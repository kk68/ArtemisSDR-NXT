#include "gui/SendAssistController.h"

#include "core/AppSettings.h"
#include "core/AudioEngine.h"
#include "core/ClientTxSpeechSource.h"
#include "gui/SendAssistPanel.h"
#include "gui/SendAssistSettings.h"
#include "gui/SendAssistSettingsDialog.h"
#include "gui/VoiceModeGate.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"
#include "models/TransmitModel.h"
#include "tts/SpeechChunker.h"
#include "tts/TtsResample.h"

#include <QAudioDevice>
#include <QAudioFormat>
#include <QAudioSink>
#include <QBuffer>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLoggingCategory>
#include <QMediaDevices>
#include <QProcess>
#include <QTcpSocket>
#include <QTimer>
#include <QUrl>
#include <QtEndian>

#include <algorithm>
#include <cmath>

namespace AetherSDR {

Q_LOGGING_CATEGORY(lcSendAssist, "aether.sendassist")

namespace {

constexpr int    kPollMs = 40;
constexpr int    kMaxOverMs = 5 * 60 * 1000;      // a runaway over is unkeyed regardless
constexpr int    kRecordSeconds = 20;
constexpr int    kDspRate = 48000;
constexpr quint16 kLocalPort = 17865;
constexpr const char* kDefaultUrl = "http://127.0.0.1:17865";

QString boolText(bool on) { return on ? QStringLiteral("True") : QStringLiteral("False"); }
bool textBool(const QVariant& v, bool def)
{
    const QString s = v.toString();
    if (s.isEmpty()) {
        return def;
    }
    return s == QLatin1String("True") || s == QLatin1String("true") || s == QLatin1String("1");
}

// 16-bit mono WAV for the clone upload.
QByteArray encodeWavMono16(const std::vector<float>& mono, int rate)
{
    const quint32 dataBytes = static_cast<quint32>(mono.size() * 2);
    QByteArray wav;
    wav.reserve(44 + static_cast<int>(dataBytes));
    auto put32 = [&wav](quint32 v) { char b[4]; qToLittleEndian(v, b); wav.append(b, 4); };
    auto put16 = [&wav](quint16 v) { char b[2]; qToLittleEndian(v, b); wav.append(b, 2); };
    wav.append("RIFF", 4); put32(36 + dataBytes); wav.append("WAVE", 4);
    wav.append("fmt ", 4); put32(16); put16(1); put16(1); put32(static_cast<quint32>(rate));
    put32(static_cast<quint32>(rate) * 2); put16(2); put16(16);
    wav.append("data", 4); put32(dataBytes);
    for (const float f : mono) {
        const float c = std::clamp(f, -1.0f, 1.0f);
        put16(static_cast<quint16>(static_cast<qint16>(std::lround(c * 32767.0f))));
    }
    return wav;
}

} // namespace

SendAssistController::SendAssistController(AudioEngine* audio, RadioModel* radio,
                                           SendAssistPanel* panel, QObject* parent)
    : QObject(parent)
    , m_audio(audio)
    , m_radio(radio)
    , m_panel(panel)
{
    m_settings = new SendAssistSettingsDialog(m_panel);
    m_client = new TtsClient(this);
    m_poll = new QTimer(this);
    m_poll->setInterval(kPollMs);
    connect(m_poll, &QTimer::timeout, this, &SendAssistController::pollPlayback);
    m_healthTimer = new QTimer(this);
    m_healthTimer->setSingleShot(true);
    connect(m_healthTimer, &QTimer::timeout, this, &SendAssistController::checkServer);

    loadSettings();
    wirePanel();
    wireDialog();
    wireClient();
    wireRadio();
    // First health probe as soon as the event loop runs; the result
    // schedules the next one at a cadence that depends on the state.
    scheduleHealthCheck(0);
}

SendAssistController::~SendAssistController()
{
    // QWidget tears down sibling controls before deleting QObject children.
    // The panel's QPointer can still be non-null while its buttons are gone.
    m_panel = nullptr;
    stop();
    stopLocalPlayback();
}

PersistentDialog* SendAssistController::settingsDialog() const
{
    return m_settings;
}

// ------------------------------------------------------------- settings ---
void SendAssistController::loadSettings()
{
    using namespace SendAssistSettings;
    const QString url = value(QStringLiteral("ServerUrl"), QString::fromLatin1(kDefaultUrl)).toString();
    m_client->setBaseUrl(url.isEmpty() ? QString::fromLatin1(kDefaultUrl) : url);
    m_settings->setServerUrl(m_client->baseUrl());

    m_voiceId = value(QStringLiteral("VoiceId"), QStringLiteral("qwen-ryan")).toString();
    m_voiceName = value(QStringLiteral("VoiceName"), QStringLiteral("Ryan")).toString();
    m_style = value(QStringLiteral("Style")).toString();
    m_speedPct = std::clamp(value(QStringLiteral("SpeedPct"), QStringLiteral("100")).toInt(), 50, 200);
    m_levelDb = std::clamp(value(QStringLiteral("LevelDb"), QStringLiteral("-6")).toInt(), -30, 0);
    m_tailMs = std::clamp(value(QStringLiteral("TailMs"), QStringLiteral("300")).toInt(), 0, 3000);
    m_phonetics.phoneticCallsigns = textBool(value(QStringLiteral("PhoneticCallsigns")), true);
    m_phonetics.spokenDigits = textBool(value(QStringLiteral("SpokenDigits")), true);
    m_phonetics.spellInitialisms = textBool(value(QStringLiteral("SpellInitialisms")), true);
    m_phonetics.niner = textBool(value(QStringLiteral("Niner")), false);
    const QString pronunciations = value(QStringLiteral("Pronunciations")).toString();
    QString pronunciationError;
    if (!hamParsePronunciations(pronunciations, &m_phonetics.pronunciations, &pronunciationError)) {
        qCWarning(lcSendAssist) << "Ignoring invalid stored pronunciations:" << pronunciationError;
    }
    m_settings->setPronunciations(pronunciations);

    m_panel->setCurrentVoice(m_voiceId, m_voiceName);
    m_panel->setStyle(m_style);
    m_panel->setSpeedPct(m_speedPct);
    m_settings->setPhoneticCallsigns(m_phonetics.phoneticCallsigns);
    m_settings->setSpokenDigits(m_phonetics.spokenDigits);
    m_settings->setSpellInitialisms(m_phonetics.spellInitialisms);
    m_settings->setNiner(m_phonetics.niner);
    m_settings->setLevelDb(m_levelDb);
    m_settings->setTailMs(m_tailMs);
    for (int i = 0; i < kMacroCount; ++i) {
        const QString name = value(macroNameField(i)).toString();
        const QString text = value(macroTextField(i)).toString();
        m_settings->setMacro(i, name, text);
        m_panel->setMacro(i, name, text);
    }
    if (auto* src = m_audio ? m_audio->clientTxSpeechSource() : nullptr) {
        src->setLevelDb(static_cast<float>(m_levelDb));
    }
}

void SendAssistController::applyPhonetics()
{
    using namespace SendAssistSettings;
    m_phonetics.phoneticCallsigns = m_settings->phoneticCallsigns();
    m_phonetics.spokenDigits = m_settings->spokenDigits();
    m_phonetics.spellInitialisms = m_settings->spellInitialisms();
    m_phonetics.niner = m_settings->niner();
    if (hamParsePronunciations(m_settings->pronunciations(), &m_phonetics.pronunciations)) {
        setValue(QStringLiteral("Pronunciations"), m_settings->pronunciations());
    }
    setValue(QStringLiteral("PhoneticCallsigns"), boolText(m_phonetics.phoneticCallsigns));
    setValue(QStringLiteral("SpokenDigits"), boolText(m_phonetics.spokenDigits));
    setValue(QStringLiteral("SpellInitialisms"), boolText(m_phonetics.spellInitialisms));
    setValue(QStringLiteral("Niner"), boolText(m_phonetics.niner));
}

// --------------------------------------------------------------- wiring ---
void SendAssistController::wirePanel()
{
    connect(m_panel, &SendAssistPanel::speakRequested, this, &SendAssistController::speak);
    connect(m_panel, &SendAssistPanel::stopRequested, this, &SendAssistController::stop);
    connect(m_panel, &SendAssistPanel::previewRequested, this, &SendAssistController::previewText);
    connect(m_panel, &SendAssistPanel::macroRequested, this, [this](int idx) {
        const QString text = m_settings->macroText(idx);
        if (!text.isEmpty()) {
            speak(text);
        }
    });
    connect(m_panel, &SendAssistPanel::voiceChanged, this, [this](const QString& id) {
        if (id.isEmpty()) {
            return;
        }
        m_voiceId = id;
        for (const TtsVoice& v : m_voices) {
            if (v.id == id) {
                m_voiceName = v.name;
            }
        }
        SendAssistSettings::setValue(QStringLiteral("VoiceId"), m_voiceId);
        SendAssistSettings::setValue(QStringLiteral("VoiceName"), m_voiceName);
    });
    connect(m_panel, &SendAssistPanel::styleChanged, this, [this](const QString& style) {
        m_style = style;
        SendAssistSettings::setValue(QStringLiteral("Style"), m_style);
    });
    connect(m_panel, &SendAssistPanel::speedChanged, this, [this](int pct) {
        m_speedPct = pct;
        SendAssistSettings::setValue(QStringLiteral("SpeedPct"), QString::number(pct));
    });
    connect(m_panel, &SendAssistPanel::settingsRequested, this, [this] {
        ensureLibraryLoaded();
        m_settings->show();
        m_settings->raise();
        m_settings->activateWindow();
    });
    connect(m_panel, &SendAssistPanel::startServiceRequested, this,
            &SendAssistController::launchLocalService);
    m_panel->setTransmitAllowed(m_txAllowed);
}

void SendAssistController::wireDialog()
{
    connect(m_settings, &SendAssistSettingsDialog::serverUrlChanged, this, [this](const QString& url) {
        m_client->setBaseUrl(url.isEmpty() ? QString::fromLatin1(kDefaultUrl) : url);
        SendAssistSettings::setValue(QStringLiteral("ServerUrl"), m_client->baseUrl());
        m_libraryLoaded = false;
        ensureLibraryLoaded();
    });
    connect(m_settings, &SendAssistSettingsDialog::startServiceRequested, this,
            &SendAssistController::launchLocalService);
    connect(m_settings, &SendAssistSettingsDialog::refreshVoicesRequested, this, [this] {
        m_libraryLoaded = false;
        ensureLibraryLoaded();
    });
    connect(m_settings, &SendAssistSettingsDialog::previewVoiceRequested, this,
            &SendAssistController::previewVoice);
    connect(m_settings, &SendAssistSettingsDialog::designVoiceRequested, this,
            [this](const QString& name, const QString& desc, const QString& style) {
        m_settings->setLibraryStatus(tr("Designing “%1”…").arg(name));
        m_client->designVoice(name, desc, style);
    });
    connect(m_settings, &SendAssistSettingsDialog::cloneFileRequested, this,
            [this](const QString& name, const QString& path, const QString& transcript) {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) {
            m_settings->setLibraryStatus(tr("Could not read %1").arg(QFileInfo(path).fileName()));
            return;
        }
        if (f.size() > 50 * 1024 * 1024) {
            m_settings->setLibraryStatus(tr("Reference clip is too large (50 MB max)."));
            return;
        }
        const QByteArray data = f.read(50 * 1024 * 1024 + 1);
        m_settings->setLibraryStatus(tr("Uploading “%1”…").arg(name));
        m_client->cloneVoice(name, data, transcript, QStringLiteral("qwen"), QString());
    });
    connect(m_settings, &SendAssistSettingsDialog::recordVoiceRequested, this,
            &SendAssistController::startRecording);
    connect(m_settings, &SendAssistSettingsDialog::styledCopyRequested, this,
            [this](const QString& id, const QString& name, const QString& style) {
        m_client->copyVoice(id, name, style);
    });
    connect(m_settings, &SendAssistSettingsDialog::deleteVoiceRequested, this,
            [this](const QString& id) { m_client->deleteVoice(id); });
    connect(m_settings, &SendAssistSettingsDialog::phoneticsChanged, this,
            &SendAssistController::applyPhonetics);
    connect(m_settings, &SendAssistSettingsDialog::levelDbChanged, this, [this](int db) {
        m_levelDb = db;
        SendAssistSettings::setValue(QStringLiteral("LevelDb"), QString::number(db));
        if (auto* src = m_audio ? m_audio->clientTxSpeechSource() : nullptr) {
            src->setLevelDb(static_cast<float>(db));
        }
    });
    connect(m_settings, &SendAssistSettingsDialog::tailMsChanged, this, [this](int ms) {
        m_tailMs = ms;
        SendAssistSettings::setValue(QStringLiteral("TailMs"), QString::number(ms));
    });
    connect(m_settings, &SendAssistSettingsDialog::macroChanged, this,
            [this](int idx, const QString& name, const QString& text) {
        SendAssistSettings::setValue(SendAssistSettings::macroNameField(idx), name);
        SendAssistSettings::setValue(SendAssistSettings::macroTextField(idx), text);
        m_panel->setMacro(idx, name, text);
    });
}

