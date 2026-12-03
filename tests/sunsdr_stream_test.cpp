#include "core/backends/sunsdr/SunSdrStream.h"

#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QNetworkDatagram>
#include <QUdpSocket>

#include <cstdio>
#include <vector>

using namespace AetherSDR::sunsdr;

namespace {
int failures = 0;
void check(bool condition, const char* message)
{
    std::printf("%s %s\n", condition ? "[ OK ]" : "[FAIL]", message);
    if (!condition) {
        ++failures;
    }
}

void spinFor(int milliseconds)
{
    QDeadlineTimer deadline(milliseconds);
    while (!deadline.hasExpired()) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    }
}

QByteArray frame(std::uint16_t sequence)
{
    QByteArray bytes(static_cast<qsizetype>(kIqDatagramBytes), 0);
    bytes[0] = 0x32;
    bytes[1] = static_cast<char>(0xff);
    bytes[2] = static_cast<char>(0xfe);
    bytes[3] = static_cast<char>(0xff);
    bytes[4] = static_cast<char>(0xb0);
    bytes[5] = 0x04;
    bytes[6] = static_cast<char>(sequence);
    bytes[7] = static_cast<char>(sequence >> 8);
    return bytes;
}
} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    QUdpSocket radio;
    QUdpSocket foreign;
    radio.bind(QHostAddress::LocalHost, 0);
    foreign.bind(QHostAddress::LocalHost, 0);

    int delivered = 0;
    SunSdrStream stream;
    check(stream.open(QHostAddress::LocalHost,
                      [&](const IqDatagram&) { ++delivered; },
                      0, radio.localPort()),
          "binds IQ receiver and records the expected radio source port");

    radio.writeDatagram(frame(10), QHostAddress::LocalHost, stream.localPort());
    radio.writeDatagram(frame(13), QHostAddress::LocalHost, stream.localPort());
    foreign.writeDatagram(frame(14), QHostAddress::LocalHost, stream.localPort());
    QByteArray malformed = frame(15);
    malformed.chop(1);
    radio.writeDatagram(malformed, QHostAddress::LocalHost, stream.localPort());
    spinFor(50);

    check(delivered == 2 && stream.acceptedPackets() == 2,
          "delivers only valid IQ packets from the selected radio endpoint");
    check(stream.missingPackets() == 2, "counts forward sequence gaps");
    check(stream.missingPackets(0) == 2 && stream.missingPackets(1) == 0,
          "attributes the gap to the receiver that carried it");
    check(stream.takeLargestGap() == 2 && stream.takeLargestGap() == 0,
          "reports the largest gap once, then clears it");
    check(stream.rejectedPackets() == 1,
          "connected UDP peer filters foreign source and decoder rejects truncation");
    // The kernel grants at least double the historical 64 KB default on every
    // supported platform (Linux caps at rmem_max, still well above this).
    check(stream.receiveBufferBytes() >= 131072,
          "asks the kernel for a receive buffer large enough to ride out a stall");

    stream.requestSequenceResync();
    radio.writeDatagram(frame(0), QHostAddress::LocalHost, stream.localPort());
    radio.writeDatagram(frame(1), QHostAddress::LocalHost, stream.localPort());
    spinFor(50);
    check(delivered == 4 && stream.missingPackets() == 2,
          "a requested resync does not count the stream restart as loss");
    check(stream.iqPackets(0) == 4 && stream.iqPackets(1) == 0
              && stream.telemetryPackets() == 0,
          "counts IQ datagrams per receiver apart from telemetry");

    // The radio hands its stream to TX while keyed; the first datagram after
    // the pause carries a far-advanced sequence and must not read as loss.
    // A stale pre-key datagram can consume an explicit resync first, so the
    // pause itself is the evidence.
    spinFor(300);
    radio.writeDatagram(frame(9000), QHostAddress::LocalHost, stream.localPort());
    spinFor(30);
    check(delivered == 5 && stream.missingPackets() == 2,
          "a sequence jump after a >250 ms pause restarts the count, not loss");
    radio.writeDatagram(frame(9005), QHostAddress::LocalHost, stream.localPort());
    spinFor(30);
    check(delivered == 6 && stream.missingPackets() == 6,
          "a jump without a pause is still counted as loss");

    stream.startIdleTraffic();
    spinFor(35);
    QList<QByteArray> idlePackets;
    while (radio.hasPendingDatagrams())
        idlePackets.append(radio.receiveDatagram().data());
    check(idlePackets.size() >= 4 && idlePackets.size() <= 9,
          "paces RX-idle stream traffic near 195.3125 packets per second");
    bool idleFormatOk = !idlePackets.isEmpty();
    for (int index = 0; index < idlePackets.size(); ++index) {
        const QByteArray& idle = idlePackets[index];
        idleFormatOk = idleFormatOk && idle.size() == static_cast<qsizetype>(kIqDatagramBytes)
            && static_cast<unsigned char>(idle[0]) == 0x32
            && static_cast<unsigned char>(idle[1]) == 0xff
            && static_cast<unsigned char>(idle[2]) == 0xfe
            && static_cast<unsigned char>(idle[3]) == 0xff
            && static_cast<unsigned char>(idle[4]) == 0xb0
            && static_cast<unsigned char>(idle[5]) == 0x04
            && static_cast<unsigned char>(idle[6]) == index
            && static_cast<unsigned char>(idle[7]) == 0
            && static_cast<unsigned char>(idle[8]) == 0x01
            && static_cast<unsigned char>(idle[9]) == 0x00;
    }
    check(idleFormatOk, "emits the exact Artemis RX-idle header and sequence");
    stream.stopIdleTraffic();
    return failures == 0 ? 0 : 1;
}
