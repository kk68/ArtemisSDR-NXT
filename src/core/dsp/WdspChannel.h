#pragma once

#include <QMetaType>

#include <atomic>
#include <cstddef>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <vector>

// Owns one complete WDSP channel and hides WDSP's process-global numeric
// channel table. Construction, reconfiguration, and filter changes are control-
// thread operations; processIq() is the allocation-free real-time operation.
class WdspChannel final
{
public:
    enum class Direction
    {
        Receive,
        Transmit
    };

    enum class Mode
    {
        Lsb,
        Usb,
        Dsb,
        Cwl,
        Cwu,
        Fm,
        Am,
        Digu,
        Spec,
        Digl,
        Sam,
        Drm,
        Wbfm
    };

    struct Config
    {
        Direction direction = Direction::Receive;
        std::size_t inputBlockSize = 1024;
        std::size_t dspBlockSize = 1024;
        int inputSampleRate = 48000;
        int dspSampleRate = 48000;
        int outputSampleRate = 48000;
        Mode mode = Mode::Usb;
        double filterLowHz = 150.0;
        double filterHighHz = 3000.0;
        int agcMode = 3;
        double maximumAgcGainDb = 120.0;
        // Output level difference between very weak and very strong signals.
        // WDSP defaults this to 0, which is TOTAL compression — every signal
        // and the noise floor between them come out at the same level, so the
        // ceiling is applied to noise and the result clips. pihpsdr sets 35.
        int agcSlopeDb = 35;
        // Gain applied when the AGC is OFF. Never setting it leaves WDSP's
        // default, which is why "AGC off" was the loudest and worst-clipping
        // setting of all rather than the quietest.
        double agcFixedGainDb = 10.0;
        // Channel mute envelope, in seconds. WDSP applies these when a channel
        // starts and stops, and they are the anti-click mechanism: an abrupt DSP
        // mute clicks on every transition, which on a full-duplex radio means
        // every T/R change. Values match both reference clients (Thetis
        // cmaster.c, pihpsdr receiver.c) — leaving them at zero, as this did,
        // disables the ramp entirely and is invisible until you go hunting for
        // the click.
        double muteDelayUpSec = 0.010;
        double muteSlewUpSec = 0.025;
        double muteDelayDownSec = 0.000;
        double muteSlewDownSec = 0.010;
        // Bandpass filter length and phase mode — the selectivity/latency
        // trade. More coefficients sharpen the skirt and add delay;
        // minimum-phase trades linear phase for lower latency. 2048 is WDSP's
        // own default (max(2048, dsp_size)), so this changes nothing on its own
        // — it makes the value explicit and tunable instead of implicit.
        // pihpsdr runs 8192 by comparison.
        int filterTaps = 2048;
        bool minimumPhase = false;
        bool blockForOutput = false;
        // TXA-only modulation and gain stages. Ignored by receive channels.
        double txAmCarrierLevel = 0.5;
        double txFmDeviationHz = 5000.0;
        bool txCtcssEnabled = false;
        // Sub-audible tone for FM repeater access. Applied with the run flag so
        // a rebuilt channel keeps the operator's tone rather than WDSP's 100 Hz.
        double txCtcssHz = 100.0;
        double txPanelGain = 1.0;
        bool txCfirEnabled = true;
        // Optional spectral-shaping stages are explicit even when bypassed;
        // relying on WDSP construction defaults makes the transmitted signal
        // change when the vendored library changes its defaults.
        bool txEqualizerEnabled = false;
        bool txCfcEnabled = false;
        bool txAlcEnabled = true;
        int txAlcDecayMs = 10;
        double txAlcMaximumGainDb = 3.0;
        bool txLevelerEnabled = true;
        int txLevelerDecayMs = 100;
        double txLevelerMaximumGainDb = 15.0;
        bool txCompressorEnabled = false;
        double txCompressorGainDb = 1.0;
        // Impulse noise blanker — see the setNoiseBlanker() block below. Kept
        // in Config, not just as a runtime setter, so that reconfigure() (a
        // sample-rate or block-size change) rebuilds the channel with the
        // operator's blanker rather than silently switching it off, the same
        // way the shift and the AGC are carried.
        // Requested ANF state. Voice-mode eligibility is enforced inside RXA
        // setup and setMode(), so automation cannot notch CW/data or WFM stereo.
        bool autoNotchEnabled = false;
        // Neural noise reduction (WDSP 2.10 nnr.c). `level` is the seam's
        // 0..100 and maps onto the net's mask floor through
        // noiseReductionMaskFloorDb(); `model` is the built-in slot, 0 small
        // or 1 large, both always loaded.
        bool noiseReductionEnabled = false;
        int noiseReductionLevel = 50;
        int noiseReductionModel = 0;
        // Where the operator-facing noise stages (ANF and NNR) sit in the RXA
        // chain: false = position 0, between the demodulator and the AGC;
        // true = position 1, after the AGC. ONE knob for every stage, so the
        // chain never has the notch on one side of the AGC and the net on
        // the other. Thetis exposes the same choice as "NR/ANF before or
        // after AGC".
        bool noiseStagesAfterAgc = false;
        bool noiseBlankerEnabled = false;
        // 0..100, the seam's units. Mapped to WDSP's threshold by
        // noiseBlankerThresholdForLevel().
        int noiseBlankerLevel = 50;
        // Receive squelch. `squelchLevel` is the seam's 0..100. In every mode
        // but FM it maps through squelchThresholdDbm() onto WDSP's signal-
        // level gate (amsq), whose trigger is the same pre-demodulation
        // bandpass output the S-meter reads; `squelchReferenceDb` is the
        // offset that turns that meter's full-scale-relative dB into dBm
        // (dBm = meter + offset), so a threshold chosen against the S-meter
        // lands on the S-meter's scale whatever the front end is doing. FM
        // uses WDSP's discriminator-noise squelch (fmsq) instead, whose
        // threshold is the noise ratio fmSquelchThreshold() derives from the
        // same level. Carried in Config for the reason the blanker is: a
        // rebuild must come back with the operator's gate, not silently open.
        bool squelchEnabled = false;
        int squelchLevel = 20;
        double squelchReferenceDb = 0.0;
    };

