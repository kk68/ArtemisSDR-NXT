// anan_client_test — the Protocol 2 client and discovery against a fake
// radio on localhost. Structurally unable to reach hardware: every socket is
// bound to 127.0.0.1 on ephemeral ports handed to the client explicitly.

#include "core/backends/anan/AnanClient.h"
#include "core/backends/anan/AnanDiscovery.h"
#include "core/backends/anan/AnanProtocol.h"

#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QNetworkDatagram>
#include <QUdpSocket>

#include <cstdio>
#include <functional>
#include <string>

using namespace AetherSDR;
using namespace AetherSDR::anan;

namespace {

int g_failed = 0;

void check(bool ok, const char* name, const std::string& detail = {})
{
    std::printf("[%s] %s%s%s\n", ok ? " OK " : "FAIL", name,
                detail.empty() ? "" : " — ", detail.c_str());
    if (!ok) { ++g_failed; }
}

bool spinUntil(const std::function<bool()>& done, int timeoutMs = 3000)
{
    QDeadlineTimer deadline(timeoutMs);
    while (!done() && !deadline.hasExpired())
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    return done();
}

void spinFor(int ms)
{
    QDeadlineTimer deadline(ms);
    while (!deadline.hasExpired())
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
}

std::uint32_t be32(const QByteArray& b, int off)
{
    return (std::uint32_t(std::uint8_t(b[off])) << 24) | (std::uint32_t(std::uint8_t(b[off + 1])) << 16)
         | (std::uint32_t(std::uint8_t(b[off + 2])) << 8) | std::uint32_t(std::uint8_t(b[off + 3]));
}

// A radio-shaped set of sockets: general on one port, the five host->radio
// stream ports at base..base+4, and DDC IQ sources at base+10+ddc. The radio
// replies from the port a real radio replies from, so the client's
// source-port demux is exercised for real.
class FakeRadio final : public QObject {
public:
    bool bindAll()
    {
        for (int candidate = 30000; candidate < 60000; candidate += 20) {
            if (tryBind(candidate)) { return true; }
        }
        return false;
    }
    bool tryBind(int base)
    {
        release();
        if (!general.bind(QHostAddress::LocalHost, static_cast<quint16>(base - 1))) { return false; }
        for (int i = 0; i < 5; ++i) {
            if (!streams[i].bind(QHostAddress::LocalHost, static_cast<quint16>(base + i))) { release(); return false; }
        }
        if (!ddc2.bind(QHostAddress::LocalHost, static_cast<quint16>(base + 12))) { release(); return false; }
        if (!ddc0.bind(QHostAddress::LocalHost, static_cast<quint16>(base + 10))) { release(); return false; }
        portBase = base;
        generalPort = static_cast<quint16>(base - 1);
        connect(&general, &QUdpSocket::readyRead, this, [this]() { drain(general, generalPackets, true); });
        connect(&streams[0], &QUdpSocket::readyRead, this, [this]() { drain(streams[0], rxPackets, false); });
        connect(&streams[1], &QUdpSocket::readyRead, this, [this]() { drain(streams[1], txPackets, false); });
        connect(&streams[2], &QUdpSocket::readyRead, this, [this]() { drain(streams[2], hpPackets, false); });
        return true;
    }
    void release()
    {
        general.close();
        for (auto& s : streams) { s.close(); }
        ddc2.close();
        ddc0.close();
    }
    void drain(QUdpSocket& socket, QList<QByteArray>& into, bool isGeneral)
    {
        while (socket.hasPendingDatagrams()) {
            const QNetworkDatagram d = socket.receiveDatagram();
            clientAddress = d.senderAddress();
            clientPort = d.senderPort();
            if (isGeneral && d.data().size() == 60 && std::uint8_t(d.data()[4]) == 0x02) {
                discoveryRequests.append(d.data());
                if (answerDiscovery) {
                    QByteArray reply(60, '\0');
                    reply[4] = static_cast<char>(discoveryStatus);
                    const std::uint8_t mac[6] = {0x00, 0x1c, 0xc0, 0xa2, 0x13, 0xdd};
                    for (int i = 0; i < 6; ++i) { reply[5 + i] = static_cast<char>(mac[i]); }
                    reply[11] = static_cast<char>(discoveryBoard); reply[12] = 44; reply[13] = 22; reply[20] = 8; reply[21] = 1; reply[23] = 3;
                    general.writeDatagram(reply, d.senderAddress(), d.senderPort());
                }
                continue;
            }
            into.append(d.data());
        }
    }
    void sendIq(std::uint32_t seq, float firstI = 0.25f)
    {
        std::array<std::uint8_t, kDucIqPacketSize> raw{};
        raw[0] = seq >> 24; raw[1] = seq >> 16; raw[2] = seq >> 8; raw[3] = seq;
        raw[13] = 24; raw[15] = 238;
        const std::int32_t i24 = static_cast<std::int32_t>(firstI * 8388607.0f);
        raw[16] = (i24 >> 16) & 0xff; raw[17] = (i24 >> 8) & 0xff; raw[18] = i24 & 0xff;
        ddc2.writeDatagram(reinterpret_cast<const char*>(raw.data()), raw.size(), clientAddress, clientPort);
    }
    void sendPairIq(std::uint32_t seq)
    {
        std::array<std::uint8_t, kDucIqPacketSize> raw{};
        raw[0] = seq >> 24; raw[1] = seq >> 16; raw[2] = seq >> 8; raw[3] = seq;
        raw[13] = 24; raw[15] = 238;
        ddc0.writeDatagram(reinterpret_cast<const char*>(raw.data()), raw.size(), clientAddress, clientPort);
    }
    void sendStatus(std::uint32_t seq, std::uint16_t fwd, bool ptt)
    {
        std::array<std::uint8_t, kStatusPacketSize> raw{};
        raw[0] = seq >> 24; raw[1] = seq >> 16; raw[2] = seq >> 8; raw[3] = seq;
        raw[4] = ptt ? 0x01 : 0x00;
        raw[4 + 10] = fwd >> 8; raw[4 + 11] = fwd & 0xff;
        streams[0].writeDatagram(reinterpret_cast<const char*>(raw.data()), raw.size(), clientAddress, clientPort);
    }
    void sendMic(std::uint32_t seq)
    {
        std::array<std::uint8_t, kMicPacketSize> raw{};
        raw[3] = static_cast<std::uint8_t>(seq);
        raw[4] = 0x40;   // first sample +0.5
        streams[1].writeDatagram(reinterpret_cast<const char*>(raw.data()), raw.size(), clientAddress, clientPort);
    }

