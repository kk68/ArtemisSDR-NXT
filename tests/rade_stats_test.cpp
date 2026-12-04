#include "core/RadeStats.h"

#include <cmath>
#include <cstdio>
#include <vector>

using namespace AetherSDR;

namespace {
int failures = 0;
void check(bool condition, const char* message)
{
    std::printf("%s %s\n", condition ? "[ OK ]" : "[FAIL]", message);
    if (!condition)
        ++failures;
}

constexpr int kNmf = RadeStatsAccumulator::kFrameSamples;
constexpr int kM = 160;
constexpr int kBuf = 2 * kNmf + kM + 32;   // RADE_RX_BUF_SIZE

// Drives the accumulator the way rade_rx() moves its timing: frames arrive
// every kNmf * (1 + ppm) samples of this receiver's clock, the receiver keeps
// the frame inside its buffer by slipping its intake by one symbol (M) and
// moving tmax the other way, exactly as rade_rx.c does.
struct ReceiverSim {
    explicit ReceiverSim(double ppm) : spacing(kNmf * (1.0 + ppm * 1e-6)) {}

    double spacing;
    double framePos = 0.0;   // absolute sample position of the next frame
    long long consumed = 0;
    int nin = kNmf;
    bool synced = false;
    bool started = false;

    RadeStatsAccumulator::RxFrame next(bool syncAfter, int snr = 5, bool eoo = false)
    {
        RadeStatsAccumulator::RxFrame f;
        f.syncedBefore = synced;
        f.nin = nin;
        consumed += nin;
        if (!started) {
            // Place the first frame comfortably inside the buffer.
            framePos = static_cast<double>(consumed - kBuf + 400);
            started = true;
        }
        int tmax = static_cast<int>(std::lround(framePos - static_cast<double>(consumed - kBuf)));
        int ninNext = kNmf;
        if (tmax >= kNmf - kM) {
            ninNext = kNmf + kM;
            tmax -= kM;
        }
        if (tmax < kM) {
            ninNext = kNmf - kM;
            tmax += kM;
        }
        f.syncedAfter = syncAfter;
        f.endOfOver = eoo;
        f.tmax = tmax;
        f.ninNext = syncAfter ? ninNext : kNmf;
        f.bufSamples = kBuf;
        f.snrDb = snr;
        f.freqOffsetHz = 12.5f;
        f.decodeUs = 4000;
        nin = f.ninNext;
        synced = syncAfter;
        framePos += spacing;
        return f;
    }
};

double estimatePpm(double truePpm, int frames, bool* valid)
{
    RadeStatsAccumulator acc;
    acc.reset(0);
    ReceiverSim sim(truePpm);
    for (int i = 0; i < frames; ++i)
        acc.onRxFrame(sim.next(true));
    double ppm = 0.0;
    *valid = acc.clockOffset(&ppm, nullptr);
    return ppm;
}
} // namespace

