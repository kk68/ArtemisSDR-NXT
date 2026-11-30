#pragma once

#include "core/ClientTxSpeechSource.h"
#include "gui/SendAssistPanel.h"
#include "tts/HamSpeechText.h"
#include "tts/TtsClient.h"
#include "tts/TtsResample.h"
#include <QAudioFormat>

#include <QByteArray>
#include <QElapsedTimer>
#include <QList>
#include <QMap>
#include <QObject>
#include <QPointer>
#include <QString>

#include <map>
#include <memory>
#include <vector>

class QAudioSink;
class QBuffer;
class QTimer;

namespace AetherSDR {

class AudioEngine;
class ClientTxSpeechSource;
class PersistentDialog;
class RadioModel;
class SendAssistPanel;
class SendAssistSettingsDialog;
class TransmitModel;

// Owns everything behind the Send Assist panel: the speech client, the
// keying sequence, the settings dialog and the voice library round-trips.
//
// The over: text -> ham text preparation -> sentence chunks -> one speech
// request per chunk, one in flight at a time -> clips resampled to 48 kHz and
// held in arrival order -> the transmitter is keyed only once the FIRST clip
// is in hand (no dead air while the model renders) -> clips are enqueued in
// order into ClientTxSpeechSource as they arrive -> when every chunk has
// been delivered and the source has drained, the tail delay runs out and
// the transmitter is unkeyed.
//
// Principle VI: TX requires explicit operator intent: Speak / macro / QSO
// approval, or the QSO trial's nonpersistent bounded auto-clarification arm.
// An unkey from
// anywhere else (MOX button, footswitch, radio) stops playback immediately.
class SendAssistController : public QObject {
    Q_OBJECT
public:
    SendAssistController(AudioEngine* audio, RadioModel* radio, SendAssistPanel* panel,
                         QObject* parent = nullptr);
    ~SendAssistController() override;

    PersistentDialog* settingsDialog() const;

    // MainWindow tells us whether the gate is open (voice mode on the TX
    // slice, host takes TX audio); the panel greys Speak otherwise.
    void setTransmitAllowed(bool allowed);
    bool isSpeaking() const { return m_speaking; }

    // Ensure the voice list has been fetched at least once (first show).
    void ensureLibraryLoaded();

    SendAssistPanel::ServiceState serviceState() const { return m_serviceState; }

public slots:
    void speak(const QString& text);
    void stop();
    // Start the local WSL speech service (panel Start button, settings
    // dialog button, or on demand when Speak/Preview find it down).
    void launchLocalService();

signals:
    void speakingChanged(bool speaking);
    void stopped();

private:
    struct PendingChunk {
        int index = 0;
        std::unique_ptr<ClientTxSpeechSource::Clip> clip;
    };

    void loadSettings();
    void applyPhonetics();
    void wirePanel();
    void wireDialog();
    void wireClient();
    void wireRadio();

    void onSpeechFinished(int requestId);
    void onSpeechReady(int requestId, const TtsAudio& audio);
    void onRequestFailed(int requestId, const QString& error);
    void onVoicesReady(const QList<TtsVoice>& voices);
    void onMoxChanged(bool on);
    void pollPlayback();
    void finishOver(const QString& status, bool completed = false);
    void enqueueReady();
    bool keyIfNeeded();

    std::unique_ptr<ClientTxSpeechSource::Clip> makeClip(const TtsAudio& audio, uint32_t seq);
    void playLocally(const TtsAudio& audio);
    void stopLocalPlayback();
    void pumpLocalPlayback();

    void previewText(const QString& text);
    void previewVoice(const QString& voiceId);
    void startRecording(const QString& name, const QString& transcript);
    void onTxMonitorPcm(const QByteArray& int16Stereo, bool clientLeveled);
    void finishRecording();
    bool startLocalService(QString* error);
    void checkServer();
    void setStatus(const QString& text);
    void onHealthChecked(const TtsHealth& health);
    void applyServiceState(SendAssistPanel::ServiceState state, const QString& detail);
    void scheduleHealthCheck(int ms);
    bool serviceIsLocal() const;
    // False (after kicking off a launch) when the service is down and the
    // URL is local; the caller then reports and returns instead of sending.
    bool ensureServiceForRequest();

    QPointer<AudioEngine> m_audio;
    QPointer<RadioModel> m_radio;
    QPointer<SendAssistPanel> m_panel;
    SendAssistSettingsDialog* m_settings{nullptr};
    TtsClient*     m_client{nullptr};
    QTimer*        m_poll{nullptr};
    QTimer*        m_healthTimer{nullptr};

    HamSpeechOptions m_phonetics;
    QString  m_voiceId;
    QString  m_voiceName;
    QString  m_style;
    int      m_speedPct{100};
    int      m_levelDb{-6};
    int      m_tailMs{300};
    bool     m_txAllowed{false};
    bool     m_libraryLoaded{false};
    QList<TtsVoice> m_voices;

    // The over in flight.
    bool     m_speaking{false};        // an over is being rendered/aired
    bool     m_keyed{false};           // we asked for PTT and it came up
    bool     m_pttRequested{false};
    int      m_chunkCount{0};
    int      m_nextToEnqueue{0};
    int      m_received{0};
    int      m_completedSentences{0};
    TtsStreamResampler m_txResampler;
    int      m_delivered{0};           // chunks handed to the source
    QStringList m_chunks;
    uint32_t m_sequence{0};
    QMap<int, int> m_requestToChunk;   // client request id -> chunk index
    std::map<int, std::unique_ptr<ClientTxSpeechSource::Clip>> m_ready;   // by chunk index
    QElapsedTimer m_drainedSince;
    bool     m_draining{false};
    QElapsedTimer m_overStarted;

    // Local preview.
    int      m_previewRequest{-1};
    QAudioSink* m_previewSink{nullptr};
    QIODevice* m_previewDevice{nullptr};
    QTimer* m_previewPump{nullptr};
    QAudioFormat m_previewFormat;
    QByteArray m_previewPcm;

    // Record-my-voice capture off the TX monitor tap (24 kHz stereo int16).
    bool     m_recording{false};
    QString  m_recordName;
    QString  m_recordTranscript;
    std::vector<float> m_recordMono;
    QElapsedTimer m_recordStarted;
    QMetaObject::Connection m_recordConn;
    int      m_recordRequest{-1};

    // Library round-trips we want to react to.
    int      m_voicesRequest{-1};
    int      m_healthRequest{-1};

    // Speech service supervision: the last derived state, and the launch
    // we are waiting on (elapsed time shown while it comes up).
    SendAssistPanel::ServiceState m_serviceState{SendAssistPanel::ServiceState::Unknown};
    bool          m_serviceLaunchPending{false};
    QElapsedTimer m_serviceLaunched;
};

} // namespace AetherSDR
