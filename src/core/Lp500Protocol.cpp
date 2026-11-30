#include "core/Lp500Protocol.h"

#include <algorithm>

namespace AetherSDR::Lp500 {
namespace {

std::uint16_t bigEndian(std::span<const unsigned char> report, std::size_t offset)
{
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(report[offset]) << 8)
        | static_cast<std::uint16_t>(report[offset + 1]));
}

void setError(std::string* error, const char* message)
{
    if (error) {
        *error = message;
    }
}

} // namespace

std::array<unsigned char, kReportSize + 1> pollReport()
{
    std::array<unsigned char, kReportSize + 1> report{};
    report[0] = 0;      // HID report ID
    report[1] = '0';    // TelePost telemetry command (decimal 48)
    return report;
}

bool isCommandEcho(std::span<const unsigned char> report) noexcept
{
    if (report.size() != kReportSize || report[0] < '0' || report[0] > '?') {
        return false;
    }
    return std::all_of(report.begin() + 1, report.end(),
                       [](unsigned char value) { return value == 0; });
}

std::optional<Telemetry> decodeTelemetry(std::span<const unsigned char> report,
                                         std::string* error) noexcept
{
    if (report.size() != kReportSize) {
        setError(error, "report must contain exactly 64 bytes");
        return std::nullopt;
    }
    if (isCommandEcho(report)) {
        setError(error, "command echo, not telemetry");
        return std::nullopt;
    }
    if (report[4] > 4 || report[5] > 4) {
        setError(error, "channel field is outside 0..4");
        return std::nullopt;
    }
    if (report[6] > 11) {
        setError(error, "range field is outside 0..11");
        return std::nullopt;
    }

    Telemetry value;
    value.rawPeakHold = bigEndian(report, 0);
    value.rawPeak = bigEndian(report, 23);
    value.rawAverage = bigEndian(report, 25);
    value.rawSwr = static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(report[2]) << 8) | report[37]);
    value.peakHoldWatts = static_cast<double>(value.rawPeakHold) * 0.2;
    value.peakWatts = static_cast<double>(value.rawPeak) * 0.2;
    value.averageWatts = static_cast<double>(value.rawAverage) * 0.2;
    value.swr = std::max(1.0, static_cast<double>(value.rawSwr) / 100.0);
    value.channel = report[4] == 0 ? report[5] : report[4];
    value.autoChannel = report[4] == 0 ? report[5] : 0;
    value.rangeIndex = report[6];
    value.topMode = report[3];
    value.powerMode = report[8];
    value.alarmEnabled = report[7] == 0;
    return value;
}

const char* rangeName(int index) noexcept
{
    static constexpr std::array<const char*, 12> names{
        "5 W", "10 W", "25 W", "50 W", "100 W", "250 W",
        "500 W", "1 kW", "2.5 kW", "5 kW", "10 kW", "Auto"};
    return index >= 0 && index < static_cast<int>(names.size()) ? names[index] : "Unknown";
}

const char* topModeName(int mode) noexcept
{
    static constexpr std::array<const char*, 4> names{
        "Power/SWR", "Waveform", "Spectrum", "Setup"};
    return mode >= 0 && mode < static_cast<int>(names.size()) ? names[mode] : "Unknown";
}

const char* powerModeName(int mode) noexcept
{
    static constexpr std::array<const char*, 3> names{"Peak hold", "Average", "Tune"};
    return mode >= 0 && mode < static_cast<int>(names.size()) ? names[mode] : "Unknown";
}

} // namespace AetherSDR::Lp500
