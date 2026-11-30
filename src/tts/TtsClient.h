#pragma once

#include <QByteArray>
#include <QList>
#include <QMap>
#include <QObject>
#include <QString>

#include <memory>
#include <vector>

class QNetworkAccessManager;
class QNetworkReply;
class QNetworkRequest;

namespace AetherSDR {

// One entry in the speech server's voice library (GET /v1/voices).
struct TtsVoice {
    QString id;
    QString name;
    QString engine;        // "qwen" | "chatterbox" | ...
    QString kind;          // "preset" | "designed" | "cloned"
    QString description;
    QString language;
    QString style;
    bool builtin = false;

    bool operator==(const TtsVoice& o) const { return id == o.id; }
};

// What GET /health said. `reachable` is false when the request itself
// failed (refused, timed out, non-2xx) and `error` then carries why. Our
// tts_server.py reports one entry per engine worker with a state of
// "ready", "loading", "error" or "missing"; a foreign server reports none.
struct TtsHealth {
    bool reachable = false;
    QString error;
    QMap<QString, QString> engineStates;
    QMap<QString, QString> engineErrors;
    int voices = 0;

    // "qwen: ready, chatterbox: missing" — the dialog's status line.
    QString summary() const;
};

// Decoded synthesizer output: mono float at the server's native rate. The
// caller resamples to the TX chain rate.
struct TtsAudio {
    std::vector<float> mono;
    int sampleRate = 0;
    bool streamed = false;
};

// Asynchronous client for an OpenAI-compatible speech endpoint plus the voice
// library routes AetherSDR's own tts_server.py adds. Lives on the GUI thread
// and reports through signals; nothing here blocks. Every request carries an
// id so the caller can match replies and drop stale ones.
//
// This is the "bring your own server" path, the mirror of RemoteAsrBackend:
// the client ships no model, and `baseUrl` may point at any server that
// speaks POST /v1/audio/speech. The library routes are optional; a server
// without them simply yields an empty picker and the operator types a voice
// name by hand.
class TtsClient : public QObject {
    Q_OBJECT
public:
    explicit TtsClient(QObject* parent = nullptr);
    ~TtsClient() override;

    void setBaseUrl(const QString& url);   // e.g. http://127.0.0.1:17865
    QString baseUrl() const { return m_baseUrl; }
    void setApiKey(const QString& key) { m_apiKey = key; }
    void setTimeoutMs(int ms) { m_timeoutMs = ms; }

    // Fire-and-report calls. Each returns the request id it will report with.
    int checkHealth();
    int fetchVoices();
    int synthesize(const QString& text, const QString& voiceId,
                   const QString& instructions = QString(), double speed = 1.0,
                   const QString& engine = QString());
    int preview(const QString& voiceId);
    int cloneVoice(const QString& name, const QByteArray& wav, const QString& transcript,
                   const QString& engine, const QString& style);
    int designVoice(const QString& name, const QString& description, const QString& style);
    int copyVoice(const QString& voiceId, const QString& name, const QString& style);
    int deleteVoice(const QString& voiceId);

    // Abort everything in flight; no signals are emitted for aborted requests.
    void cancelAll();
    bool busy() const { return m_inFlight > 0; }

    // RIFF/WAVE -> mono float. Accepts 16-bit PCM and 32-bit float, one or two
    // channels (averaged). Bounds-checked at every chunk; a malformed file
    // fails closed with an error rather than reading past the buffer.
    static bool decodeWav(const QByteArray& wav, TtsAudio* out, QString* error);
    static QList<TtsVoice> parseVoices(const QByteArray& json, QString* error);
    // A 2xx /health body -> TtsHealth with reachable = true. Tolerates a
    // bare "{}" (foreign server) and non-JSON (empty engine map).
    static TtsHealth parseHealth(const QByteArray& json);

signals:
    void healthResult(int requestId, bool ok, const QString& summary);
    void healthChecked(int requestId, const TtsHealth& health);
    void voicesReady(int requestId, const QList<TtsVoice>& voices);
    void speechReady(int requestId, const TtsAudio& audio);
    void speechFinished(int requestId);
    void voiceCreated(int requestId, const TtsVoice& voice);
    void voiceDeleted(int requestId, const QString& voiceId);
    void requestFailed(int requestId, const QString& error);

private:
    enum class Kind { Health, Voices, Speech, Preview, Clone, Design, Copy, Delete };
    QNetworkRequest makeRequest(const QString& path) const;
    int track(QNetworkReply* reply, Kind kind, const QString& subject = QString());
    void finish(QNetworkReply* reply, int id, Kind kind, const QString& subject);
    static QString errorText(QNetworkReply* reply, const QByteArray& body);

    QString m_baseUrl = QStringLiteral("http://127.0.0.1:17865");
    QString m_apiKey;
    int m_timeoutMs = 210000; // cold GPU model load plus one sentence
    int m_nextId = 1;
    int m_inFlight = 0;
    std::unique_ptr<QNetworkAccessManager> m_nam;
    QList<QNetworkReply*> m_replies;
};

} // namespace AetherSDR