void SendAssistController::wireClient()
{
    connect(m_client, &TtsClient::speechFinished, this, &SendAssistController::onSpeechFinished);
    connect(m_client, &TtsClient::speechReady, this, &SendAssistController::onSpeechReady);
    connect(m_client, &TtsClient::requestFailed, this, &SendAssistController::onRequestFailed);
    connect(m_client, &TtsClient::voicesReady, this, [this](int, const QList<TtsVoice>& voices) {
        onVoicesReady(voices);
    });
    connect(m_client, &TtsClient::healthChecked, this, [this](int, const TtsHealth& health) {
        onHealthChecked(health);
    });
    connect(m_client, &TtsClient::voiceCreated, this, [this](int, const TtsVoice& v) {
        m_settings->setLibraryStatus(tr("Added “%1”.").arg(v.name));
        m_libraryLoaded = false;
        ensureLibraryLoaded();
    });
    connect(m_client, &TtsClient::voiceDeleted, this, [this](int, const QString&) {
        m_settings->setLibraryStatus(tr("Voice removed."));
        m_libraryLoaded = false;
        ensureLibraryLoaded();
    });
}

void SendAssistController::wireRadio()
{
    if (m_radio == nullptr) {
        return;
    }
    connect(&m_radio->transmitModel(), &TransmitModel::moxChanged, this,
            &SendAssistController::onMoxChanged);
    connect(m_radio, &RadioModel::connectionStateChanged, this, [this](bool connected) {
        if (!connected) {
            stop();
        }
    });
    connect(&m_radio->transmitModel(), &TransmitModel::pttBlocked, this, [this](const QString& msg) {
        if (m_pttRequested && !m_keyed) {
            finishOver(tr("Blocked: %1").arg(msg));
        }
    });
}

