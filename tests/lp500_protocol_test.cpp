#include "core/Lp500Protocol.h"

#include <array>
#include <cmath>
#include <cstdio>

using namespace AetherSDR::Lp500;

namespace {
int failures = 0;

void check(const char* name, bool condition)
{
    std::printf("%s %s\n", condition ? "[ OK ]" : "[FAIL]", name);
    failures += condition ? 0 : 1;
}

bool closeTo(double actual, double expected)
{
    return std::fabs(actual - expected) < 0.001;
}
} // namespace

int main()
{
    const auto poll = pollReport();
    check("poll report has HID report ID zero", poll[0] == 0);
    check("poll report sends TelePost command 0x30", poll[1] == 0x30);

    std::array<unsigned char, kReportSize> echo{};
    echo[0] = 0x30;
    check("exact command acknowledgement is identified", isCommandEcho(echo));
    check("command acknowledgement is not telemetry", !decodeTelemetry(echo));

    // Live LP-500 observation, 2026-09-03: SunSDR TUNE at 5% on
    // 7.299 MHz into the operator's load. The LP-500 front panel and USB
    // decode both read 3.4 W and approximately 1.32 SWR on auto channel 2.
    std::array<unsigned char, kReportSize> live{};
    live[0] = 0x00;
    live[1] = 17;  // firmware peak hold, big endian
    live[2] = 0;
    live[3] = 0;   // Power/SWR page
    live[4] = 0;   // automatic channel selection
    live[5] = 2;
    live[6] = 11;  // automatic range
    live[7] = 0;   // alarm enabled (inverted wire polarity)
    live[8] = 0;   // peak-hold mode
    live[23] = 0;
    live[24] = 17;
    live[25] = 0;
    live[26] = 17;
    live[37] = 132;

    std::string error;
    const auto reading = decodeTelemetry(live, &error);
    check("live frame decodes", reading.has_value());
    if (reading) {
        check("live average power matches LP-500 display",
              closeTo(reading->averageWatts, 3.4));
        check("live peak power matches LP-500 display",
              closeTo(reading->peakWatts, 3.4));
        check("split SWR field decodes to 1.32", closeTo(reading->swr, 1.32));
        check("auto channel resolves to physical channel 2",
              reading->channel == 2 && reading->autoChannel == 2);
        check("range and operating modes decode",
              reading->rangeIndex == 11 && reading->topMode == 0
                  && reading->powerMode == 0 && reading->alarmEnabled);
    }

    std::array<unsigned char, kReportSize> idle = live;
    idle[0] = idle[1] = idle[23] = idle[24] = idle[25] = idle[26] = 0;
    idle[37] = 100;
    const auto idleReading = decodeTelemetry(idle);
    check("idle frame preserves the physical SWR floor",
          idleReading && closeTo(idleReading->averageWatts, 0.0)
              && closeTo(idleReading->swr, 1.0));

    std::array<unsigned char, kReportSize - 1> shortFrame{};
    check("short reports are rejected", !decodeTelemetry(shortFrame));
    live[6] = 12;
    check("invalid range is rejected", !decodeTelemetry(live));

    return failures == 0 ? 0 : 1;
}