    QUdpSocket general;
    QUdpSocket streams[5];
    QUdpSocket ddc2;
    QUdpSocket ddc0;   // the synced DDC0/DDC1 pair (PureSignal, diversity)
    int portBase = 0;
    quint16 generalPort = 0;
    QHostAddress clientAddress;
    quint16 clientPort = 0;
    QList<QByteArray> generalPackets, rxPackets, txPackets, hpPackets, discoveryRequests;
    bool answerDiscovery = true;
    std::uint8_t discoveryStatus = 0x02;
    std::uint8_t discoveryBoard = 0x05;
};

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    std::printf("ANAN Protocol 2 client test\n\n");

    FakeRadio radio;
    if (!radio.bindAll()) {
        std::printf("[FAIL] could not bind a fake radio port block on localhost\n");
        return 1;
    }

    // ── Discovery ───────────────────────────────────────────────────────────
    {
        AnanDiscovery discovery;
        QList<RadioInfo> found, updated;
        QObject::connect(&discovery, &AnanDiscovery::radioDiscovered, [&](const RadioInfo& i) { found.append(i); });
        QObject::connect(&discovery, &AnanDiscovery::radioUpdated, [&](const RadioInfo& i) { updated.append(i); });
        discovery.probe(QHostAddress::LocalHost, radio.generalPort);
        check(spinUntil([&] { return !found.isEmpty(); }), "discovery: unicast probe answered");
        if (!found.isEmpty()) {
            const RadioInfo& i = found.first();
            check(i.family == QStringLiteral("anan") && i.model == QStringLiteral("ANAN-7000DLE")
                      && i.serial == QStringLiteral("00:1C:C0:A2:13:DD") && i.version == QStringLiteral("2.2.3")
                      && !i.inUse && i.status == QStringLiteral("Available"),
                  "discovery: family, model, MAC serial, FW 2.2.3, available");
        }
        radio.discoveryStatus = 0x03;
        discovery.probe(QHostAddress::LocalHost, radio.generalPort);
        check(spinUntil([&] { return !updated.isEmpty(); }) && updated.first().inUse
                  && updated.first().status == QStringLiteral("In_Use"),
              "discovery: status 3 reported as in use");
        radio.discoveryStatus = 0x02;
    }

