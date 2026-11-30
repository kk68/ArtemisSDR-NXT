#include "core/backends/sunsdr/SunSdrTransport.h"

#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QHostAddress>
#include <QNetworkDatagram>
#include <QUdpSocket>

#include <cstdio>
#include <functional>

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

bool spinUntil(const std::function<bool()>& done, int timeoutMs = 1000)
{
    QDeadlineTimer deadline(timeoutMs);
    while (!done() && !deadline.hasExpired()) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    }
    return done();
}

class FakeRadio final : public QObject {
public:
    FakeRadio()
    {
        socket.bind(QHostAddress::LocalHost, 0);
        connect(&socket, &QUdpSocket::readyRead, this, [this]() {
            while (socket.hasPendingDatagrams()) {
                QNetworkDatagram request = socket.receiveDatagram();
                ++requests;
                if (dropCount > 0) {
                    --dropCount;
                    continue;
                }
                QByteArray reply = request.data();
                socket.writeDatagram(reply, request.senderAddress(), request.senderPort());
            }
        });
    }

    QUdpSocket socket;
    int requests = 0;
    int dropCount = 0;
};
} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);

    FakeRadio radio;
    SunSdrTransport transport;
    check(transport.open(QHostAddress::LocalHost, radio.socket.localPort()),
          "opens an IPv4 UDP control endpoint");

    bool completed = false;
    bool succeeded = false;
    radio.dropCount = 1;
    const std::array<std::uint8_t, 8> frequency = encodeFrequency(14'200'000.0);
    check(transport.send(Command::CompanionFrequency, 0, frequency,
                         [&](bool ok, std::string) {
                             succeeded = ok;
                             completed = true;
                         }, 20, 3),
          "accepts one command while idle");
    check(!transport.send(Command::Information, 0, {}, [](bool, std::string) {}),
          "rejects a second command while acknowledgement is pending");
    check(spinUntil([&]() { return completed; }) && succeeded && radio.requests == 2,
          "retries a dropped request and accepts the matching CRC-valid reply");

    completed = false;
    succeeded = true;
    radio.dropCount = 10;
    check(transport.send(Command::Information, 0, {},
                         [&](bool ok, std::string) {
                             succeeded = ok;
                             completed = true;
                         }, 10, 3),
          "starts timeout test command");
    check(spinUntil([&]() { return completed; }) && !succeeded && radio.requests == 5,
          "fails after exactly three unanswered attempts");

    radio.dropCount = 0;
    check(transport.sendUnacknowledged(Command::PrimaryFrequency, 0, frequency),
          "sends a non-transactional tuning write while idle");
    check(spinUntil([&]() { return radio.requests == 6; }),
          "non-transactional write is emitted exactly once");

    return failures == 0 ? 0 : 1;
}
