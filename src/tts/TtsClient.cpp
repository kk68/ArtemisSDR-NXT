#include "tts/TtsClient.h"
#include "tts/TtsStreamDecoder.h"

#include <QHttpMultiPart>
#include <QHttpPart>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QUrl>
#include <QtEndian>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace AetherSDR {

Q_LOGGING_CATEGORY(lcTtsClient, "aether.tts.client")

namespace {

constexpr int kMaxWavBytes = 64 * 1024 * 1024;   // 64 MiB of speech is an error, not an over

TtsVoice voiceFromJson(const QJsonObject& o)
{
    TtsVoice v;
    v.id = o.value(QStringLiteral("id")).toString();
    v.name = o.value(QStringLiteral("name")).toString();
    v.engine = o.value(QStringLiteral("engine")).toString();
    v.kind = o.value(QStringLiteral("kind")).toString();
    v.description = o.value(QStringLiteral("description")).toString();
    v.language = o.value(QStringLiteral("language")).toString();
    v.style = o.value(QStringLiteral("style")).toString();
    v.builtin = o.value(QStringLiteral("builtin")).toBool(false);
    return v;
}

} // namespace

TtsClient::TtsClient(QObject* parent)
    : QObject(parent)
    , m_nam(std::make_unique<QNetworkAccessManager>())
{
    m_nam->setTransferTimeout(m_timeoutMs);
}

TtsClient::~TtsClient()
{
    cancelAll();
}

void TtsClient::setBaseUrl(const QString& url)
{
    QString u = url.trimmed();
    while (u.endsWith(QLatin1Char('/'))) {
        u.chop(1);
    }
    m_baseUrl = u;
}

QNetworkRequest TtsClient::makeRequest(const QString& path) const
{
    QNetworkRequest req(QUrl(m_baseUrl + path));
    req.setTransferTimeout(m_timeoutMs);
    if (!m_apiKey.isEmpty()) {
        req.setRawHeader("Authorization", "Bearer " + m_apiKey.toUtf8());
    }
    return req;
}

int TtsClient::track(QNetworkReply* reply, Kind kind, const QString& subject)
{
    const int id = m_nextId++;
    ++m_inFlight;
    m_replies.append(reply);
    auto decoder = std::make_shared<TtsStreamDecoder>();
    auto readStream = [this, reply, id, kind, decoder] {
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status >= 200 && status < 300 && (kind == Kind::Speech || kind == Kind::Preview)
            && reply->header(QNetworkRequest::ContentTypeHeader).toString().startsWith(
                QLatin1String("application/x-ndjson"))) {
            reply->setProperty("ttsStream", true);
            QList<TtsAudio> chunks;
            if (!decoder->append(reply->readAll(), &chunks)) {
                reply->abort();
                return;
            }
            for (const TtsAudio& audio : chunks) {
                if (!m_replies.contains(reply)) {
                    break; // A previous chunk can synchronously trigger Stop.
                }
                emit speechReady(id, audio);
            }
        } else if (reply->bytesAvailable() > kMaxWavBytes) {
            reply->abort();
        }
    };
    connect(reply, &QIODevice::readyRead, this, readStream);
    connect(reply, &QNetworkReply::finished, this, [this, reply, id, kind, subject, decoder, readStream] {
        readStream();
        if (!m_replies.removeOne(reply)) {
            return;
        }
        --m_inFlight;
        if (reply->property("ttsStream").toBool()) {
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            if (reply->error() == QNetworkReply::NoError && status >= 200 && status < 300
                && decoder->finish()) {
                emit speechFinished(id);
            } else {
                emit requestFailed(id, decoder->error().isEmpty()
                    ? reply->errorString() : decoder->error());
            }
        } else {
            finish(reply, id, kind, subject);
        }
        reply->deleteLater();
    });
    return id;
}

void TtsClient::cancelAll()
{
    const QList<QNetworkReply*> replies = m_replies;
    m_replies.clear();
    for (QNetworkReply* r : replies) {
        disconnect(r, nullptr, this, nullptr);
        r->abort();
        r->deleteLater();
    }
    m_inFlight = 0;
}