    // The shared discovery socket routes Saturn to G2, never to Orion TX.
    {
        radio.discoveryBoard = 0x0a;
        AnanDiscovery discovery;
        QList<RadioInfo> found;
        QObject::connect(&discovery, &AnanDiscovery::radioDiscovered,
                         [&](const RadioInfo& info) { found.append(info); });
        discovery.probe(QHostAddress::LocalHost, radio.generalPort);
        check(spinUntil([&] { return !found.isEmpty(); })
                  && found.first().family == QStringLiteral("anang2")
                  && found.first().model == QStringLiteral("ANAN-G2")
                  && found.first().version == QStringLiteral("22"),
              "discovery: Saturn uses separate G2 family and integer gateware version");
        radio.discoveryBoard = 0x05;
    }

    // ── Bring-up ────────────────────────────────────────────────────────────
    AnanClient client;
    check(client.open(0) && client.isOpen(), "client: bound to an ephemeral local port");

    int iqCalls = 0;
    float firstSample = 0.0f;
    client.setIqHandler([&](int ddc, const float* iq, int pairs) {
        if (ddc == 2 && pairs == kDdcSamplesPerPacket) { ++iqCalls; firstSample = iq[0]; }
    });
    int firstIqSignals = 0;
    QObject::connect(&client, &AnanClient::firstIqReceived, [&] { ++firstIqSignals; });
    QList<HighPriorityStatus> statuses;
    QObject::connect(&client, &AnanClient::statusReceived, [&](const HighPriorityStatus& s) { statuses.append(s); });
    int micPackets = 0;
    QObject::connect(&client, &AnanClient::micReceived, [&](const std::array<float, kMicSamplesPerPacket>& s) {
        if (s[0] > 0.49f) ++micPackets;
    });

    CommandState initial;
    initial.rxFreqHz[2] = 7'074'000ULL;
    initial.txFreqHz = 7'074'000ULL;
    initial.ddcEnable[2] = true;
    initial.ddcRateKhz[2] = 192;
    initial.hpfBits = alex::computeBpf1(7.074);
    initial.lpfBitsRx = alex::computeLpf(7.074);
    initial.lpfBitsTx = alex::computeLpf(7.074);

    AnanClient::Endpoint endpoint;
    endpoint.address = QHostAddress::LocalHost;
    endpoint.generalPort = radio.generalPort;
    endpoint.portBase = radio.portBase;
    check(client.start(endpoint, initial) && client.isRunning(), "client: start accepted");
    check(spinUntil([&] { return radio.generalPackets.size() >= 1 && radio.rxPackets.size() >= 1
                                 && radio.txPackets.size() >= 1 && radio.hpPackets.size() >= 1; }),
          "client: general, rx-specific, tx-specific and high-priority all sent");
    if (!radio.hpPackets.isEmpty() && !radio.generalPackets.isEmpty() && !radio.rxPackets.isEmpty()) {
        const QByteArray& g = radio.generalPackets.first();
        const QByteArray& hp = radio.hpPackets.first();
        const QByteArray& rx = radio.rxPackets.first();
        check(g.size() == 60 && be32(g, 0) == 0 && std::uint8_t(g[38]) == 1 && std::uint8_t(g[59]) == 3,
              "client: general packet 60 B, seq 0, watchdog armed, Alex enabled");
        check(hp.size() == 1444 && be32(hp, 0) == 0 && (std::uint8_t(hp[4]) & 0x03) == 0x01,
              "client: high-priority seq 0 with run=1 and PTT clear");
        check(be32(hp, 17) == hzToPhaseWord(7'074'000ULL, 1.0), "client: DDC2 phase word on the wire");
        check(rx.size() == 1444 && be32(rx, 0) == 0 && std::uint8_t(rx[7]) == 0x04
                  && std::uint8_t(rx[17 + 12 + 2]) == 192,
              "client: rx-specific enables DDC2 at 192 kHz");
        check(std::uint8_t(radio.txPackets.first()[15]) == 192, "client: tx-specific carries 192 kHz");
    }

    // ── Streams in ──────────────────────────────────────────────────────────
    radio.sendIq(1, 0.25f);
    radio.sendIq(2, 0.25f);
    radio.sendIq(4, 0.25f);   // one gap
    check(spinUntil([&] { return iqCalls >= 3; }), "client: three DDC2 packets reached the IQ handler");
    check(firstIqSignals == 1, "client: firstIqReceived emitted once");
    check(firstSample > 0.249f && firstSample < 0.251f, "client: sample scaling through the handler");
    check(client.linkStats().iqPackets == 3 && client.linkStats().iqSequenceErrors == 1,
          "client: link stats count packets and the sequence gap",
          std::to_string(client.linkStats().iqSequenceErrors));
    check(client.linkStats().iqPacketsMissing == 1,
          "client: the gap skipped exactly one frame",
          std::to_string(client.linkStats().iqPacketsMissing));