int main()
{
    {
        bool valid = false;
        const double ppm = estimatePpm(50.0, 400, &valid);
        std::printf("       +50 ppm estimated as %.2f ppm\n", ppm);
        check(valid && std::fabs(ppm - 50.0) < 3.0, "a +50 ppm clock offset is measured within 3 ppm");
    }
    {
        bool valid = false;
        const double ppm = estimatePpm(-120.0, 400, &valid);
        std::printf("       -120 ppm estimated as %.2f ppm\n", ppm);
        check(valid && std::fabs(ppm + 120.0) < 3.0, "a -120 ppm clock offset is measured within 3 ppm");
    }
    {
        // Large enough to force intake slips in both directions of the test.
        bool valid = false;
        const double fast = estimatePpm(2000.0, 450, &valid);
        std::printf("       +2000 ppm estimated as %.2f ppm\n", fast);
        check(valid && std::fabs(fast - 2000.0) < 5.0, "timing slips are undone: +2000 ppm measured within 5 ppm");
        const double slow = estimatePpm(-2000.0, 450, &valid);
        std::printf("       -2000 ppm estimated as %.2f ppm\n", slow);
        check(valid && std::fabs(slow + 2000.0) < 5.0, "timing slips are undone: -2000 ppm measured within 5 ppm");
    }
    {
        bool valid = true;
        estimatePpm(50.0, RadeStatsAccumulator::kClockMinFrames - 1, &valid);
        check(!valid, "no clock figure from less than about 10 s of tracking");
    }
    {
        bool valid = false;
        const double ppm = estimatePpm(0.0, 600, &valid);
        check(valid && std::fabs(ppm) < 1.0, "a matched clock reads 0 ppm");
    }

    {
        // Two overs: one ends with an end-of-over frame, one fades out.
        RadeStatsAccumulator acc;
        acc.reset(0);
        ReceiverSim sim(0.0);
        for (int i = 0; i < 5; ++i)
            acc.onRxFrame(sim.next(false));
        // Over 1: SNR 20 for the settling second, then 3..7.
        for (int i = 0; i < RadeStatsAccumulator::kSnrSettleFrames; ++i)
            acc.onRxFrame(sim.next(true, 20));
        const int snrs[] = {3, 7, 5, 5};
        for (int snr : snrs)
            acc.onRxFrame(sim.next(true, snr));
        acc.onCallsign(1000, QStringLiteral(" k0koz "));
        acc.onRxFrame(sim.next(false, 5, true));   // EOO
        RadeStatsSnapshot s = acc.snapshot(1000);
        check(s.acquisitions == 1 && s.endOfOvers == 1 && s.syncLosses == 0,
              "an over closed by its end-of-over counts as a clean end, not a sync loss");
        check(s.overValid && !s.overActive && s.overSnrMin == 3 && s.overSnrMax == 7
                  && std::fabs(s.overSnrMean - 5.0) < 1e-9,
              "over SNR min/avg/max skip the settling second");
        check(s.overUwBits == 0, "frames without unique-word bits add none");
        check(!s.synced && s.syncedForSeconds == 0.0, "not synced after the end-of-over");
        check(s.heard.size() == 1 && s.heard.first().callsign == QStringLiteral("K0KOZ")
                  && s.heard.first().snrDb == 5 && s.heard.first().snrMinDb == 3
                  && s.heard.first().snrMaxDb == 7,
              "the decoded callsign is listed, upper-cased, with the over's SNR");
        check(std::fabs(s.sessionSeconds - (5 + 8 + 4 + 1) * 0.12) < 1e-9,
              "session time is counted in 120 ms modem frames");
        check(std::fabs(s.syncedSeconds - 12 * 0.12) < 1e-9, "time in sync counts synced frames");
        check(s.framesDecoded == 12, "the end-of-over frame is not counted as decoded speech");

        // Over 2 fades out without an EOO.
        for (int i = 0; i < 3; ++i)
            acc.onRxFrame(sim.next(true, 1));
        acc.onRxFrame(sim.next(false));
        s = acc.snapshot(2000);
        check(s.acquisitions == 2 && s.syncLosses == 1 && s.endOfOvers == 1,
              "an over that fades out is counted as a sync loss");
        check(!s.overValid, "a new over restarts the per-over figures");
    }

    {
        // Unique word: errors counted per frame, losses split by cause.
        RadeStatsAccumulator acc;
        acc.reset(0);
        ReceiverSim sim(0.0);
        acc.onRxFrame(sim.next(true));                 // acquisition frame: nothing checked
        for (int i = 0; i < 10; ++i) {
            auto f = sim.next(true);
            f.uwBits = RadeStatsAccumulator::kUwBitsPerFrame;
            f.uwErrors = i < 4 ? 1 : 0;
            acc.onRxFrame(f);
        }
        RadeStatsSnapshot s = acc.snapshot(1000);
        check(s.uwBits == 30 && s.uwErrors == 4 && s.uwBitsWindow == 30 && s.uwErrorsWindow == 4,
              "unique-word bits and errors are counted");
        check(s.overUwBits == 30 && s.overUwErrors == 4, "and per over");
        auto drop = sim.next(false);
        drop.uwBits = 3;
        drop.uwErrors = 3;
        drop.uwFail = true;
        acc.onRxFrame(drop);
        acc.onRxFrame(sim.next(true));
        acc.onRxFrame(sim.next(false));                // fades
        s = acc.snapshot(2000);
        check(s.syncLosses == 2 && s.syncLossesUw == 1 && s.syncLossesFade == 1,
              "a drop on unique-word errors and a fade are told apart");
        check(s.uwBitsWindow == 3 && s.uwErrorsWindow == 3 && s.uwBits == 33,
              "the error window closes each snapshot; the session total is kept");
    }

    {
        RadeStatsAccumulator acc;
        acc.reset(0);
        check(!acc.due(999) && acc.due(1000), "a snapshot is due once a second");
        const float rx[] = {0.5f, -1.0f, 0.25f, 0.9995f};
        acc.onRxInput(rx, 4);
        std::vector<float> tx(960, 0.0f);
        tx[0] = 0.5f;
        tx[1] = -0.5f;
        acc.onTxFrame(tx.data(), static_cast<int>(tx.size()), 30000);
        acc.onEooSent();
        RadeStatsSnapshot s = acc.snapshot(1000);
        check(s.rxInputValid && std::fabs(s.rxPeakDbfs) < 1e-6 && s.rxClipsWindow == 2,
              "radio input peak and full-scale samples are counted");
        check(s.txActive && s.txFrames == 1 && s.eooSent == 1, "transmit frames and EOO are counted");
        check(std::fabs(s.txPeakDbfs - 20.0 * std::log10(0.5)) < 1e-6, "transmit peak level in dBFS");
        check(std::fabs(s.encodeMeanMs - 30.0) < 1e-9, "encoder cost per modem frame");
        s = acc.snapshot(2000);
        check(!s.rxInputValid && s.rxClipsWindow == 0 && s.rxClipsTotal == 2,
              "the input window closes each snapshot; the total is kept");
        check(!s.txActive && s.txFrames == 1 && std::fabs(s.txPeakDbfs - 20.0 * std::log10(0.5)) < 1e-6,
              "after key-up the last transmit levels stay on show");
    }

    {
        RadeStatsAccumulator acc;
        acc.reset(0);
        for (int i = 0; i < RadeStatsAccumulator::kHeardMax + 5; ++i)
            acc.onCallsign(i, QStringLiteral("N%1CALL").arg(i));
        const RadeStatsSnapshot s = acc.snapshot(1000);
        check(s.heard.size() == RadeStatsAccumulator::kHeardMax
                  && s.heard.first().callsign == QStringLiteral("N24CALL"),
              "heard list keeps the newest 20, newest first");
    }

    std::printf("%s\n", failures == 0 ? "ALL PASSED" : "FAILURES");
    return failures == 0 ? 0 : 1;
}