void SendAssistController::setTransmitAllowed(bool allowed)
{
    m_txAllowed = allowed;
    m_panel->setTransmitAllowed(allowed);
    if (!allowed && m_speaking) {
        stop();
    }
}

void SendAssistController::ensureLibraryLoaded()
{
    if (m_libraryLoaded) {
        return;
    }
    m_healthRequest = m_client->checkHealth();
}

void SendAssistController::checkServer()
{
    m_healthRequest = m_client->checkHealth();
}

void SendAssistController::scheduleHealthCheck(int ms)
{
    m_healthTimer->start(std::max(0, ms));
}

bool SendAssistController::serviceIsLocal() const
{
    const QString host = QUrl(m_client->baseUrl()).host().toLower();
    return host == QLatin1String("127.0.0.1") || host == QLatin1String("localhost")
        || host == QLatin1String("::1");
}

void SendAssistController::applyServiceState(SendAssistPanel::ServiceState state, const QString& detail)
{
    if (state != m_serviceState) {
        qCInfo(lcSendAssist) << "speech service" << static_cast<int>(state) << detail;
    }
    m_serviceState = state;
    if (m_panel) {
        m_panel->setServiceState(state, detail);
    }
}

// Health -> light. Cadence: 3 s while it is coming up, 30 s while ready,
// 15 s while down, so a service that dies (WSL restart, reboot) shows red
// within half a minute and one that is starting turns green within seconds.
void SendAssistController::onHealthChecked(const TtsHealth& health)
{
    using S = SendAssistPanel::ServiceState;
    constexpr qint64 kLaunchGraceMs = 30 * 60 * 1000;   // first start may download models
    S state = S::Down;
    QString detail;
    int nextMs = 15000;

    if (!health.reachable) {
        m_settings->setServerStatus(tr("Not reachable: %1").arg(health.error));
        if (m_serviceLaunchPending && m_serviceLaunched.elapsed() < kLaunchGraceMs) {
            state = S::Starting;
            detail = tr("Starting the local speech service (%1 s)… %2")
                         .arg(m_serviceLaunched.elapsed() / 1000).arg(health.error);
            nextMs = 3000;
        } else if (m_serviceLaunchPending) {
            m_serviceLaunchPending = false;
            state = S::Failed;
            detail = tr("The speech service did not come up: %1").arg(health.error);
        } else {
            state = S::Down;
            detail = health.error;
        }
    } else {
        m_settings->setServerStatus(tr("Connected (%1)").arg(health.summary()));
        bool anyReady = false;
        bool anyLoading = false;
        QStringList problems;
        for (auto it = health.engineStates.constBegin(); it != health.engineStates.constEnd(); ++it) {
            const QString s = it.value();
            if (s == QLatin1String("ready")) {
                anyReady = true;
            } else if (s == QLatin1String("loading")) {
                anyLoading = true;
            } else if (s == QLatin1String("error") || s == QLatin1String("missing")) {
                const QString why = health.engineErrors.value(it.key());
                problems << (why.isEmpty() ? QStringLiteral("%1: %2").arg(it.key(), s)
                                           : QStringLiteral("%1: %2").arg(it.key(), why));
            } else {
                anyReady = true;   // idle worker: the server accepts requests and starts it on demand
            }
        }
        if (anyReady || health.engineStates.isEmpty()) {
            m_serviceLaunchPending = false;
            state = S::Ready;
            detail = health.engineStates.isEmpty() ? tr("Connected") : health.summary();
            nextMs = 30000;
        } else if (anyLoading) {
            state = S::Loading;
            detail = tr("Loading models… %1").arg(health.summary());
            nextMs = 3000;
        } else {
            m_serviceLaunchPending = false;
            state = S::Failed;
            detail = problems.join(QStringLiteral("; "));
        }
    }
    applyServiceState(state, detail);
    if (state == S::Ready && !m_libraryLoaded) {
        m_voicesRequest = m_client->fetchVoices();
    }
    scheduleHealthCheck(nextMs);
}