    enum class ProcessResult
    {
        Ok,
        Underrun,
        Busy,
        InvalidBuffer,
        AllocationViolation,
        EngineError
    };

    static std::unique_ptr<WdspChannel> create(const Config& config,
                                               std::string* error = nullptr) noexcept;

    ~WdspChannel();

    WdspChannel(const WdspChannel&) = delete;
    WdspChannel& operator=(const WdspChannel&) = delete;
    WdspChannel(WdspChannel&&) = delete;
    WdspChannel& operator=(WdspChannel&&) = delete;

    ProcessResult processIq(std::span<const float> inputI,
                            std::span<const float> inputQ,
                            std::span<float> outputLeft,
                            std::span<float> outputRight) noexcept;

    // The caller must stop feeding processIq() before a control operation.
    bool reconfigure(const Config& config, std::string* error = nullptr) noexcept;
    bool setMode(Mode mode) noexcept;
    bool setFilter(double lowHz, double highHz) noexcept;
    // Stop, synchronously flush every WDSP channel stage, then restart with
    // the existing configuration. The caller must stop processIq() first.
    bool reset() noexcept;
    bool setTxPanelGain(double linearGain) noexcept;
    bool setTxCfirEnabled(bool enabled) noexcept;
    bool setTxCompressor(bool enabled, double gainDb) noexcept;
    bool setTxLevelerEnabled(bool enabled) noexcept;
    // FM transmit CTCSS (repeater access tone). Hz in 60..260.
    bool setTxCtcss(bool enabled, double toneHz) noexcept;

    // Two-tone test signal from the TXA output generator (WDSP gen1, sits
    // after the microphone chain and before the PureSignal corrector, so a
    // calibration fits against it exactly as against speech). Thetis' 2TON:
    // 700 and 1900 Hz, each at `magnitude` (0.49 each peaks just under full
    // scale). Off returns the channel to the microphone.
    bool setTxTwoToneGenerator(bool on, double f1Hz, double f2Hz, double magnitude) noexcept;