QString TtsClient::errorText(QNetworkReply* reply, const QByteArray& body)
{
    const QJsonDocument doc = QJsonDocument::fromJson(body);
    if (doc.isObject()) {
        const QString msg = doc.object().value(QStringLiteral("error")).toString();
        if (!msg.isEmpty()) {
            return msg;
        }
    }
    if (reply->error() != QNetworkReply::NoError) {
        return reply->errorString();
    }
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    return QStringLiteral("HTTP %1").arg(status);
}

int TtsClient::checkHealth()
{
    return track(m_nam->get(makeRequest(QStringLiteral("/health"))), Kind::Health);
}

int TtsClient::fetchVoices()
{
    return track(m_nam->get(makeRequest(QStringLiteral("/v1/voices"))), Kind::Voices);
}

int TtsClient::synthesize(const QString& text, const QString& voiceId,
                          const QString& instructions, double speed, const QString& engine)
{
    QJsonObject body;
    body.insert(QStringLiteral("input"), text);
    body.insert(QStringLiteral("voice"), voiceId);
    body.insert(QStringLiteral("model"), engine.isEmpty() ? QStringLiteral("auto") : engine);
    body.insert(QStringLiteral("response_format"), QStringLiteral("wav"));
    body.insert(QStringLiteral("speed"), speed);
    if (!instructions.isEmpty()) {
        body.insert(QStringLiteral("instructions"), instructions);
    }
    QNetworkRequest req = makeRequest(QStringLiteral("/v1/audio/speech"));
    req.setHeader(QNetworkRequest::ContentTypeHeader, QByteArrayLiteral("application/json"));
    req.setRawHeader("Accept", "application/x-ndjson, audio/wav");
    return track(m_nam->post(req, QJsonDocument(body).toJson(QJsonDocument::Compact)),
                 Kind::Speech);
}

int TtsClient::preview(const QString& voiceId)
{
    return track(m_nam->get(makeRequest(QStringLiteral("/v1/voices/%1/preview")
                                            .arg(QString::fromUtf8(QUrl::toPercentEncoding(voiceId))))),
                 Kind::Preview);
}

int TtsClient::cloneVoice(const QString& name, const QByteArray& wav, const QString& transcript,
                          const QString& engine, const QString& style)
{
    auto* multi = new QHttpMultiPart(QHttpMultiPart::FormDataType);
    auto addText = [multi](const QString& field, const QString& value) {
        if (value.isEmpty()) {
            return;
        }
        QHttpPart part;
        part.setHeader(QNetworkRequest::ContentDispositionHeader,
                       QStringLiteral("form-data; name=\"%1\"").arg(field));
        part.setBody(value.toUtf8());
        multi->append(part);
    };
    QHttpPart filePart;
    filePart.setHeader(QNetworkRequest::ContentTypeHeader, QByteArrayLiteral("audio/wav"));
    filePart.setHeader(QNetworkRequest::ContentDispositionHeader,
                       QByteArrayLiteral("form-data; name=\"file\"; filename=\"reference.wav\""));
    filePart.setBody(wav);
    multi->append(filePart);
    addText(QStringLiteral("name"), name);
    addText(QStringLiteral("transcript"), transcript);
    addText(QStringLiteral("engine"), engine);
    addText(QStringLiteral("style"), style);
    QNetworkReply* reply = m_nam->post(makeRequest(QStringLiteral("/v1/voices/clone")), multi);
    multi->setParent(reply);
    return track(reply, Kind::Clone);
}

int TtsClient::designVoice(const QString& name, const QString& description, const QString& style)
{
    QJsonObject body;
    body.insert(QStringLiteral("name"), name);
    body.insert(QStringLiteral("description"), description);
    if (!style.isEmpty()) {
        body.insert(QStringLiteral("style"), style);
    }
    QNetworkRequest req = makeRequest(QStringLiteral("/v1/voices/design"));
    req.setHeader(QNetworkRequest::ContentTypeHeader, QByteArrayLiteral("application/json"));
    return track(m_nam->post(req, QJsonDocument(body).toJson(QJsonDocument::Compact)), Kind::Design);
}

