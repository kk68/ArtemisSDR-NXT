#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>

namespace AetherSDR::Lp500 {

inline constexpr std::uint16_t kVendorId = 0x04d8;
inline constexpr std::uint16_t kProductId = 0x0001;
inline constexpr std::size_t kReportSize = 64;

struct Telemetry {
    std::uint16_t rawPeakHold{0};
    std::uint16_t rawPeak{0};
    std::uint16_t rawAverage{0};
    std::uint16_t rawSwr{0};
    double peakHoldWatts{0.0};
    double peakWatts{0.0};
    double averageWatts{0.0};
    double swr{1.0};
    int channel{0};
    int autoChannel{0};
    int rangeIndex{0};
    int topMode{0};
    int powerMode{0};
    bool alarmEnabled{false};
};

[[nodiscard]] std::array<unsigned char, kReportSize + 1> pollReport();
[[nodiscard]] bool isCommandEcho(std::span<const unsigned char> report) noexcept;
[[nodiscard]] std::optional<Telemetry> decodeTelemetry(
    std::span<const unsigned char> report, std::string* error = nullptr) noexcept;
[[nodiscard]] const char* rangeName(int index) noexcept;
[[nodiscard]] const char* topModeName(int mode) noexcept;
[[nodiscard]] const char* powerModeName(int mode) noexcept;

} // namespace AetherSDR::Lp500