    // ── PureSignal (transmit channels) ───────────────────────────────────
    // WDSP's calibrator (calcc.c) lives inside every TXA channel and applies
    // its correction through the channel's iqc block by itself; the host
    // feeds it the exciter reference and the PA feedback and drives the
    // control bits. Thetis / pihpsdr semantics: docs/anan/PURESIGNAL.md.
    struct PureSignalInfo {
        std::array<int, 16> info{};   // GetPSInfo: [4] feedback level (256 * hw/rx scale),
                                      // [14] correcting, [15] calibrator state
        double maxTx = 0.0;           // GetPSMaxTX
        double hardwarePeak = 0.0;    // GetPSHWPeak
    };
    bool pureSignalConfigure(int feedbackRateHz, double hardwarePeak) noexcept;
    bool pureSignalSetRunCalibration(bool run) noexcept;
    bool pureSignalSetMox(bool keyed) noexcept;
    bool pureSignalControl(bool reset, bool manualCal, bool automode, bool turnOn) noexcept;
    // Interleaved I/Q doubles, `pairs` complex samples each; any thread.
    void pureSignalFeed(const double* reference, const double* feedback, int pairs) noexcept;
    [[nodiscard]] PureSignalInfo pureSignalInfo() const noexcept;
    // Runtime RX AGC change. agcMode is the WDSP RXA AGC mode (0 off, 1 long,
    // 2 slow, 3 medium, 4 fast); maximumGainDb is the AGC "top", the ceiling on
    // how much gain the AGC may apply. Receive channels only — returns false on
    // a transmit channel, on a non-finite ceiling, or if a control operation is
    // already in flight. Control-path work, guarded exactly like setMode(); it
    // must not be called from the processIq() callback.
    bool setAgc(int agcMode, double maximumGainDb) noexcept;
    struct AgcGuideReadback {
        double thresholdDb = 0.0;
        double hangLevelDb = 0.0;
    };
    // Set a real WDSP input threshold and return WDSP's computed bandscope
    // threshold/hang coordinates. This is deliberately separate from AGC top.
    bool setAgcThreshold(double thresholdDb, AgcGuideReadback* readback) noexcept;
    bool agcGuideReadback(AgcGuideReadback* readback) noexcept;
    // ── Impulse noise blanker ─────────────────────────────────────────────
    //
    // WDSP's ANB (nob.c), run on the RAW IQ ahead of the channel. It has to be
    // ahead: an impulse is short in time and wide in frequency, so once the
    // bandpass has smeared it across milliseconds there is no longer a spike to
    // blank. That is also why it cannot be an RXA stage — WDSP does not put one
    // there, and both reference clients call it outside the channel too.
    //
    // Receive channels only. A transmit channel returns false rather than
    // blanking the operator's own audio.
    //
    // `level` is 0..100 in the SEAM's units, not WDSP's: the slice model's NB
    // level, where LARGER means MORE aggressive. WDSP's own parameter runs the
    // other way (it is a multiple of the running average magnitude, so smaller
    // triggers more often), and noiseBlankerThresholdForLevel() is the one
    // place that inversion happens.
    //
    // Control-path work, guarded exactly like setMode(); not callable from
    // processIq(). Turning the blanker ON flushes it first, so it starts from a
    // known state rather than from whatever the last enabled period left.
    bool setNoiseBlanker(bool on, int level) noexcept;
    bool setAutoNotch(bool on) noexcept;
    [[nodiscard]] bool autoNotchActive() const noexcept;
    [[nodiscard]] static bool supportsAutoNotch(Mode mode) noexcept;
    // ── Neural noise reduction ────────────────────────────────────────────
    // Enable and level travel together, as they do across the seam. The model
    // and the placement are radio-level preferences and have their own
    // setters; all three survive reconfigure() through Config.
    bool setNoiseReduction(bool on, int level) noexcept;
    // Returns false when WDSP stayed on the previous slot (a slot that failed
    // to load); m_config then records the slot actually in use.
    bool setNoiseReductionModel(int slot) noexcept;
    bool setNoiseStagesAfterAgc(bool after) noexcept;
    [[nodiscard]] bool noiseReductionActive() const noexcept;
    [[nodiscard]] static int noiseReductionModelCount() noexcept { return 2; }
    [[nodiscard]] static double noiseReductionMaskFloorDb(int level) noexcept;
    // ── Receive squelch ───────────────────────────────────────────────────
    // Enable and level travel together, as they do across the seam. Which
    // WDSP gate runs follows the mode (usesFmSquelch()) and is re-selected by
    // setMode(), so an FM slice retuned to USB keeps its squelch on the
    // signal-level gate rather than on a noise detector that no longer sees
    // any noise. Control-path work, guarded exactly like setMode().
    bool setSquelch(bool on, int level) noexcept;
    // Meter-to-dBm offset for the signal-level gate; see Config. Cheap to
    // call repeatedly: it re-pushes the thresholds only.
    bool setSquelchReferenceDb(double offsetDb) noexcept;
    [[nodiscard]] bool squelchActive() const noexcept;
    // Level 0..100 to the signal-level threshold in dBm: -150 dBm at 0, one
    // dB per step, -50 dBm at 100. The default level of 20 (-130 dBm) sits
    // under any HF noise floor, so a freshly enabled squelch opens.
    [[nodiscard]] static double squelchThresholdDbm(int level) noexcept;
    // Level 0..100 to the FM noise-squelch ratio, the pihpsdr/Thetis law
    // 10^(-2 * level / 100): 1.0 (always open) at 0, WDSP's own default
    // (0.75) near 6, 0.01 (tightest) at 100.
    [[nodiscard]] static double fmSquelchThreshold(int level) noexcept;
    [[nodiscard]] static bool usesFmSquelch(Mode mode) noexcept;
    // Real-time-safe suspend, for a backend that clocks the channel with
    // SILENCE while transmitting.
    //
    // This exists because the blanker's trigger is relative, not absolute: it
    // fires on magnitude > threshold * running-average-magnitude. Feed it a
    // transmit period of zeros and that average decays to nothing, so the first
    // real receive sample afterwards is thousands of times the average and the
    // blanker gates the audio off — a hole at the start of every receive
    // period, in the same family as the NR filter-state gap. Held, the stage is
    // skipped entirely and its average is FROZEN at the pre-transmit signal
    // level — so releasing the hold does NOT flush it, and must not: flushing
    // re-arms the average from full scale and buys ~200 ms of blind blanker at
    // the head of every receive period, which is the very hole this exists to
    // close. See the note in processIq().
    //
    // Safe from the processIq() thread, unlike every other control call here:
    // it stores an atomic and the flush it schedules writes only into buffers
    // the stage already owns.
    void setNoiseBlankerHold(bool hold) noexcept;
    [[nodiscard]] bool noiseBlankerEnabled() const noexcept
    {
        return m_config.noiseBlankerEnabled;
    }
    // The seam-level -> WDSP-threshold map, exposed because it is a policy
    // decision rather than an implementation detail and a test should be able
    // to pin it. Geometric, so equal steps of the slider are equal RATIOS of
    // the trigger; 100 at level 0 (so conservative it effectively never fires)
    // down to 4 at level 100, passing through 20 at the slice model's default
    // level of 50 — 20 being the fixed value pihpsdr ships with no slider at
    // all, so the default reproduces the reference client exactly.
    [[nodiscard]] static double noiseBlankerThresholdForLevel(int level) noexcept;