int TtsClient::copyVoice(const QString& voiceId, const QString& name, const QString& style)
{
    QJsonObject body;
    body.insert(QStringLiteral("name"), name);
    body.insert(QStringLiteral("style"), style);
    QNetworkRequest req = makeRequest(QStringLiteral("/v1/voices/%1/copy")
                                          .arg(QString::fromUtf8(QUrl::toPercentEncoding(voiceId))));
    req.setHeader(QNetworkRequest::ContentTypeHeader, QByteArrayLiteral("application/json"));
    return track(m_nam->post(req, QJsonDocument(body).toJson(QJsonDocument::Compact)), Kind::Copy);
}

int TtsClient::deleteVoice(const QString& voiceId)
{
    return track(m_nam->deleteResource(makeRequest(QStringLiteral("/v1/voices/%1")
                                                       .arg(QString::fromUtf8(QUrl::toPercentEncoding(voiceId))))),
                 Kind::Delete, voiceId);
}

void TtsClient::finish(QNetworkReply* reply, int id, Kind kind, const QString& subject)
{
    const QByteArray body = reply->readAll();
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const bool ok = reply->error() == QNetworkReply::NoError && status >= 200 && status < 300;

    if (kind == Kind::Health) {
        if (!ok) {
            TtsHealth down;
            down.error = errorText(reply, body);
            emit healthResult(id, false, down.error);
            emit healthChecked(id, down);
            return;
        }
        const TtsHealth health = parseHealth(body);
        emit healthResult(id, true, health.summary());
        emit healthChecked(id, health);
        return;
    }
    if (!ok) {
        const QString err = errorText(reply, body);
        qCWarning(lcTtsClient) << "request" << id << "failed:" << err;
        emit requestFailed(id, err);
        return;
    }
    switch (kind) {
    case Kind::Voices: {
        QString err;
        const QList<TtsVoice> voices = parseVoices(body, &err);
        if (!err.isEmpty()) {
            emit requestFailed(id, err);
        } else {
            emit voicesReady(id, voices);
        }
        break;
    }
    case Kind::Speech:
    case Kind::Preview: {
        TtsAudio audio;
        QString err;
        if (!decodeWav(body, &audio, &err)) {
            emit requestFailed(id, err);
        } else {
            emit speechReady(id, audio);
            emit speechFinished(id);
        }
        break;
    }
    case Kind::Clone:
    case Kind::Design:
    case Kind::Copy: {
        const QJsonObject o = QJsonDocument::fromJson(body).object().value(QStringLiteral("voice")).toObject();
        if (o.isEmpty()) {
            emit requestFailed(id, QStringLiteral("server returned no voice"));
        } else {
            emit voiceCreated(id, voiceFromJson(o));
        }
        break;
    }
    case Kind::Delete:
        emit voiceDeleted(id, subject);
        break;
    case Kind::Health:
        break;
    }
}

QString TtsHealth::summary() const
{
    QStringList parts;
    for (auto it = engineStates.constBegin(); it != engineStates.constEnd(); ++it) {
        parts << QStringLiteral("%1: %2").arg(it.key(), it.value());
    }
    return parts.join(QStringLiteral(", "));
}

TtsHealth TtsClient::parseHealth(const QByteArray& json)
{
    TtsHealth health;
    health.reachable = true;
    const QJsonObject o = QJsonDocument::fromJson(json).object();
    const QJsonObject engines = o.value(QStringLiteral("engines")).toObject();
    for (auto it = engines.constBegin(); it != engines.constEnd(); ++it) {
        const QJsonObject e = it.value().toObject();
        health.engineStates.insert(it.key(), e.value(QStringLiteral("state")).toString());
        health.engineErrors.insert(it.key(), e.value(QStringLiteral("error")).toString());
    }
    health.voices = o.value(QStringLiteral("voices")).toInt(0);
    return health;
}

QList<TtsVoice> TtsClient::parseVoices(const QByteArray& json, QString* error)
{
    QJsonParseError perr{};
    const QJsonDocument doc = QJsonDocument::fromJson(json, &perr);
    if (perr.error != QJsonParseError::NoError || !doc.isObject()) {
        if (error != nullptr) {
            *error = QStringLiteral("voice list is not JSON: %1").arg(perr.errorString());
        }
        return {};
    }
    QList<TtsVoice> out;
    const QJsonArray arr = doc.object().value(QStringLiteral("voices")).toArray();
    for (const QJsonValue& v : arr) {
        const TtsVoice voice = voiceFromJson(v.toObject());
        if (!voice.id.isEmpty()) {
            out.append(voice);
        }
    }
    return out;
}

