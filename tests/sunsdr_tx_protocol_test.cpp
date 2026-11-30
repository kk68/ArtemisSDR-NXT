#include "core/backends/sunsdr/SunSdrTxProtocol.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <vector>

using namespace AetherSDR::sunsdr;

namespace {

void check(bool condition, const char* message)
{
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(1);
    }
}

std::uint16_t get16(const std::vector<std::uint8_t>& bytes, std::size_t offset)
{
    return static_cast<std::uint16_t>(bytes.at(offset))
         | static_cast<std::uint16_t>(bytes.at(offset + 1) << 8);
}

std::uint32_t get32(const std::vector<std::uint8_t>& bytes, std::size_t offset)
{
    return static_cast<std::uint32_t>(bytes.at(offset))
         | (static_cast<std::uint32_t>(bytes.at(offset + 1)) << 8)
         | (static_cast<std::uint32_t>(bytes.at(offset + 2)) << 16)
         | (static_cast<std::uint32_t>(bytes.at(offset + 3)) << 24);
}

std::uint64_t get64(const std::vector<std::uint8_t>& bytes, std::size_t offset)
{
    std::uint64_t value = 0;
    for (int byte = 0; byte < 8; ++byte) {
        value |= static_cast<std::uint64_t>(bytes.at(offset + byte)) << (8 * byte);
    }
    return value;
}

class FakeTxTransport final : public ISunSdrTxTransport {
public:
    [[nodiscard]] bool isNetworkCapable() const noexcept override { return false; }

    bool submit(const TxCommandDatagram& datagram) override
    {
        transactions.push_back(datagram);
        return !datagram.bytes.empty();
    }

    std::vector<TxCommandDatagram> transactions;
};

void checkU32(const TxCommandDatagram& datagram, Command command,
              std::uint32_t expectedValue)
{
    check(datagram.bytes.size() == 22, "u32 command is 22 bytes");
    check(get16(datagram.bytes, 0) == kMagic, "u32 command magic");
    check(get16(datagram.bytes, 2) == static_cast<std::uint16_t>(command),
          "u32 command opcode");
    check(get16(datagram.bytes, 4) == 4, "u32 payload size");
    check(get32(datagram.bytes, 10) == 1, "u32 request flag");
    check(get32(datagram.bytes, 18) == expectedValue, "u32 payload value");
    std::vector<std::uint8_t> crcInput = datagram.bytes;
    const std::uint32_t expectedCrc = get32(crcInput, 14);
    std::fill(crcInput.begin() + 14, crcInput.begin() + 18, 0);
    check(crc32(crcInput) == expectedCrc, "u32 command CRC");
}

} // namespace

