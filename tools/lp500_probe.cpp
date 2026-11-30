#include "core/Lp500Protocol.h"

#include <hidapi/hidapi.h>

#include <array>
#include <chrono>
#include <cstdio>
#include <thread>

int main()
{
    using namespace AetherSDR::Lp500;
    if (hid_init() != 0) {
        std::fprintf(stderr, "LP-500: hidapi initialization failed\n");
        return 1;
    }

    hid_device* device = hid_open(kVendorId, kProductId, nullptr);
    if (!device) {
        std::fprintf(stderr, "LP-500 not found (expected USB HID %04X:%04X)\n",
                     kVendorId, kProductId);
        hid_exit();
        return 2;
    }
    hid_set_nonblocking(device, 0);
    std::puts("LP-500 connected. Polling for 20 seconds (Ctrl+C to stop)...");

    const auto request = pollReport();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    int samples = 0;
    while (std::chrono::steady_clock::now() < deadline) {
        if (hid_write(device, request.data(), request.size()) < 0) {
            std::fwprintf(stderr, L"LP-500 write failed: %ls\n", hid_error(device));
            break;
        }

        std::array<unsigned char, kReportSize> input{};
        for (int attempt = 0; attempt < 3; ++attempt) {
            const int count = hid_read_timeout(device, input.data(), input.size(), 250);
            if (count < 0) {
                std::fwprintf(stderr, L"LP-500 read failed: %ls\n", hid_error(device));
                hid_close(device);
                hid_exit();
                return 3;
            }
            if (count == 0 || isCommandEcho(input)) {
                continue;
            }
            std::string error;
            const auto reading = decodeTelemetry(input, &error);
            if (!reading) {
                std::fprintf(stderr, "Ignored HID frame: %s\n", error.c_str());
                continue;
            }
            ++samples;
            std::printf("%4d  avg=%7.1f W [raw %5u]  peak=%7.1f W [raw %5u]  "
                        "hold=%7.1f W [raw %5u]  SWR=%5.2f [raw %5u]  "
                        "CH=%d%s range=%s mode=%s/%s\n",
                        samples, reading->averageWatts, reading->rawAverage,
                        reading->peakWatts, reading->rawPeak,
                        reading->peakHoldWatts, reading->rawPeakHold,
                        reading->swr, reading->rawSwr, reading->channel,
                        reading->autoChannel ? " (auto)" : "",
                        rangeName(reading->rangeIndex), topModeName(reading->topMode),
                        powerModeName(reading->powerMode));
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    hid_close(device);
    hid_exit();
    std::printf("LP-500 probe complete: %d telemetry samples\n", samples);
    return samples > 0 ? 0 : 4;
}