void SendAssistController::launchLocalService()
{
    using S = SendAssistPanel::ServiceState;
    if (!serviceIsLocal()) {
        const QString msg = tr("Server URL %1 is not this machine; start the service there.")
                                .arg(m_client->baseUrl());
        applyServiceState(S::Failed, msg);
        m_settings->setServerStatus(msg);
        return;
    }
    QString error;
    if (startLocalService(&error)) {
        m_serviceLaunchPending = true;
        m_serviceLaunched.restart();
        applyServiceState(S::Starting, tr("Starting the local speech service…"));
        m_settings->setServerStatus(tr("Starting the local speech service… the first "
                                       "start installs the runtime and downloads about "
                                       "12 GB of models."));
        scheduleHealthCheck(3000);
    } else {
        applyServiceState(S::Failed, error);
        m_settings->setServerStatus(error);
    }
}

bool SendAssistController::ensureServiceForRequest()
{
    using S = SendAssistPanel::ServiceState;
    if (m_serviceState != S::Down && m_serviceState != S::Failed) {
        return true;
    }
    if (!serviceIsLocal()) {
        setStatus(tr("Speech server %1 is not reachable").arg(m_client->baseUrl()));
        return false;
    }
    launchLocalService();
    setStatus(m_serviceState == S::Starting
                  ? tr("Speech service starting — try again when the light turns green")
                  : tr("Speech service could not be started"));
    return false;
}

void SendAssistController::setStatus(const QString& text)
{
    if (m_panel) {
        m_panel->setStatus(text);
    }
}

void SendAssistController::onVoicesReady(const QList<TtsVoice>& voices)
{
    m_voices = voices;
    m_libraryLoaded = true;
    QList<QPair<QString, QString>> picker;
    for (const TtsVoice& v : voices) {
        QString label = v.name;
        if (v.kind == QLatin1String("cloned")) {
            label += QStringLiteral(" ★");
        } else if (v.kind == QLatin1String("designed")) {
            label += QStringLiteral(" ✎");
        }
        picker.append({v.id, label});
    }
    m_panel->setVoices(picker);
    m_panel->setCurrentVoice(m_voiceId, m_voiceName);
    m_settings->setVoices(voices);
    m_settings->setLibraryStatus(tr("%1 voices. Cloned voices are marked ★, designed ✎.")
                                     .arg(voices.size()));
}

