#include "SunSdrTxProtocol.h"

#include <cmath>
#include <limits>

namespace AetherSDR::sunsdr {
namespace {

// Owner-authorized Artemis template, normalized to Aether's statically proven
// CRC-framed control schema. Byte zero is the RX-state field: 0 enters TX and
// 1 returns to RX. The remaining 51 bytes stay opaque until their SdrCw names
// are independently reconciled.
constexpr std::array<std::uint8_t, 52> kHfConfigPayload{
    0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x64, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x1e, 0x00, 0x00, 0x00,
    0xbc, 0x02, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00,
    0x64, 0x00, 0x00, 0x00, 0x2c, 0x01, 0x00, 0x00,
    0x64, 0x00, 0x00, 0x00,
};

std::array<std::uint8_t, 4> encodeU32(std::uint32_t value) noexcept
{
    return {static_cast<std::uint8_t>(value),
            static_cast<std::uint8_t>(value >> 8),
            static_cast<std::uint8_t>(value >> 16),
            static_cast<std::uint8_t>(value >> 24)};
}

TxCommandDatagram makeU32(Command command, std::uint32_t value)
{
    const std::array<std::uint8_t, 4> payload = encodeU32(value);
    return {command, encodeCommand(command, 0, payload)};
}

} // namespace

std::atomic_bool SunSdrTxInhibit::s_active{true};

bool SunSdrTxInhibit::active() noexcept
{
    return s_active.load(std::memory_order_acquire);
}

TxCommandDatagram encodeMox(bool asserted)
{
    return makeU32(Command::Mox, asserted ? 1U : 0U);
}

TxCommandDatagram encodeTxFrequency(double displayedCarrierHz)
{
    constexpr double kMaximumEncodableHz =
        static_cast<double>(std::numeric_limits<std::uint64_t>::max()) / 10.0;
    if (!std::isfinite(displayedCarrierHz) || displayedCarrierHz <= 0.0
        || displayedCarrierHz > kMaximumEncodableHz) {
        return {Command::PrimaryFrequency, {}};
    }
    const std::array<std::uint8_t, 8> payload = encodeFrequency(displayedCarrierHz);
    return {Command::PrimaryFrequency,
            encodeCommand(Command::PrimaryFrequency, 0, payload)};
}

std::array<TxCommandDatagram, 2> encodeHfTxAntenna(HfTxAntenna antenna)
{
    std::uint32_t preamble = 0;
    std::uint32_t selector = 0;
    switch (antenna) {
    case HfTxAntenna::A2:
        selector = 0x01;
        break;
    case HfTxAntenna::A3:
        selector = 0x02;
        break;
    case HfTxAntenna::DirectDac:
        preamble = 1;
        selector = 0x01;
        break;
    }
    return {makeU32(Command::AntennaPreamble, preamble),
            makeU32(Command::RxAntenna, selector)};
}

TxCommandDatagram encodeDrive(std::uint8_t rawDrive)
{
    return makeU32(Command::TxDrive, rawDrive);
}

TxCommandDatagram encodeExternalPa(bool enabled)
{
    return makeU32(Command::ExternalPa, enabled ? 1U : 0U);
}

TxCommandDatagram encodeConfigBlock(bool receiveState, ConfigProfile profile)
{
    std::array<std::uint8_t, kHfConfigPayload.size()> payload = kHfConfigPayload;
    payload[0] = receiveState && profile != ConfigProfile::BroadcastFm ? 1 : 0;
    payload[4] = profile == ConfigProfile::NarrowFm ? 0 : 1;
    return {Command::ConfigBlock, encodeCommand(Command::ConfigBlock, 0, payload)};
}

std::optional<bool> decodeHardwarePtt(
    std::span<const std::uint8_t> datagram) noexcept
{
    constexpr std::size_t kPacketBytes = 22;
    constexpr std::uint32_t kHardwarePttMask = (1U << 0) | (1U << 3);
    if (datagram.size() != kPacketBytes || datagram[0] != 0x32
        || datagram[1] != 0xff || datagram[2] != 0x01
        || datagram[3] != 0x1f) {
        return std::nullopt;
    }
    const std::uint32_t status = static_cast<std::uint32_t>(datagram[18])
        | (static_cast<std::uint32_t>(datagram[19]) << 8)
        | (static_cast<std::uint32_t>(datagram[20]) << 16)
        | (static_cast<std::uint32_t>(datagram[21]) << 24);
    return (status & kHardwarePttMask) != 0;
}

} // namespace AetherSDR::sunsdr