bool TtsClient::decodeWav(const QByteArray& wav, TtsAudio* out, QString* error)
{
    auto fail = [error](const QString& why) {
        if (error != nullptr) {
            *error = why;
        }
        return false;
    };
    if (out == nullptr) {
        return fail(QStringLiteral("no output"));
    }
    if (wav.size() > kMaxWavBytes) {
        return fail(QStringLiteral("speech reply too large"));
    }
    if (wav.size() < 12 || std::memcmp(wav.constData(), "RIFF", 4) != 0
        || std::memcmp(wav.constData() + 8, "WAVE", 4) != 0) {
        return fail(QStringLiteral("reply is not a WAV file"));
    }
    const auto* p = reinterpret_cast<const uchar*>(wav.constData());
    const qsizetype n = wav.size();
    qsizetype pos = 12;
    quint16 format = 0;
    quint16 channels = 0;
    quint32 rate = 0;
    quint16 bits = 0;
    bool haveFmt = false;
    while (pos + 8 <= n) {
        const char* tag = wav.constData() + pos;
        const quint32 size = qFromLittleEndian<quint32>(p + pos + 4);
        pos += 8;
        if (size > static_cast<quint32>(n - pos)) {
            return fail(QStringLiteral("WAV chunk runs past the end"));
        }
        if (std::memcmp(tag, "fmt ", 4) == 0) {
            if (size < 16) {
                return fail(QStringLiteral("WAV fmt chunk too short"));
            }
            format = qFromLittleEndian<quint16>(p + pos);
            channels = qFromLittleEndian<quint16>(p + pos + 2);
            rate = qFromLittleEndian<quint32>(p + pos + 4);
            bits = qFromLittleEndian<quint16>(p + pos + 14);
            if (format == 0xFFFE && size >= 26) {          // WAVE_FORMAT_EXTENSIBLE
                format = qFromLittleEndian<quint16>(p + pos + 24);
            }
            haveFmt = true;
        } else if (std::memcmp(tag, "data", 4) == 0) {
            if (!haveFmt) {
                return fail(QStringLiteral("WAV data before fmt"));
            }
            if (channels < 1 || channels > 2 || rate < 8000 || rate > 192000) {
                return fail(QStringLiteral("unsupported WAV layout (%1 ch, %2 Hz)")
                                .arg(channels).arg(rate));
            }
            const bool pcm16 = format == 1 && bits == 16;
            const bool f32 = format == 3 && bits == 32;
            if (!pcm16 && !f32) {
                return fail(QStringLiteral("unsupported WAV sample format"));
            }
            const int bytesPerSample = pcm16 ? 2 : 4;
            if (size == 0 || size % (bytesPerSample * channels) != 0) {
                return fail(QStringLiteral("empty or incomplete WAV frames"));
            }
            const qsizetype frames = static_cast<qsizetype>(size) / (bytesPerSample * channels);
            out->mono.assign(static_cast<size_t>(frames), 0.0f);
            out->sampleRate = static_cast<int>(rate);
            const uchar* d = p + pos;
            for (qsizetype i = 0; i < frames; ++i) {
                float acc = 0.0f;
                for (int c = 0; c < channels; ++c) {
                    const uchar* s = d + (i * channels + c) * bytesPerSample;
                    if (pcm16) {
                        acc += static_cast<float>(qFromLittleEndian<qint16>(s)) / 32768.0f;
                    } else {
                        const quint32 bitsLe = qFromLittleEndian<quint32>(s);
                        float f = 0.0f;
                        std::memcpy(&f, &bitsLe, sizeof f);
                        acc += std::isfinite(f) ? f : 0.0f;
                    }
                }
                out->mono[static_cast<size_t>(i)] = std::clamp(acc / channels, -1.0f, 1.0f);
            }
            return true;
        }
        pos += size + (size & 1u);   // chunks are word-aligned
    }
    return fail(QStringLiteral("WAV has no data chunk"));
}

} // namespace AetherSDR
