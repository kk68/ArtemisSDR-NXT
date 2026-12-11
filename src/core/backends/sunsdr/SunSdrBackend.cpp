#include "SunSdrBackend.h"
#include "core/backends/HostSpectrumCalibration.h"
#include "core/LogManager.h"
#include "core/backends/hl2/Hl2FreqCal.h"
#include "core/RadioSettingsScope.h"

#include <QJsonArray>
#include "models/BandDefs.h"

#include <QMetaObject>
#include <QTimer>
#include <QDateTime>
#include <QJsonObject>
#include <QThread>

#include <complex>
#include <algorithm>
#include <cmath>
#include <cstring>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <mmsystem.h>
#include <avrt.h>
#pragma comment(lib, "winmm.lib")
#pragma comment(lib, "avrt.lib")
#else
#include <arpa/inet.h>
#include <sys/socket.h>
#endif

namespace AetherSDR::sunsdr {
namespace {
constexpr auto kPanId = "0xe1000000";
constexpr auto kRx2PanId = "0xe1000001";
constexpr double kPrimaryOffsetHz = 92'500.0;
// Frequencies restored at start-up: anything the operator could tune, including
// outside the amateur bands (GEN). 2 m is sampled in the third Nyquist zone of
// the 122.88 MHz ADC clock, which ends at 184.32 MHz.
constexpr double kMinRestoreHz = 100'000.0;
constexpr double kMaxRestoreHz = 184'320'000.0;
constexpr double kDxMeterCalibrationDb = 18.98;
constexpr int kMeterPublishIntervalMs = 100;
constexpr std::chrono::nanoseconds kTxPacketPeriod{5'120'000};

int sunAgcThresholdDbm(int persisted)
{
    if (persisted >= 0)
        return qBound(-140, qRound(-140.0 + persisted * 0.6), -20);
    return qBound(-140, persisted, -20);
}

void applySunAgc(hl2::Hl2RxDsp& dsp, int mode, int thresholdDbm)
{
    dsp.setAgc(mode, 120.0);
    dsp.setAgcThreshold(thresholdDbm);
}

bool parseTxMode(const QString& text, SunSdrTxMode& mode)
{
    const QString normalized = text.trimmed().toUpper();
    if (normalized == QLatin1String("LSB")) mode = SunSdrTxMode::Lsb;
    else if (normalized == QLatin1String("USB")) mode = SunSdrTxMode::Usb;
    else if (normalized == QLatin1String("DSB")) mode = SunSdrTxMode::Dsb;
    else if (normalized == QLatin1String("AM") || normalized == QLatin1String("SAM")) mode = SunSdrTxMode::Am;
    else if (normalized == QLatin1String("CWL")) mode = SunSdrTxMode::Cwl;
    else if (normalized == QLatin1String("CW") || normalized == QLatin1String("CWU")) mode = SunSdrTxMode::Cwu;
    else if (normalized == QLatin1String("DIGL")) mode = SunSdrTxMode::Digl;
    else if (normalized == QLatin1String("DIGU")) mode = SunSdrTxMode::Digu;
    else if (normalized == QLatin1String("FM") || normalized == QLatin1String("NFM")) mode = SunSdrTxMode::Nfm;
    else return false;
    return true;
}

SunSdrTxFilter txFilter(SunSdrTxMode mode, int lowHz, int highHz)
{
    const double low = std::max(0, lowHz);
    const double high = std::max(lowHz + 1, highHz);
    if (mode == SunSdrTxMode::Lsb || mode == SunSdrTxMode::Digl
        || mode == SunSdrTxMode::Cwl) {
        return {-high, -low};
    }
    if (mode == SunSdrTxMode::Dsb || mode == SunSdrTxMode::Am) {
        return {-high, high};
    }
    if (mode == SunSdrTxMode::Nfm) {
        return {std::max(300.0, low), std::min(3000.0, high)};
    }
    return {low, high};
}

double txMicGain(int level)
{
    const int clamped = std::clamp(level, 0, 100);
    return clamped == 0 ? 0.0
        : std::pow(10.0, (static_cast<double>(clamped) - 50.0) * 0.4 / 20.0);
}

bool sendNativeTxDatagram(qintptr descriptor,
                          std::span<const std::uint8_t> datagram) noexcept
{
#ifdef Q_OS_WIN
    const int sent = ::send(static_cast<SOCKET>(descriptor),
        reinterpret_cast<const char*>(datagram.data()),
        static_cast<int>(datagram.size()), 0);
#else
    const ssize_t sent = ::send(static_cast<int>(descriptor), datagram.data(),
                                datagram.size(), 0);
#endif
    return sent == static_cast<decltype(sent)>(datagram.size());
}

std::uint8_t calibratedHfDriveByte(double hz, int percent)
{
    if (percent <= 0) {
        return 0;
    }
    // The DX is a nominal 100 W HF radio, so one UI percent is one target
    // watt. This is the Artemis/existing-app voltage calibration pipeline,
    // not a linear byte percentage (1 W on 40 m is about raw 0x1e).
    const double watts = qBound(0, percent, 100);
    const double baseline = hz < 2.0e6 ? 37.4
        : hz < 4.0e6 ? 37.6
        : hz < 6.0e6 ? 37.7
        : hz < 8.0e6 ? 37.7
        : hz < 12.0e6 ? 37.4
        : hz < 16.0e6 ? 36.9
        : hz < 19.0e6 ? 36.3
        : hz < 23.0e6 ? 35.3
        : hz < 26.0e6 ? 35.3
        : 35.3;
    constexpr std::array<double, 9> adjustment{
        0.13, -0.55, -0.84, -1.05, -1.13, -1.35, -1.40, -1.41, -1.26};
    const int window = qBound(0, static_cast<int>(watts) / 10, 9);
    const double low = window == 0 ? 0.0 : adjustment[window - 1];
    const double high = window >= 9 ? 0.0 : adjustment[window];
    const double fraction = (watts - window * 10.0) / 10.0;
    const double adjust = watts >= 100.0 ? 0.0
        : low + fraction * (high - low);
    const double targetDbm = 10.0 * std::log10(watts * 1000.0)
        - (baseline - adjust);
    const double targetVolts = std::sqrt(std::pow(10.0, targetDbm * 0.1) * 0.05);
    const double factor = std::clamp(targetVolts / 0.8 * 1.02, 0.0, 1.0);
    return static_cast<std::uint8_t>(qBound(1, qRound(255.0 * factor), 255));
}

std::uint8_t calibratedVhfDriveByte(int percent)
{
    return static_cast<std::uint8_t>(qBound(
        0, qRound(qBound(0, percent, 100) * 255.0 / 100.0), 255));
}

const QStringList& receiveModeNames()
{
    static const QStringList modes{
        QStringLiteral("LSB"), QStringLiteral("USB"), QStringLiteral("DSB"),
        QStringLiteral("CW"), QStringLiteral("CWL"), QStringLiteral("CWU"),
        QStringLiteral("AM"), QStringLiteral("SAM"),
        QStringLiteral("FM"), QStringLiteral("NFM"), QStringLiteral("WFM"),
        QStringLiteral("DIGU"), QStringLiteral("DIGL")};
    return modes;
}

std::pair<int, int> defaultPassbandForMode(const QString& mode)
{
    if (mode == QLatin1String("USB"))  return {100, 2900};
    if (mode == QLatin1String("LSB"))  return {-2900, -100};
    if (mode == QLatin1String("DIGU")) return {150, 3000};
    if (mode == QLatin1String("DIGL")) return {-3000, -150};
    if (mode == QLatin1String("CW") || mode == QLatin1String("CWU")
        || mode == QLatin1String("CWL")) return {-250, 250};
    if (mode == QLatin1String("AM") || mode == QLatin1String("SAM")
        || mode == QLatin1String("DSB")) return {-3000, 3000};
    if (mode == QLatin1String("FM") || mode == QLatin1String("NFM"))
        return {-8000, 8000};
    if (mode == QLatin1String("WFM")) return {-80'000, 80'000};
    return {100, 2900};
}

bool normalizePassbandForMode(const QString& mode, int& lowHz, int& highHz)
{
    const int oldLow = lowHz;
    const int oldHigh = highHz;
    const bool carrierCentered = mode == QLatin1String("AM")
        || mode == QLatin1String("SAM") || mode == QLatin1String("DSB")
        || mode == QLatin1String("FM") || mode == QLatin1String("NFM")
        || mode == QLatin1String("WFM");
    if (carrierCentered) {
        // A sideband filter can cross zero by a few Hz (for example
        // -3648/+164) and still be wholly unsuitable for AM.  On a mode
        // transition, make the passband genuinely carrier-centred rather than
        // merely testing whether zero happens to be inside it.
        const int maximumHalfWidth = mode == QLatin1String("WFM")
            ? 90'000 : 12'000;
        const int minimumHalfWidth = mode == QLatin1String("WFM")
            ? 30'000 : 500;
        const int halfWidth = qBound(minimumHalfWidth,
            std::max(std::abs(lowHz), std::abs(highHz)), maximumHalfWidth);
        lowHz = -halfWidth;
        highHz = halfWidth;
    } else if (mode == QLatin1String("USB") || mode == QLatin1String("DIGU")) {
        if (lowHz < 0 && highHz > 0) {
            std::tie(lowHz, highHz) = defaultPassbandForMode(mode);
        } else if (highHz <= 0) {
            const int lo = lowHz;
            lowHz = -highHz;
            highHz = -lo;
        }
    } else if (mode == QLatin1String("LSB") || mode == QLatin1String("DIGL")) {
        if (lowHz < 0 && highHz > 0) {
            std::tie(lowHz, highHz) = defaultPassbandForMode(mode);
        } else if (lowHz >= 0) {
            const int lo = lowHz;
            lowHz = -highHz;
            highHz = -lo;
        }
    }
    return lowHz != oldLow || highHz != oldHigh;
}
}

SunSdrBackend::SunSdrBackend(QObject* parent)
    : IRadioBackend(parent), m_control(this),
      m_txSession(*this, *this),
      m_txAudioResampler(std::make_unique<Resampler>(24'000, 48'000, 4096)),
      m_dsp(this), m_subDsp(this),
      m_rx2Dsp(this), m_rx2SubDsp(this),
      m_nativeSpectrum(kSpectrumFftSize, kSpectrumHopSize),
      m_waterfallSpectrum(kWaterfallFftSize, kWaterfallHopSize),
      m_rx2NativeSpectrum(kSpectrumFftSize, kSpectrumHopSize),
      m_rx2WaterfallSpectrum(kWaterfallFftSize, kWaterfallHopSize),
      m_txSpectrum(kTxSpectrumFftSize, kTxSpectrumHopSize, false),
      m_iResampler(std::make_unique<Resampler>(kNativeSampleRate, kDspInputRate, 1024)),
      m_qResampler(std::make_unique<Resampler>(kNativeSampleRate, kDspInputRate, 1024)),
      m_rx2IResampler(std::make_unique<Resampler>(kNativeSampleRate, kDspInputRate, 1024)),
      m_rx2QResampler(std::make_unique<Resampler>(kNativeSampleRate, kDspInputRate, 1024)),
      m_firstIqTimer(std::make_unique<QTimer>()),
      m_sessionKeepaliveTimer(std::make_unique<QTimer>()),
      m_txSpectrumTimer(std::make_unique<QTimer>()),
      m_rx2TopologyTimer(std::make_unique<QTimer>())
{
    // Keep UDP reception and the complete receive DSP hot path off the GUI
    // event loop.  The stream invokes its frame handler synchronously, so that
    // handler now runs on this dedicated thread and can hand audio onward
    // before any main-thread display work.
    m_rxThread = std::make_unique<QThread>();
    m_rxThread->setObjectName(QStringLiteral("sunsdr-rx"));
    m_stream = std::make_unique<SunSdrStream>();
    m_stream->moveToThread(m_rxThread.get());
    m_rxThread->start();
    m_rxThread->setPriority(QThread::TimeCriticalPriority);
    // Network diagnostics. The stream publishes from sunsdr-rx; the copy lands
    // here (queued), so linkStats() is a plain read on the reader's thread.
    qRegisterMetaType<AetherSDR::IRadioBackend::LinkStats>();
    connect(m_stream.get(), &SunSdrStream::linkCountersUpdated, this,
            [this](const IRadioBackend::LinkStats& c) {
        if (!m_connected)
            return;   // a late window from a closed session
        m_link.rxBytes = c.rxBytes;
        m_link.txBytes = c.txBytes
            + static_cast<qint64>(m_txPacerBytes.load(std::memory_order_relaxed));
        m_link.rxPackets = c.rxPackets;
        m_link.rxPacketsLost = c.rxPacketsLost;
        // rttMs is owned by publishLinkStats(): the control channel times it.
        m_link.gapMs = c.gapMs;
        m_link.gapMaxMs = c.gapMaxMs;
        m_link.jitterMs = c.jitterMs;
        m_link.localEndpoint = c.localEndpoint;
        m_link.streams = c.streams;
    });
    m_linkStatsTimer = new QTimer(this);
    m_linkStatsTimer->setInterval(1000);
    connect(m_linkStatsTimer, &QTimer::timeout, this, &SunSdrBackend::publishLinkStats);
    m_displayThread = std::make_unique<QThread>();
    m_displayThread->setObjectName(QStringLiteral("sunsdr-display"));
    m_displayWorker = std::make_unique<QObject>();
    m_displayWorker->moveToThread(m_displayThread.get());
    m_displayThread->start();
    m_txDsp.setPacketHandler([this](std::span<const std::complex<float>> packet) {
        // Producer bursts can briefly outrun the fixed 5.12 ms network clock.
        // A full queue is an OVERRUN, not loss of the live audio source: drop
        // this newest packet and keep the established session keyed. Treating
        // it as an underrun used to unkey behind an optimistically-lit MOX
        // button, which stranded the next operator click as an apparent no-op.
        if (m_txAudioAdmitted.load(std::memory_order_acquire)) {
            processTxSpectrum(packet);
        }
        (void)enqueueTxAudioPacket(packet);
    });
    // MON: the TX DSP demodulates its own output while keyed and hands 24 kHz
    // mono blocks here. The radio hands the hardware stream to TX for the
    // whole MOX (m_rxIqEnabled is false), so the RX audio bus is idle and the
    // monitor is the only producer on it — the ArtemisSDR-Next owner-switch,
    // without needing a gate. Lands on the AudioEngine thread through the
    // same ownsRxAudio() route as receive audio.
    m_txDsp.monitor().setHandler([this](std::span<const float> mono) {
        emit audioFrameReady(AetherSDR::dsp::txMonitorStereoFrame(mono));
    });
    setProperty("separateWaterfallRows", true);
    m_firstIqTimer->setSingleShot(true);
    m_firstIqTimer->setInterval(2000);
    connect(m_firstIqTimer.get(), &QTimer::timeout, this, [this]() {
        if (!m_connecting)
            return;
        m_connecting = false;
        QMetaObject::invokeMethod(m_stream.get(), [stream = m_stream.get()]() {
            stream->close();
        }, Qt::QueuedConnection);
        m_control.close();
        emit connectionError(QStringLiteral(
            "SunSDR start was sent once, but no valid IQ arrived within 2 seconds"));
    });
    m_txSpectrumTimer->setInterval(40);
    connect(m_txSpectrumTimer.get(), &QTimer::timeout, this, [this]() {
        if (!m_txTuneActive || m_txSession.state() == TxSessionState::Rx) {
            return;
        }
        // TUNE repeats one phase-continuous DC packet at the carrier. Feed the
        // exact packet into the same analyzer often enough to produce moving
        // waterfall rows; this analyzer retains DC because it is the wanted
        // RF carrier, not a receiver ADC offset.
        for (int block = 0; block < 8; ++block) {
            processTxSpectrum(m_txPacket);
        }
    });
    m_sessionKeepaliveTimer->setInterval(2000);
    m_alwaysStateRepeat = qEnvironmentVariableIntValue("ARTEMIS_SUNSDR_STATE_REPEAT") == 1;
    connect(m_sessionKeepaliveTimer.get(), &QTimer::timeout, this, [this]() {
        if (!m_connected) {
            return;
        }
        const std::array<std::uint8_t, 4> zero{};
        // Heartbeat: the u32-zero 0x18 keepalive every 2 s.
        //
        // It used to be the old ArtemisSDR bundle 0x5A + 0x18 ("mimic what
        // ExpertSDR3 sends periodically"). ExpertSDR does not: in the
        // 2026-03-11 captures it sends nothing at all on 50001 for 20 s of
        // idle, and the radio streams 1562.52 IQ datagrams/s to it with no
        // sequence gaps, telemetry 47.6/s. With the 2 s 0x5A the radio sent
        // this app 1557-1560/s, also gap-free, in every 60 s window logged
        // (-0.23%): samples the radio never sent. That shortfall is the
        // SunSDR RX chop the PortAudio rate matcher was built to hide, and it
        // left RADE decoding a stream with a hole in about a third of its
        // frames. 0x5A asks the radio to repeat its state; it is now sent
        // only if telemetry stops, which is what it was kept for.
        const bool telemetryStale = !m_lastTelemetryClock.isValid()
            || m_lastTelemetryClock.elapsed() > kTelemetryStaleMs;
        if (m_alwaysStateRepeat || telemetryStale) {
            if (telemetryStale && !m_alwaysStateRepeat) {
                qCInfo(lcSunSdrRx) << "SunSDR: no telemetry for"
                                   << (m_lastTelemetryClock.isValid()
                                           ? m_lastTelemetryClock.elapsed() : -1)
                                   << "ms; sending state repeat (0x5A)";
            }
            m_control.sendUnacknowledged(Command::StateRepeat, 0, {});
        }
        m_control.sendUnacknowledged(Command::Keepalive, 0, zero);
    });
    m_rx2TopologyTimer->setSingleShot(true);
    connect(m_rx2TopologyTimer.get(), &QTimer::timeout,
            this, &SunSdrBackend::processRx2TopologyStep);
    {
        StepAttenuatorController::Config cfg;
        cfg.minLevel = 0;
        cfg.maxLevel = 3;
        m_autoAtt.setConfig(cfg);
        m_autoAtt.setBand(txBandKeyForHz(m_frequencyHz));
        m_autoAtt.setOperatorLevel(3 - m_frontEndState);
        m_autoAttTimer = new QTimer(this);
        m_autoAttTimer->setInterval(200);
        connect(m_autoAttTimer, &QTimer::timeout, this, &SunSdrBackend::onAutoAttTick);
        m_autoAttTimer->start();
    }
    connect(&m_dsp, &hl2::Hl2RxDsp::audioReady, this,
            [this](const std::vector<float>& pcm) {
                handleSliceAudio(0, pcm);
            }, Qt::DirectConnection);
    connect(&m_subDsp, &hl2::Hl2RxDsp::audioReady, this,
            [this](const std::vector<float>& pcm) {
                if (m_rtSubSliceActive.load(std::memory_order_acquire)) {
                    handleSliceAudio(1, pcm);
                }
            }, Qt::DirectConnection);
    connect(&m_rx2Dsp, &hl2::Hl2RxDsp::audioReady, this,
            [this](const std::vector<float>& pcm) {
                if (m_rtRx2Enabled.load(std::memory_order_acquire)) {
                    handleRx2SliceAudio(2, pcm);
                }
            }, Qt::DirectConnection);
    connect(&m_rx2SubDsp, &hl2::Hl2RxDsp::audioReady, this,
            [this](const std::vector<float>& pcm) {
                if (m_rtRx2Enabled.load(std::memory_order_acquire)
                    && m_rtRx2SubSliceActive.load(std::memory_order_acquire)) {
                    handleRx2SliceAudio(3, pcm);
                }
            }, Qt::DirectConnection);
    const auto wireSliceMeter = [this](hl2::Hl2RxDsp* dsp, int sliceId) {
        connect(dsp, &hl2::Hl2RxDsp::meterUpdate, this, [this, sliceId](float dbfs) {
        // Artemis reads WDSP RXA_S_PK and applies the SunSDR2 DX calibration
        // anchor of +18.98 dB. Hl2RxDsp exposes that same pre-AGC SignalPeak
        // meter. Apply the same antenna-reference front-end correction as
        // the spectrum; AGC and speaker volume cannot falsify this reading.
        const double dbm = qBound(-140.0,
                                  static_cast<double>(dbfs)
                                      + m_spectrumCalibrationDb.load(std::memory_order_acquire),
                                  0.0);
        if (!m_haveSMeter[static_cast<std::size_t>(sliceId)]) {
            m_sMeterDbm[static_cast<std::size_t>(sliceId)] = dbm;
            m_haveSMeter[static_cast<std::size_t>(sliceId)] = true;
        } else {
            double& smoothed = m_sMeterDbm[static_cast<std::size_t>(sliceId)];
            const double alpha = dbm > smoothed ? 0.55 : 0.18;
            smoothed = alpha * dbm + (1.0 - alpha) * smoothed;
        }
        QElapsedTimer& clock = m_meterClocks[static_cast<std::size_t>(sliceId)];
        if (clock.isValid() && clock.elapsed() < kMeterPublishIntervalMs)
            return;
        clock.restart();
        const QString meterId = sliceId == 0 ? QStringLiteral("SLC:LEVEL")
            : QStringLiteral("SLC%1:LEVEL").arg(sliceId);
        emit meterUpdate(meterId, m_sMeterDbm[static_cast<std::size_t>(sliceId)]);
        });
    };
    wireSliceMeter(&m_dsp, 0);
    wireSliceMeter(&m_subDsp, 1);
    wireSliceMeter(&m_rx2Dsp, 2);
    wireSliceMeter(&m_rx2SubDsp, 3);
}

SunSdrBackend::~SunSdrBackend()
{
    // Before any member goes: the worker touches the receive chains and posts
    // to this object.
    if (m_dspSetupThread.joinable()) {
        m_dspSetupThread.request_stop();
        m_dspSetupThread.join();
    }
    if (m_rxThread && m_rxThread->isRunning()) {
        QMetaObject::invokeMethod(m_stream.get(), [stream = m_stream.get()]() {
            stream->close();
        }, Qt::BlockingQueuedConnection);
        m_rxThread->quit();
        m_rxThread->wait();
    }
    if (m_displayThread && m_displayThread->isRunning()) {
        m_displayThread->quit();
        m_displayThread->wait();
    }
    m_stream.reset();
    m_displayWorker.reset();
}

void SunSdrBackend::publishRxRealtimeState() noexcept
{
    m_rtRx2Enabled.store(m_rx2Enabled, std::memory_order_release);
    m_rtRx2SubSliceActive.store(m_rx2SubSliceActive, std::memory_order_release);
    m_rtSubSliceActive.store(m_subSliceActive, std::memory_order_release);
    m_rtRx2PanCenterHz.store(m_rx2PanCenterHz, std::memory_order_release);
    m_rtRx2ViewCenterHz.store(m_rx2ViewCenterHz, std::memory_order_release);
    m_rtPanCenterHz.store(m_panCenterHz, std::memory_order_release);
    m_rtViewCenterHz.store(m_viewCenterHz, std::memory_order_release);
    m_rtDisplayBandwidthHz.store(m_displayBandwidthHz, std::memory_order_release);
}

void SunSdrBackend::queueRxDisplayFrame(const IqDatagram& frame)
{
    bool scheduleDrain = false;
    {
        const std::lock_guard<std::mutex> lock(m_displayQueueMutex);
        if (m_displayFrames.size() >= kMaxPendingDisplayFrames) {
            // If display processing genuinely falls behind for more than the
            // transient buffer, discard the oldest visual-only block and catch
            // up to live data. RX audio has already consumed this frame on the
            // real-time thread, so this cannot create an audio discontinuity.
            m_displayFrames.pop_front();
        }
        m_displayFrames.push_back(frame);
        if (!m_displayDrainScheduled) {
            m_displayDrainScheduled = true;
            scheduleDrain = true;
        }
    }

    if (scheduleDrain) {
        QMetaObject::invokeMethod(m_displayWorker.get(), [this]() {
            drainRxDisplayFrames();
        }, Qt::QueuedConnection);
    }
}

void SunSdrBackend::drainRxDisplayFrames()
{
    std::deque<IqDatagram> batch;
    {
        const std::lock_guard<std::mutex> lock(m_displayQueueMutex);
        const std::size_t count = std::min(
            m_displayFrames.size(), kDisplayDrainBatchFrames);
        for (std::size_t i = 0; i < count; ++i) {
            batch.push_back(std::move(m_displayFrames.front()));
            m_displayFrames.pop_front();
        }
    }

    for (IqDatagram& frame : batch) {
        processRxDisplayFrame(std::move(frame));
    }

    bool scheduleNext = false;
    {
        const std::lock_guard<std::mutex> lock(m_displayQueueMutex);
        if (m_displayFrames.empty()) {
            m_displayDrainScheduled = false;
        } else {
            scheduleNext = true;
        }
    }
    if (scheduleNext) {
        QMetaObject::invokeMethod(m_displayWorker.get(), [this]() {
            drainRxDisplayFrames();
        }, Qt::QueuedConnection);
    }
}

void SunSdrBackend::updateSpectrumCalibration()
{
    m_spectrumCalibrationDb.store(kDxMeterCalibrationDb + m_meterCalibrationTrimDb
        + HostSpectrumCalibration::sunFrontEndCorrectionDb(m_frontEndState),
        std::memory_order_release);
    applySquelchReferences();
    emit capabilitiesChanged();
}

void SunSdrBackend::applySquelchReferences()
{
    // The S-meter publishes dbfs + m_spectrumCalibrationDb as dBm, so the same
    // offset puts the squelch threshold on the S-meter's scale: a threshold of
    // -100 dBm gates at the reading the meter shows as -100 dBm, whatever the
    // front-end selector (preamp/attenuator) is doing.
    const double referenceDb = m_spectrumCalibrationDb.load(std::memory_order_acquire);
    for (hl2::Hl2RxDsp* dsp : {&m_dsp, &m_subDsp, &m_rx2Dsp, &m_rx2SubDsp}) {
        dsp->setSquelchReferenceDb(referenceDb);
    }
}

void SunSdrBackend::calibrateSpectrum(std::vector<float>& bins, int fftSize) const
{
    const double offset = HostSpectrumCalibration::densityOffsetDb(kNativeSampleRate,
        fftSize, m_spectrumCalibrationDb.load(std::memory_order_acquire), 0.0, 0.0);
    for (float& bin : bins) { bin += static_cast<float>(offset); }
}

void SunSdrBackend::processRxDisplayFrame(IqDatagram frame)
{
    std::vector<std::complex<float>> iq;
    iq.reserve(frame.samples.size());
    for (const IqSample& sample : frame.samples) {
        iq.emplace_back(sample.i, -sample.q);
    }

    const double displayBandwidthHz =
        m_rtDisplayBandwidthHz.load(std::memory_order_acquire);
    if (frame.receiver == 1) {
        if (!m_rtRx2Enabled.load(std::memory_order_acquire)) {
            return;
        }
        const double panCenterHz = m_rtRx2PanCenterHz.load(std::memory_order_acquire);
        const double viewCenterHz = m_rtRx2ViewCenterHz.load(std::memory_order_acquire);
        if (!m_rx2SpectrumClock.isValid()) {
            m_rx2SpectrumClock.start();
        }
        const int spectrumIntervalMs = std::max(
            1, qRound(1000.0 / m_rx2PanFrameRateFps.load(std::memory_order_relaxed)));
        const bool spectrumDue = m_rx2LastSpectrumMs == 0
            || m_rx2SpectrumClock.elapsed() - m_rx2LastSpectrumMs >= spectrumIntervalMs;
        if (spectrumDue) {
            if (m_rx2NativeSpectrum.process(iq, m_rx2SpectrumBins) > 0) {
                calibrateSpectrum(m_rx2SpectrumBins, m_rx2NativeSpectrum.fftSize());
                const int nativeCount = static_cast<int>(m_rx2SpectrumBins.size());
                int displayCount = qRound(nativeCount * displayBandwidthHz / kNativeSampleRate);
                displayCount = qBound(2, displayCount, nativeCount);
                if ((displayCount & 1) != 0) {
                    --displayCount;
                }
                const double firstF = nativeCount * 0.5
                    + (viewCenterHz - panCenterHz) * nativeCount / kNativeSampleRate
                    - displayCount * 0.5;
                const int first = qBound(0, qRound(firstF), nativeCount - displayCount);
                m_rx2DisplaySpectrumBins.assign(m_rx2SpectrumBins.begin() + first,
                                                m_rx2SpectrumBins.begin() + first + displayCount);
                emit spectrumFrameReady(1, floatBytes(m_rx2DisplaySpectrumBins));
                m_rx2LastSpectrumMs = m_rx2SpectrumClock.elapsed();
            }
        } else {
            m_rx2NativeSpectrum.accumulate(iq);
        }
        if (m_rx2WaterfallSpectrum.process(iq, m_rx2WaterfallBins) > 0) {
            calibrateSpectrum(m_rx2WaterfallBins, m_rx2WaterfallSpectrum.fftSize());
            QMetaObject::invokeMethod(this, [this, panCenterHz]() {
                setProperty("waterfallFrameCenterMhz.1", panCenterHz / 1.0e6);
                setProperty("waterfallFrameBandwidthMhz.1", kNativeSampleRate / 1.0e6);
            }, Qt::QueuedConnection);
            emit waterfallRowReady(1, floatBytes(m_rx2WaterfallBins));
        }
        return;
    }
    if (frame.receiver != 0) {
        return;
    }

    const double panCenterHz = m_rtPanCenterHz.load(std::memory_order_acquire);
    const double configuredViewCenterHz = m_rtViewCenterHz.load(std::memory_order_acquire);
    if (!m_spectrumClock.isValid()) {
        m_spectrumClock.start();
    }
    const int spectrumIntervalMs = std::max(
        1, qRound(1000.0 / m_panFrameRateFps.load(std::memory_order_relaxed)));
    const bool spectrumDue = m_lastSpectrumMs == 0
        || m_spectrumClock.elapsed() - m_lastSpectrumMs >= spectrumIntervalMs;
    if (spectrumDue) {
        if (m_nativeSpectrum.process(iq, m_spectrumBins) > 0) {
            calibrateSpectrum(m_spectrumBins, m_nativeSpectrum.fftSize());
            const int nativeCount = static_cast<int>(m_spectrumBins.size());
            int displayCount = qRound(nativeCount * displayBandwidthHz / kNativeSampleRate);
            displayCount = qBound(2, displayCount, nativeCount);
            if ((displayCount & 1) != 0) {
                --displayCount;
            }
            const double viewCenterHz = configuredViewCenterHz > 0.0
                ? configuredViewCenterHz : panCenterHz;
            const double firstF = nativeCount * 0.5
                + (viewCenterHz - panCenterHz) * nativeCount / kNativeSampleRate
                - displayCount * 0.5;
            const int first = qBound(0, qRound(firstF), nativeCount - displayCount);
            m_displaySpectrumBins.assign(m_spectrumBins.begin() + first,
                                         m_spectrumBins.begin() + first + displayCount);
            emit spectrumFrameReady(0, floatBytes(m_displaySpectrumBins));
            m_lastSpectrumMs = m_spectrumClock.elapsed();
        }
    } else {
        m_nativeSpectrum.accumulate(iq);
    }
    if (m_waterfallSpectrum.process(iq, m_waterfallBins) > 0) {
        calibrateSpectrum(m_waterfallBins, m_waterfallSpectrum.fftSize());
        m_displayWaterfallBins = m_waterfallBins;
        QMetaObject::invokeMethod(this, [this, panCenterHz]() {
            setProperty("waterfallFrameCenterMhz", panCenterHz / 1.0e6);
            setProperty("waterfallFrameBandwidthMhz", kNativeSampleRate / 1.0e6);
            setProperty("waterfallFrameCenterMhz.0", panCenterHz / 1.0e6);
            setProperty("waterfallFrameBandwidthMhz.0", kNativeSampleRate / 1.0e6);
        }, Qt::QueuedConnection);
        emit waterfallRowReady(0, floatBytes(m_displayWaterfallBins));
    }
}

RadioCapabilities SunSdrBackend::capabilities() const
{
    RadioCapabilities c;
    c.family = QStringLiteral("sunsdr2dx");
    c.manufacturer = QStringLiteral("Expert Electronics");
    c.model = QStringLiteral("SunSDR2 DX");
    c.maxSlices = 4;
    c.maxPanadapters = 2;
    c.sampleRatesHz = {39062, 78125, 156250, 312500};
    c.tuningMinHz = 0.0;
    c.tuningMaxHz = kMaxRestoreHz;
    c.canTransmit = true;
    c.hostModulates = true;
    c.takesTxAudioOverSeam = true;
    c.hasTuner = false;
    c.hasAmplifier = false;
    // Host frequency calibration (Radio Setup -> Calibration), as on the ANAN
    // and HL2: the radio tunes off its own reference and nothing corrects it.
    // nominalClockHz is only for the page's "effective clock" readout:
    // 312.5 kS/s x 256.
    c.hostFrequencyCalibration = true;
    c.frequencyCalibrationNamespace = QStringLiteral("sunsdr");
    c.nominalClockHz = 80'000'000.0;
    c.hasExternalPaControl = true;
    c.hasTxCfirControl = true;
    c.hasTxFilterControls = true;
    c.hasRadioSideDsp = false;
    c.hasHostAutoNotch = true;
    c.hasHostNoiseReduction = true;
    c.hasHostNoiseBlanker = true;
    c.hasFmFilterWidths = true;
    c.hasHostAutoAttenuation = true;
    c.hasHostTxDriveCalibration = true;
    c.txDriveCalibrationNamespace = QStringLiteral("sunsdr");
    c.hasHostAutoAgcThreshold = true;
    c.extensions.insert(QStringLiteral("spectrum.units"), QStringLiteral("dBm/Hz"));
    c.extensions.insert(QStringLiteral("spectrum.rbwHz"),
        HostSpectrumCalibration::hannNoiseBandwidthHz(kNativeSampleRate, kSpectrumFftSize));
    c.extensions.insert(QStringLiteral("spectrum.displayShiftDb"),
        HostSpectrumCalibration::densityOffsetDb(kNativeSampleRate, kSpectrumFftSize,
            m_spectrumCalibrationDb.load(std::memory_order_acquire), 0.0, 0.0));
    c.hasRadioSideWaterfallAutoBlack = false;
    c.hasProfiles = false;
    c.hasMultiClientSessions = false;
    c.radioOwnsDbmScale = false;
    c.receiveOnlyModes = {QStringLiteral("WFM")};
    // SunSDR delivers raw IQ and all receive demodulation already runs through
    // the shared WDSP channel on this host. Manual TNFs therefore use the same
    // proven notched-bandpass implementation as Hermes-Lite rather than a
    // nonexistent SunSDR wire command.
    c.maxNotchFilters = 1024;
    c.notchHasDepth = false;
    c.notchMinWidthHz = hl2::Hl2RxDsp::kMinNotchWidthHz;
    c.notchMaxWidthHz = 6000.0;
    c.clientSettingsDomains = RadioCapabilities::ClientSettingsDomain::Tuning
                            | RadioCapabilities::ClientSettingsDomain::Passband
                            | RadioCapabilities::ClientSettingsDomain::SpanRate
                            | RadioCapabilities::ClientSettingsDomain::RfGain
                            | RadioCapabilities::ClientSettingsDomain::Agc
                            | RadioCapabilities::ClientSettingsDomain::TxSetpoints
                            | RadioCapabilities::ClientSettingsDomain::Cw
                            | RadioCapabilities::ClientSettingsDomain::RxDsp;
    return c;
}

void SunSdrBackend::applyRestoredState(const RestoredRadioState& state)
{
    // Full reset first: an empty document means this radio has no remembered
    // state and must not inherit a preceding same-family radio's values.
    m_frequencyHz = 14'200'000.0;
    m_panCenterHz = 0.0;
    m_viewCenterHz = 0.0;
    m_currentBandIsVhf = false;
    m_mode = QStringLiteral("USB");
    m_filterLow = 100;
    m_filterHigh = 2900;
    m_agcThreshold = -101;
    m_subSliceActive = false;
    m_rx2Enabled = false;
    m_restoreRx2 = false;
    m_activeSliceId = 0;
    m_txSliceId = 0;
    m_sliceAudioPending[0].clear();
    m_sliceAudioPending[1].clear();
    m_frontEndState = 2;
    m_displayBandwidthHz = kNativeSampleRate;
    m_rxAntenna = QStringLiteral("ANT1");
    m_meterCalibrationTrimDb = 0.0;
    m_tuningStepHz = 500;
    m_panMinDbm = -150.0;
    m_panMaxDbm = -30.0;
    m_autoNotchBands = {};
    m_squelchBands = {};
    m_repeaterMemory = {};
    m_audioGainBands = {};
    m_audioBandKey = {};
    m_nbOn = {false, false, false, false};
    m_nbLevel = {50, 50, 50, 50};
    m_nrOn = {false, false, false, false};
    m_nrLevel = {50, 50, 50, 50};
    m_nnrModel = 0;
    m_noiseStagesAfterAgc = false;
    for (int sliceId = 0; sliceId < 4; ++sliceId) {
        sliceRxDsp(sliceId)->setAutoNotch(false);
        sliceRxDsp(sliceId)->setNoiseReduction(false, 50);
        sliceRxDsp(sliceId)->setNoiseBlanker(false, 50);
    }
    applyNoiseStagePreferences();
    m_txBandSettings.clear();
    m_txDrivePercent = 1;
    m_txTunePercent = 1;
    m_txDriveHardwarePercent = 1;
    m_txTuneHardwarePercent = 1;
    m_txFilterLowHz = 100;
    m_txFilterHighHz = 3000;
    m_txMicGain = 50;
    m_txMonitorLevel = 0;
    m_txProcessorLevel = 0;
    m_txMonitorEnabled = false;
    m_txProcessorEnabled = false;
    m_voxEnable = false;
    m_voxLevel = 50;
    m_voxDelay = 50;
    m_amCarrierLevel = 50;
    m_micAcc = false;
    m_sliceLocked = {};
    applyTxMonitor();
    m_txAntenna = QStringLiteral("A2");
    m_externalPaEnabled = false;
    m_txCfirEnabled = true;
    setProperty("sunsdr.restoredAgcMode", QVariant{});
    setProperty("sunsdr.agcMode", QStringLiteral("med"));

    if (state.rfFrequencyHz >= kMinRestoreHz && state.rfFrequencyHz <= kMaxRestoreHz)
        m_frequencyHz = state.rfFrequencyHz;
    const QString mode = state.mode.trimmed().toUpper();
    if (receiveModeNames().contains(mode)) m_mode = mode;
    const double maximumFilterEdge = m_mode == QLatin1String("WFM")
        ? 90'000.0 : 12'000.0;
    if (state.filterLowHz < state.filterHighHz
        && state.filterLowHz >= -maximumFilterEdge
        && state.filterHighHz <= maximumFilterEdge) {
        m_filterLow = qRound(state.filterLowHz);
        m_filterHigh = qRound(state.filterHighHz);
    }
    normalizePassbandForMode(m_mode, m_filterLow, m_filterHigh);
    if (state.agcThreshold >= -140 && state.agcThreshold <= 100)
        m_agcThreshold = sunAgcThresholdDbm(state.agcThreshold);
    if (!state.agcMode.isEmpty()) {
        const QString agc = state.agcMode.trimmed().toLower();
        if (agc == QLatin1String("off") || agc == QLatin1String("slow")
            || agc == QLatin1String("med") || agc == QLatin1String("fast")) {
            // The slice's AGC mode is published from m_mode independently;
            // preserve the neutral string in a dynamic property until DSP setup.
            setProperty("sunsdr.restoredAgcMode", agc);
            setProperty("sunsdr.agcMode", agc);
        }
    }
    const QJsonObject gain = state.extension.value(QStringLiteral("rfGain")).toObject();
    if (gain.contains(QStringLiteral("frontEndState")))
        m_frontEndState = qBound(0, gain.value(QStringLiteral("frontEndState")).toInt(2), 3);
    m_autoAttHoldSeconds = qBound(1, gain.value(QStringLiteral("autoAttHoldSeconds")).toInt(10), 60);
    {
        StepAttenuatorController::Config cfg = m_autoAtt.config();
        cfg.undoDelaySec = m_autoAttHoldSeconds;
        cfg.adaptiveHoldMs = m_autoAttHoldSeconds * 1000;
        m_autoAtt.setConfig(cfg);
        m_autoAtt.setMode(StepAttenuatorController::modeFromName(
            gain.value(QStringLiteral("autoAttMode")).toString(), AutoAttMode::Off));
        m_autoAtt.setBand(txBandKeyForHz(state.rfFrequencyHz > 0.0 ? state.rfFrequencyHz : m_frequencyHz));
        m_autoAtt.setBandLevels(gain.value(QStringLiteral("autoAttBands")).toObject());
        m_autoAtt.setOperatorLevel(3 - m_frontEndState);
    }
    const QString antenna = gain.value(QStringLiteral("rxAntenna")).toString().toUpper();
    if (antenna == QLatin1String("ANT1") || antenna == QLatin1String("ANT2"))
        m_rxAntenna = antenna;
    if (state.sampleRateHz >= 39'062 && state.sampleRateHz <= kNativeSampleRate)
        m_displayBandwidthHz = state.sampleRateHz;
    if (state.extension.contains(QStringLiteral("meterCalibrationTrimDb")))
        m_meterCalibrationTrimDb = qBound(
            -30.0, state.extension.value(QStringLiteral("meterCalibrationTrimDb")).toDouble(),
            30.0);
    if (state.extension.contains(QStringLiteral("tuningStepHz")))
        m_tuningStepHz = qBound(1, state.extension.value(
            QStringLiteral("tuningStepHz")).toInt(500), 1'000'000);
    const QJsonObject panRange = state.extension.value(
        QStringLiteral("panDbmRange")).toObject();
    const double restoredMin = panRange.value(QStringLiteral("minDbm")).toDouble(-150.0);
    const double restoredMax = panRange.value(QStringLiteral("maxDbm")).toDouble(-30.0);
    if (restoredMin >= -180.0 && restoredMax <= 20.0
        && restoredMax - restoredMin >= 10.0) {
        m_panMinDbm = restoredMin;
        m_panMaxDbm = restoredMax;
    }
    const QJsonObject rx1Audio = state.extension.value(
        QStringLiteral("rx1Audio")).toObject();
    m_sliceAudioMuted[0] = rx1Audio.value(QStringLiteral("muted")).toBool(false);
    m_sliceAudioGain[0] = qBound(0.0, rx1Audio.value(
        QStringLiteral("audioGain")).toDouble(0.5), 1.0);
    m_sliceAudioPan[0] = qBound(0, rx1Audio.value(
        QStringLiteral("audioPan")).toInt(50), 100);
    const QJsonArray gainSlices = rx1Audio.value(QStringLiteral("gainBands")).toArray();
    for (int sliceId = 0; sliceId < std::min(4, static_cast<int>(gainSlices.size())); ++sliceId) {
        const QJsonObject bands = gainSlices[sliceId].toObject();
        if (bands.size() > 64) {
            continue;
        }
        for (auto it = bands.begin(); it != bands.end(); ++it) {
            if (!it.key().isEmpty() && it.key().size() <= 16 && it.value().isDouble()) {
                m_audioGainBands[sliceId].insert(
                    it.key(), qBound(0.0, it.value().toDouble(), 1.0));
            }
        }
    }
    const QJsonObject sub = state.extension.value(QStringLiteral("rx1SubSlice")).toObject();
    if (sub.value(QStringLiteral("enabled")).toBool(false)) {
        const double frequencyHz = sub.value(QStringLiteral("frequencyHz")).toDouble(0.0);
        const QString subMode = sub.value(QStringLiteral("mode")).toString().trimmed().toUpper();
        const int low = sub.value(QStringLiteral("filterLowHz")).toInt(100);
        const int high = sub.value(QStringLiteral("filterHighHz")).toInt(2900);
        const QString agc = sub.value(QStringLiteral("agcMode")).toString().trimmed().toLower();
        if (frequencyHz >= kMinRestoreHz && frequencyHz <= kMaxRestoreHz
            && receiveModeNames().contains(subMode) && low < high) {
            m_subSliceActive = true;
            m_subFrequencyHz = frequencyHz;
            m_subMode = subMode;
            m_subFilterLow = low;
            m_subFilterHigh = high;
            m_subAgcMode = agc.isEmpty() ? QStringLiteral("med") : agc;
            m_subAgcThreshold = sunAgcThresholdDbm(sub.value(
                QStringLiteral("agcThreshold")).toInt(-101));
            m_sliceAudioMuted[1] = sub.value(QStringLiteral("muted")).toBool(false);
            m_sliceAudioGain[1] = qBound(0.0, sub.value(
                QStringLiteral("audioGain")).toDouble(1.0), 1.0);
            m_sliceAudioPan[1] = qBound(0, sub.value(
                QStringLiteral("audioPan")).toInt(50), 100);
        }
    }
    const QJsonObject rx2 = state.extension.value(QStringLiteral("rx2")).toObject();
    if (rx2.value(QStringLiteral("enabled")).toBool(false)) {
        m_restoreRx2 = true;
        m_rx2FrequencyHz = qBound(kMinRestoreHz,
            rx2.value(QStringLiteral("frequencyHz")).toDouble(m_frequencyHz),
            kMaxRestoreHz);
        const QString restoredMode = rx2.value(QStringLiteral("mode"))
            .toString(QStringLiteral("USB")).trimmed().toUpper();
        if (receiveModeNames().contains(restoredMode)) m_rx2Mode = restoredMode;
        m_rx2FilterLow = rx2.value(QStringLiteral("filterLowHz")).toInt(100);
        m_rx2FilterHigh = rx2.value(QStringLiteral("filterHighHz")).toInt(2900);
        if (m_rx2FilterLow >= m_rx2FilterHigh) {
            std::tie(m_rx2FilterLow, m_rx2FilterHigh) = defaultPassbandForMode(m_rx2Mode);
        }
        m_rx2AgcMode = rx2.value(QStringLiteral("agcMode"))
            .toString(QStringLiteral("med")).toLower();
        m_rx2AgcThreshold = sunAgcThresholdDbm(rx2.value(
            QStringLiteral("agcThreshold")).toInt(-101));
        m_sliceAudioMuted[2] = rx2.value(QStringLiteral("muted")).toBool(false);
        m_sliceAudioGain[2] = qBound(0.0, rx2.value(
            QStringLiteral("audioGain")).toDouble(1.0), 1.0);
        m_sliceAudioPan[2] = qBound(0, rx2.value(
            QStringLiteral("audioPan")).toInt(50), 100);
        const QJsonObject sub = rx2.value(QStringLiteral("subSlice")).toObject();
        if (sub.value(QStringLiteral("enabled")).toBool(false)) {
            m_rx2SubSliceActive = true;
            m_rx2SubFrequencyHz = qBound(kMinRestoreHz, sub.value(
                QStringLiteral("frequencyHz")).toDouble(m_rx2FrequencyHz), kMaxRestoreHz);
            const QString mode = sub.value(QStringLiteral("mode"))
                .toString(m_rx2Mode).trimmed().toUpper();
            m_rx2SubMode = receiveModeNames().contains(mode) ? mode : m_rx2Mode;
            m_rx2SubFilterLow = sub.value(QStringLiteral("filterLowHz")).toInt(100);
            m_rx2SubFilterHigh = sub.value(QStringLiteral("filterHighHz")).toInt(2900);
            if (m_rx2SubFilterLow >= m_rx2SubFilterHigh) {
                std::tie(m_rx2SubFilterLow, m_rx2SubFilterHigh) =
                    defaultPassbandForMode(m_rx2SubMode);
            }
            m_rx2SubAgcMode = sub.value(QStringLiteral("agcMode"))
                .toString(QStringLiteral("med")).toLower();
            m_rx2SubAgcThreshold = sunAgcThresholdDbm(sub.value(
                QStringLiteral("agcThreshold")).toInt(-101));
            m_sliceAudioMuted[3] = sub.value(QStringLiteral("muted")).toBool(false);
            m_sliceAudioGain[3] = qBound(0.0, sub.value(
                QStringLiteral("audioGain")).toDouble(1.0), 1.0);
            m_sliceAudioPan[3] = qBound(0, sub.value(
                QStringLiteral("audioPan")).toInt(50), 100);
        }
        m_sliceAudioGain[2] = qBound(0.0, rx2.value(
            QStringLiteral("audioGain")).toDouble(1.0), 1.0);
        m_sliceAudioPan[2] = qBound(0, rx2.value(
            QStringLiteral("audioPan")).toInt(50), 100);
    }
    const QJsonArray anfSlices = state.extension.value(QStringLiteral("rxDsp"))
        .toObject().value(QStringLiteral("autoNotchBands")).toArray();
    for (int sliceId = 0; sliceId < std::min(4, static_cast<int>(anfSlices.size())); ++sliceId) {
        const QJsonObject bands = anfSlices[sliceId].toObject();
        if (bands.size() > 64) {
            continue;
        }
        for (auto it = bands.begin(); it != bands.end(); ++it) {
            if (!it.key().isEmpty() && it.key().size() <= 16 && it.value().isBool()) {
                m_autoNotchBands[sliceId].insert(it.key(), it.value());
            }
        }
    }
    const QJsonObject rxDsp = state.extension.value(QStringLiteral("rxDsp")).toObject();
    const QJsonArray sqlSlices = rxDsp.value(QStringLiteral("squelchBands")).toArray();
    for (int sliceId = 0; sliceId < std::min(4, static_cast<int>(sqlSlices.size())); ++sliceId) {
        const QJsonObject bands = sqlSlices[sliceId].toObject();
        if (bands.size() > 64) {
            continue;
        }
        for (auto it = bands.begin(); it != bands.end(); ++it) {
            if (it.key().isEmpty() || it.key().size() > 16 || !it.value().isObject()) {
                continue;
            }
            const QJsonObject band = it.value().toObject();
            if (!band.value(QStringLiteral("on")).isBool()
                || !band.value(QStringLiteral("level")).isDouble()) {
                continue;
            }
            m_squelchBands[sliceId].insert(it.key(), QJsonObject{
                {QStringLiteral("on"), band.value(QStringLiteral("on")).toBool()},
                {QStringLiteral("level"),
                 qBound(0, band.value(QStringLiteral("level")).toInt(20), 100)}});
        }
    }
    const QJsonArray nbSlices = rxDsp.value(QStringLiteral("noiseBlanker")).toArray();
    for (int sliceId = 0; sliceId < std::min(4, static_cast<int>(nbSlices.size())); ++sliceId) {
        const QJsonObject nb = nbSlices[sliceId].toObject();
        m_nbOn[sliceId] = nb.value(QStringLiteral("on")).toBool(false);
        m_nbLevel[sliceId] = qBound(0, nb.value(QStringLiteral("level")).toInt(50), 100);
    }
    const QJsonArray nrSlices = rxDsp.value(QStringLiteral("noiseReduction")).toArray();
    for (int sliceId = 0; sliceId < std::min(4, static_cast<int>(nrSlices.size())); ++sliceId) {
        const QJsonObject nr = nrSlices[sliceId].toObject();
        m_nrOn[sliceId] = nr.value(QStringLiteral("on")).toBool(false);
        m_nrLevel[sliceId] = qBound(0, nr.value(QStringLiteral("level")).toInt(50), 100);
    }
    m_nnrModel = qBound(0, rxDsp.value(QStringLiteral("nnrModel")).toInt(0),
                        WdspChannel::noiseReductionModelCount() - 1);
    m_noiseStagesAfterAgc = rxDsp.value(QStringLiteral("noiseStagesAfterAgc")).toBool(false);
    applyNoiseStagePreferences();
    restoreNotches(rxDsp.value(QStringLiteral("notches")).toArray());
    const QJsonArray locks = state.extension.value(QStringLiteral("sliceLock")).toArray();
    for (int sliceId = 0; sliceId < std::min(4, static_cast<int>(locks.size())); ++sliceId) {
        m_sliceLocked[static_cast<std::size_t>(sliceId)] = locks[sliceId].toBool(false);
    }
    const QJsonObject repeaters = state.extension.value(QStringLiteral("fmRepeater")).toObject();
    if (repeaters.size() <= 500) {
        for (auto it = repeaters.begin(); it != repeaters.end(); ++it) {
            bool keyOk = false;
            it.key().toLongLong(&keyOk);
            if (keyOk && it.value().isObject()) {
                m_repeaterMemory.insert(it.key(), it.value());
            }
        }
    }
    for (int sliceId = 0; sliceId < 4; ++sliceId) {
        applySliceAutoNotch(sliceId);
        applySliceNoiseReduction(sliceId);
        applySliceNoiseBlanker(sliceId);
        applySliceSquelch(sliceId);
        // Every slice frequency is restored by now: adopt the band each
        // slice is on, and its remembered level where that band has one.
        applySliceAudioBand(sliceId);
    }
    updateSpectrumCalibration();
    restoreTxSetpoints(state.extension.value(
        QStringLiteral("txSetpoints")).toObject());
    m_txBandKey = txBandKeyForHz(m_frequencyHz);
    restoreTxBandState(m_txBandKey);
    publishRxRealtimeState();
}

RestoredRadioState SunSdrBackend::currentOperatingState() const
{
    RestoredRadioState state;
    state.rfFrequencyHz = m_frequencyHz;
    state.mode = m_mode;
    state.filterLowHz = m_filterLow;
    state.filterHighHz = m_filterHigh;
    // The wire remains fixed at 312.5 ksample/s; this state domain represents
    // the operator's visible span, implemented by cropping native FFT bins.
    state.sampleRateHz = qRound(m_displayBandwidthHz);
    state.agcMode = property("sunsdr.agcMode").toString();
    if (state.agcMode.isEmpty()) state.agcMode = QStringLiteral("med");
    state.agcThreshold = m_agcThreshold;
    state.extensionSchemaVersion = 1;
    QJsonArray anfSlices;
    for (const QJsonObject& bands : m_autoNotchBands) {
        anfSlices.append(bands);
    }
    QJsonArray sqlSlices;
    for (const QJsonObject& bands : m_squelchBands) {
        sqlSlices.append(bands);
    }
    QJsonArray nbSlices;
    QJsonArray nrSlices;
    for (int sliceId = 0; sliceId < 4; ++sliceId) {
        nbSlices.append(QJsonObject{{QStringLiteral("on"), m_nbOn[sliceId]},
                                    {QStringLiteral("level"), m_nbLevel[sliceId]}});
        nrSlices.append(QJsonObject{{QStringLiteral("on"), m_nrOn[sliceId]},
                                    {QStringLiteral("level"), m_nrLevel[sliceId]}});
    }
    state.extension.insert(QStringLiteral("rxDsp"), QJsonObject{
        {QStringLiteral("autoNotchBands"), anfSlices},
        {QStringLiteral("squelchBands"), sqlSlices},
        {QStringLiteral("noiseReduction"), nrSlices},
        {QStringLiteral("noiseBlanker"), nbSlices},
        {QStringLiteral("nnrModel"), m_nnrModel},
        {QStringLiteral("noiseStagesAfterAgc"), m_noiseStagesAfterAgc},
        {QStringLiteral("notches"), notchesJson()}});
    state.extension.insert(QStringLiteral("fmRepeater"), m_repeaterMemory);
    state.extension.insert(QStringLiteral("sliceLock"), QJsonArray{
        m_sliceLocked[0], m_sliceLocked[1], m_sliceLocked[2], m_sliceLocked[3]});
    state.extension.insert(QStringLiteral("rfGain"),
        QJsonObject{{QStringLiteral("frontEndState"), 3 - m_autoAtt.operatorLevel()},
                    {QStringLiteral("autoAttMode"), StepAttenuatorController::modeName(m_autoAtt.mode())},
                    {QStringLiteral("autoAttHoldSeconds"), m_autoAttHoldSeconds},
                    {QStringLiteral("autoAttBands"), m_autoAtt.bandLevels()},
                    {QStringLiteral("rxAntenna"), m_rxAntenna}});
    state.extension.insert(QStringLiteral("meterCalibrationTrimDb"),
                           m_meterCalibrationTrimDb);
    state.extension.insert(QStringLiteral("tuningStepHz"), m_tuningStepHz);
    state.extension.insert(QStringLiteral("panDbmRange"),
        QJsonObject{{QStringLiteral("minDbm"), m_panMinDbm},
                    {QStringLiteral("maxDbm"), m_panMaxDbm}});
    QJsonArray gainSlices;
    for (int sliceId = 0; sliceId < 4; ++sliceId) {
        QJsonObject bands = m_audioGainBands[sliceId];
        // The band a slice is on always saves the level it is playing at.
        if (!m_audioBandKey[sliceId].isEmpty()) {
            bands.insert(m_audioBandKey[sliceId],
                         qRound(100.0 * m_sliceAudioGain[sliceId]) / 100.0);
        }
        gainSlices.append(bands);
    }
    state.extension.insert(QStringLiteral("rx1Audio"), QJsonObject{
        {QStringLiteral("muted"), m_sliceAudioMuted[0]},
        {QStringLiteral("audioGain"), m_sliceAudioGain[0]},
        {QStringLiteral("audioPan"), m_sliceAudioPan[0]},
        {QStringLiteral("gainBands"), gainSlices}});
    state.extension.insert(QStringLiteral("rx1SubSlice"), QJsonObject{
        {QStringLiteral("enabled"), m_subSliceActive},
        {QStringLiteral("frequencyHz"), m_subFrequencyHz},
        {QStringLiteral("mode"), m_subMode},
        {QStringLiteral("filterLowHz"), m_subFilterLow},
        {QStringLiteral("filterHighHz"), m_subFilterHigh},
        {QStringLiteral("agcMode"), m_subAgcMode},
        {QStringLiteral("agcThreshold"), m_subAgcThreshold},
        {QStringLiteral("muted"), m_sliceAudioMuted[1]},
        {QStringLiteral("audioGain"), m_sliceAudioGain[1]},
        {QStringLiteral("audioPan"), m_sliceAudioPan[1]}});
    state.extension.insert(QStringLiteral("rx2"), QJsonObject{
        {QStringLiteral("enabled"), m_rx2Enabled || m_restoreRx2},
        {QStringLiteral("frequencyHz"), m_rx2FrequencyHz},
        {QStringLiteral("mode"), m_rx2Mode},
        {QStringLiteral("filterLowHz"), m_rx2FilterLow},
        {QStringLiteral("filterHighHz"), m_rx2FilterHigh},
        {QStringLiteral("agcMode"), m_rx2AgcMode},
        {QStringLiteral("agcThreshold"), m_rx2AgcThreshold},
        {QStringLiteral("muted"), m_sliceAudioMuted[2]},
        {QStringLiteral("audioGain"), m_sliceAudioGain[2]},
        {QStringLiteral("audioPan"), m_sliceAudioPan[2]},
        {QStringLiteral("subSlice"), QJsonObject{
            {QStringLiteral("enabled"), m_rx2SubSliceActive},
            {QStringLiteral("frequencyHz"), m_rx2SubFrequencyHz},
            {QStringLiteral("mode"), m_rx2SubMode},
            {QStringLiteral("filterLowHz"), m_rx2SubFilterLow},
            {QStringLiteral("filterHighHz"), m_rx2SubFilterHigh},
            {QStringLiteral("agcMode"), m_rx2SubAgcMode},
            {QStringLiteral("agcThreshold"), m_rx2SubAgcThreshold},
            {QStringLiteral("muted"), m_sliceAudioMuted[3]},
            {QStringLiteral("audioGain"), m_sliceAudioGain[3]},
            {QStringLiteral("audioPan"), m_sliceAudioPan[3]}}}});
    state.extension.insert(QStringLiteral("txSetpoints"), captureTxSetpoints());
    return state;
}

void SunSdrBackend::connectRadio(const RadioConnectRequest& request)
{
    if (m_connected || m_connecting || m_control.isPending()) {
        return;
    }
    // Before any frequency is commanded: every tune goes through
    // sunsdr::encodeFrequency, which applies this radio's calibration.
    m_radioSerial = request.serial;
    applyFreqCalPpb(Hl2FreqCal::loadPpb(
        RadioSettingsScope(QStringLiteral("sunsdr2dx"), m_radioSerial)), false);
    qCInfo(lcSunSdrRx) << "SunSDR: frequency calibration" << m_freqCalPpb << "ppb, factor"
                       << QString::number(frequencyCorrectionScale(), 'f', 9);
    if (m_dspSetupThread.joinable()) {
        if (m_dspSetupInFlight.load(std::memory_order_acquire)) {
            // A cancelled setup is still inside an FFTW plan it cannot leave.
            emit connectionError(QStringLiteral(
                "SunSDR2 DX signal processing from the previous connection is "
                "still being prepared; try again in a moment"));
            return;
        }
        m_dspSetupThread.join();
    }
    hl2::Hl2RxDsp::Config config;
    config.inputSampleRateHz = kDspInputRate;
    config.mode = dspMode(m_mode);
    config.filterLowHz = m_filterLow;
    config.filterHighHz = m_filterHigh;
    // SunSDR UDP delivery is bursty enough to outrun WDSP's asynchronous
    // fexchange2 worker. In non-blocking mode an internal underrun drops an
    // entire 128-frame audio block; the next block then begins at a different
    // waveform phase, heard as a click whose size follows signal amplitude.
    // Wait for each output block so the demodulated stream remains contiguous.
    config.blockForOutput = true;

    // The four receive chains are built on a worker thread, not here. Each
    // WdspChannel open measures its FFTW plans (PATIENT) the first time a
    // machine sees them: 21 s on the reference i9 with a cold cache, minutes
    // on an old desktop, and the cache is only written once a chain has been
    // opened to completion. Doing that on the GUI thread froze the window for
    // the whole time; on a slow machine Windows called the application not
    // responding, the operator killed it, no wisdom was written, and every
    // launch with the radio on repeated the same freeze (KK68, 2026-09-30).
    // The sockets are opened and Start is sent only once the chains are ready,
    // so the radio sees the same back-to-back sequence it always did.
    const unsigned generation = ++m_dspSetupGeneration;
    m_dspSetupInFlight.store(true, std::memory_order_release);
    m_dspSetupThread = std::jthread([this, config, request, generation](std::stop_token stop) {
        struct Stage {
            hl2::Hl2RxDsp* dsp;
            const char* label;
            const char* name;
        };
        const std::array<Stage, 4> stages{{
            {&m_dsp, "Preparing the primary receiver (1 of 5)…", "SunSDR2 DX DSP"},
            {&m_subDsp, "Preparing the secondary receiver (2 of 5)…", "SunSDR2 DX SubRX DSP"},
            {&m_rx2Dsp, "Preparing RX2 (3 of 5)…", "SunSDR2 DX RX2 DSP"},
            {&m_rx2SubDsp, "Preparing the RX2 secondary receiver (4 of 5)…",
             "SunSDR2 DX RX2 DSP"},
        }};
        // Four receive chains plus the transmitter's.
        const int stageCount = static_cast<int>(stages.size()) + 1;
        const auto progress = [this, stageCount](const QString& stage, int done) {
            // Explicit this->: MSVC 14.50 (VS 18) rejects the implicit member
            // call through the captured this of a lambda nested in a lambda
            // (C2662); 14.44 accepted it.
            QMetaObject::invokeMethod(this, [this, stage, done, stageCount]() {
                emit this->dspSetupProgress(stage, done, stageCount);
            }, Qt::QueuedConnection);
        };
        QString failure;
        for (std::size_t index = 0; index < stages.size(); ++index) {
            if (stop.stop_requested()) {
                break;
            }
            progress(QString::fromUtf8(stages[index].label), static_cast<int>(index));
            std::string error;
            if (!stages[index].dsp->configure(config, &error)) {
                failure = QStringLiteral("%1: %2")
                    .arg(QString::fromUtf8(stages[index].name), QString::fromStdString(error));
                break;
            }
        }
        if (failure.isEmpty() && !stop.stop_requested()) {
            // The transmitter's chain is planned here as well, so the first
            // key on a cold machine does not measure its FFTs on the GUI
            // thread at the moment of keying. prepareAndFlush rebuilds it per
            // MOX as before, from wisdom that is then warm. A mode the
            // transmitter cannot take is not a connect failure: receive works.
            progress(QStringLiteral("Preparing the transmitter (5 of 5)…"),
                     static_cast<int>(stages.size()));
            if (!configureTxDsp()) {
                qCInfo(lcSunSdrTx) << "TX chain not prepared at connect (mode"
                                   << txMode() << "); it is built at the first key";
            }
            progress(QStringLiteral("Signal processing is ready."), stageCount);
        }
        m_dspSetupInFlight.store(false, std::memory_order_release);
        QMetaObject::invokeMethod(this, [this, request, generation, failure]() {
            emit dspSetupFinished();
            if (generation != m_dspSetupGeneration) {
                return;   // disconnected while the chains were being prepared
            }
            if (!failure.isEmpty()) {
                emit connectionError(failure);
                return;
            }
            openSession(request);
        }, Qt::QueuedConnection);
    });
}

void SunSdrBackend::openSession(const RadioConnectRequest& request)
{
    // TNFs are remembered per radio (rxDsp.notches) and reseeded below.
    // RadioModel clears its markers on disconnect, so publishInitialState()
    // reports every record again. IDs continue increasing and never recycle.
    const QHostAddress address(request.host);
    m_radioIpv4 = address.toIPv4Address();
    const quint16 controlPort = request.port == 0 ? kControlPort : request.port;
    const quint16 streamLocalPort = request.params.value(
        QStringLiteral("sunsdr.streamLocalPort"), kStreamPort).value<quint16>();
    const quint16 streamSourcePort = request.params.value(
        QStringLiteral("sunsdr.streamSourcePort"), kStreamPort).value<quint16>();
    if (!m_control.open(address, controlPort)) {
        emit connectionError(QStringLiteral("SunSDR2 DX control socket could not be opened"));
        return;
    }
    bool streamOpened = false;
    QMetaObject::invokeMethod(m_stream.get(), [this, &streamOpened, address,
                                         streamLocalPort, streamSourcePort]() {
        streamOpened = m_stream->open(address, [this](const IqDatagram& frame) {
            if (m_firstIqPending.exchange(false, std::memory_order_acq_rel)) {
                QMetaObject::invokeMethod(this, [this]() {
                    if (!m_connecting) {
                        return;
                    }
                    m_connecting = false;
                    m_firstIqTimer->stop();
                    m_connected = true;
                    m_sessionKeepaliveTimer->start();
                    // Started on the first IQ, not at connectRadio(): before
                    // it there is no link to describe.
                    m_link = LinkStats{};
                    m_linkRxPacketsAtLastTick = 0;
                    m_txPacerBytes.store(0, std::memory_order_relaxed);
                    m_txPath.reset();
                    m_txPathPublisher.reset();
                    m_rttNoReplyLogged = false;
                    m_rttFirstLogged = false;
                    m_lastKeyedClock.invalidate();
                    m_pinger.start(m_radioIpv4);
                    m_linkStatsTimer->start();
                    emit connected();
                    publishInitialState();
                    tune(m_frequencyHz);
                    applyFrontEndState(m_frontEndState, true);
                    applyRxAntenna(m_rxAntenna, true);
                    if (m_restoreRx2) {
                        QTimer::singleShot(0, this, [this]() {
                            const double restoredFrequency = m_rx2FrequencyHz;
                            if (createPanadapter()
                                && std::abs(restoredFrequency - m_rx2FrequencyHz) > 0.5) {
                                setSliceFrequency(2, restoredFrequency);
                            }
                            m_restoreRx2 = false;
                        });
                    }
                }, Qt::QueuedConnection);
            }
            std::array<float, kComplexSamplesPerDatagram> i{};
            std::array<float, kComplexSamplesPerDatagram> q{};
            std::uint32_t clipped = 0;
            for (std::size_t index = 0; index < frame.samples.size(); ++index) {
                i[index] = frame.samples[index].i;
                q[index] = frame.samples[index].q;
                // Raw 24-bit samples pinned at the rail are the only ADC
                // overload signal this wire offers.
                if (std::abs(i[index]) >= 0.98f || std::abs(q[index]) >= 0.98f) ++clipped;
            }
            if (clipped != 0) {
                m_rawClippedSamples.fetch_add(clipped, std::memory_order_relaxed);
            }
            reportRxHealth();
            // CONFIG_BLOCK has handed the hardware stream to TX. Any late RX
            // datagrams from before that boundary must not overwrite the local
            // outgoing-IQ display or feed stale receiver audio during MOX.
            if (!m_rxIqEnabled.load(std::memory_order_acquire)) {
                return;
            }
            const bool rx2Enabled = m_rtRx2Enabled.load(std::memory_order_acquire);
            const bool rx2SubSliceActive =
                m_rtRx2SubSliceActive.load(std::memory_order_acquire);
            const bool subSliceActive =
                m_rtSubSliceActive.load(std::memory_order_acquire);
            // The SunSDR stream tags every IQ datagram with its physical RX
            // source. RX2 must have completely independent FFT, resampling,
            // WDSP and meter state; feeding it through RX1 produces visible
            // cross-contamination and discontinuous audio. Keep receiver 1
            // dormant until the ordered RX2 topology transaction completes.
            if (frame.receiver == 1) {
                if (!rx2Enabled) {
                    return;
                }
                // Audio is the real-time consumer.  Run its small resample/DSP
                // chain before either display FFT: a slow spectrum or waterfall
                // publication must never hold an already-received IQ datagram
                // in front of the speaker path.
                const QByteArray outI = m_rx2IResampler->process(
                    i.data(), static_cast<int>(i.size()));
                const QByteArray outQ = m_rx2QResampler->process(
                    q.data(), static_cast<int>(q.size()));
                const qsizetype count = std::min(outI.size(), outQ.size())
                    / static_cast<qsizetype>(sizeof(float));
                const float* ri = reinterpret_cast<const float*>(outI.constData());
                const float* rq = reinterpret_cast<const float*>(outQ.constData());
                std::vector<std::complex<float>> audioIq;
                audioIq.reserve(static_cast<std::size_t>(count));
                for (qsizetype index = 0; index < count; ++index) {
                    audioIq.emplace_back(ri[index], rq[index]);
                }
                m_rx2Dsp.processIqBlock(audioIq);
                if (rx2SubSliceActive) {
                    m_rx2SubDsp.processIqBlock(audioIq);
                }
                queueRxDisplayFrame(frame);
                return;
            }
            if (frame.receiver != 0) {
                return;
            }
            // Keep received audio ahead of optional UI work.  Previously the
            // two FFT analyzers and their queued frame publications ran first,
            // turning display stalls into ASIO starvation even though the IQ
            // carrying the missing audio was already in memory.
            const QByteArray outI = m_iResampler->process(
                i.data(), static_cast<int>(i.size()));
            const QByteArray outQ = m_qResampler->process(
                q.data(), static_cast<int>(q.size()));
            const qsizetype count = std::min(outI.size(), outQ.size())
                                  / static_cast<qsizetype>(sizeof(float));
            const float* ri = reinterpret_cast<const float*>(outI.constData());
            const float* rq = reinterpret_cast<const float*>(outQ.constData());
            std::vector<std::complex<float>> audioIq;
            audioIq.reserve(static_cast<std::size_t>(count));
            for (qsizetype index = 0; index < count; ++index) {
                audioIq.emplace_back(ri[index], rq[index]);
            }
            m_rxIqSamplesToDsp += static_cast<std::uint64_t>(count);
            if (const auto tap = m_sliceIqTap.load(std::memory_order_acquire); tap && *tap) {
                // The wire is the conjugate of analytic IQ (a signal above the
                // centre arrives at a negative frequency; see Hl2RxDsp). The
                // tap promises analytic IQ, so FM reads the right way up and
                // the slice offset points at the slice.
                thread_local std::vector<std::complex<float>> analytic;
                analytic.resize(audioIq.size());
                for (std::size_t n = 0; n < audioIq.size(); ++n)
                    analytic[n] = std::conj(audioIq[n]);
                (*tap)(analytic.data(), analytic.size(), kDspInputRate, m_dsp.shiftHz());
            }
            m_dsp.processIqBlock(audioIq);
            if (subSliceActive) {
                m_subDsp.processIqBlock(audioIq);
            }
            queueRxDisplayFrame(frame);

        }, streamLocalPort, streamSourcePort,
        [this](std::span<const std::uint8_t> bytes) {
            const QByteArray copy(reinterpret_cast<const char*>(bytes.data()),
                                  static_cast<qsizetype>(bytes.size()));
            QMetaObject::invokeMethod(this, [this, copy]() {
                handleStreamTelemetry(copy);
            }, Qt::QueuedConnection);
        });
    }, Qt::BlockingQueuedConnection);
    if (!streamOpened) {
        m_control.close();
        emit connectionError(QStringLiteral("SunSDR2 DX IQ socket could not bind"));
        return;
    }
    // Evidence line: the granted size is what decides how long the receive
    // thread may stall before datagrams are lost (~34 ms per 64 KB per receiver).
    qCInfo(lcSunSdrRx) << "SunSDR RX: IQ socket receive buffer"
                       << m_stream->receiveBufferBytes() << "bytes";
    m_rxHealthLast = {};
    m_rxReportClock.invalidate();
    m_rxReportTicks = 0;
    m_rxIqSamplesToDsp = 0;
    m_rxAudioFramesEmitted = 0;
    m_rxRateClock.invalidate();
    seedAllNotches();
    const QString restoredAgc = property("sunsdr.restoredAgcMode").toString();
    const QString initialAgc = restoredAgc.isEmpty() ? QStringLiteral("med") : restoredAgc;
    setProperty("sunsdr.agcMode", initialAgc);
    applySunAgc(m_dsp, initialAgc == QLatin1String("off") ? 0
        : initialAgc == QLatin1String("slow") ? 2
        : initialAgc == QLatin1String("fast") ? 4 : 3, m_agcThreshold);
    applySunAgc(m_subDsp, 3, m_subAgcThreshold);
    const std::array<std::uint8_t, 50> start = encodeStart(SampleRate::R312500, 1);
    // The radio applies Start but does not reliably return a reply matching the
    // transactional decoder. Retrying Start audibly cycles its RF/stream state.
    // Emit it once and use the first validated IQ frame as positive proof that
    // the requested receive session is running.
    m_connecting = true;
    publishRxRealtimeState();
    m_firstIqPending.store(true, std::memory_order_release);
    m_firstIqTimer->start();
    if (!m_control.sendUnacknowledged(Command::StartStream, 0, start)) {
        m_connecting = false;
        m_firstIqTimer->stop();
        m_stream->close();
        m_control.close();
        emit connectionError(QStringLiteral("SunSDR start command could not be sent"));
        return;
    }
    m_stream->startIdleTraffic();
}

void SunSdrBackend::publishLinkStats()
{
    LinkStats s = m_link;
    // Reported from the moment we are connected, even before the stream's
    // first one-second window has closed; otherwise the first tick reads as
    // "this transport measures nothing".
    s.reported = true;
    // Proof of life for the heartbeat: datagrams arrived since the last tick.
    // During MOX the radio hands its IQ stream to TX; the 0x1F telemetry
    // (which carries rear-jack PTT, so it has to reach us while keyed) also
    // counts here. Live MOX behaviour of this beat is to be confirmed.
    s.alive = m_connected && m_link.rxPackets != m_linkRxPacketsAtLastTick;
    m_linkRxPacketsAtLastTick = m_link.rxPackets;

    // Round trip by ICMP echo (IcmpPinger). The radio's own protocol has
    // nothing to time: it does not answer the keepalive or state repeat
    // (confirmed live, 2026-12-03). A reply older than three echoes is not a
    // current measurement.
    const qint64 rttAge = m_pinger.lastReplyAgeMs();
    const bool rttCurrent = rttAge >= 0 && rttAge < 3 * IcmpPinger::kIntervalMs + 500;
    s.rttUs = rttCurrent ? m_pinger.lastRttUs() : -1;
    s.rttMaxUs = m_pinger.maxRttUs();
    s.rttMs = s.rttUs >= 0 ? (s.rttUs + 500) / 1000 : -1;
    if (s.rttUs >= 0 && !m_rttFirstLogged) {
        m_rttFirstLogged = true;
        qCInfo(lcSunSdrRx) << "SunSDR link: ICMP echo answered, round trip" << s.rttUs << "us";
    } else if (!m_rttNoReplyLogged && IcmpPinger::supported() && m_pinger.replies() == 0
               && m_pinger.sent() >= 5) {
        m_rttNoReplyLogged = true;
        qCInfo(lcSunSdrRx) << "SunSDR link: no reply to" << m_pinger.sent()
                           << "ICMP echoes; round trip not measurable";
    }

    // While keyed the radio sends only telemetry on this socket, and the
    // first window after unkey still spans the handover pause: flag RX as
    // paused for the key-down plus 2.5 s so neither is scored as the network.
    const bool keyedNow = m_txSession.state() != TxSessionState::Rx;
    if (keyedNow)
        m_lastKeyedClock.start();
    s.rxPaused = keyedNow
        || (m_lastKeyedClock.isValid() && m_lastKeyedClock.elapsed() < 2500);

    // 1e5 / 512 = 195.3125 TX IQ datagrams per second (5.12 ms each).
    s.tx = m_txPathPublisher.snapshot(m_txPath, keyedNow, 100000.0 / 512.0);
    m_link.rttMs = s.rttMs;
    m_link.rttUs = s.rttUs;
    m_link.rttMaxUs = s.rttMaxUs;
    m_link.tx = s.tx;
    m_link.rxPaused = s.rxPaused;
    emit linkStatsUpdated(s);
}

IRadioBackend::LinkStats SunSdrBackend::linkStats() const
{
    LinkStats s = m_link;
    s.reported = m_connected;
    return s;
}

void SunSdrBackend::disconnectRadio()
{
    m_txSession.onDisconnect();
    m_overloadLevelPublished = 0;
    {
        RadioDelta delta;
        delta.adcOverload = 0;
        emit radioChanged(delta);
    }
    m_rx2TopologyTimer->stop();
    m_rx2TopologyActive = false;
    m_rx2TopologySteps.clear();
    m_rx2AudioBlocks.clear();
    m_restoreRx2 = m_rx2Enabled;
    m_rx2Enabled = false;
    publishRxRealtimeState();
    m_firstIqTimer->stop();
    m_sessionKeepaliveTimer->stop();
    m_lastTelemetryClock.invalidate();
    setFrequencyCorrectionScale(1.0);
    m_linkStatsTimer->stop();
    m_pinger.stop();
    m_hardwarePttActive = false;
    if (m_dspSetupInFlight.load(std::memory_order_acquire)) {
        // The chains are still being prepared: no socket is open and nothing
        // has been sent. Orphan that setup (its completion checks the
        // generation) and let it finish its current plan in the background.
        ++m_dspSetupGeneration;
        m_dspSetupThread.request_stop();
        emit dspSetupFinished();
    }
    if (!m_connected && !m_connecting) {
        m_stream->close();
        m_control.close();
        return;
    }
    m_connecting = false;
    m_stream->stopIdleTraffic();
    const std::array<std::uint8_t, 4> zero{};
    m_control.sendUnacknowledged(Command::StopStream, 0, zero);
    m_connected = false;
    m_stream->close();
    // Keep the UDP socket alive briefly so Windows can hand the one-shot Stop
    // datagram to the network stack before close tears down the socket.
    QTimer::singleShot(25, this, [this]() {
        m_control.close();
        emit disconnected();
    });
}

void SunSdrBackend::setSliceFrequency(int sliceId, double hz)
{
    if (sliceId == 0 && m_connected && hz > 0.0) {
        tune(hz);
    } else if (sliceId == 1 && m_connected && m_subSliceActive && hz > 0.0) {
        if (std::abs(hz - m_panCenterHz) > kMaxDspShiftHz) {
            emit configurationWarning(QStringLiteral(
                "RX1-B must remain within the shared 192 kHz DSP window"));
            SliceDelta unchanged;
            unchanged.frequency = m_subFrequencyHz / 1.0e6;
            emit sliceChanged(1, unchanged);
            return;
        }
        m_subFrequencyHz = hz;
        m_subDsp.setShift(hz - m_panCenterHz);
        SliceDelta delta;
        delta.frequency = hz / 1.0e6;
        delta.anf = applySliceAutoNotch(1);
        applySliceSquelch(1, delta);
        applySliceAudioBand(1, delta);
        fillRepeaterState(1, delta);
        emit sliceChanged(1, delta);
        emit operatingStateChanged();
    } else if (sliceId == 2 && m_connected && m_rx2Enabled && hz > 0.0) {
        const bool recenter = m_rx2PanCenterHz <= 0.0
            || std::abs(hz - m_rx2PanCenterHz) > kMaxDspShiftHz;
        if (recenter) {
            if (!m_control.sendEncodedUnacknowledged(encodeRx2Frequency(hz))) {
                emit configurationWarning(QStringLiteral("SunSDR RX2 tune failed"));
                return;
            }
            m_rx2PanCenterHz = hz;
            m_rx2ViewCenterHz = hz;
            publishRxRealtimeState();
        }
        m_rx2FrequencyHz = hz;
        m_rx2Dsp.setShift(hz - m_rx2PanCenterHz);
        syncNotchTuneFrequencies();
        SliceDelta delta;
        delta.frequency = hz / 1.0e6;
        delta.anf = applySliceAutoNotch(2);
        applySliceSquelch(2, delta);
        applySliceAudioBand(2, delta);
        fillRepeaterState(2, delta);
        emit sliceChanged(2, delta);
        if (recenter) {
            emit panCenterBandwidthChanged(QString::fromLatin1(kRx2PanId),
                                           m_rx2ViewCenterHz / 1.0e6,
                                           m_displayBandwidthHz / 1.0e6);
        }
        emit operatingStateChanged();
    } else if (sliceId == 3 && m_connected && m_rx2Enabled
               && m_rx2SubSliceActive && hz > 0.0) {
        if (std::abs(hz - m_rx2PanCenterHz) > kMaxDspShiftHz) {
            emit configurationWarning(QStringLiteral(
                "RX2-B must remain within the shared 192 kHz DSP window"));
            SliceDelta unchanged;
            unchanged.frequency = m_rx2SubFrequencyHz / 1.0e6;
            emit sliceChanged(3, unchanged);
            return;
        }
        m_rx2SubFrequencyHz = hz;
        m_rx2SubDsp.setShift(hz - m_rx2PanCenterHz);
        SliceDelta delta;
        delta.frequency = hz / 1.0e6;
        delta.anf = applySliceAutoNotch(3);
        applySliceSquelch(3, delta);
        applySliceAudioBand(3, delta);
        fillRepeaterState(3, delta);
        emit sliceChanged(3, delta);
        emit operatingStateChanged();
    }
}

int SunSdrBackend::notchIndexFor(int notchId) const
{
    for (std::size_t index = 0; index < m_notches.size(); ++index) {
        if (m_notches[index].id == notchId)
            return static_cast<int>(index);
    }
    return -1;
}

void SunSdrBackend::syncNotchTuneFrequencies()
{
    const double rx1Center = m_panCenterHz > 0.0 ? m_panCenterHz : m_frequencyHz;
    const double rx2Center = m_rx2PanCenterHz > 0.0
        ? m_rx2PanCenterHz : m_rx2FrequencyHz;
    m_dsp.setNotchTuneFrequency(rx1Center);
    m_subDsp.setNotchTuneFrequency(rx1Center);
    m_rx2Dsp.setNotchTuneFrequency(rx2Center);
    m_rx2SubDsp.setNotchTuneFrequency(rx2Center);
}

void SunSdrBackend::seedNotches(hl2::Hl2RxDsp& dsp, double tuneHz)
{
    dsp.setNotchTuneFrequency(tuneHz);
    dsp.clearNotches();
    for (std::size_t index = 0; index < m_notches.size(); ++index) {
        const NotchRecord& notch = m_notches[index];
        dsp.addNotch(static_cast<int>(index), notch.centerHz,
                     notch.widthHz, notch.active);
    }
    dsp.setNotchesEnabled(m_notchesEnabled);
}

void SunSdrBackend::createNotch(double centerHz, double widthHz)
{
    if (!m_connected || centerHz <= 0.0 || !std::isfinite(centerHz)
        || !std::isfinite(widthHz)
        || static_cast<int>(m_notches.size()) >= capabilities().maxNotchFilters) {
        return;
    }
    const double width = std::clamp(
        widthHz, hl2::Hl2RxDsp::kMinNotchWidthHz, 6000.0);
    const int index = static_cast<int>(m_notches.size());
    const NotchRecord notch{m_nextNotchId++, centerHz, width, true};
    m_notches.push_back(notch);
    syncNotchTuneFrequencies();
    m_dsp.addNotch(index, centerHz, width, true);
    m_subDsp.addNotch(index, centerHz, width, true);
    m_rx2Dsp.addNotch(index, centerHz, width, true);
    m_rx2SubDsp.addNotch(index, centerHz, width, true);

    NotchDelta applied;
    applied.centerHz = centerHz;
    applied.widthHz = width;
    applied.active = true;
    emit notchChanged(notch.id, applied);
    emit operatingStateChanged();   // the store follows the set
}

void SunSdrBackend::setNotch(int notchId, const NotchDelta& delta)
{
    const int index = notchIndexFor(notchId);
    if (index < 0)
        return;
    NotchRecord& notch = m_notches[static_cast<std::size_t>(index)];
    if (delta.centerHz && std::isfinite(*delta.centerHz))
        notch.centerHz = *delta.centerHz;
    if (delta.widthHz && std::isfinite(*delta.widthHz)) {
        notch.widthHz = std::clamp(
            *delta.widthHz, hl2::Hl2RxDsp::kMinNotchWidthHz, 6000.0);
    }
    if (delta.active)
        notch.active = *delta.active;

    for (hl2::Hl2RxDsp* dsp : {&m_dsp, &m_subDsp, &m_rx2Dsp, &m_rx2SubDsp}) {
        dsp->editNotch(index, notch.centerHz, notch.widthHz, notch.active);
    }
    NotchDelta applied;
    applied.centerHz = notch.centerHz;
    applied.widthHz = notch.widthHz;
    applied.active = notch.active;
    emit notchChanged(notch.id, applied);
    emit operatingStateChanged();   // the store follows the set
}

void SunSdrBackend::removeNotch(int notchId)
{
    const int index = notchIndexFor(notchId);
    if (index < 0)
        return;
    m_notches.erase(m_notches.begin() + index);
    for (hl2::Hl2RxDsp* dsp : {&m_dsp, &m_subDsp, &m_rx2Dsp, &m_rx2SubDsp})
        dsp->removeNotch(index);
    emit notchRemoved(notchId);
    emit operatingStateChanged();
}

void SunSdrBackend::setNotchesEnabled(bool on)
{
    m_notchesEnabled = on;
    for (hl2::Hl2RxDsp* dsp : {&m_dsp, &m_subDsp, &m_rx2Dsp, &m_rx2SubDsp})
        dsp->setNotchesEnabled(on);
}

void SunSdrBackend::seedAllNotches()
{
    syncNotchTuneFrequencies();
    const double rx1Center = m_panCenterHz > 0.0 ? m_panCenterHz : m_frequencyHz;
    seedNotches(m_dsp, rx1Center);
    seedNotches(m_subDsp, rx1Center);
    seedNotches(m_rx2Dsp, m_rx2PanCenterHz);
    seedNotches(m_rx2SubDsp, m_rx2PanCenterHz);
}

QJsonArray SunSdrBackend::notchesJson() const
{
    QJsonArray saved;
    for (const NotchRecord& notch : m_notches) {
        saved.append(QJsonObject{{QStringLiteral("centerHz"), notch.centerHz},
                                 {QStringLiteral("widthHz"), notch.widthHz},
                                 {QStringLiteral("active"), notch.active}});
    }
    return saved;
}

void SunSdrBackend::restoreNotches(const QJsonArray& saved)
{
    // The store replaces the set, as it does for every other remembered
    // value; an empty state is a radio with no notches. Fresh ids: the GUI
    // learns them from publishInitialState() after the connect.
    m_notches.clear();
    const int ceiling = capabilities().maxNotchFilters;
    for (const QJsonValue& value : saved) {
        if (!value.isObject() || static_cast<int>(m_notches.size()) >= ceiling)
            break;
        const QJsonObject notch = value.toObject();
        const double centerHz = notch.value(QStringLiteral("centerHz")).toDouble(0.0);
        const double widthHz = notch.value(QStringLiteral("widthHz")).toDouble(0.0);
        if (!std::isfinite(centerHz) || centerHz <= 0.0 || centerHz > 200.0e6
            || !std::isfinite(widthHz) || widthHz <= 0.0)
            continue;
        m_notches.push_back(NotchRecord{
            m_nextNotchId++, centerHz,
            std::clamp(widthHz, hl2::Hl2RxDsp::kMinNotchWidthHz, 6000.0),
            notch.value(QStringLiteral("active")).toBool(true)});
    }
    seedAllNotches();
}

bool SunSdrBackend::createSlice(const QString& panId, double frequencyHz)
{
    if (m_connected && m_rx2Enabled && !m_rx2SubSliceActive
        && panId == QLatin1String(kRx2PanId) && frequencyHz > 0.0
        && std::abs(frequencyHz - m_rx2PanCenterHz) <= kMaxDspShiftHz) {
        m_rx2SubSliceActive = true;
        publishRxRealtimeState();
        m_rx2SubFrequencyHz = frequencyHz;
        m_rx2SubMode = m_rx2Mode;
        m_rx2SubFilterLow = m_rx2FilterLow;
        m_rx2SubFilterHigh = m_rx2FilterHigh;
        m_rx2SubAgcThreshold = m_rx2AgcThreshold;
        m_rx2SubAgcMode = m_rx2AgcMode;
        m_rx2SubDsp.setShift(frequencyHz - m_rx2PanCenterHz);
        m_rx2SubDsp.setMode(dspMode(m_rx2SubMode));
        m_rx2SubDsp.setFilter(m_rx2SubFilterLow, m_rx2SubFilterHigh);
        const int agc = m_rx2SubAgcMode == QLatin1String("off") ? 0
            : m_rx2SubAgcMode == QLatin1String("slow") ? 2
            : m_rx2SubAgcMode == QLatin1String("fast") ? 4 : 3;
        applySunAgc(m_rx2SubDsp, agc, m_rx2SubAgcThreshold);
        SliceDelta slice;
        slice.panId = QString::fromLatin1(kRx2PanId);
        slice.letter = QStringLiteral("B");
        slice.frequency = frequencyHz / 1.0e6;
        slice.mode = m_rx2SubMode;
        slice.filterLow = m_rx2SubFilterLow;
        slice.filterHigh = m_rx2SubFilterHigh;
        slice.agcMode = m_rx2SubAgcMode;
        slice.agcThreshold = m_rx2SubAgcThreshold;
        slice.step = m_tuningStepHz;
        slice.stepList = QStringLiteral("10,50,100,250,500,1000,2500,5000,10000");
        slice.rxAntennaList = QStringList{QStringLiteral("ANT1"), QStringLiteral("ANT2")};
        slice.rxAntenna = m_rxAntenna;
        slice.modeList = receiveModeNames();
        slice.active = false;
        slice.txSlice = false;
        slice.inUse = true;
        slice.anf = applySliceAutoNotch(3);
        applySliceSquelch(3, slice);
        applySliceAudioBand(3, slice);
        fillRepeaterState(3, slice);
        slice.nr = applySliceNoiseReduction(3);
        slice.nb = applySliceNoiseBlanker(3);
        slice.nbLevel = m_nbLevel[3];
        slice.nrLevel = m_nrLevel[3];
        emit sliceChanged(3, slice);
        RadioDelta radio;
        radio.slicesAvailable = (m_subSliceActive ? 0 : 1);
        emit radioChanged(radio);
        emit operatingStateChanged();
        return true;
    }
    if (!m_connected || m_subSliceActive || panId != QLatin1String(kPanId)
        || frequencyHz <= 0.0
        || std::abs(frequencyHz - m_panCenterHz) > kMaxDspShiftHz) {
        return false;
    }
    m_subSliceActive = true;
    publishRxRealtimeState();
    m_subFrequencyHz = frequencyHz;
    m_subMode = m_mode;
    m_subFilterLow = m_filterLow;
    m_subFilterHigh = m_filterHigh;
    m_subAgcThreshold = m_agcThreshold;
    m_subAgcMode = property("sunsdr.agcMode").toString();
    if (m_subAgcMode.isEmpty()) m_subAgcMode = QStringLiteral("med");
    m_subDsp.setShift(m_subFrequencyHz - m_panCenterHz);
    m_subDsp.setMode(dspMode(m_subMode));
    m_subDsp.setFilter(m_subFilterLow, m_subFilterHigh);
    applySunAgc(m_subDsp, m_subAgcMode == QLatin1String("off") ? 0
        : m_subAgcMode == QLatin1String("slow") ? 2
        : m_subAgcMode == QLatin1String("fast") ? 4 : 3, m_subAgcThreshold);
    SliceDelta slice;
    slice.panId = QString::fromLatin1(kPanId);
    slice.letter = QStringLiteral("B");
    slice.frequency = m_subFrequencyHz / 1.0e6;
    slice.mode = m_subMode;
    slice.filterLow = m_subFilterLow;
    slice.filterHigh = m_subFilterHigh;
    slice.agcMode = m_subAgcMode;
    slice.agcThreshold = m_subAgcThreshold;
    slice.step = m_tuningStepHz;
    slice.stepList = QStringLiteral("10,50,100,250,500,1000,2500,5000,10000");
    slice.rxAntennaList = QStringList{QStringLiteral("ANT1"), QStringLiteral("ANT2")};
    slice.rxAntenna = m_rxAntenna;
    slice.txAntennaList = QStringList{QStringLiteral("ANT1")};
    slice.txAntenna = QStringLiteral("ANT1");
    slice.modeList = receiveModeNames();
    slice.audioMute = m_sliceAudioMuted[2];
    slice.audioGain = 100.0 * m_sliceAudioGain[2];
    slice.audioPan = m_sliceAudioPan[2];
    slice.active = false;
    slice.txSlice = false;
    slice.inUse = true;
    slice.anf = applySliceAutoNotch(1);
    applySliceSquelch(1, slice);
    applySliceAudioBand(1, slice);
    fillRepeaterState(1, slice);
    slice.nr = applySliceNoiseReduction(1);
    slice.nb = applySliceNoiseBlanker(1);
    slice.nbLevel = m_nbLevel[1];
    slice.nrLevel = m_nrLevel[1];
    emit sliceChanged(1, slice);
    RadioDelta radio;
    radio.slicesAvailable = 0;
    emit radioChanged(radio);
    emit operatingStateChanged();
    return true;
}

bool SunSdrBackend::removeSlice(int sliceId)
{
    if (sliceId == 3 && m_rx2SubSliceActive) {
        if (m_txSliceId == 3) {
            m_txSliceId = 2;
            SliceDelta primaryTx;
            primaryTx.txSlice = true;
            emit sliceChanged(2, primaryTx);
        }
        if (m_activeSliceId == 3) {
            m_activeSliceId = 2;
            SliceDelta primary;
            primary.active = true;
            emit sliceChanged(2, primary);
        }
        m_rx2SubSliceActive = false;
        publishRxRealtimeState();
        m_sliceAudioPending[2].clear();
        m_sliceAudioPending[3].clear();
        emit sliceRemoved(3);
        RadioDelta radio;
        radio.slicesAvailable = (m_subSliceActive ? 0 : 1) + 1;
        emit radioChanged(radio);
        emit operatingStateChanged();
        return true;
    }
    if (sliceId != 1 || !m_subSliceActive) return false;
    if (m_txSliceId == 1) {
        m_txSliceId = 0;
        SliceDelta primaryTx;
        primaryTx.txSlice = true;
        emit sliceChanged(0, primaryTx);
    }
    m_subSliceActive = false;
    publishRxRealtimeState();
    if (m_activeSliceId == 1) {
        m_activeSliceId = 0;
        SliceDelta primary;
        primary.active = true;
        emit sliceChanged(0, primary);
    }
    m_sliceAudioPending[0].clear();
    m_sliceAudioPending[1].clear();
    emit sliceRemoved(1);
    RadioDelta radio;
    radio.slicesAvailable = 1;
    emit radioChanged(radio);
    emit operatingStateChanged();
    return true;
}

bool SunSdrBackend::createPanadapter()
{
    if (!m_connected || m_rx2Enabled || m_rx2TopologyActive
        || m_txSession.state() != TxSessionState::Rx) {
        return false;
    }
    if (!m_restoreRx2) {
        m_rx2FrequencyHz = m_frequencyHz;
        m_rx2Mode = m_mode;
        m_rx2FilterLow = m_filterLow;
        m_rx2FilterHigh = m_filterHigh;
        m_rx2AgcThreshold = m_agcThreshold;
        m_rx2AgcMode = QStringLiteral("med");
    }
    m_rx2PanCenterHz = m_rx2FrequencyHz;
    m_rx2ViewCenterHz = m_rx2FrequencyHz;
    publishRxRealtimeState();
    m_rx2TopologySteps = encodeRxTopology(
        true, m_frequencyHz, m_rx2FrequencyHz, m_currentBandIsVhf,
        m_rxAntenna == QLatin1String("ANT2"), m_externalPaEnabled);
    m_rx2TopologyTarget = true;
    m_rx2TopologyActive = true;
    m_rx2TopologyIndex = 0;
    m_rx2TopologyTimer->start(0);
    return true;
}

void SunSdrBackend::completeRx2Topology(bool enabled)
{
    if (!enabled) {
        if (m_rx2SubSliceActive) {
            m_rx2SubSliceActive = false;
            publishRxRealtimeState();
            emit sliceRemoved(3);
        }
        m_rx2Enabled = false;
        publishRxRealtimeState();
        if (m_txSliceId == 2 || m_txSliceId == 3) {
            m_txSliceId = 0;
            SliceDelta primaryTx;
            primaryTx.txSlice = true;
            emit sliceChanged(0, primaryTx);
        }
        if (m_activeSliceId == 2 || m_activeSliceId == 3) {
            m_activeSliceId = 0;
            SliceDelta primaryActive;
            primaryActive.active = true;
            emit sliceChanged(0, primaryActive);
        }
        m_sliceAudioPending[2].clear();
        m_sliceAudioPending[3].clear();
        m_rx2AudioBlocks.clear();
        emit sliceRemoved(2);
        emit panRemoved(QString::fromLatin1(kRx2PanId));
        emit operatingStateChanged();
        return;
    }
    m_rx2Dsp.setShift(m_rx2FrequencyHz - m_rx2PanCenterHz);
    syncNotchTuneFrequencies();
    m_rx2Dsp.setMode(dspMode(m_rx2Mode));
    m_rx2Dsp.setFilter(m_rx2FilterLow, m_rx2FilterHigh);
    applySunAgc(m_rx2Dsp, 3, m_rx2AgcThreshold);
    m_rx2Enabled = true;
    publishRxRealtimeState();

    MeterDef rx2Level;
    rx2Level.index = 4;
    rx2Level.source = QStringLiteral("SLC");
    rx2Level.sourceIndex = 2;
    rx2Level.name = QStringLiteral("LEVEL");
    rx2Level.unit = QStringLiteral("dBm");
    rx2Level.low = -140.0;
    rx2Level.high = 0.0;
    rx2Level.description = QStringLiteral(
        "RX2-A signal peak, WDSP calibrated for SunSDR2 DX");
    emit meterDefined(rx2Level);

    SliceDelta slice;
    slice.panId = QString::fromLatin1(kRx2PanId);
    slice.letter = QStringLiteral("A");
    slice.frequency = m_rx2FrequencyHz / 1.0e6;
    slice.mode = m_rx2Mode;
    slice.filterLow = m_rx2FilterLow;
    slice.filterHigh = m_rx2FilterHigh;
    slice.agcMode = m_rx2AgcMode;
    slice.agcThreshold = m_rx2AgcThreshold;
    slice.step = m_tuningStepHz;
    slice.stepList = QStringLiteral("10,50,100,250,500,1000,2500,5000,10000");
    slice.rxAntennaList = QStringList{QStringLiteral("ANT1"), QStringLiteral("ANT2")};
    slice.rxAntenna = m_rxAntenna;
    slice.modeList = receiveModeNames();
    slice.active = false;
    slice.txSlice = false;
    slice.inUse = true;
    slice.anf = applySliceAutoNotch(2);
    applySliceSquelch(2, slice);
    applySliceAudioBand(2, slice);
    fillRepeaterState(2, slice);
    slice.nr = applySliceNoiseReduction(2);
    slice.nb = applySliceNoiseBlanker(2);
    slice.nbLevel = m_nbLevel[2];
    slice.nrLevel = m_nrLevel[2];
    emit sliceChanged(2, slice);
    if (m_rx2SubSliceActive) {
        m_rx2SubDsp.setShift(m_rx2SubFrequencyHz - m_rx2PanCenterHz);
        m_rx2SubDsp.setMode(dspMode(m_rx2SubMode));
        m_rx2SubDsp.setFilter(m_rx2SubFilterLow, m_rx2SubFilterHigh);
        const int subAgc = m_rx2SubAgcMode == QLatin1String("off") ? 0
            : m_rx2SubAgcMode == QLatin1String("slow") ? 2
            : m_rx2SubAgcMode == QLatin1String("fast") ? 4 : 3;
        applySunAgc(m_rx2SubDsp, subAgc, m_rx2SubAgcThreshold);
        MeterDef rx2SubLevel = rx2Level;
        rx2SubLevel.index = 5;
        rx2SubLevel.sourceIndex = 3;
        rx2SubLevel.description = QStringLiteral(
            "RX2-B signal peak, WDSP calibrated for SunSDR2 DX");
        emit meterDefined(rx2SubLevel);
        SliceDelta subSlice;
        subSlice.panId = QString::fromLatin1(kRx2PanId);
        subSlice.letter = QStringLiteral("B");
        subSlice.frequency = m_rx2SubFrequencyHz / 1.0e6;
        subSlice.mode = m_rx2SubMode;
        subSlice.filterLow = m_rx2SubFilterLow;
        subSlice.filterHigh = m_rx2SubFilterHigh;
        subSlice.agcMode = m_rx2SubAgcMode;
        subSlice.agcThreshold = m_rx2SubAgcThreshold;
        subSlice.step = m_tuningStepHz;
        subSlice.stepList = QStringLiteral("10,50,100,250,500,1000,2500,5000,10000");
        subSlice.rxAntennaList = QStringList{QStringLiteral("ANT1"), QStringLiteral("ANT2")};
        subSlice.rxAntenna = m_rxAntenna;
        subSlice.modeList = receiveModeNames();
        subSlice.active = false;
        subSlice.txSlice = false;
        subSlice.inUse = true;
        subSlice.anf = applySliceAutoNotch(3);
        applySliceSquelch(3, subSlice);
        applySliceAudioBand(3, subSlice);
        fillRepeaterState(3, subSlice);
        subSlice.nr = applySliceNoiseReduction(3);
        subSlice.nb = applySliceNoiseBlanker(3);
        subSlice.nbLevel = m_nbLevel[3];
        subSlice.nrLevel = m_nrLevel[3];
        emit sliceChanged(3, subSlice);
    }
    RadioDelta radio;
    radio.slicesAvailable = (m_subSliceActive ? 0 : 1)
        + (m_rx2SubSliceActive ? 0 : 1);
    emit radioChanged(radio);
    emit panCenterBandwidthChanged(QString::fromLatin1(kRx2PanId),
                                   m_rx2ViewCenterHz / 1.0e6,
                                   m_displayBandwidthHz / 1.0e6);
    emit panBandwidthLimitsChanged(QString::fromLatin1(kRx2PanId),
                                   0.0390625, 0.3125);
    emit panRangeChanged(QString::fromLatin1(kRx2PanId), m_panMinDbm, m_panMaxDbm);
    emit operatingStateChanged();
}

void SunSdrBackend::handleRx2SliceAudio(int sliceId, const std::vector<float>& pcm)
{
    const std::lock_guard<std::recursive_mutex> lock(m_rxAudioStateMutex);
    emit sliceAudioFrameReady(sliceId, floatBytes(pcm));
    m_sliceAudioPending[static_cast<std::size_t>(sliceId)] = pcm;
    const bool rx2SubSliceActive =
        m_rtRx2SubSliceActive.load(std::memory_order_acquire);
    if (rx2SubSliceActive
        && (m_sliceAudioPending[2].empty() || m_sliceAudioPending[3].empty())) {
        return;
    }
    const std::size_t count = rx2SubSliceActive
        ? (std::min(m_sliceAudioPending[2].size(), m_sliceAudioPending[3].size())
           & ~std::size_t{1})
        : (m_sliceAudioPending[2].size() & ~std::size_t{1});
    std::vector<float> mixed(count, 0.0f);
    const int lastSource = rx2SubSliceActive ? 3 : 2;
    for (int source = 2; source <= lastSource; ++source) {
        if (m_sliceAudioMuted[static_cast<std::size_t>(source)]) continue;
        const float gain = m_sliceAudioGain[static_cast<std::size_t>(source)];
        const int pan = m_sliceAudioPan[static_cast<std::size_t>(source)];
        const float left = gain * (pan <= 50 ? 1.0f : (100 - pan) / 50.0f);
        const float right = gain * (pan >= 50 ? 1.0f : pan / 50.0f);
        const std::vector<float>& input = m_sliceAudioPending[static_cast<std::size_t>(source)];
        for (std::size_t i = 0; i + 1 < count; i += 2) {
            mixed[i] += input[i] * left;
            mixed[i + 1] += input[i + 1] * right;
        }
    }
    for (float& sample : mixed) sample = std::clamp(sample, -1.0f, 1.0f);
    constexpr std::size_t kMaxRx2AudioBlocks = 8;
    if (m_rx2AudioBlocks.size() >= kMaxRx2AudioBlocks) m_rx2AudioBlocks.pop_front();
    m_rx2AudioBlocks.push_back(std::move(mixed));
    m_sliceAudioPending[2].clear();
    m_sliceAudioPending[3].clear();
}

bool SunSdrBackend::removePanadapter(const QString& panId)
{
    if (!m_connected || !m_rx2Enabled || m_rx2TopologyActive
        || panId != QLatin1String(kRx2PanId)
        || m_txSession.state() != TxSessionState::Rx) {
        return false;
    }
    m_rx2TopologySteps = encodeRxTopology(
        false, m_frequencyHz, m_rx2FrequencyHz, m_currentBandIsVhf,
        m_rxAntenna == QLatin1String("ANT2"), m_externalPaEnabled);
    m_rx2TopologyTarget = false;
    m_rx2TopologyActive = true;
    m_rx2TopologyIndex = 0;
    m_rx2TopologyTimer->start(0);
    return true;
}

void SunSdrBackend::processRx2TopologyStep()
{
    if (!m_rx2TopologyActive) return;
    if (!m_connected || m_txSession.state() != TxSessionState::Rx) {
        m_rx2TopologyActive = false;
        m_rx2TopologySteps.clear();
        emit configurationWarning(QStringLiteral(
            "SunSDR RX2 topology transition was interrupted"));
        return;
    }
    if (m_rx2TopologyIndex >= m_rx2TopologySteps.size()) {
        const bool target = m_rx2TopologyTarget;
        m_rx2TopologyActive = false;
        m_rx2TopologySteps.clear();
        completeRx2Topology(target);
        return;
    }
    const RxTopologyStep& step = m_rx2TopologySteps[m_rx2TopologyIndex++];
    if (!m_control.sendEncodedUnacknowledged(step.datagram)) {
        m_rx2TopologyActive = false;
        m_rx2TopologySteps.clear();
        emit connectionError(QStringLiteral("SunSDR RX2 topology command failed"));
        return;
    }
    m_rx2TopologyTimer->start(qMax(0, step.delayMs));
}

void SunSdrBackend::handleSliceAudio(int sliceId, const std::vector<float>& demodulated)
{
    const std::lock_guard<std::recursive_mutex> lock(m_rxAudioStateMutex);
    // Digital voice decoded in the app replaces slice A's FM audio (the
    // buzz of the digital signal) while a call is on the air.
    const std::vector<float>* source = &demodulated;
    if (sliceId == 0) {
        if (const auto substitute = m_sliceAudioSubstitute.load(std::memory_order_acquire);
            substitute && *substitute) {
            m_substitutedAudio.assign(demodulated.begin(), demodulated.end());
            if ((*substitute)(m_substitutedAudio.data(), m_substitutedAudio.size() / 2,
                              kSliceAudioRateHz))
                source = &m_substitutedAudio;
        }
    }
    const std::vector<float>& pcm = *source;
    emit sliceAudioFrameReady(sliceId, floatBytes(pcm));
    if (!m_rtSubSliceActive.load(std::memory_order_acquire)) {
        m_audioMix.assign(pcm.size(), 0.0f);
        if (!m_sliceAudioMuted[0]) {
            const float left = m_sliceAudioGain[0]
                * (m_sliceAudioPan[0] <= 50 ? 1.0f
                                            : (100 - m_sliceAudioPan[0]) / 50.0f);
            const float right = m_sliceAudioGain[0]
                * (m_sliceAudioPan[0] >= 50 ? 1.0f : m_sliceAudioPan[0] / 50.0f);
            for (std::size_t i = 0; i + 1 < m_audioMix.size(); i += 2) {
                m_audioMix[i] = pcm[i] * left;
                m_audioMix[i + 1] = pcm[i + 1] * right;
            }
        }
        mixRx2Audio(m_audioMix);
        m_rxAudioFramesEmitted += m_audioMix.size() / 2;
        emit audioFrameReady(floatBytes(m_audioMix));
        return;
    }

    m_sliceAudioPending[static_cast<std::size_t>(sliceId)] = pcm;
    if (m_sliceAudioPending[0].empty() || m_sliceAudioPending[1].empty()) return;
    const std::size_t count = std::min(m_sliceAudioPending[0].size(),
                                       m_sliceAudioPending[1].size()) & ~std::size_t{1};
    m_audioMix.assign(count, 0.0f);
    for (int source = 0; source < 2; ++source) {
        if (m_sliceAudioMuted[static_cast<std::size_t>(source)]) continue;
        const float gain = m_sliceAudioGain[static_cast<std::size_t>(source)];
        const int pan = m_sliceAudioPan[static_cast<std::size_t>(source)];
        const float left = gain * (pan <= 50 ? 1.0f : (100 - pan) / 50.0f);
        const float right = gain * (pan >= 50 ? 1.0f : pan / 50.0f);
        const std::vector<float>& input = m_sliceAudioPending[static_cast<std::size_t>(source)];
        for (std::size_t i = 0; i + 1 < count; i += 2) {
            m_audioMix[i] += input[i] * left;
            m_audioMix[i + 1] += input[i + 1] * right;
        }
    }
    for (float& sample : m_audioMix) sample = std::clamp(sample, -1.0f, 1.0f);
    mixRx2Audio(m_audioMix);
    m_sliceAudioPending[0].clear();
    m_sliceAudioPending[1].clear();
    emit audioFrameReady(floatBytes(m_audioMix));
}

void SunSdrBackend::handleStreamTelemetry(const QByteArray& data)
{
    m_lastTelemetryClock.start();
    const auto bytes = std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(data.constData()),
        static_cast<std::size_t>(data.size()));
    if (const std::optional<HardwarePttTelemetry> ptt =
            decodeHardwarePttTelemetry(bytes)) {
        const bool active = ptt->rearPtt || ptt->micPtt;
        if (active != m_hardwarePttActive) {
            m_hardwarePttActive = active;
            m_txTuneActive = false;
            if (!m_txSession.requestHardwareCertificationIntent(
                    TxIntentSource::HardwarePtt, active, makeTxSessionPlan())) {
                emit connectionError(QString::fromStdString(m_txSession.lastError()));
            }
            TransmitDelta tx;
            tx.mox = active;
            emit transmitChanged(tx);
        }
        return;
    }
    const double meterFrequencyHz = txFrequencyHz();
    const bool vhf = meterFrequencyHz >= 60.0e6;
    const std::optional<PowerTelemetry> telemetry =
        decodePowerTelemetry(bytes, vhf);
    if (!telemetry) {
        return;
    }
    if (m_txAcct.rfRecording.load(std::memory_order_relaxed)) {
        const int slot = m_txAcct.rfCount.fetch_add(1, std::memory_order_relaxed);
        if (slot < TxAudioAccounting::kRfSlots) {
            m_txAcct.rfMs[slot].store(m_txAcct.nowMs(), std::memory_order_relaxed);
            m_txAcct.rfAdc[slot].store(static_cast<int>(telemetry->forwardAdc),
                                       std::memory_order_relaxed);
        }
    }
    if (m_txMeterClock.isValid() && m_txMeterClock.elapsed() < 100) {
        return;
    }
    m_txMeterClock.restart();
    // Evidence for the power meter: the raw counts the radio sent and the
    // legacy watts derived from them, once a second while keyed. When the
    // S-meter disagrees with an external wattmeter this line says whether
    // the radio's own coupler agrees with the meter or with the wattmeter.
    // The radio streams this frame on receive too (forward count ~11, zero
    // watts), so gate on measurable RF rather than filling the log at 1 Hz
    // all day.
    const double legacyWatts = forwardPowerWatts(telemetry->forwardAdc, meterFrequencyHz);
    if (legacyWatts >= 0.5
        && (!m_txTelemetryLogClock.isValid() || m_txTelemetryLogClock.elapsed() >= 1000)) {
        m_txTelemetryLogClock.restart();
        qCInfo(lcSunSdrTx).noquote()
            << QStringLiteral("power telemetry: bytes=%1 vhf=%2 fwdAdc=%3 revAdc=%4 "
                              "legacyWatts=%5 txHz=%6")
                   .arg(bytes.size()).arg(vhf ? 1 : 0)
                   .arg(telemetry->forwardAdc).arg(telemetry->reverseAdc)
                   .arg(legacyWatts, 0, 'f', 1)
                   .arg(meterFrequencyHz, 0, 'f', 0);
    }
    emit meterUpdate(QStringLiteral("TX:FWDADC"), telemetry->forwardAdc);
    emit meterUpdate(QStringLiteral("TX:REVADC"), telemetry->reverseAdc);
    emit meterUpdate(QStringLiteral("TX:FWDPWR"),
                     forwardPowerWatts(telemetry->forwardAdc, meterFrequencyHz));
    // ReverseAdc is retained as raw evidence only. It is not watts or SWR;
    // publishing either before coupler calibration would make the safety
    // meter confidently wrong.
}

void SunSdrBackend::mixRx2Audio(std::vector<float>& output)
{
    if (!m_rx2Enabled || m_rx2AudioBlocks.empty()) return;
    std::vector<float> input = std::move(m_rx2AudioBlocks.front());
    m_rx2AudioBlocks.pop_front();
    const std::size_t count = std::min(output.size(), input.size()) & ~std::size_t{1};
    for (std::size_t i = 0; i + 1 < count; i += 2) {
        output[i] = std::clamp(output[i] + input[i], -1.0f, 1.0f);
        output[i + 1] = std::clamp(output[i + 1] + input[i + 1], -1.0f, 1.0f);
    }
}

hl2::Hl2RxDsp* SunSdrBackend::sliceRxDsp(int sliceId)
{
    switch (sliceId) {
    case 0: return &m_dsp;
    case 1: return &m_subDsp;
    case 2: return &m_rx2Dsp;
    case 3: return &m_rx2SubDsp;
    default: return nullptr;
    }
}

bool SunSdrBackend::appliedAutoNotch(int sliceId) const
{
    const std::array<const hl2::Hl2RxDsp*, 4> channels{
        &m_dsp, &m_subDsp, &m_rx2Dsp, &m_rx2SubDsp};
    return sliceId >= 0 && sliceId < 4 && channels[sliceId]->autoNotchActive();
}

QString SunSdrBackend::sliceBandKey(int sliceId) const
{
    const std::array<double, 4> frequencies{
        m_frequencyHz, m_subFrequencyHz, m_rx2FrequencyHz, m_rx2SubFrequencyHz};
    // Reuse SunSDR's established per-band persistence keys, including GEN.
    return txBandKeyForHz(frequencies[sliceId]);
}

bool SunSdrBackend::applySliceAutoNotch(int sliceId)
{
    hl2::Hl2RxDsp* dsp = sliceRxDsp(sliceId);
    if (!dsp) {
        return false;
    }
    const bool requested = m_autoNotchBands[sliceId]
        .value(sliceBandKey(sliceId)).toBool(false);
    if (!dsp->setAutoNotch(requested)) {
        emit configurationWarning(QStringLiteral("SunSDR automatic notch could not be applied"));
    }
    return dsp->autoNotchActive();
}

bool SunSdrBackend::appliedNoiseReduction(int sliceId) const
{
    const std::array<const hl2::Hl2RxDsp*, 4> channels{
        &m_dsp, &m_subDsp, &m_rx2Dsp, &m_rx2SubDsp};
    return sliceId >= 0 && sliceId < 4 && channels[sliceId]->noiseReductionActive();
}

bool SunSdrBackend::applySliceNoiseReduction(int sliceId)
{
    hl2::Hl2RxDsp* dsp = sliceRxDsp(sliceId);
    if (!dsp) {
        return false;
    }
    if (!dsp->setNoiseReduction(m_nrOn[sliceId], m_nrLevel[sliceId])) {
        emit configurationWarning(QStringLiteral("SunSDR noise reduction could not be applied"));
    }
    return dsp->noiseReductionActive();
}

void SunSdrBackend::applyNoiseStagePreferences()
{
    for (int sliceId = 0; sliceId < 4; ++sliceId) {
        hl2::Hl2RxDsp* dsp = sliceRxDsp(sliceId);
        dsp->setNoiseStagesAfterAgc(m_noiseStagesAfterAgc);
        dsp->setNoiseReductionModel(m_nnrModel);
    }
}

void SunSdrBackend::setSliceNoiseReduction(int sliceId, bool on, int level)
{
    if (!m_connected || sliceId < 0 || sliceId > 3
        || (sliceId == 1 && !m_subSliceActive)
        || (sliceId == 2 && !m_rx2Enabled)
        || (sliceId == 3 && !m_rx2SubSliceActive)) {
        return;
    }
    hl2::Hl2RxDsp* dsp = sliceRxDsp(sliceId);
    if (dsp->setNoiseReduction(on, level)) {
        m_nrOn[sliceId] = on;
        m_nrLevel[sliceId] = qBound(0, level, 100);
        emit operatingStateChanged();
    }
    SliceDelta delta;
    delta.nr = dsp->noiseReductionActive();
    delta.nrLevel = m_nrLevel[sliceId];
    emit sliceChanged(sliceId, delta);
}

bool SunSdrBackend::appliedNoiseBlanker(int sliceId) const
{
    const std::array<const hl2::Hl2RxDsp*, 4> channels{
        &m_dsp, &m_subDsp, &m_rx2Dsp, &m_rx2SubDsp};
    return sliceId >= 0 && sliceId < 4 && channels[sliceId]->appliedNoiseBlankerEnabled();
}

bool SunSdrBackend::applySliceNoiseBlanker(int sliceId)
{
    hl2::Hl2RxDsp* dsp = sliceRxDsp(sliceId);
    if (!dsp) { return false; }
    dsp->setNoiseBlanker(m_nbOn[sliceId], m_nbLevel[sliceId]);
    return dsp->appliedNoiseBlankerEnabled();
}

void SunSdrBackend::setSliceNoiseBlanker(int sliceId, bool on, int level)
{
    if (!m_connected || sliceId < 0 || sliceId > 3
        || (sliceId == 1 && !m_subSliceActive)
        || (sliceId == 2 && !m_rx2Enabled)
        || (sliceId == 3 && !m_rx2SubSliceActive)) {
        return;
    }
    m_nbOn[sliceId] = on;
    m_nbLevel[sliceId] = qBound(0, level, 100);
    SliceDelta delta;
    delta.nb = applySliceNoiseBlanker(sliceId);
    delta.nbLevel = sliceRxDsp(sliceId)->appliedNoiseBlankerLevel();
    emit sliceChanged(sliceId, delta);
    emit operatingStateChanged();
}

void SunSdrBackend::setSliceAutoNotch(int sliceId, bool on)
{
    if (!m_connected || sliceId < 0 || sliceId > 3
        || (sliceId == 1 && !m_subSliceActive)
        || (sliceId == 2 && !m_rx2Enabled)
        || (sliceId == 3 && !m_rx2SubSliceActive)) {
        return;
    }
    hl2::Hl2RxDsp* dsp = sliceRxDsp(sliceId);
    // Unsupported modes must not let CAT/UI intents erase a voice preference
    // or enable a filter that could remove the wanted CW/data/stereo signal.
    if (WdspChannel::supportsAutoNotch(dsp->mode()) && dsp->setAutoNotch(on)) {
        m_autoNotchBands[sliceId].insert(sliceBandKey(sliceId), on);
        emit operatingStateChanged();
    }
    SliceDelta delta;
    delta.anf = dsp->autoNotchActive();
    emit sliceChanged(sliceId, delta);
}

bool SunSdrBackend::appliedSquelch(int sliceId) const
{
    const std::array<const hl2::Hl2RxDsp*, 4> channels{
        &m_dsp, &m_subDsp, &m_rx2Dsp, &m_rx2SubDsp};
    return sliceId >= 0 && sliceId < 4 && channels[sliceId]->squelchActive();
}

int SunSdrBackend::appliedSquelchLevel(int sliceId) const
{
    const std::array<const hl2::Hl2RxDsp*, 4> channels{
        &m_dsp, &m_subDsp, &m_rx2Dsp, &m_rx2SubDsp};
    return sliceId >= 0 && sliceId < 4 ? channels[sliceId]->squelchLevel() : 0;
}

bool SunSdrBackend::applySliceSquelch(int sliceId)
{
    hl2::Hl2RxDsp* dsp = sliceRxDsp(sliceId);
    if (!dsp) {
        return false;
    }
    // A band the operator never touched has the squelch OFF at the default
    // threshold, whatever the previous band was doing: the 2 m FM gate must
    // not follow the slice down to 40 m SSB.
    const QJsonObject band = m_squelchBands[sliceId].value(sliceBandKey(sliceId)).toObject();
    const bool on = band.value(QStringLiteral("on")).toBool(false);
    const int level = qBound(0, band.value(QStringLiteral("level")).toInt(20), 100);
    if (!dsp->setSquelch(on, level)) {
        emit configurationWarning(QStringLiteral("SunSDR squelch could not be applied"));
    }
    return dsp->squelchActive();
}

void SunSdrBackend::applySliceSquelch(int sliceId, SliceDelta& delta)
{
    delta.squelchOn = applySliceSquelch(sliceId);
    delta.squelchLevel = appliedSquelchLevel(sliceId);
}

void SunSdrBackend::setSliceSquelch(int sliceId, bool on, int level)
{
    if (!m_connected || sliceId < 0 || sliceId > 3
        || (sliceId == 1 && !m_subSliceActive)
        || (sliceId == 2 && !m_rx2Enabled)
        || (sliceId == 3 && !m_rx2SubSliceActive)) {
        return;
    }
    hl2::Hl2RxDsp* dsp = sliceRxDsp(sliceId);
    level = qBound(0, level, 100);
    if (dsp->setSquelch(on, level)) {
        // Remembered for THIS band only (Principle III: the client is this
        // radio's memory for the rxDsp domain). Other bands are untouched.
        m_squelchBands[sliceId].insert(sliceBandKey(sliceId), QJsonObject{
            {QStringLiteral("on"), on}, {QStringLiteral("level"), level}});
        emit operatingStateChanged();
    }
    SliceDelta delta;
    delta.squelchOn = dsp->squelchActive();
    delta.squelchLevel = dsp->squelchLevel();
    emit sliceChanged(sliceId, delta);
}

void SunSdrBackend::setSliceAudioMute(int sliceId, bool mute)
{
    const std::lock_guard<std::recursive_mutex> lock(m_rxAudioStateMutex);
    if (sliceId < 0 || sliceId > 3 || (sliceId == 1 && !m_subSliceActive)
        || (sliceId == 2 && !m_rx2Enabled) || (sliceId == 3 && !m_rx2SubSliceActive)) return;
    m_sliceAudioMuted[static_cast<std::size_t>(sliceId)] = mute;
    emit operatingStateChanged();
}

void SunSdrBackend::setSliceAudioGain(int sliceId, int gainPercent)
{
    const std::lock_guard<std::recursive_mutex> lock(m_rxAudioStateMutex);
    if (sliceId < 0 || sliceId > 3 || (sliceId == 1 && !m_subSliceActive)
        || (sliceId == 2 && !m_rx2Enabled) || (sliceId == 3 && !m_rx2SubSliceActive)) return;
    m_sliceAudioGain[static_cast<std::size_t>(sliceId)] =
        qBound(0, gainPercent, 100) / 100.0f;
    // Remembered for the band the slice is on, and only that band.
    m_audioBandKey[static_cast<std::size_t>(sliceId)] = sliceBandKey(sliceId);
    m_audioGainBands[static_cast<std::size_t>(sliceId)].insert(
        m_audioBandKey[static_cast<std::size_t>(sliceId)],
        qBound(0, gainPercent, 100) / 100.0);
    emit operatingStateChanged();
}

int SunSdrBackend::appliedAudioGainPercent(int sliceId) const
{
    const std::lock_guard<std::recursive_mutex> lock(m_rxAudioStateMutex);
    return sliceId >= 0 && sliceId < 4
        ? qRound(100.0 * m_sliceAudioGain[static_cast<std::size_t>(sliceId)]) : 0;
}

bool SunSdrBackend::applySliceAudioBand(int sliceId)
{
    if (sliceId < 0 || sliceId > 3) {
        return false;
    }
    const std::lock_guard<std::recursive_mutex> lock(m_rxAudioStateMutex);
    const auto index = static_cast<std::size_t>(sliceId);
    const QString key = sliceBandKey(sliceId);
    if (key == m_audioBandKey[index]) {
        return false;
    }
    // The band being left keeps the level it was left at.
    if (!m_audioBandKey[index].isEmpty()) {
        m_audioGainBands[index].insert(m_audioBandKey[index],
                                       qRound(100.0 * m_sliceAudioGain[index]) / 100.0);
    }
    m_audioBandKey[index] = key;
    // The band being entered recalls its own level. One never visited has
    // none: the slice keeps the level it arrived with, and that becomes the
    // band's level until the operator moves the slider there.
    const QJsonValue remembered = m_audioGainBands[index].value(key);
    if (remembered.isDouble()) {
        m_sliceAudioGain[index] =
            static_cast<float>(qBound(0.0, remembered.toDouble(), 1.0));
    }
    return true;
}

void SunSdrBackend::applySliceAudioBand(int sliceId, SliceDelta& delta)
{
    if (applySliceAudioBand(sliceId)) {
        delta.audioGain = static_cast<double>(appliedAudioGainPercent(sliceId));
    }
}

void SunSdrBackend::setSliceAudioPan(int sliceId, int panPercent)
{
    const std::lock_guard<std::recursive_mutex> lock(m_rxAudioStateMutex);
    if (sliceId < 0 || sliceId > 3 || (sliceId == 1 && !m_subSliceActive)
        || (sliceId == 2 && !m_rx2Enabled) || (sliceId == 3 && !m_rx2SubSliceActive)) return;
    m_sliceAudioPan[static_cast<std::size_t>(sliceId)] = qBound(0, panPercent, 100);
    emit operatingStateChanged();
}

void SunSdrBackend::setActiveSlice(int sliceId)
{
    if (sliceId < 0 || sliceId > 3 || (sliceId == 1 && !m_subSliceActive)
        || (sliceId == 2 && !m_rx2Enabled) || (sliceId == 3 && !m_rx2SubSliceActive)) return;
    const int previous = m_activeSliceId;
    m_activeSliceId = sliceId;
    SliceDelta oldDelta;
    oldDelta.active = previous == sliceId;
    emit sliceChanged(previous, oldDelta);
    if (previous != sliceId) {
        SliceDelta newDelta;
        newDelta.active = true;
        emit sliceChanged(sliceId, newDelta);
    }
}

void SunSdrBackend::setTxSlice(int sliceId)
{
    if (sliceId < 0 || sliceId > 3 || (sliceId == 1 && !m_subSliceActive)
        || (sliceId == 2 && !m_rx2Enabled) || (sliceId == 3 && !m_rx2SubSliceActive)) return;
    if (m_txSession.state() != TxSessionState::Rx) {
        emit configurationWarning(QStringLiteral(
            "Cannot move the TX slice while transmitting"));
        SliceDelta unchanged;
        unchanged.txSlice = true;
        emit sliceChanged(m_txSliceId, unchanged);
        return;
    }
    const int previous = m_txSliceId;
    m_txSliceId = sliceId;
    SliceDelta oldDelta;
    oldDelta.txSlice = previous == sliceId;
    emit sliceChanged(previous, oldDelta);
    if (previous != sliceId) {
        SliceDelta newDelta;
        newDelta.txSlice = true;
        emit sliceChanged(sliceId, newDelta);
    }
}

double SunSdrBackend::txFrequencyHz() const noexcept
{
    return txReceiveFrequencyHz() + repeaterTxShiftHz(m_txSliceId);
}

double SunSdrBackend::sliceRxFrequencyHz(int sliceId) const noexcept
{
    if (sliceId == 3 && m_rx2SubSliceActive) return m_rx2SubFrequencyHz;
    if (sliceId == 2 && m_rx2Enabled) return m_rx2FrequencyHz;
    return sliceId == 1 && m_subSliceActive ? m_subFrequencyHz : m_frequencyHz;
}

QString SunSdrBackend::repeaterKey(int sliceId) const
{
    return QString::number(std::llround(sliceRxFrequencyHz(sliceId) / 1000.0));
}

SunSdrBackend::RepeaterState SunSdrBackend::repeaterFor(int sliceId) const
{
    RepeaterState r;
    const QJsonObject o = m_repeaterMemory.value(repeaterKey(sliceId)).toObject();
    if (o.isEmpty()) return r;
    const QString dir = o.value(QStringLiteral("dir")).toString();
    if (dir == QLatin1String("up") || dir == QLatin1String("down")) r.direction = dir;
    r.offsetHz = qBound(0.0, o.value(QStringLiteral("offsetHz")).toDouble(0.0), 10'000'000.0);
    r.toneOn = o.value(QStringLiteral("toneOn")).toBool(false);
    const double tone = o.value(QStringLiteral("toneHz")).toDouble(100.0);
    r.toneHz = tone >= 60.0 && tone <= 260.0 ? tone : 100.0;
    return r;
}

void SunSdrBackend::storeRepeater(int sliceId, const RepeaterState& r)
{
    const QString key = repeaterKey(sliceId);
    const bool isDefault = r.direction == QLatin1String("simplex") && r.offsetHz <= 0.0
        && !r.toneOn;
    if (isDefault) {
        m_repeaterMemory.remove(key);
    } else if (m_repeaterMemory.contains(key) || m_repeaterMemory.size() < 500) {
        m_repeaterMemory.insert(key, QJsonObject{
            {QStringLiteral("dir"), r.direction},
            {QStringLiteral("offsetHz"), r.offsetHz},
            {QStringLiteral("toneOn"), r.toneOn},
            {QStringLiteral("toneHz"), r.toneHz}});
    }
    if (sliceId == m_txSliceId) applyTxCtcss();
    emitRepeaterState(sliceId);
    emit operatingStateChanged();
}

bool SunSdrBackend::setSliceAudioSubstitute(int sliceId, SliceAudioSubstitute substitute)
{
    if (sliceId != 0)
        return false;
    if (substitute)
        m_sliceAudioSubstitute.store(
            std::make_shared<const SliceAudioSubstitute>(std::move(substitute)),
            std::memory_order_release);
    else
        m_sliceAudioSubstitute.store(nullptr, std::memory_order_release);
    return true;
}

bool SunSdrBackend::setSliceIqTap(int sliceId, SliceIqTap tap){
    // Slice A only for now: it owns the main receiver's IQ and shift.
    if (sliceId != 0)
        return false;
    if (tap)
        m_sliceIqTap.store(std::make_shared<const SliceIqTap>(std::move(tap)),
                           std::memory_order_release);
    else
        m_sliceIqTap.store(nullptr, std::memory_order_release);
    return true;
}

double SunSdrBackend::repeaterTxShiftHz(int sliceId) const noexcept
{
    if (sliceId < 0 || sliceId > 3) return 0.0;
    const QString mode = txMode().trimmed().toUpper();
    if (mode != QLatin1String("FM") && mode != QLatin1String("NFM")) return 0.0;
    const RepeaterState r = repeaterFor(sliceId);
    if (r.direction == QLatin1String("up")) return r.offsetHz;
    if (r.direction == QLatin1String("down")) return -r.offsetHz;
    return 0.0;
}

void SunSdrBackend::emitRepeaterState(int sliceId)
{
    SliceDelta d;
    fillRepeaterState(sliceId, d);
    emit sliceChanged(sliceId, d);
}

void SunSdrBackend::fillRepeaterState(int sliceId, SliceDelta& d) const
{
    const RepeaterState r = repeaterFor(sliceId);
    d.repeaterOffsetDir = r.direction;
    d.fmRepeaterOffsetFreq = r.offsetHz / 1.0e6;
    d.txOffsetFreq = r.direction == QLatin1String("up") ? r.offsetHz / 1.0e6
        : r.direction == QLatin1String("down") ? -r.offsetHz / 1.0e6 : 0.0;
    d.fmToneMode = r.toneOn ? QStringLiteral("ctcss_tx") : QStringLiteral("off");
    d.fmToneValue = r.toneHz;
    d.locked = m_sliceLocked[static_cast<std::size_t>(std::clamp(sliceId, 0, 3))];
}

void SunSdrBackend::applyTxCtcss()
{
    if (m_txSliceId < 0 || m_txSliceId > 3) return;
    const RepeaterState r = repeaterFor(m_txSliceId);
    if (!m_txDsp.setCtcss(r.toneOn, r.toneHz) && m_txDsp.configured()) {
        qCWarning(lcSunSdrTx) << "TX CTCSS not applied" << r.toneOn << r.toneHz;
    }
}

void SunSdrBackend::setSliceFmToneMode(int sliceId, const QString& mode)
{
    if (sliceId < 0 || sliceId > 3) return;
    const QString m = mode.trimmed().toLower();
    if (m != QLatin1String("off") && m != QLatin1String("ctcss_tx")) {
        qCWarning(lcSunSdrTx) << "refusing unsupported FM tone mode" << mode;
        return;
    }
    RepeaterState r = repeaterFor(sliceId);
    r.toneOn = m == QLatin1String("ctcss_tx");
    qCInfo(lcSunSdrTx) << "FM repeater:" << repeaterKey(sliceId) << "kHz tone" << m;
    storeRepeater(sliceId, r);
}

void SunSdrBackend::setSliceFmToneValue(int sliceId, double hz)
{
    if (sliceId < 0 || sliceId > 3) return;
    if (!std::isfinite(hz) || hz < 60.0 || hz > 260.0) {
        qCWarning(lcSunSdrTx) << "refusing invalid CTCSS tone" << hz;
        return;
    }
    RepeaterState r = repeaterFor(sliceId);
    r.toneHz = hz;
    qCInfo(lcSunSdrTx) << "FM repeater:" << repeaterKey(sliceId) << "kHz tone" << hz << "Hz";
    storeRepeater(sliceId, r);
}

void SunSdrBackend::setSliceRepeaterOffsetDir(int sliceId, const QString& direction)
{
    if (sliceId < 0 || sliceId > 3) return;
    const QString d = direction.trimmed().toLower();
    if (d != QLatin1String("up") && d != QLatin1String("down")
        && d != QLatin1String("simplex")) {
        qCWarning(lcSunSdrTx) << "refusing invalid repeater offset direction" << direction;
        return;
    }
    RepeaterState rep = repeaterFor(sliceId);
    rep.direction = d;
    if (d != QLatin1String("simplex") && rep.offsetHz <= 0.0) {
        // Choosing a direction with no offset entered means the band's
        // standard split, as every FM rig does; 0 Hz would be simplex.
        const double rxHz = sliceRxFrequencyHz(sliceId);
        if (rxHz >= 28'000'000.0 && rxHz < 30'000'000.0) rep.offsetHz = 100'000.0;
        else if (rxHz >= 50'000'000.0 && rxHz < 54'000'000.0) rep.offsetHz = 1'000'000.0;
        else if (rxHz >= 144'000'000.0 && rxHz < 148'000'000.0) rep.offsetHz = 600'000.0;
        else if (rxHz >= 222'000'000.0 && rxHz < 225'000'000.0) rep.offsetHz = 1'600'000.0;
        else if (rxHz >= 420'000'000.0 && rxHz < 450'000'000.0) rep.offsetHz = 5'000'000.0;
    }
    qCInfo(lcSunSdrTx) << "FM repeater:" << repeaterKey(sliceId) << "kHz offset" << d
                       << rep.offsetHz << "Hz";
    storeRepeater(sliceId, rep);
}

void SunSdrBackend::setSliceFmRepeaterOffset(int sliceId, double hz)
{
    if (sliceId < 0 || sliceId > 3) return;
    if (!std::isfinite(hz) || hz < 0.0 || hz > 10'000'000.0) {
        qCWarning(lcSunSdrTx) << "refusing invalid repeater offset" << hz;
        return;
    }
    RepeaterState r = repeaterFor(sliceId);
    r.offsetHz = std::round(hz);
    qCInfo(lcSunSdrTx) << "FM repeater:" << repeaterKey(sliceId) << "kHz offset"
                       << r.direction << r.offsetHz << "Hz";
    storeRepeater(sliceId, r);
}

double SunSdrBackend::txReceiveFrequencyHz() const noexcept
{
    if (m_txSliceId == 3 && m_rx2SubSliceActive) return m_rx2SubFrequencyHz;
    if (m_txSliceId == 2 && m_rx2Enabled) return m_rx2FrequencyHz;
    return m_txSliceId == 1 && m_subSliceActive ? m_subFrequencyHz : m_frequencyHz;
}

const QString& SunSdrBackend::txMode() const noexcept
{
    if (m_txSliceId == 3 && m_rx2SubSliceActive) return m_rx2SubMode;
    if (m_txSliceId == 2 && m_rx2Enabled) return m_rx2Mode;
    return m_txSliceId == 1 && m_subSliceActive ? m_subMode : m_mode;
}

void SunSdrBackend::tune(double hz)
{
    captureTxBandState();
    const bool targetIsVhf = hz >= 62'000'000.0;
    m_frequencyHz = hz;
    if (targetIsVhf != m_currentBandIsVhf) {
        m_currentBandIsVhf = targetIsVhf;
        if (!switchRxBandPath(targetIsVhf)) {
            m_currentBandIsVhf = !targetIsVhf;
            return;
        }
    }
    const QString txBandKey = txBandKeyForHz(hz);
    if (txBandKey != m_txBandKey) {
        m_txBandKey = txBandKey;
        restoreTxBandState(m_txBandKey);
        m_autoAtt.setBand(txBandKey);
        if (3 - m_autoAtt.targetLevel() != m_frontEndState) {
            applyFrontEndLevel(m_autoAtt.targetLevel());
        }
        TransmitDelta tx;
        tx.rfPower = m_txDrivePercent;
        tx.tunePower = m_txTunePercent;
        tx.externalPaEnabled = m_externalPaEnabled;
        tx.txCfirEnabled = m_txCfirEnabled;
        tx.txFilterLow = m_txFilterLowHz;
        tx.txFilterHigh = m_txFilterHighHz;
        tx.micSelection = QStringLiteral("PC");
        tx.micLevel = m_txMicGain;
        tx.sbMonitor = m_txMonitorEnabled;
        tx.monGainSb = m_txMonitorLevel;
        tx.speechProcEnable = m_txProcessorEnabled;
        tx.speechProcLevel = m_txProcessorLevel;
        tx.voxEnable = m_voxEnable;
        tx.voxLevel = m_voxLevel;
        tx.voxDelay = m_voxDelay;
        tx.amCarrierLevel = m_amCarrierLevel;
        tx.micAcc = m_micAcc;
        emit transmitChanged(tx);
    }
    // The panafall retains the full native 312.5 kHz capture, while WDSP sees
    // the inner 192 kHz after resampling. Recenter before the selected filter
    // can cross that DSP edge; this is the full-view edge-follow path.
    const double usableHz = kMaxDspShiftHz;
    const double desiredCenter = m_subSliceActive
        ? (hz + m_subFrequencyHz) * 0.5 : hz;
    const bool centerInvalid = m_panCenterHz <= 0.0;
    const bool centerMoved = centerInvalid
        || std::abs(hz - m_panCenterHz) > usableHz
        || (m_subSliceActive
            && std::abs(m_subFrequencyHz - m_panCenterHz) > usableHz);
    if (m_subSliceActive
        && std::abs(hz - m_subFrequencyHz) > usableHz * 2.0) {
        emit configurationWarning(QStringLiteral(
            "RX1-A and RX1-B must fit inside the shared 192 kHz DSP window"));
        SliceDelta unchanged;
        unchanged.frequency = m_frequencyHz / 1.0e6;
        emit sliceChanged(0, unchanged);
        return;
    }
    if (centerMoved && !tuneHardwareCenter(desiredCenter))
        return;

    // True CPAN: the radio remains on the current COMP/IQ centre while WDSP
    // selects the receiver inside that 312.5 kHz window. The shift convention
    // is the same as the shared HL2 DSP chain: slice minus hardware centre.
    m_dsp.setShift(m_frequencyHz - m_panCenterHz);
    if (m_subSliceActive)
        m_subDsp.setShift(m_subFrequencyHz - m_panCenterHz);
    SliceDelta delta;
    delta.frequency = hz / 1.0e6;
    delta.anf = applySliceAutoNotch(0);
    applySliceSquelch(0, delta);
    applySliceAudioBand(0, delta);
    fillRepeaterState(0, delta);
    emit sliceChanged(0, delta);
    if (centerMoved) {
        m_viewCenterHz = m_panCenterHz;
        publishRxRealtimeState();
        emit panCenterBandwidthChanged(QString::fromLatin1(kPanId),
                                       m_viewCenterHz / 1.0e6,
                                       m_displayBandwidthHz / 1.0e6);
    }
    emit operatingStateChanged();
}

bool SunSdrBackend::tuneHardwareCenter(double hz)
{
    // COMP[0] is the physical IQ/display center. PRIMARY is the analog LO and
    // is offset only to move its spur away from narrowband RX. Broadcast FM is
    // the exception: its wide channel uses no offset.
    const double primaryHz = (hz >= 80'000'000.0 && hz <= 108'000'000.0)
        ? hz : hz - kPrimaryOffsetHz;
    const auto primary = encodeFrequency(primaryHz);
    const auto companion = encodeFrequency(hz);
    // The physical DX applies the ordered 0x09/0x08 RX tuning pair but does
    // not reliably return a matching command reply, so these are treated as
    // writes, not transactions. Requiring
    // an acknowledgement here falsely reports a healthy IQ session as failed
    // and retransmits frequency changes that can repeatedly switch RF relays.
    if (!m_control.sendUnacknowledged(Command::PrimaryFrequency, 0, primary)
        || !m_control.sendUnacknowledged(Command::CompanionFrequency, 0, companion)) {
        emit connectionError(QStringLiteral("SunSDR tuning command could not be sent"));
        return false;
    }
    m_panCenterHz = hz;
    if (m_viewCenterHz <= 0.0) m_viewCenterHz = hz;
    publishRxRealtimeState();
    syncNotchTuneFrequencies();
    return true;
}

ConfigProfile SunSdrBackend::rxConfigProfile() const noexcept
{
    if (m_frequencyHz >= 80'000'000.0 && m_frequencyHz <= 108'000'000.0) {
        return ConfigProfile::BroadcastFm;
    }
    if (m_currentBandIsVhf
        && (m_mode == QLatin1String("FM") || m_mode == QLatin1String("NFM"))) {
        return ConfigProfile::NarrowFm;
    }
    return ConfigProfile::Wide;
}

bool SunSdrBackend::switchRxBandPath(bool toVhf)
{
    // Crossing the 61.44 MHz ADC Nyquist boundary requires this exact ordered
    // prelude before 0x09/0x08 tuning.
    const std::array<std::uint8_t, 4> zero{};
    const std::array<std::uint8_t, 4> a1Selector{1, 0, 0, 0};
    const std::array<std::uint8_t, 12> xport{
        0, 0, 0, 0,
        static_cast<std::uint8_t>(toVhf ? 0x8c : 0x84),
        static_cast<std::uint8_t>(toVhf ? 0x86 : 0xd7),
        static_cast<std::uint8_t>(toVhf ? 0x47 : 0x17),
        0, 0, 0, 0, 0};
    const TxCommandDatagram config = encodeConfigBlock(true, rxConfigProfile());
    const auto sendStep = [this](Command command,
                                 std::span<const std::uint8_t> payload) {
        if (!m_control.sendUnacknowledged(command, 0, payload)) {
            return false;
        }
        QThread::msleep(1);
        return true;
    };
    if (!sendStep(Command::AntennaPreamble, zero)
        || !sendStep(Command::RxAntenna, a1Selector)
        || !sendStep(Command::StreamXport, xport)
        || !sendStep(Command::Keepalive, zero)
        || !m_control.sendEncodedUnacknowledged(config.bytes)
        || !sendStep(Command::Keepalive, zero)) {
        emit connectionError(QStringLiteral("SunSDR RF band-path transition failed"));
        return false;
    }
    return true;
}

void SunSdrBackend::setSliceMode(int sliceId, const QString& mode)
{
    const QString normalized = mode.trimmed().toUpper();
    if (!receiveModeNames().contains(normalized)) {
        emit configurationWarning(QStringLiteral("Unsupported SunSDR receive mode: %1")
                                  .arg(mode));
        return;
    }
    if (sliceId == 3 && m_rx2SubSliceActive) {
        m_rx2SubMode = normalized;
        std::tie(m_rx2SubFilterLow, m_rx2SubFilterHigh) =
            defaultPassbandForMode(m_rx2SubMode);
        m_rx2SubDsp.setMode(dspMode(m_rx2SubMode));
        m_rx2SubDsp.setFilter(m_rx2SubFilterLow, m_rx2SubFilterHigh);
        SliceDelta delta;
        delta.mode = m_rx2SubMode;
        delta.filterLow = m_rx2SubFilterLow;
        delta.filterHigh = m_rx2SubFilterHigh;
        delta.anf = applySliceAutoNotch(3);
        applySliceSquelch(3, delta);
        applySliceAudioBand(3, delta);
        fillRepeaterState(3, delta);
        emit sliceChanged(3, delta);
        emit operatingStateChanged();
        return;
    }
    if (sliceId == 2 && m_rx2Enabled) {
        m_rx2Mode = normalized;
        std::tie(m_rx2FilterLow, m_rx2FilterHigh) = defaultPassbandForMode(m_rx2Mode);
        m_rx2Dsp.setMode(dspMode(m_rx2Mode));
        m_rx2Dsp.setFilter(m_rx2FilterLow, m_rx2FilterHigh);
        SliceDelta delta;
        delta.mode = m_rx2Mode;
        delta.filterLow = m_rx2FilterLow;
        delta.filterHigh = m_rx2FilterHigh;
        delta.anf = applySliceAutoNotch(2);
        applySliceSquelch(2, delta);
        applySliceAudioBand(2, delta);
        fillRepeaterState(2, delta);
        emit sliceChanged(2, delta);
        emit operatingStateChanged();
        return;
    }
    if (sliceId == 1 && m_subSliceActive) {
        m_subMode = normalized;
        std::tie(m_subFilterLow, m_subFilterHigh) = defaultPassbandForMode(m_subMode);
        m_subDsp.setMode(dspMode(m_subMode));
        m_subDsp.setFilter(m_subFilterLow, m_subFilterHigh);
        SliceDelta delta;
        delta.mode = m_subMode;
        delta.filterLow = m_subFilterLow;
        delta.filterHigh = m_subFilterHigh;
        delta.anf = applySliceAutoNotch(1);
        applySliceSquelch(1, delta);
        applySliceAudioBand(1, delta);
        fillRepeaterState(1, delta);
        emit sliceChanged(1, delta);
        emit operatingStateChanged();
        return;
    }
    if (sliceId != 0) return;
    const ConfigProfile oldProfile = rxConfigProfile();
    m_mode = normalized;
    // Each mode family owns its filter geometry. Reusing the preceding mode's
    // edges made LSB retain AM's symmetric passband and vice versa. A later
    // filter-button/drag edit still applies normally until the next mode change.
    std::tie(m_filterLow, m_filterHigh) = defaultPassbandForMode(m_mode);
    const quint64 generation = ++m_modeGeneration;
    applyMode(generation, 20);
    m_dsp.setFilter(m_filterLow, m_filterHigh);
    if (m_connected && m_txSession.state() == TxSessionState::Rx
        && rxConfigProfile() != oldProfile) {
        const TxCommandDatagram config = encodeConfigBlock(true, rxConfigProfile());
        if (!m_control.sendEncodedUnacknowledged(config.bytes)) {
            emit configurationWarning(QStringLiteral(
                "SunSDR VHF receive filter profile could not be applied"));
        }
    }
    SliceDelta delta;
    delta.mode = m_mode;
    delta.filterLow = m_filterLow;
    delta.filterHigh = m_filterHigh;
    delta.anf = applySliceAutoNotch(0);
    applySliceSquelch(0, delta);
    applySliceAudioBand(0, delta);
    fillRepeaterState(0, delta);
    emit sliceChanged(0, delta);
    emit operatingStateChanged();
}

void SunSdrBackend::applyMode(quint64 generation, int attemptsRemaining)
{
    if (generation != m_modeGeneration)
        return;
    if (m_dsp.setMode(dspMode(m_mode)))
        return;
    if (attemptsRemaining <= 1) {
        emit configurationWarning(QStringLiteral(
            "SunSDR receive DSP could not apply mode %1 while IQ processing was busy")
            .arg(m_mode));
        return;
    }
    QTimer::singleShot(5, this, [this, generation, attemptsRemaining]() {
        applyMode(generation, attemptsRemaining - 1);
    });
}

void SunSdrBackend::setSliceFilter(int sliceId, int lowHz, int highHz)
{
    if (lowHz >= highHz) return;
    if (sliceId == 3 && m_rx2SubSliceActive) {
        m_rx2SubFilterLow = lowHz;
        m_rx2SubFilterHigh = highHz;
        m_rx2SubDsp.setFilter(lowHz, highHz);
        SliceDelta delta;
        delta.filterLow = lowHz;
        delta.filterHigh = highHz;
        emit sliceChanged(3, delta);
        emit operatingStateChanged();
        return;
    }
    if (sliceId == 2 && m_rx2Enabled) {
        m_rx2FilterLow = lowHz;
        m_rx2FilterHigh = highHz;
        m_rx2Dsp.setFilter(lowHz, highHz);
        SliceDelta delta;
        delta.filterLow = lowHz;
        delta.filterHigh = highHz;
        emit sliceChanged(2, delta);
        emit operatingStateChanged();
        return;
    }
    if (sliceId == 1 && m_subSliceActive) {
        m_subFilterLow = lowHz;
        m_subFilterHigh = highHz;
        m_subDsp.setFilter(lowHz, highHz);
        SliceDelta delta;
        delta.filterLow = lowHz;
        delta.filterHigh = highHz;
        emit sliceChanged(1, delta);
        emit operatingStateChanged();
        return;
    }
    if (sliceId != 0) return;
    m_filterLow = lowHz;
    m_filterHigh = highHz;
    m_dsp.setFilter(lowHz, highHz);
    SliceDelta delta;
    delta.filterLow = lowHz;
    delta.filterHigh = highHz;
    emit sliceChanged(0, delta);
    emit operatingStateChanged();
}

void SunSdrBackend::setSliceAgc(int sliceId, const QString& mode, int thresholdDb)
{
    const QString normalized = mode.toLower();
    const int wdspMode = normalized == QLatin1String("off") ? 0
        : normalized == QLatin1String("slow") ? 2
        : normalized == QLatin1String("fast") ? 4 : 3;
    if (sliceId == 3 && m_rx2SubSliceActive) {
        m_rx2SubAgcThreshold = qBound(-140, thresholdDb, -20);
        m_rx2SubAgcMode = normalized;
        applySunAgc(m_rx2SubDsp, wdspMode, m_rx2SubAgcThreshold);
        SliceDelta delta;
        delta.agcMode = m_rx2SubAgcMode;
        delta.agcThreshold = m_rx2SubAgcThreshold;
        if (wdspMode != 0) {
            delta.agcThresholdGuideDbm = m_rx2SubDsp.agcThresholdReadbackDb();
            delta.agcHangGuideDbm = m_rx2SubDsp.agcHangReadbackDb();
        }
        emit sliceChanged(3, delta);
        emit operatingStateChanged();
        return;
    }
    if (sliceId == 2 && m_rx2Enabled) {
        m_rx2AgcThreshold = qBound(-140, thresholdDb, -20);
        m_rx2AgcMode = normalized;
        applySunAgc(m_rx2Dsp, wdspMode, m_rx2AgcThreshold);
        SliceDelta delta;
        delta.agcMode = m_rx2AgcMode;
        delta.agcThreshold = m_rx2AgcThreshold;
        if (wdspMode != 0) {
            delta.agcThresholdGuideDbm = m_rx2Dsp.agcThresholdReadbackDb();
            delta.agcHangGuideDbm = m_rx2Dsp.agcHangReadbackDb();
        }
        emit sliceChanged(2, delta);
        emit operatingStateChanged();
        return;
    }
    if (sliceId == 1 && m_subSliceActive) {
        m_subAgcThreshold = qBound(-140, thresholdDb, -20);
        m_subAgcMode = normalized;
        applySunAgc(m_subDsp, wdspMode, m_subAgcThreshold);
        SliceDelta delta;
        delta.agcMode = normalized;
        delta.agcThreshold = m_subAgcThreshold;
        if (wdspMode != 0) {
            delta.agcThresholdGuideDbm = m_subDsp.agcThresholdReadbackDb();
            delta.agcHangGuideDbm = m_subDsp.agcHangReadbackDb();
        }
        emit sliceChanged(1, delta);
        emit operatingStateChanged();
        return;
    }
    if (sliceId != 0) return;
    m_agcThreshold = qBound(-140, thresholdDb, -20);
    setProperty("sunsdr.agcMode", normalized);
    applySunAgc(m_dsp, wdspMode, m_agcThreshold);
    SliceDelta delta;
    delta.agcMode = normalized;
    delta.agcThreshold = m_agcThreshold;
    if (wdspMode != 0) {
        delta.agcThresholdGuideDbm = m_dsp.agcThresholdReadbackDb();
        delta.agcHangGuideDbm = m_dsp.agcHangReadbackDb();
    }
    emit sliceChanged(0, delta);
    emit operatingStateChanged();
}

void SunSdrBackend::setPanCenter(const QString& panId, double hz, PanCenterIntent intent)
{
    if (panId == QLatin1String(kRx2PanId) && m_rx2Enabled) {
        if (intent == PanCenterIntent::Drag) {
            if (!m_control.sendEncodedUnacknowledged(encodeRx2Frequency(hz))) {
                emit configurationWarning(QStringLiteral("SunSDR RX2 CPAN move failed"));
                return;
            }
            m_rx2PanCenterHz = hz;
            m_rx2ViewCenterHz = hz;
            publishRxRealtimeState();
            m_rx2Dsp.setShift(m_rx2FrequencyHz - m_rx2PanCenterHz);
            if (m_rx2SubSliceActive) {
                m_rx2SubDsp.setShift(m_rx2SubFrequencyHz - m_rx2PanCenterHz);
            }
        } else {
            const double maxOffset = std::max(0.0,
                (static_cast<double>(kNativeSampleRate) - m_displayBandwidthHz) * 0.5);
            m_rx2ViewCenterHz = qBound(m_rx2PanCenterHz - maxOffset, hz,
                                       m_rx2PanCenterHz + maxOffset);
            publishRxRealtimeState();
        }
        emit panCenterBandwidthChanged(QString::fromLatin1(kRx2PanId),
                                       m_rx2ViewCenterHz / 1.0e6,
                                       m_displayBandwidthHz / 1.0e6);
        return;
    }
    if (panId != QLatin1String(kPanId)) return;
    if (intent == PanCenterIntent::Drag) {
        if (!tuneHardwareCenter(hz)) return;
        m_viewCenterHz = m_panCenterHz;
        publishRxRealtimeState();
        m_dsp.setShift(m_frequencyHz - m_panCenterHz);
        if (m_subSliceActive)
            m_subDsp.setShift(m_subFrequencyHz - m_panCenterHz);
        emit panCenterBandwidthChanged(QString::fromLatin1(kPanId),
                                       m_viewCenterHz / 1.0e6,
                                       m_displayBandwidthHz / 1.0e6);
        return;
    }
    // Range intent moves only the visual viewport inside the physical capture.
    // Clicking outside WDSP's inner 192 kHz window invokes tune()'s edge-follow
    // recenter, so every displayed frequency remains selectable and audible.
    const double physicalCenter = m_panCenterHz > 0.0 ? m_panCenterHz : m_frequencyHz;
    const double maxOffset = std::max(0.0,
        (static_cast<double>(kNativeSampleRate) - m_displayBandwidthHz) * 0.5);
    m_viewCenterHz = qBound(physicalCenter - maxOffset, hz,
                            physicalCenter + maxOffset);
    publishRxRealtimeState();
    emit panCenterBandwidthChanged(QString::fromLatin1(kPanId),
                                   m_viewCenterHz / 1.0e6,
                                   m_displayBandwidthHz / 1.0e6);
}

void SunSdrBackend::setPanBandwidth(const QString& panId, double hz)
{
    if (panId != QLatin1String(kPanId)
        && panId != QLatin1String(kRx2PanId)) return;
    m_displayBandwidthHz = qBound(39'062.5, hz, 312'500.0);
    publishRxRealtimeState();
    if (panId == QLatin1String(kRx2PanId)) {
        const double maxOffset = std::max(0.0,
            (static_cast<double>(kNativeSampleRate) - m_displayBandwidthHz) * 0.5);
        m_rx2ViewCenterHz = qBound(m_rx2PanCenterHz - maxOffset,
                                   m_rx2ViewCenterHz,
                                   m_rx2PanCenterHz + maxOffset);
        publishRxRealtimeState();
        emit panCenterBandwidthChanged(QString::fromLatin1(kRx2PanId),
                                       m_rx2ViewCenterHz / 1.0e6,
                                       m_displayBandwidthHz / 1.0e6);
        emit operatingStateChanged();
        return;
    }
    const double physicalCenter = m_panCenterHz > 0.0 ? m_panCenterHz : m_frequencyHz;
    const double maxOffset = std::max(0.0,
        (static_cast<double>(kNativeSampleRate) - m_displayBandwidthHz) * 0.5);
    const double requestedCenter = m_viewCenterHz > 0.0 ? m_viewCenterHz : physicalCenter;
    m_viewCenterHz = qBound(physicalCenter - maxOffset, requestedCenter,
                            physicalCenter + maxOffset);
    publishRxRealtimeState();
    emit panCenterBandwidthChanged(QString::fromLatin1(kPanId),
                                   m_viewCenterHz / 1.0e6,
                                   m_displayBandwidthHz / 1.0e6);
    emit operatingStateChanged();
}

void SunSdrBackend::setPanPreamp(const QString& panId, int step)
{
    if (panId != QLatin1String(kPanId)) return;
    // PRE OFF returns to bypass; PRE +10 selects the shared selector's state 3.
    const int state = qBound(0, step, 1) == 0 ? 2 : 3;
    m_autoAtt.setOperatorLevel(3 - state);
    applyFrontEndState(state);
}

void SunSdrBackend::setPanAttenuator(const QString& panId, int step)
{
    if (panId != QLatin1String(kPanId)) return;
    // SunSDR has one four-position ATT/PRE selector. Its UI order deliberately
    // matches the wire-state order: -20, -10, 0, +10 dB. The operator's pick
    // ends any automatic excursion and becomes this band's floor.
    const int state = qBound(0, step, 3);
    m_autoAtt.setOperatorLevel(3 - state);
    applyFrontEndState(state);
}

void SunSdrBackend::applyFrontEndLevel(int level)
{
    applyFrontEndState(3 - qBound(0, level, 3));
}

void SunSdrBackend::onAutoAttTick()
{
    if (!m_connected) {
        return;
    }
    if (m_rawClippedSamples.exchange(0, std::memory_order_relaxed) > 0) {
        m_autoAtt.reportOverload();
    }
    m_autoAtt.setKeyed(m_txSession.state() != TxSessionState::Rx);
    const bool changed = m_autoAtt.tick(QDateTime::currentMSecsSinceEpoch());
    publishOverload();
    if (changed) {
        qCInfo(lcSunSdrTx) << "auto-attenuation: front-end state" << m_frontEndState << "->"
                         << 3 - m_autoAtt.targetLevel() << "("
                         << StepAttenuatorController::modeName(m_autoAtt.mode())
                         << ", counter" << m_autoAtt.counter() << ")";
        applyFrontEndLevel(m_autoAtt.targetLevel());
    }
}

void SunSdrBackend::publishOverload()
{
    int level = 0;
    switch (m_autoAtt.overloadLevel()) {
    case OverloadLevel::None: level = 0; break;
    case OverloadLevel::Yellow: level = 1; break;
    case OverloadLevel::Red: level = 2; break;
    }
    if (!m_connected) {
        level = 0;
    }
    if (level == m_overloadLevelPublished) {
        return;
    }
    m_overloadLevelPublished = level;
    RadioDelta delta;
    delta.adcOverload = level;
    emit radioChanged(delta);
}

void SunSdrBackend::setPanFrameRate(const QString& panId, int fps)
{
    // SunSDR supplies raw IQ rather than a radio-rendered panadapter. Honour
    // Display -> FFT FPS here, before doing the FFT, instead of the historical
    // hard-coded 25 FPS cap. The overlapping analyzer supports 60 FPS without
    // sacrificing the 8192-point frequency resolution.
    const int clamped = qBound(1, fps, 76);
    if (panId == QLatin1String(kRx2PanId)) {
        m_rx2PanFrameRateFps.store(clamped, std::memory_order_relaxed);
        return;
    }
    if (panId == QLatin1String(kPanId)) {
        m_panFrameRateFps.store(clamped, std::memory_order_relaxed);
    }
}

void SunSdrBackend::applyFrontEndState(int state, bool forceWrite)
{
    state = qBound(0, state, 3);
    if (m_connected && (forceWrite || state != m_frontEndState)) {
        std::array<std::uint8_t, 4> payload{
            static_cast<std::uint8_t>(0x80U | static_cast<unsigned>(state)), 0, 0, 0};
        if (!m_control.sendUnacknowledged(Command::FrontEndGain, 0, payload)) {
            emit connectionError(QStringLiteral("SunSDR front-end gain command could not be sent"));
            return;
        }
    }
    m_frontEndState = state;
    updateSpectrumCalibration();
    emit panPreampChanged(QString::fromLatin1(kPanId), state == 3 ? 1 : 0);
    emit panAttenuatorChanged(QString::fromLatin1(kPanId), state);
    emit operatingStateChanged();
}

void SunSdrBackend::setSliceRxAntenna(int sliceId, const QString& antenna)
{
    if (sliceId == 0 || (sliceId == 1 && m_subSliceActive)) applyRxAntenna(antenna);
}

void SunSdrBackend::applyRxAntenna(const QString& antenna, bool forceWrite)
{
    const QString normalized = antenna.trimmed().toUpper();
    if (normalized != QLatin1String("ANT1") && normalized != QLatin1String("ANT2"))
        return;
    if (m_connected && (forceWrite || normalized != m_rxAntenna)) {
        const std::array<std::uint8_t, 4> preamble{
            static_cast<std::uint8_t>(m_currentBandIsVhf
                && normalized == QLatin1String("ANT2") ? 1 : 0), 0, 0, 0};
        const std::array<std::uint8_t, 4> selector{
            static_cast<std::uint8_t>(m_currentBandIsVhf ? 0x01
                : normalized == QLatin1String("ANT1") ? 0x01 : 0x03),
            0, 0, 0};
        const std::array<std::uint8_t, 4> zero{};
        if (!m_control.sendUnacknowledged(Command::AntennaPreamble, 0, preamble)
            || !m_control.sendUnacknowledged(Command::RxAntenna, 0, selector)
            || !m_control.sendUnacknowledged(Command::Keepalive, 0, zero)) {
            emit connectionError(QStringLiteral("SunSDR antenna command could not be sent"));
            return;
        }
    }
    m_rxAntenna = normalized;
    SliceDelta delta;
    delta.rxAntenna = m_rxAntenna;
    emit sliceChanged(0, delta);
    emit panRxAntennaChanged(QString::fromLatin1(kPanId), m_rxAntenna);
    emit operatingStateChanged();
}

bool SunSdrBackend::submit(const TxCommandDatagram& datagram)
{
    return m_control.sendEncodedUnacknowledged(datagram.bytes);
}

void SunSdrBackend::logTxAudioAccounting(const char* when)
{
    const auto r = [](const std::atomic<quint64>& v) {
        return static_cast<qulonglong>(v.load(std::memory_order_relaxed));
    };
    constexpr double kMsPerPacket = 5.12;
    qCInfo(lcSunSdrTx).noquote()
        << QStringLiteral("TX audio accounting (%1): band=%2 queued=%3 overrunDropped=%4 "
                          "(%5 ms) sentAudio=%6 (%7 ms) silenceBefore=%8 silenceGaps=%9 "
                          "maxDepth=%10/%11 blockedBeforeAdmit=%12 frames (%13 ms)")
               .arg(QLatin1String(when))
               .arg(m_currentBandIsVhf ? QStringLiteral("vhf") : QStringLiteral("hf"))
               .arg(r(m_txAcct.enqueued))
               .arg(r(m_txAcct.overrunDropped))
               .arg(r(m_txAcct.overrunDropped) * kMsPerPacket, 0, 'f', 0)
               .arg(r(m_txAcct.sentAudio))
               .arg(r(m_txAcct.sentAudio) * kMsPerPacket, 0, 'f', 0)
               .arg(r(m_txAcct.silenceBefore))
               .arg(r(m_txAcct.silenceGaps))
               .arg(m_txAcct.maxDepth.load(std::memory_order_relaxed))
               .arg(kTxAudioQueueCapacity - 1)
               .arg(r(m_txAcct.blockedFrames))
               .arg(r(m_txAcct.blockedFrames) / 24.0, 0, 'f', 0);
}

void SunSdrBackend::logTxRfTimeline()
{
    m_txAcct.rfRecording.store(false, std::memory_order_relaxed);
    const int n = std::min(m_txAcct.rfCount.load(), TxAudioAccounting::kRfSlots);
    int maxAdc = 0;
    for (int i = 0; i < n; ++i)
        maxAdc = std::max(maxAdc, m_txAcct.rfAdc[i].load());
    // "On" = forward count above half the session's peak.
    int onFrom = -1, onTo = -1;
    QStringList samples;
    for (int i = 0; i < n; ++i) {
        const int ms = m_txAcct.rfMs[i].load(), adc = m_txAcct.rfAdc[i].load();
        if (maxAdc > 0 && adc * 2 > maxAdc) {
            if (onFrom < 0) onFrom = ms;
            onTo = ms;
        }
        samples << QStringLiteral("%1:%2").arg(ms).arg(adc);
    }
    qCInfo(lcSunSdrTx).noquote()
        << QStringLiteral("TX RF timeline (ms from key start): audioSent %1..%2  unkey %3  "
                          "RF>50%% %4..%5  peakAdc %6  samples=%7 [%8]")
               .arg(m_txAcct.firstAudioMs.load()).arg(m_txAcct.lastAudioMs.load())
               .arg(m_txAcct.unkeyMs.load()).arg(onFrom).arg(onTo).arg(maxAdc).arg(n)
               .arg(samples.join(QLatin1Char(' ')));
}

bool SunSdrBackend::prepareAndFlush()
{
    m_txAcct.reset();
    m_txAcctArmed = true;
    m_rxIqEnabled.store(false, std::memory_order_release);
    m_txSpectrumTimer->stop();
    m_txSpectrum.reset();
    m_txSpectrumBins.clear();
    m_displayTxSpectrumBins.clear();
    m_stream->stopIdleTraffic();
    retireTxPacerThread();
    m_txPacer.reset();
    m_txAudioAdmitted.store(false, std::memory_order_release);
    m_txDsp.endSession();
    resetTxAudioQueue();
    if (!m_txTuneActive && (!configureTxDsp() || !m_txDsp.beginSession())) {
        return false;
    }
    // Always arm with zero IQ. Modulated/tune content is admitted only after
    // the ordered CONFIG/MOX transaction has committed.
    m_txPacket.fill({});
    for (std::size_t index = 0;
         index < SunSdrTxPacketPacer::kMaximumQueuedPackets; ++index) {
        if (!m_txPacer.enqueue(m_txPacket)) {
            return false;
        }
    }
    return true;
}

bool SunSdrBackend::beginZeroIqReadiness()
{
    // Artemis keeps the active-IQ gate closed through the entire control
    // preamble. Readiness validates the connected stream socket only; the
    // first 0xFD packet (sequence zero) is emitted after MOX=1.
    return m_stream->socketDescriptor() >= 0;
}

bool SunSdrBackend::admitModulatedIq()
{
    const std::complex<float> sample = m_txTuneActive
        ? std::complex<float>{0.99F, 0.0F} : std::complex<float>{};
    m_txPacket.fill(sample);
    m_txAudioAdmitted.store(!m_txTuneActive, std::memory_order_release);
    m_txSpectrumTimer->start();
    startTxPacerThread();
    return true;
}

bool SunSdrBackend::stopDrainAndFlush() noexcept
{
    m_txSpectrumTimer->stop();
    m_txAudioAdmitted.store(false, std::memory_order_release);
    retireTxPacerThread();
    if (m_txAcctArmed) {
        // Audio still queued here never reaches the wire: report it as such.
        const std::size_t w = m_txAudioWrite.load(std::memory_order_acquire);
        const std::size_t rd = m_txAudioRead.load(std::memory_order_acquire);
        const std::size_t leftover = (w + kTxAudioQueueCapacity - rd) % kTxAudioQueueCapacity;
        m_txAcct.unkeyMs.store(m_txAcct.nowMs(), std::memory_order_relaxed);
        try {
            if (leftover > 0)
                qCInfo(lcSunSdrTx) << "TX audio discarded at unkey:" << leftover
                                   << "packets (" << leftover * 5.12 << "ms)";
            logTxAudioAccounting("unkey");
            // Keep sampling forward power: the radio may radiate buffered IQ
            // after MOX release. Report the whole envelope once it settles.
            QTimer::singleShot(1500, this, [this] { logTxRfTimeline(); });
        } catch (...) {
        }
        m_txAcctArmed = false;
    }
    m_txPacer.reset();
    m_txDsp.endSession();
    m_txSpectrum.reset();
    m_txSpectrumBins.clear();
    m_displayTxSpectrumBins.clear();
    resetTxAudioQueue();
    m_txPacket.fill({});
    m_rxIqEnabled.store(true, std::memory_order_release);
    // The hardware stream restarts after MOX; do not count the sequence jump
    // as loss.
    m_stream->requestSequenceResync();
    if (m_connected) {
        m_stream->startIdleTraffic();
    }
    return true;
}

// Runs on sunsdr-rx from the frame handler. One line per second, only for
// seconds in which something went missing: datagrams the kernel dropped
// (sequence gaps), datagrams rejected at the boundary, and WDSP blocks that
// produced no audio. ANAN has logged the same evidence since its first live
// session; SunSDR counted it but never surfaced it, which is why an RX chop
// there had no timestamp in the support log.
void SunSdrBackend::reportRxHealth()
{
    if (!m_rxReportClock.isValid()) {
        m_rxReportClock.start();
        return;
    }
    if (m_rxReportClock.elapsed() < 1000) {
        return;
    }
    m_rxReportClock.restart();
    RxHealth now;
    now.accepted = m_stream->acceptedPackets();
    now.rejected = m_stream->rejectedPackets();
    now.missingRx1 = m_stream->missingPackets(0);
    now.missingRx2 = m_stream->missingPackets(1);
    now.dropped = m_dsp.droppedBlocks() + m_subDsp.droppedBlocks()
                + m_rx2Dsp.droppedBlocks() + m_rx2SubDsp.droppedBlocks();
    now.busy = m_dsp.busyBlocks() + m_subDsp.busyBlocks()
             + m_rx2Dsp.busyBlocks() + m_rx2SubDsp.busyBlocks();
    now.iqSamples = m_rxIqSamplesToDsp;
    now.dspBlocks = m_dsp.outputBlocks();
    now.audioFrames = m_rxAudioFramesEmitted;
    const std::uint32_t largestGap = m_stream->takeLargestGap();
    const RxHealth& last = m_rxHealthLast;
    // Rate line every 10 s: where a shortfall against the nominal 1562.5
    // datagrams, 192000 IQ samples, 187.5 blocks and 24000 frames per second
    // first appears is where the audio is being lost.
    if (++m_rxReportTicks % 10 == 0) {
        qCInfo(lcSunSdrRx).nospace()
            << "SunSDR RX: rate 1 s: datagrams " << (now.accepted - last.accepted)
            << " iq->dsp " << (now.iqSamples - last.iqSamples)
            << " wdsp blocks " << (now.dspBlocks - last.dspBlocks)
            << " audio frames " << (now.audioFrames - last.audioFrames);
    }
    // A one-second window quantises to whole 128-frame blocks (0.53%), which
    // is the size of the effect being measured. Every 60 s, report rates
    // against the QPC clock with the telemetry share removed.
    const std::uint64_t iq1 = m_stream->iqPackets(0);
    const std::uint64_t telemetry = m_stream->telemetryPackets();
    const std::uint64_t idle = m_stream->idlePacketsSent();
    if (!m_rxRateClock.isValid()) {
        m_rxRateClock.start();
        m_rxRateStart = now;
        m_rxRateStartIq1 = iq1;
        m_rxRateStartTelemetry = telemetry;
        m_rxRateStartIdle = idle;
    } else if (m_rxReportTicks % 60 == 0) {
        const double seconds = static_cast<double>(m_rxRateClock.nsecsElapsed()) * 1e-9;
        if (seconds > 1.0) {
            const double iqRate = static_cast<double>(iq1 - m_rxRateStartIq1) / seconds;
            qCInfo(lcSunSdrRx).nospace()
                << "SunSDR RX: 60 s: RX1 IQ datagrams " << QString::number(iqRate, 'f', 3)
                << "/s (nominal 1562.500) = " << QString::number(iqRate * 200.0, 'f', 1)
                << " S/s (nominal 312500); idle sent "
                << QString::number(static_cast<double>(idle - m_rxRateStartIdle) / seconds, 'f', 3)
                << "/s (nominal 195.3125); telemetry "
                << QString::number(static_cast<double>(telemetry - m_rxRateStartTelemetry) / seconds, 'f', 2)
                << "/s; iq->dsp " << QString::number(static_cast<double>(now.iqSamples - m_rxRateStart.iqSamples) / seconds, 'f', 1)
                << "/s (nominal 192000); audio frames "
                << QString::number(static_cast<double>(now.audioFrames - m_rxRateStart.audioFrames) / seconds, 'f', 1)
                << "/s (nominal 24000); window " << QString::number(seconds, 'f', 3) << " s";
        }
        m_rxRateClock.restart();
        m_rxRateStart = now;
        m_rxRateStartIq1 = iq1;
        m_rxRateStartTelemetry = telemetry;
        m_rxRateStartIdle = idle;
    }
    const bool lost = now.missingRx1 != last.missingRx1
        || now.missingRx2 != last.missingRx2
        || now.rejected != last.rejected
        || now.dropped != last.dropped;
    if (lost) {
        qCInfo(lcSunSdrRx).nospace()
            << "SunSDR RX: 1 s: datagrams " << (now.accepted - last.accepted)
            << " missing RX1/RX2 " << (now.missingRx1 - last.missingRx1)
            << "/" << (now.missingRx2 - last.missingRx2)
            << " largest gap " << largestGap
            << " rejected " << (now.rejected - last.rejected)
            << " wdsp no-output blocks " << (now.dropped - last.dropped)
            << " (busy " << (now.busy - last.busy) << ")";
    }
    m_rxHealthLast = now;
}

void SunSdrBackend::retireTxPacerThread()
{
    if (m_txPacerThread.joinable()) {
        m_txPacerThread.request_stop();
        int notStarted = 0;
        if (!m_txPacerState.compare_exchange_strong(notStarted, 2,
                                                    std::memory_order_acq_rel)) {
            // Running: wait for its loop to end, at most one packet period
            // plus a send. A thread that never started is cancelled above.
            int state = m_txPacerState.load(std::memory_order_acquire);
            while (state != 2) {
                m_txPacerState.wait(state, std::memory_order_acquire);
                state = m_txPacerState.load(std::memory_order_acquire);
            }
        }
        m_retiredTxPacers.push_back(std::move(m_txPacerThread));
    }
    // Reap only threads that have fully exited, so this never blocks.
    std::erase_if(m_retiredTxPacers, [](std::jthread& t) {
#ifdef Q_OS_WIN
        return !t.joinable()
            || ::WaitForSingleObject(static_cast<HANDLE>(t.native_handle()), 0)
                   == WAIT_OBJECT_0;
#else
        return !t.joinable();
#endif
    });
}

void SunSdrBackend::startTxPacerThread()
{
    const qintptr descriptor = m_stream->socketDescriptor();
    const SunSdrTxResampler::Packet initialPacket = m_txPacket;
    const bool tuneActive = m_txTuneActive;
    constexpr std::uint16_t firstSequence = 0;
    m_txPacerState.store(0, std::memory_order_release);
    m_txPacerThread = std::jthread(
        [this, descriptor, initialPacket, tuneActive, firstSequence](std::stop_token stop) {
            int notStarted = 0;
            if (!m_txPacerState.compare_exchange_strong(notStarted, 1,
                                                        std::memory_order_acq_rel)) {
                return;  // unkeyed before this thread got to run
            }
            SunSdrTxResampler::Packet packet = initialPacket;
#ifdef Q_OS_WIN
            const bool timerResolutionRaised = ::timeBeginPeriod(1) == TIMERR_NOERROR;
            constexpr DWORD kHighResolutionTimer = 0x00000002;
            HANDLE timer = ::CreateWaitableTimerExW(
                nullptr, nullptr,
                CREATE_WAITABLE_TIMER_MANUAL_RESET | kHighResolutionTimer,
                TIMER_ALL_ACCESS);
            if (timer == nullptr) {
                timer = ::CreateWaitableTimerExW(
                    nullptr, nullptr, CREATE_WAITABLE_TIMER_MANUAL_RESET,
                    TIMER_ALL_ACCESS);
            }
            DWORD taskIndex = 0;
            HANDLE mmcss = ::AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIndex);
            if (mmcss != nullptr) {
                ::AvSetMmThreadPriority(mmcss, AVRT_PRIORITY_HIGH);
            } else {
                ::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
            }
            LARGE_INTEGER frequency{};
            LARGE_INTEGER counter{};
            ::QueryPerformanceFrequency(&frequency);
            ::QueryPerformanceCounter(&counter);
            const LONGLONG ticksPerPacket = frequency.QuadPart * 512 / 100000;
            // Current Artemis native pacer: wake 250 us early, then hold the
            // exact QPC deadline. A longer spin only burns CPU and increases
            // contention with the producer and UI threads.
            const LONGLONG spinMargin = frequency.QuadPart / 4000;
            LONGLONG nextTarget = counter.QuadPart + ticksPerPacket;
#else
            auto nextTarget = std::chrono::steady_clock::now() + kTxPacketPeriod;
#endif
            std::uint16_t sequence = firstSequence;
            while (!stop.stop_requested()) {
#ifdef Q_OS_WIN
                ::QueryPerformanceCounter(&counter);
                const LONGLONG remaining = nextTarget - counter.QuadPart;
                const LONGLONG timerTicks = remaining - spinMargin;
                if (timer != nullptr && timerTicks > 0) {
                    LARGE_INTEGER due{};
                    due.QuadPart = -(timerTicks * 10'000'000 / frequency.QuadPart);
                    if (::SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
                        ::WaitForSingleObject(timer, INFINITE);
                    }
                }
                do {
                    ::QueryPerformanceCounter(&counter);
                    if (counter.QuadPart >= nextTarget) {
                        break;
                    }
                    YieldProcessor();
                } while (!stop.stop_requested());
#else
                std::this_thread::sleep_until(nextTarget - std::chrono::microseconds(1500));
                while (!stop.stop_requested()
                       && std::chrono::steady_clock::now() < nextTarget) {
                    std::this_thread::yield();
                }
#endif
                if (stop.stop_requested()) {
                    break;
                }
                if (!tuneActive) {
                    SunSdrTxResampler::Packet queued{};
                    if (dequeueTxAudioPacket(queued)) {
                        packet = queued;
                        m_txAcct.sentAudio.fetch_add(1, std::memory_order_relaxed);
                        {
                            const int ms = m_txAcct.nowMs();
                            if (!m_txAcct.sawAudio.exchange(true, std::memory_order_relaxed))
                                m_txAcct.firstAudioMs.store(ms, std::memory_order_relaxed);
                            m_txAcct.lastAudioMs.store(ms, std::memory_order_relaxed);
                        }
                    } else {
                        // Silence is safer than replaying speech when capture stalls.
                        packet.fill({});
                        m_txPath.silencePadded.fetch_add(1, std::memory_order_relaxed);
                        (m_txAcct.sawAudio.load(std::memory_order_relaxed)
                             ? m_txAcct.silenceGaps
                             : m_txAcct.silenceBefore)
                            .fetch_add(1, std::memory_order_relaxed);
                    }
                }
                const auto datagram = encodeTxIq(sequence++, packet);
                if (!sendNativeTxDatagram(descriptor, datagram)) {
                    m_txPath.sendFailures.fetch_add(1, std::memory_order_relaxed);
                    QMetaObject::invokeMethod(
                        this, [this]() { m_txSession.onUnderrun(); },
                        Qt::QueuedConnection);
                    break;
                }
                m_txPacerBytes.fetch_add(datagram.size(), std::memory_order_relaxed);
                m_txPath.packets.fetch_add(1, std::memory_order_relaxed);
#ifdef Q_OS_WIN
                ::QueryPerformanceCounter(&counter);
                // How far past its deadline this packet actually left.
                m_txPath.noteLateUs(static_cast<int>(std::max<LONGLONG>(0,
                    (counter.QuadPart - nextTarget) * 1'000'000 / frequency.QuadPart)));
                const TxDeadlineAdvance advance = advanceTxDeadline(
                    nextTarget, counter.QuadPart, ticksPerPacket);
                if (advance.resynchronized)
                    m_txPath.lateResyncs.fetch_add(1, std::memory_order_relaxed);
                nextTarget = advance.nextTarget;
#else
                m_txPath.noteLateUs(static_cast<int>(std::max<long long>(0,
                    std::chrono::duration_cast<std::chrono::microseconds>(
                        std::chrono::steady_clock::now() - nextTarget).count())));
                nextTarget += kTxPacketPeriod;
#endif
            }
            // No more datagrams from here: release the unkey path. Nothing
            // below touches the backend.
            m_txPacerState.store(2, std::memory_order_release);
            m_txPacerState.notify_all();
#ifdef Q_OS_WIN
            if (mmcss != nullptr) {
                ::AvRevertMmThreadCharacteristics(mmcss);
            }
            if (timer != nullptr) {
                ::CloseHandle(timer);
            }
            if (timerResolutionRaised) {
                ::timeEndPeriod(1);
            }
#endif
        });
}