// ----------------------------------------------------------------- over ---
void SendAssistController::speak(const QString& rawText)
{
    if (!ensureServiceForRequest()) {
        return;
    }
    const QString text = rawText.trimmed();
    if (text.isEmpty() || m_speaking) {
        return;
    }
    if (text.size() > 4000) {
        setStatus(tr("An over is limited to 4000 characters"));
        return;
    }
    if (!m_txAllowed) {
        setStatus(tr("Transmit slice is not in a voice mode"));
        return;
    }
    if (m_audio == nullptr || m_audio->clientTxSpeechSource() == nullptr) {
        setStatus(tr("No audio engine"));
        return;
    }
    if (!m_audio->isTxStreaming()) {
        setStatus(tr("PC microphone path is not running — enable PC audio for TX"));
        return;
    }
    if (!m_radio || !m_radio->isConnected() || m_radio->transmitModel().isMox()
        || m_radio->transmitModel().isTuning()) {
        setStatus(tr("Send Assist requires a connected radio in receive"));
        return;
    }
    if (m_voiceId.isEmpty()) {
        setStatus(tr("Pick a voice first"));
        return;
    }
    stopLocalPlayback();

    const QString prepared = hamSpeechPrepare(text, m_phonetics);
    const QStringList chunks = speechChunks(prepared);
    if (chunks.isEmpty()) {
        return;
    }

    m_speaking = true;
    emit speakingChanged(true);
    m_keyed = false;
    m_pttRequested = false;
    m_draining = false;
    m_chunkCount = chunks.size();
    m_nextToEnqueue = 0;
    m_delivered = 0;
    m_received = 0;
    m_completedSentences = 0;
    m_txResampler.reset();
    m_requestToChunk.clear();
    m_ready.clear();
    m_overStarted.start();
    m_panel->setSpeaking(true);
    setStatus(tr("Rendering %1 sentence(s)…").arg(m_chunkCount));
    qCInfo(lcSendAssist) << "over:" << m_chunkCount << "chunks, voice" << m_voiceId;

    // One request at a time: the GPU serializes synthesis anyway. Parallel
    // HTTP requests time out in its queue and keep rendering after Stop.
    m_chunks = chunks;
    const int req = m_client->synthesize(chunks.first(), m_voiceId, m_style, m_speedPct / 100.0);
    m_requestToChunk.insert(req, 0);
    m_poll->start();
}

void SendAssistController::stop()
{
    emit stopped();
    m_previewRequest = -1;
    disconnect(m_recordConn);
    m_recording = false;
    m_recordMono.clear();
    stopLocalPlayback();
    if (m_panel) {
        m_panel->setBusy(false);
    }
    m_client->cancelAll();
    if (!m_speaking && !m_pttRequested) {
        return;
    }
    finishOver(tr("Stopped"));
}

std::unique_ptr<ClientTxSpeechSource::Clip>
SendAssistController::makeClip(const TtsAudio& audio, uint32_t seq)
{
    auto clip = std::make_unique<ClientTxSpeechSource::Clip>();
    clip->sequence = seq;
    // Preserve filter history between PCM packets on the GUI thread; the
    // audio thread only consumes ready-to-play 48 kHz samples.
    clip->fadeEdges = !audio.streamed;
    clip->mono = audio.streamed ? m_txResampler.append(audio.mono, audio.sampleRate)
                                : ttsResampleMono(audio.mono, audio.sampleRate, kDspRate);
    return clip;
}

void SendAssistController::onSpeechReady(int requestId, const TtsAudio& audio)
{
    if (requestId == m_previewRequest) {
        playLocally(audio);
        return;
    }
    const auto it = m_requestToChunk.constFind(requestId);
    if (it == m_requestToChunk.constEnd() || !m_speaking) {
        return;
    }
    auto clip = makeClip(audio, ++m_sequence);
    if (!clip->mono.empty()) {
        size_t pending = clip->mono.size();
        for (const auto& entry : m_ready) {
            pending += entry.second->mono.size();
        }
        if (pending > 12 * 1024 * 1024) {
            stop();
            setStatus(tr("Stopped: speech buffer exceeded limit"));
            return;
        }
        m_ready[m_received++] = std::move(clip);
    }
    enqueueReady();
}

void SendAssistController::onSpeechFinished(int requestId)
{
    if (requestId == m_previewRequest) {
        m_previewRequest = -1;
        m_panel->setBusy(false);
        pumpLocalPlayback();
        return;
    }
    const auto it = m_requestToChunk.constFind(requestId);
    if (it == m_requestToChunk.constEnd() || !m_speaking) {
        return;
    }
    const int index = it.value();
    m_requestToChunk.remove(requestId);
    auto tail = m_txResampler.finish();
    if (!tail.empty()) {
        auto clip = std::make_unique<ClientTxSpeechSource::Clip>();
        clip->mono = std::move(tail);
        clip->sequence = ++m_sequence;
        clip->fadeEdges = false;
        m_ready[m_received++] = std::move(clip);
    }
    ++m_completedSentences;
    enqueueReady();
    if (m_speaking && index + 1 < m_chunks.size()) {
        const int req = m_client->synthesize(m_chunks.at(index + 1), m_voiceId,
                                             m_style, m_speedPct / 100.0);
        m_requestToChunk.insert(req, index + 1);
    }
}