    // RX frequency shift in Hz, relative to the tuned (NCO) frequency. A
    // single-DDC backend uses this to move the slice inside the passband
    // without moving the NCO, which is what keeps the panadapter still while
    // the operator tunes. 0 disables the stage. Receive channels only.
    bool setShift(double shiftHz) noexcept;

    // ── Manual notch filters ──────────────────────────────────────────────
    //
    // The host-side equivalent of a Flex TNF. On a direct-sampling radio this
    // is the only notch that exists — the HL2 protocol carries no DSP at all,
    // so a notch either happens in WDSP or nowhere (HL2 oracle addendum 3 §B4).
    //
    // Centres and the tune frequency are ABSOLUTE RF Hz. WDSP subtracts the
    // tune frequency internally when it rebuilds the filter mask, which is what
    // makes a notch track the interferer instead of the audio pitch: tune away
    // and the notch stays on the carrier. Callers therefore set the notch tune
    // frequency on every NCO change; nothing else does it for them.
    //
    // No sign correction, on a conjugated input or otherwise. The notch centres
    // share an axis with the passband bounds — calc_nbp() feeds flow/fhigh and
    // fcenter into make_nbp() together — so whatever inversion applies to one
    // applies to the other. On the HL2 that means the two documented flips (a
    // wire that is the conjugate of the analytic signal, and an RXA that
    // selects the opposite sign to its passband bounds) cancel here exactly as
    // they cancel for the demodulator; see the handedness note in
    // Hl2RxDsp::onIqBlock. Negating anything here would UNDO a working
    // cancellation and put every notch on its own mirror image.
    //
    // `index` is a POSITIONAL handle into a dense array, not a stable id.
    // addNotch() inserts at `index` and shifts everything above it up;
    // removeNotch() closes the gap and shifts everything above it down. A
    // caller holding stable ids of its own must remap after every removal or it
    // will silently edit a different notch than it meant to.
    //
    // Receive channels only — a TX channel has no notch database. All of these
    // are control-path operations guarded exactly like setMode(), so they must
    // not be called from the processIq() callback.
    //
    // reconfigure() DESTROYS the notch database, because it closes and reopens
    // the channel and the database belongs to the channel. A caller that keeps
    // notches across a sample-rate or block-size change has to re-add them
    // afterwards, the same way it re-applies the shift.
    bool addNotch(int index, double centerHz, double widthHz, bool active) noexcept;
    bool editNotch(int index, double centerHz, double widthHz, bool active) noexcept;
    bool removeNotch(int index) noexcept;
    // Global run flag for the whole database — the equivalent of a Flex
    // tnf_enabled. Individual notches keep their own `active` flag under it.
    bool setNotchesEnabled(bool on) noexcept;
    // The tuned (NCO) frequency notch centres are measured against.
    bool setNotchTuneFrequency(double tuneHz) noexcept;
    [[nodiscard]] int notchCount() const noexcept;
    // Reads back what WDSP actually stored at `index`. The width is the width
    // as REQUESTED, not as applied — WDSP keeps the request and widens it when
    // it builds the mask, so this cannot be used to discover that a notch was
    // silently widened. Compare against minimumNotchWidthHz() for that.
    [[nodiscard]] bool notchAt(int index, double* centerHz, double* widthHz,
                               bool* active) const noexcept;
    // The narrowest notch this channel can actually produce, in Hz.
    //
    // Worth checking before offering a width to the operator, because WDSP
    // enforces this floor SILENTLY: the stage runs with auto-increment on, so a
    // narrower request is widened rather than refused, and the only evidence is
    // that the notch eats more of the band than the UI is drawing. The floor is
    // a function of filter length — 200 Hz at 2048 taps, 50 Hz at 8192 — so it
    // moves when Config::filterTaps does.
    [[nodiscard]] double minimumNotchWidthHz() const noexcept;
    // WDSP meter readout in dBFS-relative units. Meter is the RXA meter type
    // (0 = S peak, 1 = S average, 2 = ADC peak, 3 = ADC average, 4 = AGC gain).
    // Read-only and cheap — safe to call from a timer. Returns a large negative
    // value on a transmit channel, which has no RXA meters.
    enum class Meter { SignalPeak = 0, SignalAverage = 1,
                       AdcPeak = 2, AdcAverage = 3, AgcGain = 4 };
    [[nodiscard]] double meter(Meter which) const noexcept;

