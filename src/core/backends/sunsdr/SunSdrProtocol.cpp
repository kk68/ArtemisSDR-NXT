#include "SunSdrProtocol.h"
#include "SunSdrTxProtocol.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cmath>
#include <limits>
#include <cstdio>

namespace AetherSDR::sunsdr {
namespace {

void put16(std::span<std::uint8_t> out, std::size_t offset, std::uint16_t value)
{
    out[offset] = static_cast<std::uint8_t>(value);
    out[offset + 1] = static_cast<std::uint8_t>(value >> 8);
}

void put32(std::span<std::uint8_t> out, std::size_t offset, std::uint32_t value)
{
    for (int byte = 0; byte < 4; ++byte)
        out[offset + static_cast<std::size_t>(byte)] = static_cast<std::uint8_t>(value >> (8 * byte));
}

std::uint16_t get16(std::span<const std::uint8_t> in, std::size_t offset)
{
    return static_cast<std::uint16_t>(in[offset])
         | static_cast<std::uint16_t>(in[offset + 1] << 8);
}

std::uint32_t get32(std::span<const std::uint8_t> in, std::size_t offset)
{
    return static_cast<std::uint32_t>(in[offset])
         | (static_cast<std::uint32_t>(in[offset + 1]) << 8)
         | (static_cast<std::uint32_t>(in[offset + 2]) << 16)
         | (static_cast<std::uint32_t>(in[offset + 3]) << 24);
}

std::int32_t getS24(std::span<const std::uint8_t> in, std::size_t offset)
{
    std::uint32_t raw = static_cast<std::uint32_t>(in[offset])
                      | (static_cast<std::uint32_t>(in[offset + 1]) << 8)
                      | (static_cast<std::uint32_t>(in[offset + 2]) << 16);
    if ((raw & 0x00800000U) != 0)
        raw |= 0xff000000U;
    return static_cast<std::int32_t>(raw);
}

} // namespace

std::uint32_t crc32(std::span<const std::uint8_t> bytes) noexcept
{
    std::uint32_t crc = 0xffffffffU;
    for (const std::uint8_t value : bytes) {
        crc ^= value;
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ ((crc & 1U) ? 0xedb88320U : 0U);
    }
    return ~crc;
}

std::vector<std::uint8_t> encodeCommand(Command command,
                                        std::uint32_t receiver,
                                        std::span<const std::uint8_t> payload)
{
    if (payload.size() > std::numeric_limits<std::uint16_t>::max())
        return {};

    std::vector<std::uint8_t> result(kControlHeaderBytes + payload.size(), 0);
    put16(result, 0, kMagic);
    put16(result, 2, static_cast<std::uint16_t>(command));
    put16(result, 4, static_cast<std::uint16_t>(payload.size()));
    put32(result, 6, receiver);
    put32(result, 10, 1);
    std::copy(payload.begin(), payload.end(), result.begin() + kControlHeaderBytes);
    put32(result, 14, crc32(result));
    return result;
}

std::optional<CommandReply> decodeCommandReply(
    std::span<const std::uint8_t> datagram) noexcept
{
    if (datagram.size() < kControlHeaderBytes || get16(datagram, 0) != kMagic
        || datagram.size() != kControlHeaderBytes + get16(datagram, 4)) {
        return std::nullopt;
    }
    std::vector<std::uint8_t> crcInput(datagram.begin(), datagram.end());
    const std::uint32_t expected = get32(crcInput, 14);
    std::fill(crcInput.begin() + 14, crcInput.begin() + 18, 0);
    if (crc32(crcInput) != expected) {
        return std::nullopt;
    }
    return CommandReply{static_cast<Command>(get16(datagram, 2)),
                        get16(datagram, 4), get32(datagram, 6),
                        get32(datagram, 10)};
}

namespace {
std::atomic<double> g_frequencyCorrectionScale{1.0};
}

void setFrequencyCorrectionScale(double scale) noexcept
{
    g_frequencyCorrectionScale.store(
        (std::isfinite(scale) && scale > 0.0) ? scale : 1.0, std::memory_order_relaxed);
}

double frequencyCorrectionScale() noexcept
{
    return g_frequencyCorrectionScale.load(std::memory_order_relaxed);
}

std::array<std::uint8_t, 8> encodeFrequency(double frequencyHz)
{
    std::array<std::uint8_t, 8> payload{};
    if (!std::isfinite(frequencyHz) || frequencyHz < 0.0)
        return payload;
    const double scale = frequencyCorrectionScale();
    const auto tenths = scale == 1.0
        ? static_cast<std::uint64_t>(frequencyHz * 10.0)
        : static_cast<std::uint64_t>(std::llround(frequencyHz * scale * 10.0));
    for (int byte = 0; byte < 8; ++byte)
        payload[static_cast<std::size_t>(byte)] = static_cast<std::uint8_t>(tenths >> (8 * byte));
    return payload;
}

std::array<std::uint8_t, 50> encodeStart(SampleRate rate,
                                         std::uint32_t requestedReceivers)
{
    std::array<std::uint8_t, 50> payload{};
    for (std::size_t offset = 0; offset < 32; offset += 4)
        put32(payload, offset, 50);
    put16(payload, 36, requestedReceivers < 2 ? 1 : 2);
    put16(payload, 38, static_cast<std::uint16_t>(rate));
    put16(payload, 40, static_cast<std::uint16_t>(rate));
    return payload;
}

std::vector<std::uint8_t> encodeRx2Enable(bool enabled)
{
    std::array<std::uint8_t, 4> payload{};
    payload[0] = enabled ? 1 : 0;
    return encodeCommand(Command::Rx2Enable, 0, payload);
}

std::vector<std::uint8_t> encodeRx2Frequency(double frequencyHz)
{
    // Artemis SunSDRWireCommands.BuildSetRx2Frequency: RX2 owns COMP[1]
    // directly. It must never move RX1's primary VFO or COMP[0].
    return encodeCommand(Command::CompanionFrequency, 1,
                         encodeFrequency(frequencyHz));
}

std::vector<RxTopologyStep> encodeRxTopology(bool rx2Enabled,
                                             double rx1FrequencyHz,
                                             double rx2FrequencyHz,
                                             bool rx1Vhf,
                                             bool antenna2,
                                             bool externalPaEnabled)
{
    // Port of Artemis SunSDRRxPathReconfigureMacro. Enabling receiver 2 is a
    // stream-topology transition, not a live flag write: stop and state-sync
    // must surround 0x1b or the radio continues emitting a one-source layout.
    const auto u32 = [](Command command, std::uint32_t value) {
        std::array<std::uint8_t, 4> payload{};
        for (int i = 0; i < 4; ++i) {
            payload[static_cast<std::size_t>(i)] =
                static_cast<std::uint8_t>(value >> (8 * i));
        }
        return encodeCommand(command, 0, payload);
    };
    const auto raw = [](const char* text) {
        const std::string_view hex(text);
        std::vector<std::uint8_t> bytes(hex.size() / 2);
        for (std::size_t i = 0; i < bytes.size(); ++i) {
            unsigned value = 0;
            std::from_chars(hex.data() + i * 2, hex.data() + i * 2 + 2,
                            value, 16);
            bytes[i] = static_cast<std::uint8_t>(value);
        }
        return bytes;
    };
    const auto zero = [&u32](Command command) { return u32(command, 0); };

    std::vector<std::uint8_t> stateSync = raw(
        "32ff0100320000000000010000000000000032000000320000003200000032000000"
        "3200000032000000320000003200000000000000010003000300322af87f000028f8");
    stateSync[0x36] = rx2Enabled ? 2 : 1;
    const auto rx1Primary = encodeCommand(
        Command::PrimaryFrequency, 0, encodeFrequency(rx1FrequencyHz - 92'500.0));
    const auto rx1Companion = encodeCommand(
        Command::CompanionFrequency, 0, encodeFrequency(rx1FrequencyHz));

    std::vector<RxTopologyStep> steps;
    const auto add = [&steps](std::vector<std::uint8_t> bytes, int delayMs) {
        steps.push_back({std::move(bytes), delayMs});
    };
    add(zero(Command::StopStream), 1);
    add(zero(Command::Keepalive), 1);
    for (int i = 0; i < 3; ++i) {
        add(raw("32ff5f000600000000000100000000000000000000000000"), 10);
    }
    add(raw("32ff1d000400000000000100000000000000000000"), 1);
    add(encodeRx2Enable(rx2Enabled), 1);
    add(raw("32ff03000400000000000100000000000083000000"), 1);
    add(zero(Command::Keepalive), 1);
    add(raw("32ff190004000000000001000000000000ff000000"), 1);
    add(u32(Command::MicSource, 1), 1);
    for (int i = 0; i < 5; ++i) add(zero(Command::StateRepeat), 10);
    add(std::move(stateSync), 1);
    add(rx1Primary, 1);
    add(rx1Companion, 1);
    add(encodeRx2Frequency(rx2FrequencyHz), 100);
    const std::array<std::uint8_t, 4> antennaPreamble{
        static_cast<std::uint8_t>(rx1Vhf && antenna2 ? 1 : 0), 0, 0, 0};
    const std::array<std::uint8_t, 4> antennaSelector{
        static_cast<std::uint8_t>(rx1Vhf ? 0x01 : antenna2 ? 0x03 : 0x01),
        0, 0, 0};
    add(encodeCommand(Command::AntennaPreamble, 0, antennaPreamble), 1);
    add(encodeCommand(Command::RxAntenna, 0, antennaSelector), 1);
    add(raw("32ff07001a000000000001000000000000000000000000000000000000000000000000000000000000000000"), 1);
    add(encodeExternalPa(externalPaEnabled).bytes, 1);
    const ConfigProfile profile = rx1Vhf ? ConfigProfile::NarrowFm
                                         : ConfigProfile::Wide;
    add(encodeConfigBlock(true, profile).bytes, 1);
    add(zero(Command::Keepalive), 1);
    add(u32(static_cast<Command>(0x26), 0), 1);
    add(raw("32ff27001000000000000100000000000000dc460300b6d20000dc460300b6d20000"), 1);
    add(raw("32ff22000c00000000000100000000000000000000000084d71700000000"), 0);
    return steps;
}

std::optional<IqDatagram> decodeIq(std::span<const std::uint8_t> datagram,
                                   ComponentOrder order) noexcept
{
    if (datagram.size() != kIqDatagramBytes || get16(datagram, 0) != kMagic
        || get16(datagram, 2) != 0xfffe || get16(datagram, 4) != kIqPayloadBytes
        || datagram[9] > 1) {
        return std::nullopt;
    }

    IqDatagram decoded;
    decoded.sequence = get16(datagram, 6);
    decoded.flags = datagram[8];
    decoded.receiver = datagram[9];
    constexpr float scale = 1.0F / 8388607.0F;
    for (std::size_t sample = 0; sample < decoded.samples.size(); ++sample) {
        const std::size_t offset = kIqHeaderBytes + sample * 6;
        const float first = static_cast<float>(getS24(datagram, offset)) * scale;
        const float second = static_cast<float>(getS24(datagram, offset + 3)) * scale;
        decoded.samples[sample] = order == ComponentOrder::FirstIsI
            ? IqSample{first, second} : IqSample{second, first};
    }
    return decoded;
}

std::optional<PowerTelemetry> decodePowerTelemetry(
    std::span<const std::uint8_t> datagram, bool vhf) noexcept
{
    if ((datagram.size() != 34 && datagram.size() != 42)
        || datagram[0] != 0x32 || datagram[1] != 0xff
        || datagram[2] != 0x00 || datagram[3] != 0x1f) {
        return std::nullopt;
    }
    const std::size_t forwardOffset = vhf ? 6 : 14;
    PowerTelemetry telemetry;
    telemetry.forwardAdc = static_cast<std::uint16_t>(datagram[forwardOffset])
        | (static_cast<std::uint16_t>(datagram[forwardOffset + 1]) << 8);
    if (!vhf) {
        telemetry.reverseAdc = static_cast<std::uint16_t>(datagram[16])
            | (static_cast<std::uint16_t>(datagram[17]) << 8);
    }
    return telemetry;
}

double forwardPowerWatts(std::uint16_t adc, double frequencyHz) noexcept
{
    if (frequencyHz >= 60.0e6) {
        return adc <= 400 ? 0.0 : (static_cast<double>(adc) - 400.0) / 82.0;
    }
    // Artemis/legacy SunSDR calibration: the measured 40 m anchor differs
    // from the 20 m curve used as the honest fallback on other HF bands.
    const bool fortyMeters = frequencyHz >= 7.0e6 && frequencyHz <= 7.3e6;
    const double k = fortyMeters ? 0.00343 : 0.00412;
    const double c = fortyMeters ? 38.0 : 33.0;
    const double voltage = std::max(0.0, static_cast<double>(adc) - c);
    return k * voltage * voltage;
}

std::optional<HardwarePttTelemetry> decodeHardwarePttTelemetry(
    std::span<const std::uint8_t> datagram) noexcept
{
    if (datagram.size() != 22 || datagram[0] != 0x32
        || datagram[1] != 0xff || datagram[2] != 0x01
        || datagram[3] != 0x1f) {
        return std::nullopt;
    }
    const std::uint32_t status = static_cast<std::uint32_t>(datagram[18])
        | (static_cast<std::uint32_t>(datagram[19]) << 8)
        | (static_cast<std::uint32_t>(datagram[20]) << 16)
        | (static_cast<std::uint32_t>(datagram[21]) << 24);
    return HardwarePttTelemetry{
        .rearPtt = (status & (1U << 0)) != 0,
        .micPtt = (status & (1U << 3)) != 0,
        .txActive = (status & (1U << 24)) != 0};
}

std::string DiscoveryReply::serial() const
{
    char result[32]{};
    // Render bytes 8/9 as a four-hex-digit token and the low identity
    // component as five decimal digits. Keep that formatting policy isolated
    // because the semantic name of the token is still unresolved.
    std::snprintf(result, sizeof(result), "EED06%02X%02X%05u",
                  serialToken[0], serialToken[1], serialSuffix);
    return result;
}

std::array<std::uint8_t, 24> discoveryQuery() noexcept
{
    std::array<std::uint8_t, 24> query{};
    query[0] = 0x32;
    query[1] = 0xff;
    query[2] = 0x00;
    query[3] = 0x1a;
    // One's-complement sum of eleven little-endian words over bytes 0..21.
    std::uint32_t sum = 0;
    for (std::size_t offset = 0; offset < 22; offset += 2) {
        sum += static_cast<std::uint16_t>(query[offset])
             | static_cast<std::uint16_t>(query[offset + 1] << 8);
        sum = (sum & 0xffffU) + (sum >> 16);
    }
    const std::uint16_t checksum = static_cast<std::uint16_t>(~sum);
    query[22] = static_cast<std::uint8_t>(checksum);
    query[23] = static_cast<std::uint8_t>(checksum >> 8);
    return query;
}

std::optional<DiscoveryReply> decodeDiscoveryReply(
    std::span<const std::uint8_t> datagram) noexcept
{
    if (datagram.size() != 24 || datagram[0] != 0x32 || datagram[1] != 0xff
        || datagram[2] != 0x01 || datagram[3] != 0x1a) {
        return std::nullopt;
    }
    DiscoveryReply reply;
    reply.serialSuffix = static_cast<std::uint32_t>(datagram[4])
                       | (static_cast<std::uint32_t>(datagram[5]) << 8)
                       | (static_cast<std::uint32_t>(datagram[6]) << 16);
    reply.serialToken = {datagram[8], datagram[9]};
    std::copy_n(datagram.begin() + 10, 4, reply.advertisedIpv4.begin());
    // Offset 18 is the advertised control port. Offset 20 is normally 1 on a
    // healthy idle SunSDR2 DX; it is a flag/version field, not client-busy
    // state. Treating it as occupancy makes every real radio unconnectable.
    reply.controlPort = get16(datagram, 18);
    reply.flagsOrVersion = get16(datagram, 20);
    return reply;
}

} // namespace AetherSDR::sunsdr