void SendAssistController::onRequestFailed(int requestId, const QString& error)
{
    if (requestId == m_previewRequest) {
        m_previewRequest = -1;
        m_panel->setBusy(false);
        stopLocalPlayback();
        setStatus(tr("Preview failed: %1").arg(error));
        return;
    }
    if (requestId == m_recordRequest) {
        m_recordRequest = -1;
        m_settings->setLibraryStatus(tr("Clone failed: %1").arg(error));
        return;
    }
    if (requestId == m_voicesRequest) {
        m_settings->setLibraryStatus(tr("Voice list: %1").arg(error));
        return;
    }
    if (m_requestToChunk.contains(requestId)) {
        qCWarning(lcSendAssist) << "chunk" << m_requestToChunk.value(requestId) << "failed:" << error;
        m_client->cancelAll();
        finishOver(tr("Speech server: %1").arg(error));
    }
}

bool SendAssistController::keyIfNeeded()
{
    if (m_keyed || m_pttRequested || m_radio == nullptr) {
        return m_keyed;
    }
    m_pttRequested = true;
    // Suppress microphone audio throughout the pending-key interval too.
    m_audio->clientTxSpeechSource()->setEnabled(true);
    setStatus(tr("Keying…"));
    m_radio->transmitModel().requestPttOn(TransmitModel::PttSource::VoiceKeyer);
    return m_keyed;
}

void SendAssistController::onMoxChanged(bool on)
{
    if (on) {
        if (m_speaking && !m_pttRequested) {
            stop(); // Another operator keying action supersedes pending speech.
            return;
        }
        if (m_pttRequested && !m_keyed) {
            m_keyed = true;
            if (auto* src = m_audio->clientTxSpeechSource()) {
                src->setLevelDb(static_cast<float>(m_levelDb));
                src->setEnabled(true);
            }
            setStatus(tr("On the air"));
            enqueueReady();
        }
        return;
    }
    // Unkeyed by anyone (our own request, the MOX button, a footswitch, the
    // radio): whatever is left is dropped at once. After our own finishOver()
    // the flags are already clear, so this is a no-op for that edge.
    if (m_audio && m_audio->clientTxSpeechSource()) {
        m_audio->clientTxSpeechSource()->setEnabled(false);
    }
    if (m_speaking || m_pttRequested) {
        m_keyed = false;   // already down; do not ask for PTT off again
        m_pttRequested = false;
        m_client->cancelAll();
        finishOver(tr("Unkeyed"));
    }
}

void SendAssistController::enqueueReady()
{
    if (!m_speaking) {
        return;
    }
    if (m_ready.count(m_nextToEnqueue) != 0 && !keyIfNeeded()) {
        return;   // waiting for the radio to come up
    }
    auto* src = m_audio->clientTxSpeechSource();
    while (m_keyed && m_ready.count(m_nextToEnqueue) != 0) {
        if (src->queuedClips() >= ClientTxSpeechSource::kQueueSlots) {
            break; // Retry from pollPlayback; never lose a rendered sentence.
        }
        auto clip = std::move(m_ready[m_nextToEnqueue]);
        if (!src->enqueue(std::move(clip))) {
            qCWarning(lcSendAssist) << "speech queue full; dropping chunk" << m_nextToEnqueue;
        }
        m_ready.erase(m_nextToEnqueue);
        ++m_nextToEnqueue;
        ++m_delivered;
    }
    if (m_keyed) {
        setStatus(tr("On the air — %1/%2").arg(std::min(m_completedSentences + 1, m_chunkCount)).arg(m_chunkCount));
    }
}

void SendAssistController::pollPlayback()
{
    if (!m_speaking) {
        m_poll->stop();
        return;
    }
    if (!m_audio || !m_audio->isTxStreaming() || !m_radio || !m_radio->isConnected()) {
        stop();
        return;
    }
    enqueueReady();
    if (m_overStarted.elapsed() > kMaxOverMs) {
        m_client->cancelAll();
        finishOver(tr("Stopped: over exceeded five minutes"));
        return;
    }
    if (!m_keyed) {
        return;
    }
    auto* src = m_audio->clientTxSpeechSource();
    const bool allDelivered = m_completedSentences == m_chunkCount && m_ready.empty();
    const bool drained = !src->isPlaying() && src->queuedClips() == 0;
    if (allDelivered && drained) {
        if (!m_draining) {
            m_draining = true;
            m_drainedSince.start();
        } else if (m_drainedSince.elapsed() >= m_tailMs) {
            finishOver(tr("Done"), true);
        }
    } else {
        m_draining = false;
    }
}