    // ── The DDC0 pair is counted too, and a reconfigured stream starts fresh ──
    // The radio keeps counting on a disabled DDC, so the first pair frame after
    // enabling diversity is not a gap; a hole inside the pair stream is.
    int pairCalls = 0;
    client.setDiversityPairHandler([&](const float*, const float*, int) { ++pairCalls; });
    client.setDiversityActive(true);
    radio.sendPairIq(1'744'683);
    radio.sendPairIq(1'744'684);
    radio.sendPairIq(1'749'625);   // a 1.5 s hole
    check(spinUntil([&] { return pairCalls >= 3; }), "client: pair frames reached the diversity handler");
    check(client.linkStats().iqSequenceErrors == 2,
          "client: a hole in the diversity pair stream counts as one gap, its enable does not",
          std::to_string(client.linkStats().iqSequenceErrors));
    client.setDiversityActive(false);
    client.setDiversityActive(true);
    radio.sendPairIq(1'800'000);
    check(spinUntil([&] { return pairCalls >= 4; }), "client: pair frame after the DIV toggle delivered");
    check(client.linkStats().iqSequenceErrors == 2,
          "client: toggling diversity restarts the DDC0 count, no false gap",
          std::to_string(client.linkStats().iqSequenceErrors));

    radio.sendStatus(1, 1000, false);
    radio.sendStatus(2, 1200, true);
    check(spinUntil([&] { return statuses.size() >= 2; }) && statuses[0].forwardPower == 1000
              && statuses[1].forwardPower == 1200 && statuses[1].ptt && !statuses[0].ptt,
          "client: status packets demuxed by source port and decoded");
    radio.sendMic(1);
    check(spinUntil([&] { return micPackets >= 1; }), "client: mic packet demuxed and decoded");

    // ── Control ─────────────────────────────────────────────────────────────
    const int hpBefore = radio.hpPackets.size();
    client.setDdcFrequency(2, 14'200'000ULL);
    check(spinUntil([&] { return radio.hpPackets.size() > hpBefore; }), "client: retune sends a high-priority packet");
    {
        const QByteArray& hp = radio.hpPackets.last();
        const std::uint32_t alex0 = be32(hp, 1432);
        check(be32(hp, 17) == hzToPhaseWord(14'200'000ULL, 1.0), "client: new DDC2 phase word");
        check((alex0 & (1u << 1)) != 0 && (alex0 & (1u << 4)) == 0,
              "client: 20 m selects the 20/17/15 BPF (bit 1), not the 40/30 filter");
        check((alex0 & (1u << 20)) != 0, "client: receive low-pass 30/20 m on Alex0");
        check(be32(hp, 0) == static_cast<std::uint32_t>(radio.hpPackets.size() - 1),
              "client: high-priority sequence increments per packet");
    }
    const int rxBefore = radio.rxPackets.size();
    DdcAssignment a;
    a.ddcEnable = 0x0C; a.rate[2] = 192000; a.rate[3] = 96000; a.adcCtrl1 = 0x40;
    client.setDdcAssignment(a);
    check(spinUntil([&] { return radio.rxPackets.size() > rxBefore; })
              && std::uint8_t(radio.rxPackets.last()[7]) == 0x0C
              && std::uint8_t(radio.rxPackets.last()[17 + 18]) == 1,
          "client: DDC assignment sends rx-specific with DDC3 on ADC1");
    client.setStepAttenuator(0, 20);
    check(spinUntil([&] { return std::uint8_t(radio.hpPackets.last()[1443]) == 20; }),
          "client: attenuator reaches byte 1443");

    // ── Keepalive cadence: general only, no high-priority polling on RX ────
    const int generalBefore = radio.generalPackets.size();
    const int hpQuiet = radio.hpPackets.size();
    spinFor(1200);
    check(radio.generalPackets.size() >= generalBefore + 2,
          "client: general keepalive every 500 ms feeds the watchdog",
          std::to_string(radio.generalPackets.size() - generalBefore));
    check(radio.hpPackets.size() == hpQuiet, "client: no high-priority polling while receiving");
    {
        const QByteArray& g = radio.generalPackets.last();
        check(be32(g, 0) == static_cast<std::uint32_t>(radio.generalPackets.size() - 1),
              "client: general sequence is its own counter");
    }