    [[nodiscard]] const Config& config() const noexcept { return m_config; }
    [[nodiscard]] std::size_t outputBlockSize() const noexcept;
    [[nodiscard]] int channelIdForTest() const noexcept { return m_channelId; }

    static uint64_t allocationSequenceForTest() noexcept;
    static uint64_t outstandingAllocationsForTest() noexcept;

    // Serialize external FFTW plan setup with WDSP channel setup/teardown.
    [[nodiscard]] static std::unique_lock<std::mutex> fftwSetupLock();

private:
    explicit WdspChannel(int channelId, const Config& config) noexcept;

    static bool validateConfig(const Config& config, std::string* error) noexcept;
    // Pushes the squelch thresholds and the mode-selected run flags from
    // m_config. Caller holds the setup lock and is on the control path.
    void applyRxSquelch() noexcept;
    static int wdspMode(Mode mode) noexcept;
    // Pushes the NBP stage's copy of the shift. WDSP keeps the shift stage and
    // the notch database's idea of the shift as two unrelated values, so a
    // caller that sets one without the other gets notches that sit exactly one
    // shift away from where they were placed.
    void applyNotchShift() noexcept;
    static std::size_t computeOutputBlockSize(const Config& config) noexcept;

    void open() noexcept;
    void close() noexcept;
    // Create/destroy the ANB stage alongside the channel. The blanker's id IS
    // the channel id: nob.c keeps its own table of 32, WDSP's channel table is
    // also 32, and this class already owns the allocation and release of that
    // number — so borrowing it gives the two objects one lifetime instead of
    // two that can fall out of step. Nothing else in this process may create an
    // ANB without going through here.
    void openNoiseBlanker() noexcept;
    void closeNoiseBlanker() noexcept;
    bool beginControlOperation() noexcept;
    void endControlOperation() noexcept;

