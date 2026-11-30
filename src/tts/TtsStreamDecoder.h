#pragma once

#include "tts/TtsClient.h"
#include <QJsonDocument>
#include <QJsonObject>
#include <QtEndian>
#include <cmath>
#include <cstring>

namespace AetherSDR {

// Application speech protocol only. Bounded, fragmented NDJSON carrying
// little-endian mono float PCM; an explicit terminal record detects truncation.
class TtsStreamDecoder {
public:
    bool append(const QByteArray& bytes, QList<TtsAudio>* chunks)
    {
        m_total += bytes.size();
        if (m_total > 64 * 1024 * 1024) {
            return fail("Speech stream too large");
        }
        m_buffer += bytes;
        qsizetype end;
        while ((end = m_buffer.indexOf('\n')) >= 0) {
            if (end > 1024 * 1024 || m_done) {
                return fail("Invalid speech stream record");
            }
            const QByteArray line = m_buffer.left(end);
            m_buffer.remove(0, end + 1);
            QJsonParseError parse{};
            const QJsonDocument doc = QJsonDocument::fromJson(line, &parse);
            if (parse.error != QJsonParseError::NoError || !doc.isObject()) {
                return fail("Invalid speech stream JSON");
            }
            const QJsonObject obj = doc.object();
            if (obj.contains("error")) {
                m_error = obj.value("error").toString();
                if (m_error.isEmpty()) {
                    m_error = QStringLiteral("Speech server failed");
                }
                return false;
            }
            if (obj.value("done").toBool()) {
                m_done = true;
                continue;
            }
            const int rate = obj.value("sr").toInt();
            if (rate < 8000 || rate > 192000 || (m_rate && rate != m_rate)) {
                return fail("Invalid speech stream sample rate");
            }
            m_rate = rate;
            const auto decoded = QByteArray::fromBase64Encoding(
                obj.value("pcm_b64").toString().toLatin1(), QByteArray::AbortOnBase64DecodingErrors);
            if (!decoded || decoded.decoded.isEmpty() || decoded.decoded.size() % 4) {
                return fail("Invalid speech stream PCM");
            }
            TtsAudio audio;
            audio.sampleRate = rate;
            audio.streamed = true;
            audio.mono.resize(static_cast<size_t>(decoded.decoded.size() / 4));
            for (size_t i = 0; i < audio.mono.size(); ++i) {
                const quint32 bits = qFromLittleEndian<quint32>(decoded.decoded.constData() + i * 4);
                float value;
                std::memcpy(&value, &bits, sizeof value);
                if (!std::isfinite(value) || std::abs(value) > 1.0f) {
                    return fail("Invalid speech stream sample");
                }
                audio.mono[i] = value;
            }
            m_audio = true;
            chunks->append(std::move(audio));
        }
        return m_buffer.size() <= 1024 * 1024 || fail("Speech stream record too large");
    }
    bool finish()
    {
        return (m_done && m_audio && m_buffer.isEmpty() && m_error.isEmpty())
            || fail("Incomplete speech stream");
    }
    QString error() const { return m_error; }

private:
    bool fail(const char* error)
    {
        if (m_error.isEmpty()) {
            m_error = QString::fromLatin1(error);
        }
        return false;
    }
    QByteArray m_buffer;
    qsizetype m_total = 0;
    int m_rate = 0;
    bool m_done = false;
    bool m_audio = false;
    QString m_error;
};
} // namespace AetherSDR