    // ── A stream that falls silent is reclaimed at once ─────────────────────
    // Protocol 2 streams to the last host that commanded it; a LAN scanner
    // probing port 1024 diverts the stream until our next General. The client
    // must not wait out the 500 ms keepalive: three dropouts in a row each
    // get a General within 60 ms (the keepalive alone would manage that by
    // chance about once in three thousand).
    {
        std::uint32_t seq = 100;
        int reclaimedQuickly = 0;
        for (int round = 0; round < 3; ++round) {
            for (int i = 0; i < 5; ++i)
                radio.sendIq(seq++);
            spinUntil([&] { return client.linkStats().iqPackets > 0; });
            spinFor(5);
            const int before = radio.generalPackets.size();
            QElapsedTimer silence;
            silence.start();
            const bool got = spinUntil([&] { return radio.generalPackets.size() > before; }, 60);
            if (got && silence.elapsed() <= 60)
                ++reclaimedQuickly;
            spinFor(150);
        }
        check(reclaimedQuickly == 3, "client: silent stream reclaimed with a General within 60 ms",
              std::to_string(reclaimedQuickly));
        check(client.linkStats().streamReclaims >= 3, "client: reclaims counted");
        // A radio that stays gone gets the plain keepalive, not a storm.
        spinFor(1100);
        const int quietBefore = radio.generalPackets.size();
        spinFor(1050);
        check(radio.generalPackets.size() - quietBefore <= 3,
              "client: no reclaim storm once the radio has been silent for a second",
              std::to_string(radio.generalPackets.size() - quietBefore));
    }

    // ── Key, heartbeat, unkey grace ─────────────────────────────────────────
    client.setAntennas(1, 2, 0, false);
    spinUntil([&] { return (std::uint8_t(radio.hpPackets.last()[1428]) & 0x07) == 0x02; });
    const int hpKey = radio.hpPackets.size();
    client.setPtt(true);
    check(spinUntil([&] { return radio.hpPackets.size() > hpKey; })
              && (std::uint8_t(radio.hpPackets.last()[4]) & 0x03) == 0x03
              && (be32(radio.hpPackets.last(), 1432) & (1u << 27)) != 0,
          "client: PTT sets bit 1 and the Alex0 T/R relay");
    client.setAntennas(3, 3, 0, false);   // must not hot-switch relays
    spinFor(350);
    check(radio.hpPackets.size() >= hpKey + 3, "client: 100 ms heartbeat while keyed",
          std::to_string(radio.hpPackets.size() - hpKey));
    check((std::uint8_t(radio.hpPackets.last()[1432]) & 0x07) == 0x01, "client: antenna change deferred while keyed");
    client.setPtt(false);
    check(spinUntil([&] { return (std::uint8_t(radio.hpPackets.last()[4]) & 0x02) == 0; }),
          "client: unkey clears PTT");
    spinUntil([&] { return (std::uint8_t(radio.hpPackets.last()[1432]) & 0x07) == 0x04; });
    check((std::uint8_t(radio.hpPackets.last()[1432]) & 0x07) == 0x04, "client: deferred antenna applied on unkey");
    const int hpAfterUnkey = radio.hpPackets.size();
    spinFor(400);
    check(radio.hpPackets.size() > hpAfterUnkey, "client: MOX-off repeated during the grace window");
    spinFor(900);
    const int hpSettled = radio.hpPackets.size();
    spinFor(300);
    check(radio.hpPackets.size() == hpSettled, "client: heartbeat stops after the grace window");

    // ── Stop ────────────────────────────────────────────────────────────────
    const int hpStop = radio.hpPackets.size();
    const int generalStop = radio.generalPackets.size();
    client.stop();
    check(!client.isRunning(), "client: stopped");
    check(spinUntil([&] { return radio.hpPackets.size() > hpStop; })
              && (std::uint8_t(radio.hpPackets.last()[4]) & 0x01) == 0
              && be32(radio.hpPackets.last(), 17) == hzToPhaseWord(14'200'000ULL, 1.0),
          "client: stop is one high-priority frame with run=0 and state carried forward");
    spinFor(700);
    check(radio.generalPackets.size() == generalStop, "client: keepalive silent after stop");

    // ── Connect watchdog ────────────────────────────────────────────────────
    {
        AnanClient quiet;
        quiet.open(0);
        int timeouts = 0;
        QObject::connect(&quiet, &AnanClient::connectTimedOut, [&] { ++timeouts; });
        radio.answerDiscovery = false;
        check(quiet.start(endpoint, initial), "client: second session starts");
        check(spinUntil([&] { return timeouts == 1; }, 3000), "client: connect watchdog fires without DDC frames");
        quiet.stop();
    }

    std::printf("\n%s\n", g_failed == 0 ? "All tests passed."
                                        : (std::to_string(g_failed) + " test(s) failed.").c_str());
    return g_failed == 0 ? 0 : 1;
}