void SunSdrBackend::resetTxAudioQueue() noexcept
{
    m_txAudioRead.store(0, std::memory_order_relaxed);
    m_txAudioWrite.store(0, std::memory_order_relaxed);
    m_txMicFill = 0;
    m_txAudioResampler->reset();
}

bool SunSdrBackend::enqueueTxAudioPacket(
    std::span<const std::complex<float>> packet) noexcept
{
    if (packet.size() != kComplexSamplesPerDatagram) {
        return false;
    }
    const std::size_t write = m_txAudioWrite.load(std::memory_order_relaxed);
    const std::size_t next = (write + 1) % kTxAudioQueueCapacity;
    const std::size_t read = m_txAudioRead.load(std::memory_order_acquire);
    if (next == read) {
        m_txAcct.overrunDropped.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    std::copy(packet.begin(), packet.end(), (*m_txAudioQueue)[write].begin());
    m_txAudioWrite.store(next, std::memory_order_release);
    m_txAcct.enqueued.fetch_add(1, std::memory_order_relaxed);
    const int depth = static_cast<int>(
        (next + kTxAudioQueueCapacity - read) % kTxAudioQueueCapacity);
    int seen = m_txAcct.maxDepth.load(std::memory_order_relaxed);
    while (depth > seen
           && !m_txAcct.maxDepth.compare_exchange_weak(seen, depth, std::memory_order_relaxed)) {
    }
    return true;
}

bool SunSdrBackend::dequeueTxAudioPacket(SunSdrTxResampler::Packet& packet) noexcept
{
    const std::size_t read = m_txAudioRead.load(std::memory_order_relaxed);
    if (read == m_txAudioWrite.load(std::memory_order_acquire)) {
        return false;
    }
    packet = (*m_txAudioQueue)[read];
    m_txAudioRead.store((read + 1) % kTxAudioQueueCapacity,
                        std::memory_order_release);
    return true;
}

void SunSdrBackend::processTxSpectrum(
    std::span<const std::complex<float>> packet)
{
    if (m_txSession.state() == TxSessionState::Rx) {
        return;
    }
    // LOAD-BEARING WIRE FACT: encodeTxIq writes Q first and I second, and the
    // DX interprets wire field 1 as I. Therefore the on-air analytic sample is
    // Q+jI, not WDSP's pre-encoder I+jQ. Analyze exactly that transformation;
    // otherwise every sideband is mirrored in the self-spectrum.
    SunSdrTxResampler::Packet onAir{};
    std::transform(packet.begin(), packet.end(), onAir.begin(),
                   [](const std::complex<float>& sample) {
                       return std::complex<float>{sample.imag(), sample.real()};
                   });
    if (m_txSpectrum.process(onAir, m_txSpectrumBins) > 0) {
        publishTxSpectrum(m_txSpectrumBins);
    }
}

void SunSdrBackend::publishTxSpectrum(const std::vector<float>& wireBins)
{
    if (wireBins.empty()) {
        return;
    }

    // Artemis displays the outgoing wire IQ during TX, mapped back onto the
    // normal RF viewport. The SunSDR wire is only 39.0625 kHz wide while the
    // receiver capture is 312.5 kHz, so stretching the TX FFT across the pane
    // would lie about occupied bandwidth. Preserve the RX bin spacing and park
    // the TX bins at their actual carrier-relative frequencies instead.
    const double bandwidthHz = std::clamp(
        m_displayBandwidthHz, 1.0, static_cast<double>(kNativeSampleRate));
    int displayCount = qRound(kSpectrumFftSize * bandwidthHz
                              / static_cast<double>(kNativeSampleRate));
    displayCount = qBound(2, displayCount, kSpectrumFftSize);
    if ((displayCount & 1) != 0) {
        --displayCount;
    }
    const double displayCenterHz = m_viewCenterHz > 0.0
        ? m_viewCenterHz
        : (m_panCenterHz > 0.0 ? m_panCenterHz : m_frequencyHz);
    const double binWidthHz = bandwidthHz / displayCount;
    // Artemis TxSpectrumSource uses a fixed TX-relative presentation. Reusing
    // the RX dBm ruler makes the numerical DSP floor look like a giant filled
    // signal roof even though it is roughly 80 dB below the wanted waveform.
    constexpr float floorDb = -145.0F;
    constexpr float displayOffsetDb = -75.0F;
    const int sourceCount = static_cast<int>(wireBins.size());
    m_displayTxSpectrumBins.assign(static_cast<std::size_t>(displayCount),
                                   floorDb);

    for (int dst = 0; dst < displayCount; ++dst) {
        const double lowOffsetHz = displayCenterHz - bandwidthHz * 0.5
            + dst * binWidthHz - txFrequencyHz();
        const double highOffsetHz = lowOffsetHz + binWidthHz;
        if (highOffsetHz <= -kTxWireSampleRate * 0.5
            || lowOffsetHz >= kTxWireSampleRate * 0.5) {
            continue;
        }
        const int first = qBound(0, static_cast<int>(std::floor(
            (lowOffsetHz / kTxWireSampleRate + 0.5) * sourceCount)),
            sourceCount - 1);
        const int last = qBound(first + 1, static_cast<int>(std::ceil(
            (highOffsetHz / kTxWireSampleRate + 0.5) * sourceCount)),
            sourceCount);
        const float peakDbfs = *std::max_element(wireBins.begin() + first,
                                                 wireBins.begin() + last);
        m_displayTxSpectrumBins[static_cast<std::size_t>(dst)] =
            std::max(floorDb, displayOffsetDb + peakDbfs);
    }

    const QByteArray frame = floatBytes(m_displayTxSpectrumBins);
    emit spectrumFrameReady(0, frame);
    setProperty("waterfallFrameCenterMhz", displayCenterHz / 1.0e6);
    setProperty("waterfallFrameBandwidthMhz", bandwidthHz / 1.0e6);
    // RadioModel prefers per-pan geometry whenever it exists. RX establishes
    // these indexed properties on the first waterfall row, so updating only
    // the legacy unindexed pair here left TX rows labelled with the stale
    // 312.5 kHz RX capture frame. The panadapter used the cropped TX viewport
    // while the waterfall stretched and shifted the same samples elsewhere.
    setProperty("waterfallFrameCenterMhz.0", displayCenterHz / 1.0e6);
    setProperty("waterfallFrameBandwidthMhz.0", bandwidthHz / 1.0e6);
    emit waterfallRowReady(0, frame);
}

bool SunSdrBackend::configureTxDsp()
{
    SunSdrTxMode mode{};
    if (!parseTxMode(txMode(), mode)) {
        return false;
    }
    if (!m_txDsp.configure(mode, txFilter(mode, m_txFilterLowHz,
                                          m_txFilterHighHz))) {
        return false;
    }
    m_txDsp.setVhfOutputProfile(m_currentBandIsVhf);
    m_txDsp.setMicrophoneGain(txMicGain(m_txMicGain));
    if (!m_txDsp.setCfirEnabled(m_txCfirEnabled)) {
        return false;
    }
    m_txDsp.setProcessor(m_txProcessorEnabled,
                         static_cast<double>(m_txProcessorLevel) * 0.2);
    applyTxCtcss();
    applyTxMonitor();
    return true;
}

TxSessionPlan SunSdrBackend::makeTxSessionPlan() const
{
    const double transmitHz = txFrequencyHz();
    TxSessionPlan plan;
    plan.displayedCarrierHz = transmitHz;
    // A repeater offset moves only the transmit carrier; on unkey the 2 m
    // carrier register goes back to the receive frequency it held before.
    plan.vhfCarrierRestoreHz = txReceiveFrequencyHz();
    plan.isVhf = transmitHz >= 62'000'000.0;
    if (transmitHz != plan.vhfCarrierRestoreHz) {
        qCInfo(lcSunSdrTx) << "TX on repeater offset: RX" << qint64(plan.vhfCarrierRestoreHz)
                           << "Hz -> TX" << qint64(transmitHz) << "Hz";
    }
    plan.restoreRxAntenna = !plan.isVhf;
    plan.rxConfigProfile = rxConfigProfile();
    plan.txAntenna = m_txAntenna == QLatin1String("A3")
        ? HfTxAntenna::A3 : HfTxAntenna::A2;
    const int percent = m_txTuneActive ? m_txTuneHardwarePercent
                                       : m_txDriveHardwarePercent;
    plan.rawDrive = calibratedHfDriveByte(transmitHz, percent);
    plan.externalPaEnabled = m_externalPaEnabled;

    const double restoreCenterHz = m_panCenterHz > 0.0
        ? m_panCenterHz : m_frequencyHz;
    const double restorePrimaryHz = restoreCenterHz >= 80'000'000.0
        && restoreCenterHz <= 108'000'000.0
        ? restoreCenterHz : restoreCenterHz - kPrimaryOffsetHz;
    const std::array<std::uint8_t, 8> primary = encodeFrequency(restorePrimaryHz);
    const std::array<std::uint8_t, 8> companion = encodeFrequency(restoreCenterHz);
    plan.rxFrequencyRestore = {
        {Command::PrimaryFrequency,
         encodeCommand(Command::PrimaryFrequency, 0, primary)},
        {Command::CompanionFrequency,
         encodeCommand(Command::CompanionFrequency, 0, companion)}};
    const std::array<std::uint8_t, 4> preamble{};
    const std::array<std::uint8_t, 4> selector{
        static_cast<std::uint8_t>(m_rxAntenna == QLatin1String("ANT1")
                                      ? 0x01 : 0x03),
        0, 0, 0};
    plan.rxAntennaRestore = {
        TxCommandDatagram{Command::AntennaPreamble,
                          encodeCommand(Command::AntennaPreamble, 0, preamble)},
        TxCommandDatagram{Command::RxAntenna,
                          encodeCommand(Command::RxAntenna, 0, selector)}};
    return plan;
}

void SunSdrBackend::setExternalPaEnabled(bool enabled)
{
    // This is a preference, never an immediate relay command. Artemis samples
    // it at the next MOX/TUNE boundary; the serialized session controller then
    // sends 0x24=1 only after MOX and sends 0x24=0 before release. Changing it
    // while keyed would make the active session disagree with its cleanup plan.
    if (m_txSession.state() != TxSessionState::Rx) {
        TransmitDelta unchanged;
        unchanged.externalPaEnabled = m_externalPaEnabled;
        emit transmitChanged(unchanged);
        return;
    }
    if (m_externalPaEnabled == enabled) {
        return;
    }
    m_externalPaEnabled = enabled;
    captureTxBandState();
    emit operatingStateChanged();
    TransmitDelta delta;
    delta.externalPaEnabled = enabled;
    emit transmitChanged(delta);
}

void SunSdrBackend::setKeying(bool key)
{
    if (!m_connected) {
        return;
    }
    if (key && m_currentBandIsVhf
        && m_rxAntenna != QLatin1String("ANT1")) {
        emit connectionError(QStringLiteral(
            "SunSDR 2 m TX requires ArtemisSDR-NXT ANT1 (rear SunSDR A1)"));
        return;
    }
    m_txTuneActive = false;
    if (key && m_currentBandIsVhf && m_txSession.state() == TxSessionState::Rx
        && !submit(encodeDrive(calibratedVhfDriveByte(m_txDriveHardwarePercent)))) {
        emit connectionError(QStringLiteral("SunSDR 2 m drive setpoint could not be primed"));
        return;
    }
    if (!m_txSession.requestHardwareCertificationIntent(
            TxIntentSource::UiMox, key, makeTxSessionPlan())) {
        emit connectionError(QString::fromStdString(m_txSession.lastError()));
    }
}

void SunSdrBackend::setTune(bool on, int tunePowerPercent)
{
    if (tunePowerPercent >= 0) {
        m_txTunePercent = qBound(0, tunePowerPercent, 100);
        m_txTuneHardwarePercent = m_txTunePercent;
        captureTxBandState();
        emit operatingStateChanged();
    }
    if (!m_connected) {
        return;
    }
    if (on && m_currentBandIsVhf
        && m_rxAntenna != QLatin1String("ANT1")) {
        emit connectionError(QStringLiteral(
            "SunSDR 2 m TUNE requires ArtemisSDR-NXT ANT1 (rear SunSDR A1)"));
        return;
    }
    m_txTuneActive = on;
    if (on && m_currentBandIsVhf && m_txSession.state() == TxSessionState::Rx
        && !submit(encodeDrive(calibratedVhfDriveByte(m_txTuneHardwarePercent)))) {
        emit connectionError(QStringLiteral("SunSDR 2 m TUNE drive could not be primed"));
        m_txTuneActive = false;
        return;
    }
    if (!m_txSession.requestHardwareCertificationIntent(
            TxIntentSource::Tune, on, makeTxSessionPlan())) {
        emit connectionError(QString::fromStdString(m_txSession.lastError()));
    }
}

void SunSdrBackend::setTunePower(int percent)
{
    m_txTunePercent = qBound(0, percent, 100);
    m_txTuneHardwarePercent = m_txTunePercent;
    captureTxBandState();
    emit operatingStateChanged();
}

void SunSdrBackend::setTxPower(int percent)
{
    const int clamped = qBound(0, percent, 100);
    // Same setpoint re-sent (the model hands the calibrated drive over before
    // every key): keep the calibrated hardware percent instead of dropping
    // back to 1:1 until the calibrated verb follows.
    if (clamped == m_txDrivePercent) {
        return;
    }
    m_txDrivePercent = clamped;
    m_txDriveHardwarePercent = m_txDrivePercent;
    captureTxBandState();
    emit operatingStateChanged();
}

void SunSdrBackend::setTxFilter(int lowHz, int highHz)
{
    if (lowHz >= highHz || lowHz < -12'000 || highHz > 12'000) {
        return;
    }
    m_txFilterLowHz = lowHz;
    m_txFilterHighHz = highHz;
    captureTxBandState();
    emit operatingStateChanged();
}

void SunSdrBackend::setMicGain(int level)
{
    m_txMicGain = qBound(0, level, 100);
    m_txDsp.setMicrophoneGain(txMicGain(m_txMicGain));
    captureTxBandState();
    emit operatingStateChanged();
}

void SunSdrBackend::setTxMonitor(bool on, int level)
{
    m_txMonitorEnabled = on;
    m_txMonitorLevel = qBound(0, level, 100);
    applyTxMonitor();
    captureTxBandState();
    emit operatingStateChanged();
}

void SunSdrBackend::applyTxMonitor() noexcept
{
    // Level is a plain volume: 100 is the demodulated signal as-is, 50 is
    // -6 dB. Zero is the same as off; nothing is produced for the bus.
    AetherSDR::dsp::TxMonitorTap& tap = m_txDsp.monitor();
    tap.setGain(static_cast<float>(m_txMonitorLevel) / 100.0F);
    tap.setEnabled(m_txMonitorEnabled && m_txMonitorLevel > 0);
}

void SunSdrBackend::setVox(bool on, int level, int delayMs)
{
    const int lvl = qBound(0, level, 100);
    const int dly = qBound(0, delayMs, 100);
    if (m_voxEnable == on && m_voxLevel == lvl && m_voxDelay == dly) return;
    m_voxEnable = on;
    m_voxLevel = lvl;
    m_voxDelay = dly;
    emit operatingStateChanged();
}

void SunSdrBackend::setAmCarrierLevel(int level)
{
    const int lvl = qBound(0, level, 100);
    if (m_amCarrierLevel == lvl) return;
    m_amCarrierLevel = lvl;
    emit operatingStateChanged();
}

void SunSdrBackend::setMicAcc(bool on)
{
    if (m_micAcc == on) return;
    m_micAcc = on;
    emit operatingStateChanged();
}

void SunSdrBackend::setSliceLocked(int sliceId, bool locked)
{
    if (sliceId < 0 || sliceId > 3) return;
    bool& slot = m_sliceLocked[static_cast<std::size_t>(sliceId)];
    if (slot == locked) return;
    slot = locked;
    emit operatingStateChanged();
}

void SunSdrBackend::setSpeechProcessor(bool on, int level)
{
    m_txProcessorEnabled = on;
    m_txProcessorLevel = qBound(0, level, 100);
    m_txDsp.setProcessor(m_txProcessorEnabled,
                         static_cast<double>(m_txProcessorLevel) * 0.2);
    captureTxBandState();
    emit operatingStateChanged();
}

void SunSdrBackend::submitTxAudio(const QByteArray& int16Stereo,
                                  int sampleRateHz, bool clientLeveled)
{
    Q_UNUSED(clientLeveled);
    if (!m_txAudioAdmitted.load(std::memory_order_acquire)
        || m_txTuneActive || sampleRateHz != 24'000
        || (int16Stereo.size() % 4) != 0) {
        if (m_txAcctArmed)
            m_txAcct.blockedFrames.fetch_add(
                static_cast<quint64>(int16Stereo.size() / 4), std::memory_order_relaxed);
        return;
    }
    const auto* bytes = reinterpret_cast<const unsigned char*>(
        int16Stereo.constData());
    std::vector<float> mono;
    mono.reserve(static_cast<std::size_t>(int16Stereo.size() / 4));
    for (qsizetype offset = 0; offset < int16Stereo.size(); offset += 4) {
        const std::uint16_t leftBits = static_cast<std::uint16_t>(bytes[offset])
            | (static_cast<std::uint16_t>(bytes[offset + 1]) << 8);
        const std::uint16_t rightBits = static_cast<std::uint16_t>(bytes[offset + 2])
            | (static_cast<std::uint16_t>(bytes[offset + 3]) << 8);
        const float left = static_cast<std::int16_t>(leftBits) / 32768.0F;
        const float right = static_cast<std::int16_t>(rightBits) / 32768.0F;
        mono.push_back(0.5F * (left + right));
    }
    const QByteArray upsampled = m_txAudioResampler->process(
        mono.data(), static_cast<int>(mono.size()));
    const auto* samples = reinterpret_cast<const float*>(upsampled.constData());
    const qsizetype sampleCount = upsampled.size() / static_cast<qsizetype>(sizeof(float));
    for (qsizetype index = 0; index < sampleCount; ++index) {
        m_txMicBlock[m_txMicFill++] = samples[index];
        if (m_txMicFill == m_txMicBlock.size()) {
            m_txMicFill = 0;
            if (!m_txDsp.processMicrophone(m_txMicBlock)) {
                m_txAudioAdmitted.store(false, std::memory_order_release);
                m_txSession.onAudioLoss();
                return;
            }
            emit meterUpdate(QStringLiteral("TX:MIC"),
                             m_txDsp.microphonePeakDbfs());
            emit meterUpdate(QStringLiteral("TX:IQPEAK"),
                             m_txDsp.iqPeakDbfs());
        }
    }
}

void SunSdrBackend::applyFreqCalPpb(int ppb, bool persist)
{
    const int clamped = Hl2FreqCal::clampPpb(ppb);
    const bool changed = clamped != m_freqCalPpb;
    m_freqCalPpb = clamped;
    setFrequencyCorrectionScale(Hl2FreqCal::scaleForPpb(clamped));
    if (persist) {
        Hl2FreqCal::savePpb(RadioSettingsScope(QStringLiteral("sunsdr2dx"), m_radioSerial),
                            clamped);
    }
    // Re-command the receivers now, so a change on the Calibration page is
    // heard at once rather than at the next tune. TX picks the scale up when
    // it next keys (its carrier is commanded per over).
    if (changed && m_connected && m_txSession.state() == TxSessionState::Rx) {
        if (m_panCenterHz > 0.0)
            tuneHardwareCenter(m_panCenterHz);
        if (m_rx2Enabled && m_rx2PanCenterHz > 0.0)
            m_control.sendEncodedUnacknowledged(encodeRx2Frequency(m_rx2PanCenterHz));
    }
}

void SunSdrBackend::invokeExtension(const QString& ns, const QString& verb,
                                    quint64 requestId, const QVariant& arg)
{
    // Host frequency calibration, the HL2/ANAN contract: set persists,
    // set_live applies without touching the store, get reports the state.
    if (ns == QLatin1String("sunsdr")
        && (verb == QLatin1String("freqcal.set") || verb == QLatin1String("freqcal.set_live"))) {
        applyFreqCalPpb(arg.toInt(), verb == QLatin1String("freqcal.set"));
        if (requestId != 0) emit extensionResult(requestId, QVariant(m_freqCalPpb));
        return;
    }
    if (ns == QLatin1String("sunsdr") && verb == QLatin1String("freqcal.get")) {
        if (requestId != 0) {
            emit extensionResult(requestId, QVariantMap{
                {QStringLiteral("ppb"), m_freqCalPpb},
                {QStringLiteral("effectiveClockHz"), 80'000'000.0 * (1.0 + m_freqCalPpb / 1.0e9)},
                {QStringLiteral("nominalClockHz"), 80'000'000.0},
                {QStringLiteral("scale"), frequencyCorrectionScale()}});
        }
        return;
    }
    if (ns == QLatin1String("sunsdr") && verb == QLatin1String("autoAttMode")) {
        m_autoAtt.setMode(StepAttenuatorController::modeFromName(arg.toString(), m_autoAtt.mode()));
        if (3 - m_autoAtt.targetLevel() != m_frontEndState) {
            applyFrontEndLevel(m_autoAtt.targetLevel());
        }
        emit operatingStateChanged();
        if (requestId != 0) emit extensionResult(requestId, StepAttenuatorController::modeName(m_autoAtt.mode()));
        return;
    }
    if (ns == QLatin1String("sunsdr") && verb == QLatin1String("autoAttHoldSeconds")) {
        m_autoAttHoldSeconds = qBound(1, arg.toInt(), 60);
        StepAttenuatorController::Config cfg = m_autoAtt.config();
        cfg.undoDelaySec = m_autoAttHoldSeconds;
        cfg.adaptiveHoldMs = m_autoAttHoldSeconds * 1000;
        m_autoAtt.setConfig(cfg);
        emit operatingStateChanged();
        if (requestId != 0) emit extensionResult(requestId, m_autoAttHoldSeconds);
        return;
    }
    if (ns == QLatin1String("sunsdr")
        && (verb == QLatin1String("txHardwareDrivePercent")
            || verb == QLatin1String("tuneHardwareDrivePercent"))) {
        bool ok = false;
        const int requested = arg.toInt(&ok);
        if (!ok || requested < 0 || requested > 100) {
            if (requestId != 0) {
                emit extensionError(requestId, QStringLiteral("Invalid calibrated drive"));
            }
            return;
        }
        if (verb == QLatin1String("txHardwareDrivePercent")) {
            m_txDriveHardwarePercent = requested;
        } else {
            m_txTuneHardwarePercent = requested;
        }
        if (requestId != 0) {
            emit extensionResult(requestId, requested);
        }
        return;
    }
    if (ns == QLatin1String("sunsdr")
        && verb == QLatin1String("rxMeterCalibrationDb")) {
        bool ok = false;
        const double requested = arg.toDouble(&ok);
        if (!ok || !std::isfinite(requested)) {
            if (requestId != 0)
                emit extensionError(requestId, QStringLiteral("Invalid meter calibration"));
            return;
        }
        m_meterCalibrationTrimDb = qBound(-30.0, requested, 30.0);
        updateSpectrumCalibration();
        emit operatingStateChanged();
        if (requestId != 0)
            emit extensionResult(requestId, m_meterCalibrationTrimDb);
        return;
    }
    if (ns == QLatin1String("sunsdr") && verb == QLatin1String("nnrModel")) {
        m_nnrModel = qBound(0, arg.toInt(), WdspChannel::noiseReductionModelCount() - 1);
        applyNoiseStagePreferences();
        // Report the slot the primary chain actually took.
        m_nnrModel = m_dsp.noiseReductionModel();
        emit operatingStateChanged();
        if (requestId != 0) emit extensionResult(requestId, m_nnrModel);
        return;
    }
    if (ns == QLatin1String("sunsdr") && verb == QLatin1String("noiseStagesAfterAgc")) {
        m_noiseStagesAfterAgc = arg.toBool();
        applyNoiseStagePreferences();
        emit operatingStateChanged();
        if (requestId != 0) emit extensionResult(requestId, m_noiseStagesAfterAgc);
        return;
    }
    if (ns == QLatin1String("sunsdr") && verb == QLatin1String("tuningStepHz")) {
        bool ok = false;
        const int requested = arg.toInt(&ok);
        if (!ok || requested <= 0) {
            if (requestId != 0)
                emit extensionError(requestId, QStringLiteral("Invalid tuning step"));
            return;
        }
        m_tuningStepHz = qBound(1, requested, 1'000'000);
        SliceDelta delta;
        delta.step = m_tuningStepHz;
        emit sliceChanged(0, delta);
        emit operatingStateChanged();
        if (requestId != 0) emit extensionResult(requestId, m_tuningStepHz);
        return;
    }
    if (ns == QLatin1String("sunsdr") && verb == QLatin1String("panDbmRange")) {
        const QVariantMap range = arg.toMap();
        bool minOk = false;
        bool maxOk = false;
        const double minDbm = range.value(QStringLiteral("minDbm")).toDouble(&minOk);
        const double maxDbm = range.value(QStringLiteral("maxDbm")).toDouble(&maxOk);
        if (!minOk || !maxOk || minDbm < -180.0 || maxDbm > 20.0
            || maxDbm - minDbm < 10.0) {
            if (requestId != 0)
                emit extensionError(requestId, QStringLiteral("Invalid panadapter dBm range"));
            return;
        }
        m_panMinDbm = minDbm;
        m_panMaxDbm = maxDbm;
        emit panRangeChanged(QString::fromLatin1(kPanId), m_panMinDbm, m_panMaxDbm);
        emit operatingStateChanged();
        if (requestId != 0) emit extensionResult(requestId, range);
        return;
    }
    if (ns == QLatin1String("sunsdr") && verb == QLatin1String("txBandRouting")) {
        const QVariantMap routing = arg.toMap();
        const QString antenna = routing.value(QStringLiteral("antenna"))
                                    .toString().trimmed().toUpper();
        if (antenna != QLatin1String("A2") && antenna != QLatin1String("A3")
            && antenna != QLatin1String("DIRECT_DAC")) {
            if (requestId != 0) {
                emit extensionError(requestId, QStringLiteral("Invalid HF TX antenna"));
            }
            return;
        }
        // Setpoint only. With canTransmit=false and setKeying() a no-op this
        // cannot emit an antenna, PA, CONFIG_BLOCK, or MOX command.
        m_txAntenna = antenna;
        m_externalPaEnabled =
            routing.value(QStringLiteral("externalPaEnabled"), false).toBool();
        captureTxBandState();
        emit operatingStateChanged();
        if (requestId != 0) emit extensionResult(requestId, routing);
        return;
    }
    if (ns == QLatin1String("sunsdr") && verb == QLatin1String("txCfirEnabled")) {
        const bool requested = arg.toBool();
        if (m_txSession.state() != TxSessionState::Rx) {
            TransmitDelta unchanged;
            unchanged.txCfirEnabled = m_txCfirEnabled;
            emit transmitChanged(unchanged);
            if (requestId != 0) {
                emit extensionError(requestId,
                    QStringLiteral("CFIR can only change while transmit is idle"));
            }
            return;
        }
        m_txCfirEnabled = requested;
        captureTxBandState();
        emit operatingStateChanged();
        TransmitDelta delta;
        delta.txCfirEnabled = requested;
        emit transmitChanged(delta);
        if (requestId != 0) {
            emit extensionResult(requestId, requested);
        }
        return;
    }
    if (requestId != 0) {
        emit extensionError(requestId, ns == QLatin1String("sunsdr")
            ? QStringLiteral("Unsupported SunSDR extension")
            : QStringLiteral("Unknown extension namespace"));
    }
}

void SunSdrBackend::publishInitialState()
{
    MeterDef level;
    level.index = 1;
    level.source = QStringLiteral("SLC");
    level.sourceIndex = 0;
    level.name = QStringLiteral("LEVEL");
    level.unit = QStringLiteral("dBm");
    level.low = -140.0;
    level.high = 0.0;
    level.description = QStringLiteral(
        "Receive signal peak, WDSP calibrated for SunSDR2 DX");
    emit meterDefined(level);
    MeterDef subLevel = level;
    subLevel.index = 3;
    subLevel.sourceIndex = 1;
    subLevel.description = QStringLiteral(
        "RX1-B signal peak, WDSP calibrated for SunSDR2 DX");
    emit meterDefined(subLevel);
    MeterDef forward;
    forward.index = 2;
    forward.source = QStringLiteral("TX");
    forward.name = QStringLiteral("FWDPWR");
    forward.unit = QStringLiteral("Watts");
    forward.low = 0.0;
    forward.high = 120.0;
    forward.description = QStringLiteral(
        "SunSDR2 DX calibrated forward power telemetry");
    emit meterDefined(forward);

    RadioDelta radio;
    radio.model = QStringLiteral("SunSDR2 DX");
    radio.nickname = QStringLiteral("SunSDR2 DX");
    radio.bandsRaw = QStringLiteral(
        "160m,80m,60m,40m,30m,20m,17m,15m,12m,10m,6m,2m");
    radio.slicesAvailable = m_subSliceActive ? 0 : 1;
    emit radioChanged(radio);
    TransmitDelta transmit;
    transmit.rfPower = m_txDrivePercent;
    transmit.tunePower = m_txTunePercent;
    transmit.externalPaEnabled = m_externalPaEnabled;
    transmit.txCfirEnabled = m_txCfirEnabled;
    transmit.mox = false;
    transmit.tune = false;
    transmit.micSelection = QStringLiteral("PC");
    transmit.micLevel = m_txMicGain;
    transmit.sbMonitor = m_txMonitorEnabled;
    transmit.monGainSb = m_txMonitorLevel;
    transmit.speechProcEnable = m_txProcessorEnabled;
    transmit.speechProcLevel = m_txProcessorLevel;
    transmit.txFilterLow = m_txFilterLowHz;
    transmit.txFilterHigh = m_txFilterHighHz;
    transmit.voxEnable = m_voxEnable;
    transmit.voxLevel = m_voxLevel;
    transmit.voxDelay = m_voxDelay;
    transmit.amCarrierLevel = m_amCarrierLevel;
    transmit.micAcc = m_micAcc;
    emit transmitChanged(transmit);
    SliceDelta slice;
    slice.panId = QString::fromLatin1(kPanId);
    slice.letter = QStringLiteral("A");
    slice.frequency = m_frequencyHz / 1.0e6;
    slice.mode = m_mode;
    slice.filterLow = m_filterLow;
    slice.filterHigh = m_filterHigh;
    slice.agcMode = property("sunsdr.agcMode").toString();
    if (slice.agcMode->isEmpty()) slice.agcMode = QStringLiteral("med");
    slice.agcThreshold = m_agcThreshold;
    if (*slice.agcMode != QLatin1String("off")) {
        slice.agcThresholdGuideDbm = m_dsp.agcThresholdReadbackDb();
        slice.agcHangGuideDbm = m_dsp.agcHangReadbackDb();
    }
    slice.step = m_tuningStepHz;
    slice.stepList = QStringLiteral("10,50,100,250,500,1000,2500,5000,10000");
    slice.rxAntennaList = QStringList{QStringLiteral("ANT1"), QStringLiteral("ANT2")};
    slice.rxAntenna = m_rxAntenna;
    slice.txAntennaList = QStringList{QStringLiteral("ANT1")};
    slice.txAntenna = QStringLiteral("ANT1");
    slice.modeList = receiveModeNames();
    slice.audioMute = m_sliceAudioMuted[0];
    slice.audioGain = 100.0 * m_sliceAudioGain[0];
    slice.audioPan = m_sliceAudioPan[0];
    slice.active = true;
    slice.txSlice = true;
    slice.inUse = true;
    slice.anf = applySliceAutoNotch(0);
    applySliceSquelch(0, slice);
    applySliceAudioBand(0, slice);
    fillRepeaterState(0, slice);
    slice.nr = applySliceNoiseReduction(0);
    slice.nb = applySliceNoiseBlanker(0);
    slice.nbLevel = m_nbLevel[0];
    slice.nrLevel = m_nrLevel[0];
    emit sliceChanged(0, slice);
    if (m_subSliceActive) {
        m_subDsp.setMode(dspMode(m_subMode));
        m_subDsp.setFilter(m_subFilterLow, m_subFilterHigh);
        const int subAgc = m_subAgcMode == QLatin1String("off") ? 0
            : m_subAgcMode == QLatin1String("slow") ? 2
            : m_subAgcMode == QLatin1String("fast") ? 4 : 3;
        applySunAgc(m_subDsp, subAgc, m_subAgcThreshold);
        SliceDelta subSlice;
        subSlice.panId = QString::fromLatin1(kPanId);
        subSlice.letter = QStringLiteral("B");
        subSlice.frequency = m_subFrequencyHz / 1.0e6;
        subSlice.mode = m_subMode;
        subSlice.filterLow = m_subFilterLow;
        subSlice.filterHigh = m_subFilterHigh;
        subSlice.agcMode = m_subAgcMode;
        subSlice.agcThreshold = m_subAgcThreshold;
        if (m_subAgcMode != QLatin1String("off")) {
            subSlice.agcThresholdGuideDbm = m_subDsp.agcThresholdReadbackDb();
            subSlice.agcHangGuideDbm = m_subDsp.agcHangReadbackDb();
        }
        subSlice.step = m_tuningStepHz;
        subSlice.stepList = QStringLiteral("10,50,100,250,500,1000,2500,5000,10000");
        subSlice.rxAntennaList = QStringList{QStringLiteral("ANT1"), QStringLiteral("ANT2")};
        subSlice.rxAntenna = m_rxAntenna;
        subSlice.txAntennaList = QStringList{QStringLiteral("ANT1")};
        subSlice.txAntenna = QStringLiteral("ANT1");
        subSlice.modeList = receiveModeNames();
        subSlice.active = false;
        subSlice.txSlice = false;
        subSlice.inUse = true;
        subSlice.anf = applySliceAutoNotch(1);
        applySliceSquelch(1, subSlice);
        applySliceAudioBand(1, subSlice);
        fillRepeaterState(1, subSlice);
        subSlice.nr = applySliceNoiseReduction(1);
        subSlice.nb = applySliceNoiseBlanker(1);
        subSlice.nbLevel = m_nbLevel[1];
        subSlice.nrLevel = m_nrLevel[1];
        emit sliceChanged(1, subSlice);
    }
    emit panCenterBandwidthChanged(QString::fromLatin1(kPanId),
                                   (m_panCenterHz > 0.0 ? m_panCenterHz
                                                       : m_frequencyHz) / 1.0e6,
                                   m_displayBandwidthHz / 1.0e6);
    emit panBandwidthLimitsChanged(QString::fromLatin1(kPanId), 0.0390625, 0.3125);
    emit panRangeChanged(QString::fromLatin1(kPanId), m_panMinDbm, m_panMaxDbm);
    // No separate continuous RF-gain register has been established for the
    // DX. Publish an invalid range so the generic slider is hidden; ATT/PRE
    // remain the truthful physical controls and slice AGC GAIN remains DSP AGC.
    emit panRfGainInfoChanged(QString::fromLatin1(kPanId), 0, 0, 0, QString());
    emit panAntennaListChanged(QString::fromLatin1(kPanId),
                               QStringList{QStringLiteral("ANT1"), QStringLiteral("ANT2")});
    emit panRxAntennaChanged(QString::fromLatin1(kPanId), m_rxAntenna);
    // One physical selector, represented as one truthful control. Publishing
    // separate PRE and ATT controls allowed contradictory-looking states.
    emit panPreampInfoChanged(QString::fromLatin1(kPanId), QStringList{});
    emit panAttenuatorInfoChanged(QString::fromLatin1(kPanId),
                                  QStringList{QStringLiteral("-20 dB"),
                                              QStringLiteral("-10 dB"),
                                              QStringLiteral("0 dB"),
                                              QStringLiteral("+10 dB")});
    emit panPreampChanged(QString::fromLatin1(kPanId), m_frontEndState == 3 ? 1 : 0);
    emit panAttenuatorChanged(QString::fromLatin1(kPanId), m_frontEndState);
    // The remembered notches, as the panadapter markers: RadioModel cleared
    // its TnfModel on disconnect and rebuilds it from these reports.
    for (const NotchRecord& notch : m_notches) {
        NotchDelta applied;
        applied.centerHz = notch.centerHz;
        applied.widthHz = notch.widthHz;
        applied.active = notch.active;
        emit notchChanged(notch.id, applied);
    }
}

QString SunSdrBackend::txBandKeyForHz(double hz)
{
    const double mhz = hz / 1.0e6;
    for (const BandDef& band : kBands) {
        if (mhz >= band.lowMhz && mhz <= band.highMhz) {
            return QString::fromLatin1(band.name);
        }
    }
    return QStringLiteral("GEN");
}

void SunSdrBackend::captureTxBandState()
{
    m_txBandSettings.insert(m_txBandKey, QJsonObject{
        {QStringLiteral("drivePercent"), m_txDrivePercent},
        {QStringLiteral("tunePercent"), m_txTunePercent},
        {QStringLiteral("filterLowHz"), m_txFilterLowHz},
        {QStringLiteral("filterHighHz"), m_txFilterHighHz},
        {QStringLiteral("micGain"), m_txMicGain},
        {QStringLiteral("monitorEnabled"), m_txMonitorEnabled},
        {QStringLiteral("monitorLevel"), m_txMonitorLevel},
        {QStringLiteral("processorEnabled"), m_txProcessorEnabled},
        {QStringLiteral("processorLevel"), m_txProcessorLevel},
        {QStringLiteral("antenna"), m_txAntenna},
        {QStringLiteral("externalPaEnabled"), m_externalPaEnabled},
        {QStringLiteral("txCfirEnabled"), m_txCfirEnabled},
    });
}

void SunSdrBackend::restoreTxBandState(const QString& key)
{
    const QJsonObject state = m_txBandSettings.value(key);
    if (state.isEmpty()) {
        m_txDrivePercent = 1;
        m_txTunePercent = 1;
        m_txDriveHardwarePercent = 1;
        m_txTuneHardwarePercent = 1;
        m_txFilterLowHz = 100;
        m_txFilterHighHz = 3000;
        m_txMicGain = 50;
        m_txMonitorEnabled = false;
        m_txMonitorLevel = 0;
        applyTxMonitor();
        m_txProcessorEnabled = false;
        m_txProcessorLevel = 0;
        m_txAntenna = QStringLiteral("A2");
        m_externalPaEnabled = false;
        m_txCfirEnabled = true;
        return;
    }
    m_txDrivePercent = state.value(QStringLiteral("drivePercent")).toInt(1);
    m_txTunePercent = state.value(QStringLiteral("tunePercent")).toInt(1);
    m_txDriveHardwarePercent = m_txDrivePercent;
    m_txTuneHardwarePercent = m_txTunePercent;
    m_txFilterLowHz = state.value(QStringLiteral("filterLowHz")).toInt(100);
    m_txFilterHighHz = state.value(QStringLiteral("filterHighHz")).toInt(3000);
    m_txMicGain = state.value(QStringLiteral("micGain")).toInt(50);
    m_txMonitorEnabled = state.value(QStringLiteral("monitorEnabled")).toBool(false);
    m_txMonitorLevel = state.value(QStringLiteral("monitorLevel")).toInt(0);
    applyTxMonitor();
    m_txProcessorEnabled = state.value(QStringLiteral("processorEnabled")).toBool(false);
    m_txProcessorLevel = state.value(QStringLiteral("processorLevel")).toInt(0);
    m_txAntenna = state.value(QStringLiteral("antenna")).toString(QStringLiteral("A2"));
    m_externalPaEnabled =
        state.value(QStringLiteral("externalPaEnabled")).toBool(false);
    m_txCfirEnabled = state.value(QStringLiteral("txCfirEnabled")).toBool(true);
}

void SunSdrBackend::restoreTxSetpoints(const QJsonObject& txSetpoints)
{
    const QJsonObject phone = txSetpoints.value(QStringLiteral("phone")).toObject();
    m_voxEnable = phone.value(QStringLiteral("voxEnable")).toBool(false);
    m_voxLevel = qBound(0, phone.value(QStringLiteral("voxLevel")).toInt(50), 100);
    m_voxDelay = qBound(0, phone.value(QStringLiteral("voxDelay")).toInt(50), 100);
    m_amCarrierLevel = qBound(0, phone.value(QStringLiteral("amCarrierLevel")).toInt(50), 100);
    m_micAcc = phone.value(QStringLiteral("micAcc")).toBool(false);
    const QJsonObject bands = txSetpoints.value(QStringLiteral("bands")).toObject();
    for (auto it = bands.constBegin(); it != bands.constEnd(); ++it) {
        bool knownBand = it.key() == QLatin1String("GEN");
        for (const BandDef& band : kBands) {
            if (it.key() == QLatin1String(band.name)) {
                knownBand = true;
                break;
            }
        }
        if (!knownBand || !it.value().isObject()) {
            continue;
        }
        const QJsonObject input = it.value().toObject();
        const int filterLow = input.value(QStringLiteral("filterLowHz")).toInt(100);
        const int filterHigh = input.value(QStringLiteral("filterHighHz")).toInt(3000);
        const QString antenna = input.value(QStringLiteral("antenna"))
                                    .toString(QStringLiteral("A2")).toUpper();
        if (filterLow >= filterHigh || filterLow < -12'000 || filterHigh > 12'000
            || (antenna != QLatin1String("A2") && antenna != QLatin1String("A3")
                && antenna != QLatin1String("DIRECT_DAC"))) {
            continue;
        }
        m_txBandSettings.insert(it.key(), QJsonObject{
            {QStringLiteral("drivePercent"), qBound(0, input.value(
                QStringLiteral("drivePercent")).toInt(1), 100)},
            {QStringLiteral("tunePercent"), qBound(0, input.value(
                QStringLiteral("tunePercent")).toInt(1), 100)},
            {QStringLiteral("filterLowHz"), filterLow},
            {QStringLiteral("filterHighHz"), filterHigh},
            {QStringLiteral("micGain"), qBound(0, input.value(
                QStringLiteral("micGain")).toInt(50), 100)},
            {QStringLiteral("monitorEnabled"), input.value(
                QStringLiteral("monitorEnabled")).toBool(false)},
            {QStringLiteral("monitorLevel"), qBound(0, input.value(
                QStringLiteral("monitorLevel")).toInt(0), 100)},
            {QStringLiteral("processorEnabled"), input.value(
                QStringLiteral("processorEnabled")).toBool(false)},
            {QStringLiteral("processorLevel"), qBound(0, input.value(
                QStringLiteral("processorLevel")).toInt(0), 100)},
            {QStringLiteral("antenna"), antenna},
            {QStringLiteral("externalPaEnabled"), input.value(
                QStringLiteral("externalPaEnabled")).toBool(false)},
            {QStringLiteral("txCfirEnabled"), input.value(
                QStringLiteral("txCfirEnabled")).toBool(true)},
        });
    }
}

QJsonObject SunSdrBackend::captureTxSetpoints() const
{
    QHash<QString, QJsonObject> bands = m_txBandSettings;
    bands.insert(m_txBandKey, QJsonObject{
        {QStringLiteral("drivePercent"), m_txDrivePercent},
        {QStringLiteral("tunePercent"), m_txTunePercent},
        {QStringLiteral("filterLowHz"), m_txFilterLowHz},
        {QStringLiteral("filterHighHz"), m_txFilterHighHz},
        {QStringLiteral("micGain"), m_txMicGain},
        {QStringLiteral("monitorEnabled"), m_txMonitorEnabled},
        {QStringLiteral("monitorLevel"), m_txMonitorLevel},
        {QStringLiteral("processorEnabled"), m_txProcessorEnabled},
        {QStringLiteral("processorLevel"), m_txProcessorLevel},
        {QStringLiteral("antenna"), m_txAntenna},
        {QStringLiteral("externalPaEnabled"), m_externalPaEnabled},
        {QStringLiteral("txCfirEnabled"), m_txCfirEnabled},
    });
    QJsonObject serialized;
    for (auto it = bands.constBegin(); it != bands.constEnd(); ++it) {
        serialized.insert(it.key(), it.value());
    }
    return QJsonObject{
        {QStringLiteral("bands"), serialized},
        {QStringLiteral("phone"), QJsonObject{
            {QStringLiteral("voxEnable"), m_voxEnable},
            {QStringLiteral("voxLevel"), m_voxLevel},
            {QStringLiteral("voxDelay"), m_voxDelay},
            {QStringLiteral("amCarrierLevel"), m_amCarrierLevel},
            {QStringLiteral("micAcc"), m_micAcc}}}};
}

WdspChannel::Mode SunSdrBackend::dspMode(const QString& mode)
{
    const QString value = mode.toUpper();
    if (value == QLatin1String("LSB")) return WdspChannel::Mode::Lsb;
    if (value == QLatin1String("DSB")) return WdspChannel::Mode::Dsb;
    if (value == QLatin1String("CWL")) return WdspChannel::Mode::Cwl;
    if (value == QLatin1String("CW") || value == QLatin1String("CWU")) return WdspChannel::Mode::Cwu;
    if (value == QLatin1String("AM")) return WdspChannel::Mode::Am;
    if (value == QLatin1String("SAM")) return WdspChannel::Mode::Sam;
    if (value == QLatin1String("FM") || value == QLatin1String("NFM")) return WdspChannel::Mode::Fm;
    if (value == QLatin1String("WFM")) return WdspChannel::Mode::Wbfm;
    if (value == QLatin1String("DIGU")) return WdspChannel::Mode::Digu;
    if (value == QLatin1String("DIGL")) return WdspChannel::Mode::Digl;
    return WdspChannel::Mode::Usb;
}

QByteArray SunSdrBackend::floatBytes(const std::vector<float>& values)
{
    return QByteArray(reinterpret_cast<const char*>(values.data()),
                      static_cast<qsizetype>(values.size() * sizeof(float)));
}

} // namespace AetherSDR::sunsdr
