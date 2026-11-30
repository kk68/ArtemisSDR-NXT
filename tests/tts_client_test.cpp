// TtsClient: the pure parsing halves of the speech-server client.
// Target: tts_client_test. Run: build/tts_client_test
//
// The network round-trips are one Qt call each and visible in review; what
// can drift is the WAV decoder (bounds, formats, stereo mix-down) and the
// voice-list parser, so those are pinned here without a server.

#include "tts/TtsClient.h"
#include "tts/TtsStreamDecoder.h"
#include <QTcpServer>
#include <QTcpSocket>
#include <QEventLoop>
#include <QTimer>
#include <QJsonDocument>
#include <QJsonObject>

#include <QByteArray>
#include <QCoreApplication>
#include <QtEndian>

#include <cmath>
#include <cstdio>
#include <cstring>

using AetherSDR::TtsAudio;
using AetherSDR::TtsClient;
using AetherSDR::TtsVoice;

static int g_failed = 0;
static void report(const char* name, bool ok, const char* detail = "")
{
    std::printf("[%s] %s %s\n", ok ? " OK " : "FAIL", name, detail);
    if (!ok) {
        ++g_failed;
    }
}

static void put32(QByteArray& b, quint32 v) { char t[4]; qToLittleEndian(v, t); b.append(t, 4); }
static void put16(QByteArray& b, quint16 v) { char t[2]; qToLittleEndian(v, t); b.append(t, 2); }