void SendAssistController::finishOver(const QString& status, bool completed)
{
    if (!completed) { emit stopped(); }
    m_poll->stop();
    const bool wantUnkey = m_pttRequested;
    if (auto* src = (m_audio ? m_audio->clientTxSpeechSource() : nullptr)) {
        src->flush();
        if (!wantUnkey) {
            src->setEnabled(false);
        }
    }
    m_speaking = false;
    m_pttRequested = false;
    m_draining = false;
    m_requestToChunk.clear();
    m_ready.clear();
    m_chunks.clear();
    m_txResampler.reset();
    if (wantUnkey && m_radio != nullptr) {
        m_radio->transmitModel().requestPttOff(TransmitModel::PttSource::VoiceKeyer);
    }
    // Quindar can defer PTT-off. Keep replacing the mic with silence until
    // the authoritative unkey edge; its downstream outro remains audible.
    if (m_audio && (!m_radio || !m_radio->transmitModel().isMox())) {
        m_audio->clientTxSpeechSource()->setEnabled(false);
    }
    m_keyed = false;
    if (m_panel) {
        m_panel->setSpeaking(false);
    }
    setStatus(status);
    emit speakingChanged(false);
}

// -------------------------------------------------------------- preview ---
void SendAssistController::previewText(const QString& text)
{
    if (!ensureServiceForRequest()) {
        return;
    }
    const QString t = text.trimmed();
    if (t.isEmpty() || m_speaking) {
        return;
    }
    stopLocalPlayback();
    const QString prepared = hamSpeechPrepare(t, m_phonetics);
    m_panel->setBusy(true);
    setStatus(tr("Rendering preview…"));
    m_previewRequest = m_client->synthesize(prepared.left(600), m_voiceId, m_style,
                                            m_speedPct / 100.0);
}

void SendAssistController::previewVoice(const QString& voiceId)
{
    if (m_speaking) {
        return;
    }
    stopLocalPlayback();
    m_settings->setLibraryStatus(tr("Rendering sample…"));
    m_panel->setBusy(true);
    m_previewRequest = m_client->preview(voiceId);
}

void SendAssistController::playLocally(const TtsAudio& audio)
{
    if (audio.mono.empty()) {
        return;
    }
    if (!m_previewSink) {
        m_previewFormat.setSampleRate(audio.sampleRate);
        m_previewFormat.setChannelCount(1);
        m_previewFormat.setSampleFormat(QAudioFormat::Float);
        const QAudioDevice dev = QMediaDevices::defaultAudioOutput();
        if (!dev.isFormatSupported(m_previewFormat)) {
            m_previewFormat.setSampleFormat(QAudioFormat::Int16);
            m_previewFormat.setChannelCount(2);
            if (!dev.isFormatSupported(m_previewFormat)) {
                setStatus(tr("Preview: output device rejects the format"));
                return;
            }
        }
        m_previewSink = new QAudioSink(dev, m_previewFormat, this);
        m_previewSink->setBufferSize(m_previewFormat.bytesForDuration(100000));
        m_previewDevice = m_previewSink->start();
        if (!m_previewDevice) {
            stopLocalPlayback();
            setStatus(tr("Preview: output device could not start"));
            return;
        }
        if (!m_previewPump) {
            m_previewPump = new QTimer(this);
            m_previewPump->setInterval(10);
            connect(m_previewPump, &QTimer::timeout, this, &SendAssistController::pumpLocalPlayback);
        }
        m_previewPump->start();
        setStatus(tr("Previewing"));
        m_settings->setLibraryStatus(tr("Playing sample."));
    }
    if (m_previewFormat.sampleRate() != audio.sampleRate
        || m_previewPcm.size() + audio.mono.size() * 4 > 64 * 1024 * 1024) {
        stopLocalPlayback();
        return;
    }
    if (m_previewFormat.sampleFormat() == QAudioFormat::Float) {
        m_previewPcm.append(reinterpret_cast<const char*>(audio.mono.data()),
                            static_cast<qsizetype>(audio.mono.size() * sizeof(float)));
    } else {
        for (float sample : audio.mono) {
            const qint16 value = static_cast<qint16>(std::lround(std::clamp(sample, -1.0f, 1.0f) * 32767.0f));
            m_previewPcm.append(reinterpret_cast<const char*>(&value), sizeof value);
            m_previewPcm.append(reinterpret_cast<const char*>(&value), sizeof value);
        }
    }
    pumpLocalPlayback();
}

void SendAssistController::pumpLocalPlayback()
{
    if (!m_previewSink || !m_previewDevice) {
        return;
    }
    if (!m_previewPcm.isEmpty()) {
        const qint64 count = std::min<qint64>(m_previewPcm.size(), m_previewSink->bytesFree());
        if (count > 0) {
            const qint64 written = m_previewDevice->write(m_previewPcm.constData(), count);
            if (written > 0) {
                m_previewPcm.remove(0, written);
            } else if (written < 0) {
                stopLocalPlayback();
            }
        }
    } else if (m_previewRequest == -1 && m_previewSink->state() == QAudio::IdleState) {
        stopLocalPlayback();
    }
}

void SendAssistController::stopLocalPlayback()
{
    if (m_previewPump) {
        m_previewPump->stop();
    }
    m_previewPcm.clear();
    m_previewDevice = nullptr;
    if (m_previewSink) {
        m_previewSink->stop();
        m_previewSink->deleteLater();
        m_previewSink = nullptr;
    }
}