    int m_channelId = -1;
    Config m_config;
    // Fixed for a given Config; cached at open()/reconfigure() so the real-time
    // processIq() buffer-size check does not repeat a divide every block.
    std::size_t m_outputBlockSize = 0;
    double m_shiftHz = 0.0;
    // These two coordinate the real-time processIq() against control-thread
    // operations. The handshake is Dekker-style — each side stores its own flag
    // then reads the other's — which is only correct under sequential
    // consistency, so every access below uses memory_order_seq_cst. Do NOT relax
    // these to acquire/release: acq_rel does not order a store then a load of a
    // different atomic across threads, and both sides could then proceed at once.
    std::atomic<unsigned> m_callbacksInFlight {0};
    std::atomic<bool> m_controlOperation {false};
    bool m_open = false;

    // ── Noise blanker state ───────────────────────────────────────────────
    //
    // m_nbOpen tracks the WDSP-side stage (created for the life of a receive
    // channel whether or not it is running); m_nbActive is what processIq()
    // reads to decide whether to pay for the interleave at all. Separate,
    // because the stage exists while switched off and the real-time path must
    // not consult m_config across a control-thread write.
    bool m_nbOpen = false;
    std::atomic<bool> m_nbActive {false};
    // Set on a transmit edge; processIq() skips the stage while it is true so
    // the running average is FROZEN rather than dragged into the mute path's
    // silence. No companion "flush on release" flag: re-arming the stage on
    // every T->R edge is the defect this hold exists to avoid, not part of it.
    std::atomic<bool> m_nbHold {false};
    // ANB works on WDSP's interleaved-double buffer, in place; processIq()
    // takes separate float planes. These three are the staging buffers for
    // that conversion, sized once in open() so the real-time path never
    // allocates. Blanking has to happen before the channel sees the samples,
    // so there is no way to reuse the caller's buffers — they are const.
    std::vector<double> m_nbInterleaved;
    std::vector<float> m_nbI;
    std::vector<float> m_nbQ;
};

// Mode crosses a thread boundary as a queued Q_ARG (Hl2Backend marshals control
// verbs onto its I/O thread). An unregistered type there does not fail loudly --
// invokeMethod just warns and DROPS the call, which would silently break mode
// switching.
Q_DECLARE_METATYPE(WdspChannel::Mode)