static QByteArray wavHeader(quint16 format, quint16 channels, quint32 rate, quint16 bits,
                            quint32 dataBytes)
{
    QByteArray b;
    b.append("RIFF", 4); put32(b, 36 + dataBytes); b.append("WAVE", 4);
    b.append("fmt ", 4); put32(b, 16); put16(b, format); put16(b, channels); put32(b, rate);
    put32(b, rate * channels * bits / 8); put16(b, channels * bits / 8); put16(b, bits);
    b.append("data", 4); put32(b, dataBytes);
    return b;
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);

    QByteArray pcm;
    put32(pcm, 0x3e800000); // +0.25f
    const QByteArray record = QJsonDocument(QJsonObject{{"sr", 24000},
        {"pcm_b64", QString::fromLatin1(pcm.toBase64())}}).toJson(QJsonDocument::Compact) + "\n";
    const QByteArray terminal = "{\"done\":true}\n";
    {
        AetherSDR::TtsStreamDecoder decoder;
        QList<TtsAudio> chunks;
        bool ok = true;
        for (char byte : record + terminal) {
            ok = ok && decoder.append(QByteArray(1, byte), &chunks);
        }
        report("fragmented PCM stream preserves samples", ok && decoder.finish()
            && chunks.size() == 1 && chunks[0].mono[0] == 0.25f && chunks[0].streamed);
        report("data after terminal rejected", !decoder.append(record, &chunks));
    }
    for (const QByteArray& invalid : {record, QByteArray("{bad}\n"), terminal,
             QByteArray("{\"sr\":24000,\"pcm_b64\":\"!!!!\"}\n") + terminal,
             record + QByteArray("{\"error\":\"failed\"}\n")}) {
        AetherSDR::TtsStreamDecoder decoder;
        QList<TtsAudio> chunks;
        report("malformed/truncated stream fails closed",
               !decoder.append(invalid, &chunks) || !decoder.finish());
    }
    {
        // Loopback HTTP fixture only; no radio/backend can be reached.
        QTcpServer server;
        report("local HTTP fixture listens", server.listen(QHostAddress::LocalHost));
        bool terminalSent = false;
        QObject::connect(&server, &QTcpServer::newConnection, &app, [&] {
            QTcpSocket* socket = server.nextPendingConnection();
            QObject::connect(socket, &QTcpSocket::readyRead, socket, [&, socket] {
                socket->readAll();
                if (socket->property("served").toBool()) {
                    return;
                }
                socket->setProperty("served", true);
                socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/x-ndjson\r\nContent-Length: "
                    + QByteArray::number(record.size() + terminal.size()) + "\r\nConnection: close\r\n\r\n" + record);
                QTimer::singleShot(150, socket, [&, socket] {
                    terminalSent = true;
                    socket->write(terminal);
                    socket->disconnectFromHost();
                });
            });
        });
        TtsClient client;
        client.setBaseUrl(QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort()));
        QEventLoop loop;
        bool early = false;
        bool done = false;
        QObject::connect(&client, &TtsClient::speechReady, &loop, [&](int, const TtsAudio& audio) {
            early = !terminalSent && audio.mono.size() == 1;
        });
        QObject::connect(&client, &TtsClient::speechFinished, &loop, [&](int) { done = true; loop.quit(); });
        QObject::connect(&client, &TtsClient::requestFailed, &loop, [&](int, const QString&) { loop.quit(); });
        QTimer::singleShot(3000, &loop, &QEventLoop::quit);
        client.synthesize("Test", "Ryan");
        loop.exec();
        report("HTTP emits playable audio before synthesis ends", early && done);
        done = false;
        bool cancelled = false;
        QObject::connect(&client, &TtsClient::speechReady, &loop, [&](int, const TtsAudio&) {
            cancelled = true;
            client.cancelAll();
        });
        QTimer::singleShot(400, &loop, &QEventLoop::quit);
        client.synthesize("Stop fixture", "Ryan");
        loop.exec();
        report("Stop from first chunk suppresses remaining callbacks", cancelled && !done && !client.busy());

    }

    // 16-bit mono at 24 kHz.
    {
        QByteArray wav = wavHeader(1, 1, 24000, 16, 6);
        put16(wav, static_cast<quint16>(static_cast<qint16>(16384)));
        put16(wav, static_cast<quint16>(static_cast<qint16>(-16384)));
        put16(wav, 0);
        TtsAudio a;
        QString err;
        const bool ok = TtsClient::decodeWav(wav, &a, &err);
        report("pcm16 mono decodes", ok, qPrintable(err));
        report("rate kept", a.sampleRate == 24000);
        report("three samples", a.mono.size() == 3);
        report("scaled to float", ok && std::fabs(a.mono[0] - 0.5f) < 1e-3f
                                     && std::fabs(a.mono[1] + 0.5f) < 1e-3f);
    }

    // Float32 stereo mixes down to mono.
    {
        QByteArray wav = wavHeader(3, 2, 48000, 32, 16);
        auto putf = [&wav](float f) { quint32 u; std::memcpy(&u, &f, 4); put32(wav, u); };
        putf(1.0f); putf(0.0f);      // frame 0 -> 0.5
        putf(-1.0f); putf(-1.0f);    // frame 1 -> -1
        TtsAudio a;
        QString err;
        const bool ok = TtsClient::decodeWav(wav, &a, &err);
        report("float stereo decodes", ok, qPrintable(err));
        report("mixed to mono", ok && a.mono.size() == 2
                                    && std::fabs(a.mono[0] - 0.5f) < 1e-6f
                                    && a.mono[1] == -1.0f);
    }

    // An unknown chunk before data is skipped (word-aligned).
    {
        QByteArray wav;
        wav.append("RIFF", 4); put32(wav, 0); wav.append("WAVE", 4);
        wav.append("fmt ", 4); put32(wav, 16); put16(wav, 1); put16(wav, 1); put32(wav, 16000);
        put32(wav, 32000); put16(wav, 2); put16(wav, 16);
        wav.append("LIST", 4); put32(wav, 3); wav.append("abc", 3); wav.append('\0');  // pad
        wav.append("data", 4); put32(wav, 2); put16(wav, 0);
        TtsAudio a;
        QString err;
        report("extra chunk skipped", TtsClient::decodeWav(wav, &a, &err) && a.mono.size() == 1,
               qPrintable(err));
    }

    // Malformed input fails closed.
    {
        TtsAudio a;
        QString err;
        report("not RIFF rejected", !TtsClient::decodeWav(QByteArrayLiteral("hello"), &a, &err));
        QByteArray truncated = wavHeader(1, 1, 24000, 16, 100000);   // claims more than present
        put16(truncated, 1);
        report("overlong data chunk rejected", !TtsClient::decodeWav(truncated, &a, &err));
        QByteArray noData = wavHeader(1, 1, 24000, 16, 0).left(36);
        report("missing data chunk rejected", !TtsClient::decodeWav(noData, &a, &err));
        QByteArray eightBit = wavHeader(1, 1, 24000, 8, 1);
        eightBit.append('\x80');
        report("8-bit rejected", !TtsClient::decodeWav(eightBit, &a, &err));
        QByteArray fourCh = wavHeader(1, 4, 24000, 16, 8);
        fourCh.append(8, '\0');
        report("4-channel rejected", !TtsClient::decodeWav(fourCh, &a, &err));
        report("empty audio rejected", !TtsClient::decodeWav(wavHeader(1, 1, 24000, 16, 0), &a, &err));
        QByteArray partial = wavHeader(1, 1, 24000, 16, 1);
        partial.append('\0');
        report("partial sample rejected", !TtsClient::decodeWav(partial, &a, &err));
    }

    // Voice list parsing.
    {
        const QByteArray json = QByteArrayLiteral(
            R"({"voices":[{"id":"clone-me","name":"Me","engine":"qwen","kind":"cloned",)"
            R"("description":"d","language":"English","style":"calm","builtin":false},)"
            R"({"id":"qwen-ryan","name":"Ryan","engine":"qwen","kind":"preset","builtin":true},)"
            R"({"name":"no id"}]})");
        QString err;
        const QList<TtsVoice> voices = TtsClient::parseVoices(json, &err);
        report("voices parsed", err.isEmpty() && voices.size() == 2, qPrintable(err));
        report("fields carried", voices.size() == 2 && voices[0].id == "clone-me"
                                     && voices[0].kind == "cloned" && voices[0].style == "calm"
                                     && !voices[0].builtin && voices[1].builtin);
        const QList<TtsVoice> bad = TtsClient::parseVoices(QByteArrayLiteral("nope"), &err);
        report("bad json reported", bad.isEmpty() && !err.isEmpty());
    }

    // Base URL normalisation.
    {
        TtsClient c;
        c.setBaseUrl(QStringLiteral("http://host:1/// "));
        report("trailing slashes trimmed", c.baseUrl() == QStringLiteral("http://host:1"));
    }

    if (g_failed == 0) {
        std::printf("tts_client_test: all passed\n");
    }
    {
        const AetherSDR::TtsHealth h = TtsClient::parseHealth(QByteArrayLiteral(
            "{\"status\":\"ready\",\"engines\":{\"qwen\":{\"state\":\"ready\",\"error\":\"\"},"
            "\"chatterbox\":{\"state\":\"missing\",\"error\":\"runtime not staged\"}},\"voices\":15}"));
        report("parseHealth reads engine states and errors",
               h.reachable && h.engineStates.value(QStringLiteral("qwen")) == QStringLiteral("ready")
               && h.engineStates.value(QStringLiteral("chatterbox")) == QStringLiteral("missing")
               && h.engineErrors.value(QStringLiteral("chatterbox")).contains(QStringLiteral("staged"))
               && h.voices == 15);
        report("parseHealth summary names each engine",
               h.summary().contains(QStringLiteral("qwen: ready"))
               && h.summary().contains(QStringLiteral("chatterbox: missing")));
        const AetherSDR::TtsHealth bare = TtsClient::parseHealth(QByteArrayLiteral("{}"));
        report("parseHealth tolerates a bare reply", bare.reachable && bare.engineStates.isEmpty() && bare.voices == 0);
        const AetherSDR::TtsHealth junk = TtsClient::parseHealth(QByteArrayLiteral("nope"));
        report("parseHealth tolerates non-JSON", junk.reachable && junk.engineStates.isEmpty());
    }
    return g_failed == 0 ? 0 : 1;
}