// ------------------------------------------------------------ recording ---
void SendAssistController::startRecording(const QString& name, const QString& transcript)
{
    if (m_recording || m_speaking || m_audio == nullptr) {
        return;
    }
    if (!m_audio->isTxStreaming()) {
        m_settings->setLibraryStatus(tr("Recording needs the PC microphone path running "
                                        "(enable PC audio for TX)."));
        return;
    }
    m_recording = true;
    m_recordName = name;
    m_recordTranscript = transcript;
    m_recordMono.clear();
    m_recordMono.reserve(static_cast<size_t>(24000) * (kRecordSeconds + 1));
    m_recordStarted.start();
    QTimer::singleShot(kRecordSeconds * 1000, this, [this] {
        if (m_recording && m_recordStarted.elapsed() >= kRecordSeconds * 1000) {
            finishRecording();
        }
    });
    m_recordConn = connect(m_audio, &AudioEngine::txFinalMonitorPcmReady, this,
                           &SendAssistController::onTxMonitorPcm);
    m_settings->setLibraryStatus(tr("Recording %1 s — read the passage now, at your normal "
                                    "operating level.").arg(kRecordSeconds));
}

void SendAssistController::onTxMonitorPcm(const QByteArray& int16Stereo, bool /*clientLeveled*/)
{
    if (!m_recording) {
        return;
    }
    const auto* s = reinterpret_cast<const qint16*>(int16Stereo.constData());
    const int frames = std::min(static_cast<int>(int16Stereo.size() / 4),
                               24000 * kRecordSeconds - static_cast<int>(m_recordMono.size()));
    for (int i = 0; i < frames; ++i) {
        m_recordMono.push_back((static_cast<float>(s[i * 2]) + static_cast<float>(s[i * 2 + 1]))
                               / 65536.0f);
    }
    const int elapsed = static_cast<int>(m_recordStarted.elapsed() / 1000);
    m_settings->setLibraryStatus(tr("Recording… %1 s left").arg(std::max(0, kRecordSeconds - elapsed)));
    if (m_recordStarted.elapsed() >= kRecordSeconds * 1000) {
        finishRecording();
    }
}

void SendAssistController::finishRecording()
{
    disconnect(m_recordConn);
    m_recording = false;
    float peak = 0.0f;
    for (const float f : m_recordMono) {
        peak = std::max(peak, std::fabs(f));
    }
    if (m_recordMono.size() < 24000 * 3 || peak < 0.02f) {
        m_settings->setLibraryStatus(tr("Recording was silent or too short; nothing uploaded."));
        return;
    }
    if (peak < 0.5f) {
        const float g = 0.7f / peak;
        for (float& f : m_recordMono) {
            f *= g;
        }
    }
    m_settings->setLibraryStatus(tr("Uploading “%1”…").arg(m_recordName));
    m_recordRequest = m_client->cloneVoice(m_recordName, encodeWavMono16(m_recordMono, 24000),
                                           m_recordTranscript, QStringLiteral("qwen"), QString());
    m_recordMono.clear();
}

// ---------------------------------------------------------- local server ---
bool SendAssistController::startLocalService(QString* error)
{
#ifdef Q_OS_WIN
    QTcpSocket existing;
    existing.connectToHost(QStringLiteral("127.0.0.1"), kLocalPort);
    if (existing.waitForConnected(150)) {
        existing.disconnectFromHost();
        return true;
    }
    const QString serviceDir = QDir(QCoreApplication::applicationDirPath())
                                   .filePath(QStringLiteral("canary"));
    const QString serverPath = QDir(serviceDir).filePath(QStringLiteral("tts_server.py"));
    const QString setupPath = QDir(serviceDir).filePath(QStringLiteral("setup_tts.sh"));
    if (!QFileInfo::exists(serverPath) || !QFileInfo::exists(setupPath)) {
        if (error != nullptr) {
            *error = tr("Speech service files are missing from the application folder.");
        }
        return false;
    }
    const QString command = QStringLiteral(
        "runtime=\"$HOME/.local/share/aethersdr/tts-qwen-runtime\"; "
        "server=$(wslpath -u \"$1\"); setup=$(wslpath -u \"$2\"); "
        "if [ ! -x \"$runtime/bin/python\" ]; then bash \"$setup\"; fi; "
        "if ! \"$runtime/bin/python\" -c 'import faster_qwen3_tts' >/dev/null 2>&1; "
        "then bash \"$setup\"; fi; "
        "export HF_HOME=\"$HOME/.cache/aethersdr/huggingface\"; "
        "exec \"$runtime/bin/python\" \"$server\"");
    const QStringList arguments = {
        QStringLiteral("--exec"), QStringLiteral("bash"), QStringLiteral("-lc"),
        command, QStringLiteral("aether-tts"), QDir::toNativeSeparators(serverPath),
        QDir::toNativeSeparators(setupPath),
    };
    qint64 pid = 0;
    if (!QProcess::startDetached(QStringLiteral("wsl.exe"), arguments,
                                 QCoreApplication::applicationDirPath(), &pid)) {
        if (error != nullptr) {
            *error = tr("Could not start the speech WSL/CUDA service.");
        }
        return false;
    }
    return true;
#else
    if (error != nullptr) {
        *error = tr("The managed speech service currently requires Windows with WSL and NVIDIA CUDA.");
    }
    return false;
#endif
}

} // namespace AetherSDR
