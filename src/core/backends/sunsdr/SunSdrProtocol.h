#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>
#include <string>

namespace AetherSDR::sunsdr {

inline constexpr std::uint16_t kControlPort = 50001;
inline constexpr std::uint16_t kStreamPort = 50002;
inline constexpr std::uint16_t kMagic = 0xff32;
inline constexpr std::size_t kControlHeaderBytes = 18;
inline constexpr std::size_t kIqHeaderBytes = 10;
inline constexpr std::size_t kIqPayloadBytes = 1200;
inline constexpr std::size_t kIqDatagramBytes = kIqHeaderBytes + kIqPayloadBytes;
inline constexpr std::size_t kComplexSamplesPerDatagram = 200;

// Neutral wire roles. Do not rename these RX/TX: both can participate in a
// receive tune transaction.
enum class Command : std::uint16_t {
    StartStream = 0x0001,
    StopStream = 0x0002,
    FrontEndGain = 0x0005,
    Mox = 0x0006,
    CompanionFrequency = 0x0008,
    PrimaryFrequency = 0x0009,
    RxAntenna = 0x0015,
    TxDrive = 0x0017,
    Information = 0x001a,
    Rx2Enable = 0x001b,
    AntennaPreamble = 0x001e,
    Keepalive = 0x0018,
    ConfigBlock = 0x0020,
    MicSource = 0x0021,
    StreamXport = 0x0022,
    ExternalPa = 0x0024,
    StateRepeat = 0x005a,
};

enum class SampleRate : std::uint16_t {
    R39062_5 = 0,
    R78125 = 1,
    R156250 = 2,
    R312500 = 3,
};

enum class ComponentOrder {
    FirstIsI,
    FirstIsQ,
};

struct IqSample {
    float i = 0.0F;
    float q = 0.0F;
};

struct IqDatagram {
    std::uint16_t sequence = 0;
    std::uint8_t flags = 0;
    std::uint8_t receiver = 0;
    std::array<IqSample, kComplexSamplesPerDatagram> samples{};
};

struct RxTopologyStep {
    std::vector<std::uint8_t> datagram;
    int delayMs = 0;
};

struct PowerTelemetry {
    std::uint16_t forwardAdc = 0;
    std::uint16_t reverseAdc = 0;
};

struct HardwarePttTelemetry {
    bool rearPtt = false;
    bool micPtt = false;
    bool txActive = false;
};

struct DiscoveryReply {
    std::uint32_t serialSuffix = 0;
    std::array<std::uint8_t, 2> serialToken{};
    std::array<std::uint8_t, 4> advertisedIpv4{};
    std::uint16_t controlPort = 0;
    std::uint16_t flagsOrVersion = 0;

    [[nodiscard]] std::string serial() const;
};

struct CommandReply {
    Command command{};
    std::uint16_t payloadSize = 0;
    std::uint32_t receiver = 0;
    std::uint32_t status = 0;
};

std::uint32_t crc32(std::span<const std::uint8_t> bytes) noexcept;
std::vector<std::uint8_t> encodeCommand(Command command,
                                        std::uint32_t receiver,
                                        std::span<const std::uint8_t> payload);
std::optional<CommandReply> decodeCommandReply(
    std::span<const std::uint8_t> datagram) noexcept;
// Every RX and TX frequency the radio is commanded goes through here, so the
// host frequency calibration is applied here once: the encoded value is
// frequencyHz * frequencyCorrectionScale() (Hl2FreqCal::scaleForPpb of the
// radio's crystal error). 1.0 when uncalibrated. Set by SunSdrBackend on
// connect and on a Calibration-page change; one SunSDR session at a time.
std::array<std::uint8_t, 8> encodeFrequency(double frequencyHz);
void setFrequencyCorrectionScale(double scale) noexcept;
double frequencyCorrectionScale() noexcept;
std::array<std::uint8_t, 50> encodeStart(SampleRate rate,
                                         std::uint32_t requestedReceivers);
std::vector<std::uint8_t> encodeRx2Enable(bool enabled);
std::vector<std::uint8_t> encodeRx2Frequency(double frequencyHz);
std::vector<RxTopologyStep> encodeRxTopology(bool rx2Enabled,
                                             double rx1FrequencyHz,
                                             double rx2FrequencyHz,
                                             bool rx1Vhf = false,
                                             bool antenna2 = false,
                                             bool externalPaEnabled = false);
std::optional<IqDatagram> decodeIq(std::span<const std::uint8_t> datagram,
                                   ComponentOrder order) noexcept;
std::optional<PowerTelemetry> decodePowerTelemetry(
    std::span<const std::uint8_t> datagram, bool vhf) noexcept;
double forwardPowerWatts(std::uint16_t adc, double frequencyHz) noexcept;
std::optional<HardwarePttTelemetry> decodeHardwarePttTelemetry(
    std::span<const std::uint8_t> datagram) noexcept;
std::array<std::uint8_t, 24> discoveryQuery() noexcept;
std::optional<DiscoveryReply> decodeDiscoveryReply(
    std::span<const std::uint8_t> datagram) noexcept;

} // namespace AetherSDR::sunsdr
