// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Diagnostic: records the slice IQ around each signal that appears in the
// digital-voice receiver's channel, so an unknown or misdecoded transmission
// can be analysed offline. Enabled only with ARTEMIS_DV_CAPTURE=1 in the
// environment. Learns the channel noise floor (20th percentile of the last
// 10 s) for 3 s after start, then fires on a signal at least 8 dB above it
// for 300 ms. Keeps the last second before the signal, records until the
// channel has been quiet for 1.5 s (30 s at most), at most 20 files per start.
//
// Files: %LOCALAPPDATA%/ArtemisSDR-NXT/dv-captures/<mode>-yyyyMMdd-HHmmss.bin.
// Per block: double offsetHz, double rateHz, uint32 count, count x (float I, float Q).
// IQ thread only.

#include <complex>
#include <cstddef>
#include <cstdio>
#include <deque>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace AetherSDR {

class DvIqRecorder {
public:
    // Null unless ARTEMIS_DV_CAPTURE=1.
    static std::unique_ptr<DvIqRecorder> fromEnvironment(const std::string& mode);
    ~DvIqRecorder();

    // channelPowerDb: the receiver's channel power after this block.
    void feed(const std::complex<float>* iq, std::size_t count, double rate, double offset,
              double channelPowerDb);

private:
    explicit DvIqRecorder(std::string mode, std::string folder);
    struct Block {
        double offset{0.0};
        double rate{0.0};
        std::vector<std::complex<float>> iq;
    };
    void writeBlock(double offset, double rate, const std::complex<float>* iq, std::size_t count);
    void finish();

    std::string m_mode;
    std::string m_folder;
    std::deque<Block> m_preroll;
    double m_prerollSeconds{0.0};
    double m_runSeconds{0.0};
    std::deque<std::pair<double, double>> m_history;   // (power dB, seconds), last 10 s
    double m_historySeconds{0.0};
    double m_floorDb{0.0};
    double m_aboveSeconds{0.0};
    std::FILE* m_file{nullptr};
    std::string m_path;
    double m_recordedSeconds{0.0};
    double m_quietSeconds{0.0};
    double m_peakDb{-200.0};
    int m_files{0};
};

} // namespace AetherSDR