int main()
{
    check(SunSdrTxInhibit::active(), "TX inhibit defaults active");

    FakeTxTransport fake;
    check(!fake.isNetworkCapable(), "TX0 fake transport cannot use networking");
    check(fake.submit(encodeMox(true)), "fake records MOX assertion");
    check(fake.submit(encodeMox(false)), "fake records MOX release");
    checkU32(fake.transactions.at(0), Command::Mox, 1);
    checkU32(fake.transactions.at(1), Command::Mox, 0);

    const TxCommandDatagram frequency = encodeTxFrequency(7'225'000.0);
    check(frequency.bytes.size() == 26, "TX frequency command is 26 bytes");
    check(get16(frequency.bytes, 2) == 0x0009, "TX frequency opcode is 0x09");
    check(get64(frequency.bytes, 18) == 72'250'000ULL,
          "TX frequency is displayed carrier without RX offset");
    check(encodeTxFrequency(-1.0).bytes.empty(), "negative TX frequency rejected");
    check(encodeTxFrequency(0.0).bytes.empty(), "zero TX frequency rejected");
    check(encodeTxFrequency(std::numeric_limits<double>::infinity()).bytes.empty(),
          "infinite TX frequency rejected");
    check(encodeTxFrequency(std::numeric_limits<double>::quiet_NaN()).bytes.empty(),
          "NaN TX frequency rejected");
    check(encodeTxFrequency(std::numeric_limits<double>::max()).bytes.empty(),
          "overflowing TX frequency rejected");

    const auto a2 = encodeHfTxAntenna(HfTxAntenna::A2);
    const auto a3 = encodeHfTxAntenna(HfTxAntenna::A3);
    const auto dac = encodeHfTxAntenna(HfTxAntenna::DirectDac);
    checkU32(a2[0], Command::AntennaPreamble, 0);
    checkU32(a2[1], Command::RxAntenna, 1);
    checkU32(a3[0], Command::AntennaPreamble, 0);
    checkU32(a3[1], Command::RxAntenna, 2);
    checkU32(dac[0], Command::AntennaPreamble, 1);
    checkU32(dac[1], Command::RxAntenna, 1);

    checkU32(encodeDrive(0), Command::TxDrive, 0);
    checkU32(encodeDrive(255), Command::TxDrive, 255);
    checkU32(encodeExternalPa(true), Command::ExternalPa, 1);
    checkU32(encodeExternalPa(false), Command::ExternalPa, 0);

    const TxCommandDatagram configTx = encodeConfigBlock(false);
    const TxCommandDatagram configRx = encodeConfigBlock(true);
    check(configTx.bytes.size() == 70, "TX CONFIG_BLOCK is 70 bytes");
    check(configRx.bytes.size() == 70, "RX CONFIG_BLOCK is 70 bytes");
    check(get16(configTx.bytes, 2) == 0x0020, "CONFIG_BLOCK opcode is 0x20");
    check(get16(configTx.bytes, 4) == 52, "CONFIG_BLOCK payload is 52 bytes");
    check(configTx.bytes.at(18) == 0, "TX CONFIG_BLOCK rx_state is zero");
    check(configRx.bytes.at(18) == 1, "RX CONFIG_BLOCK rx_state is one");
    check(std::equal(configTx.bytes.begin() + 19, configTx.bytes.end(),
                     configRx.bytes.begin() + 19),
          "CONFIG_BLOCK states differ only in state and CRC");

    std::vector<std::uint8_t> configCrcInput = configTx.bytes;
    const std::uint32_t configCrc = get32(configCrcInput, 14);
    std::fill(configCrcInput.begin() + 14, configCrcInput.begin() + 18, 0);
    check(crc32(configCrcInput) == configCrc, "CONFIG_BLOCK CRC");

    std::array<std::uint8_t, 22> hardwarePtt{};
    hardwarePtt[0] = 0x32;
    hardwarePtt[1] = 0xff;
    hardwarePtt[2] = 0x01;
    hardwarePtt[3] = 0x1f;
    hardwarePtt[18] = 0x01;
    check(decodeHardwarePtt(hardwarePtt) == std::optional<bool>(true),
          "rear-panel hardware PTT bit asserts");
    hardwarePtt[18] = 0x08;
    check(decodeHardwarePtt(hardwarePtt) == std::optional<bool>(true),
          "MIC2 hardware PTT bit asserts");
    hardwarePtt[18] = 0x00;
    hardwarePtt[19] = 0x08;
    check(decodeHardwarePtt(hardwarePtt) == std::optional<bool>(false),
          "ATU bit is not hardware PTT");
    hardwarePtt[19] = 0x00;
    hardwarePtt[21] = 0x01;
    check(decodeHardwarePtt(hardwarePtt) == std::optional<bool>(false),
          "TX-active echo is not hardware PTT");
    hardwarePtt[2] = 0x00;
    check(!decodeHardwarePtt(hardwarePtt).has_value(),
          "power telemetry subtype is rejected");
    check(!decodeHardwarePtt(std::span(hardwarePtt).first(18)).has_value(),
          "truncated hardware PTT packet is rejected");

    std::cout << "SunSDR TX protocol tests passed\n";
    return 0;
}
