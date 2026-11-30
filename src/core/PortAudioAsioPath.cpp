#include "PortAudioAsioPath.h"

#include "ReceivePresentationSync.h"   // outputRingFillBudgetBytes

#ifdef HAVE_PORTAUDIO
#include <portaudio.h>
#ifdef Q_OS_WIN
#include <pa_asio.h>
#endif
#endif

#include <algorithm>
#include <cstring>
#include <mutex>
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace AetherSDR {

namespace {
std::mutex g_runtimeMutex;
int g_runtimeUsers = 0;
QString g_runtimeError;

QString lastHostErrorText()
{
#ifdef HAVE_PORTAUDIO
    const PaHostErrorInfo* info = Pa_GetLastHostErrorInfo();
    if (info && info->errorText && info->errorText[0] != '\0') {
        return QStringLiteral("%1 (host API %2, code %3)")
            .arg(QString::fromUtf8(info->errorText))
            .arg(info->hostApiType)
            .arg(info->errorCode);
    }
#endif
    return {};
}

bool acquireRuntime()
{
#ifdef HAVE_PORTAUDIO
    std::lock_guard<std::mutex> lock(g_runtimeMutex);
    if (g_runtimeUsers++ > 0) {
        return true;
    }
    const PaError error = Pa_Initialize();
    if (error == paNoError) {
        return true;
    }
    --g_runtimeUsers;
    g_runtimeError = QString::fromUtf8(Pa_GetErrorText(error));
#endif
    return false;
}

void releaseRuntime()
{
#ifdef HAVE_PORTAUDIO
    std::lock_guard<std::mutex> lock(g_runtimeMutex);
    if (g_runtimeUsers > 0 && --g_runtimeUsers == 0) {
        Pa_Terminate();
    }
#endif
}

size_t nextPowerOfTwo(size_t value)
{
    size_t result = 1;
    while (result < value) {
        result <<= 1;
    }
    return result;
}
} // namespace

class PortAudioAsioPath::Ring {
public:
    explicit Ring(size_t samples)
        : m_data(nextPowerOfTwo(std::max<size_t>(samples, 2))),
          m_mask(m_data.size() - 1)
    {
    }

    size_t readable() const
    {
        return m_write.load(std::memory_order_acquire)
               - m_read.load(std::memory_order_acquire);
    }
    size_t writable() const { return m_data.size() - readable(); }
    size_t capacity() const { return m_data.size(); }

    size_t write(const float* source, size_t count)
    {
        const size_t amount = std::min(count, writable());
        const size_t write = m_write.load(std::memory_order_relaxed);
        for (size_t i = 0; i < amount; ++i) {
            m_data[(write + i) & m_mask] = source[i];
        }
        m_write.store(write + amount, std::memory_order_release);
        return amount;
    }

    size_t read(float* destination, size_t count)
    {
        const size_t amount = std::min(count, readable());
        const size_t read = m_read.load(std::memory_order_relaxed);
        for (size_t i = 0; i < amount; ++i) {
            destination[i] = m_data[(read + i) & m_mask];
        }
        m_read.store(read + amount, std::memory_order_release);
        return amount;
    }

private:
    std::vector<float> m_data;
    size_t m_mask;
    std::atomic<size_t> m_read{0};
    std::atomic<size_t> m_write{0};
};

PortAudioAsioPath::PortAudioAsioPath(QObject* parent) : QIODevice(parent)
{
    if (acquireRuntime()) {
        open(QIODevice::ReadWrite | QIODevice::Unbuffered);
    }
}

PortAudioAsioPath::~PortAudioAsioPath()
{
    stop();
    close();
    releaseRuntime();
}

bool PortAudioAsioPath::available()
{
#if defined(HAVE_PORTAUDIO) && defined(Q_OS_WIN)
    if (!acquireRuntime()) {
        return false;
    }
    const bool found = Pa_GetDeviceCount() > 0;
    releaseRuntime();
    return found;
#else
    return false;
#endif
}

QList<PortAudioAsioPath::Device> PortAudioAsioPath::devices()
{
    QList<Device> result;
#if defined(HAVE_PORTAUDIO) && defined(Q_OS_WIN)
    if (!acquireRuntime()) {
        return result;
    }
    const int deviceCount = Pa_GetDeviceCount();
    for (int index = 0; index < deviceCount; ++index) {
        const PaDeviceInfo* info = Pa_GetDeviceInfo(index);
        if (!info) {
            continue;
        }
        const PaHostApiInfo* host = Pa_GetHostApiInfo(info->hostApi);
        Device device;
        device.name = QString::fromUtf8(info->name);
        device.hostApiName = host && host->name ? QString::fromUtf8(host->name) : QStringLiteral("Unknown");
        device.hostApiType = host ? host->type : paInDevelopment;
        device.index = index;
        device.inputChannels = info->maxInputChannels;
        device.outputChannels = info->maxOutputChannels;
        device.defaultSampleRate = info->defaultSampleRate;
        if (device.hostApiType == paASIO) {
            PaAsio_GetAvailableBufferSizes(index, &device.minBufferFrames,
                                           &device.maxBufferFrames,
                                           &device.preferredBufferFrames,
                                           &device.bufferGranularity);
        }
        for (int channel = 0; channel < device.inputChannels; ++channel) {
            const char* name = nullptr;
            if (device.hostApiType == paASIO) {
                PaAsio_GetInputChannelName(index, channel, &name);
            }
            device.inputChannelNames.append(name ? QString::fromUtf8(name)
                                                  : QString::number(channel + 1));
        }
        for (int channel = 0; channel < device.outputChannels; ++channel) {
            const char* name = nullptr;
            if (device.hostApiType == paASIO) {
                PaAsio_GetOutputChannelName(index, channel, &name);
            }
            device.outputChannelNames.append(name ? QString::fromUtf8(name)
                                                   : QString::number(channel + 1));
        }
        result.append(device);
    }
    releaseRuntime();
#endif
#ifdef Q_OS_WIN
    // An ASIO driver may be single-client even across APIs. While Radio Setup
    // is enumerating, the existing Qt/WASAPI path can legitimately own the
    // same MOTU hardware, causing PortAudio's capability probe to omit that
    // registered ASIO driver. Keep it selectable by merging the authoritative
    // 64-bit Windows ASIO registration names. The real channel capabilities
    // are queried after switching paths closes Qt audio and reinitializes PA.
    HKEY asioKey = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\ASIO", 0,
                      KEY_READ | KEY_WOW64_64KEY, &asioKey) == ERROR_SUCCESS) {
        DWORD index = 0;
        wchar_t name[256];
        DWORD nameLength = static_cast<DWORD>(std::size(name));
        while (RegEnumKeyExW(asioKey, index++, name, &nameLength, nullptr,
                             nullptr, nullptr, nullptr) == ERROR_SUCCESS) {
            const QString registeredName = QString::fromWCharArray(
                name, static_cast<qsizetype>(nameLength));
            const bool present = std::any_of(
                result.cbegin(), result.cend(), [&registeredName](const Device& device) {
                    return device.name.compare(registeredName, Qt::CaseInsensitive) == 0;
                });
            if (!present) {
                Device busyDevice;
                busyDevice.name = registeredName;
                busyDevice.hostApiName = QStringLiteral("ASIO");
                busyDevice.hostApiType = paASIO;
                busyDevice.inputChannels = 2;
                busyDevice.outputChannels = 2;
                busyDevice.defaultSampleRate = 48000.0;
                busyDevice.preferredBufferFrames = 256;
                busyDevice.inputChannelNames = {QStringLiteral("Channel 1 (probe after switch)"),
                                                QStringLiteral("Channel 2 (probe after switch)")};
                busyDevice.outputChannelNames = busyDevice.inputChannelNames;
                result.append(busyDevice);
            }
            nameLength = static_cast<DWORD>(std::size(name));
        }
        RegCloseKey(asioKey);
    }
#endif
    return result;
}

QString PortAudioAsioPath::errorText() { return g_runtimeError; }

int PortAudioAsioPath::findDevice(int hostApiType, const QString& name)
{
    for (const Device& device : devices()) {
        if (device.hostApiType == hostApiType && device.name == name) {
            return device.index;
        }
    }
    return -1;
}

bool PortAudioAsioPath::start(int hostApiType, const QString& inputDeviceName,
                              const QString& outputDeviceName,
                              int sampleRate,
                              int bufferFrames, int inputLeft, int inputRight,
                              int outputLeft, int outputRight, int ringBufferFrames,
                              int targetBufferFrames)
{
    stop();
    m_hasInput = false;
#if defined(HAVE_PORTAUDIO) && defined(Q_OS_WIN)
    m_inputDeviceIndex = findDevice(hostApiType, inputDeviceName);
    m_outputDeviceIndex = findDevice(hostApiType, outputDeviceName);
    const PaDeviceInfo* inputDevice = Pa_GetDeviceInfo(m_inputDeviceIndex);
    const PaDeviceInfo* outputDevice = Pa_GetDeviceInfo(m_outputDeviceIndex);
    const bool asio = hostApiType == paASIO;
    // Output-only endpoints are legitimate selections. A virtual cable's
    // playback half (VB-CABLE "CABLE Input", VAC's output ports) reports
    // maxInputChannels == 0, and the engine falls back to the output device
    // name when no separate input is configured -- so requiring a duplex pair
    // rejected exactly the device the operator picked, before the stream was
    // ever opened ("Invalid PortAudio channel selection (0 inputs, 2 outputs)").
    // A duplex driver like ReaRoute passes either way, which is why this only
    // ever reproduced for operators routing into a one-way virtual port
    // (reported 2026-09-21). RX plays; TX capture simply has no source here and
    // the engine is told so through hasInput().
    const bool inputUsable = inputDevice != nullptr
        && inputDevice->maxInputChannels > 0
        && inputLeft >= 0 && inputRight >= 0
        && inputLeft < inputDevice->maxInputChannels
        && inputRight < inputDevice->maxInputChannels;
    if (asio && inputUsable && m_inputDeviceIndex != m_outputDeviceIndex) {
        g_runtimeError = QStringLiteral("ASIO input and output must use the same driver");
        return false;
    }
    if (!outputDevice || outputLeft < 0 || outputRight < 0
        || outputLeft >= outputDevice->maxOutputChannels
        || outputRight >= outputDevice->maxOutputChannels) {
        const QString hostError = lastHostErrorText();
        g_runtimeError = m_outputDeviceIndex < 0
            ? QStringLiteral("PortAudio device failed capability initialization%1")
                  .arg(
                       hostError.isEmpty() ? QString()
                                           : QStringLiteral(": %1").arg(hostError))
            : QStringLiteral("Invalid PortAudio output channel selection (%1 outputs)")
                  .arg(outputDevice->maxOutputChannels);
        return false;
    }
    m_hasInput = inputUsable;

    // The stream is opened with paFramesPerBufferUnspecified, so the host --
    // not bufferFrames -- decides how many frames each callback carries. Every
    // buffer here must therefore cover the largest callback a Windows host API
    // realistically delivers, not just the configured size: a callback wider
    // than m_resampleScratch used to bail out before consuming anything, which
    // stuck outputBytesFree() at 0 and silenced RX for good. Headroom here is
    // well under a megabyte and must not change the operator's latency, which
    // is governed by m_targetBufferFrames below: the RX drain fills through
    // outputBytesFillBudget(), not outputBytesFree(), so the padding is never
    // topped up with a source backlog.
    constexpr int kMaxHostCallbackFrames = 8192;
    const int safeRingFrames = std::max({ringBufferFrames, bufferFrames * 4,
                                         kMaxHostCallbackFrames * 2});
    // Clamp against the operator's configured ring, not the padded one, so the
    // extra headroom cannot silently raise the reserve (and the latency).
    const int configuredRingFrames = std::max(ringBufferFrames, bufferFrames * 4);
    m_targetBufferFrames = std::clamp(targetBufferFrames, bufferFrames,
                                      configuredRingFrames - bufferFrames);
    m_outputPrimed = false;
    m_clockMatchAccumulator = 0.0;
    m_clockMatchBias = 0.0;
    m_smoothedQueuedFrames = static_cast<double>(m_targetBufferFrames);
    m_lastOutputLeft = 0.0f;
    m_lastOutputRight = 0.0f;
    m_inputRing = std::make_unique<Ring>(static_cast<size_t>(safeRingFrames) * 2);
    m_outputRing = std::make_unique<Ring>(static_cast<size_t>(safeRingFrames) * 2);
    m_inputScratch.resize(static_cast<size_t>(safeRingFrames) * 2);
    m_clockMatchScratch.resize((static_cast<size_t>(safeRingFrames) + 1) * 2);
    m_resampleScratch.resize(static_cast<size_t>(safeRingFrames) * 2);
    int inputSelectors[2]{inputLeft, inputRight};
    int outputSelectors[2]{outputLeft, outputRight};
    PaAsioStreamInfo inputInfo{sizeof(PaAsioStreamInfo), paASIO, 1,
                               paAsioUseChannelSelectors, inputSelectors};
    PaAsioStreamInfo outputInfo{sizeof(PaAsioStreamInfo), paASIO, 1,
                                paAsioUseChannelSelectors, outputSelectors};
    m_hostApiType = hostApiType;
    m_inputStreamChannels = m_hasInput ? (asio ? 2 : std::max(inputLeft, inputRight) + 1) : 0;
    m_outputStreamChannels = asio ? 2 : std::max(outputLeft, outputRight) + 1;
    m_inputLeft = asio ? 0 : inputLeft;
    m_inputRight = asio ? 1 : inputRight;
    m_outputLeft = asio ? 0 : outputLeft;
    m_outputRight = asio ? 1 : outputRight;
    PaStreamParameters input{m_inputDeviceIndex, m_inputStreamChannels, paFloat32,
                             static_cast<double>(bufferFrames) / sampleRate,
                             asio ? &inputInfo : nullptr};
    PaStreamParameters output{m_outputDeviceIndex, m_outputStreamChannels, paFloat32,
                              static_cast<double>(bufferFrames) / sampleRate,
                              asio ? &outputInfo : nullptr};
    // A null input parameter is how PortAudio is asked for a playback-only
    // stream; passing a populated one with a 0-input device fails the open.
    PaError error = Pa_OpenStream(&m_stream, m_hasInput ? &input : nullptr, &output,
                                  sampleRate,
                                  paFramesPerBufferUnspecified, paNoFlag,
                                  &PortAudioAsioPath::callback, this);
    if (error == paNoError) {
        error = Pa_StartStream(m_stream);
    }
    if (error != paNoError) {
        g_runtimeError = QString::fromUtf8(Pa_GetErrorText(error));
        stop();
        return false;
    }
    m_sampleRate = sampleRate;
    m_bufferFrames = bufferFrames;
    return true;
#else
    Q_UNUSED(hostApiType); Q_UNUSED(inputDeviceName); Q_UNUSED(outputDeviceName);
    Q_UNUSED(sampleRate); Q_UNUSED(bufferFrames);
    Q_UNUSED(inputLeft); Q_UNUSED(inputRight); Q_UNUSED(outputLeft);
    Q_UNUSED(outputRight); Q_UNUSED(ringBufferFrames); Q_UNUSED(targetBufferFrames);
    g_runtimeError = QStringLiteral("The PortAudio Windows path is unavailable in this build");
    return false;
#endif
}

void PortAudioAsioPath::stop()
{
#ifdef HAVE_PORTAUDIO
    if (m_stream) {
        Pa_StopStream(m_stream);
        Pa_CloseStream(m_stream);
        m_stream = nullptr;
    }
#endif
    m_inputRing.reset();
    m_outputRing.reset();
}

qint64 PortAudioAsioPath::bytesAvailable() const
{
    return m_inputRing ? static_cast<qint64>(m_inputRing->readable() * sizeof(float))
                       : 0;
}

qsizetype PortAudioAsioPath::outputBytesFree() const
{
    return m_outputRing ? static_cast<qsizetype>(m_outputRing->writable() * sizeof(float))
                        : 0;
}

qsizetype PortAudioAsioPath::outputBytesFillBudget() const
{
    if (!m_outputRing) {
        return 0;
    }
    // The host may deliver wider callbacks than the configured buffer; the
    // headroom follows the wider of the two so the prime threshold
    // (target + one callback) stays reachable.
    const int callbackFrames = std::max(
        m_bufferFrames,
        static_cast<int>(std::min<unsigned long>(m_actualCallbackFrames.load(std::memory_order_relaxed),
                                                 static_cast<unsigned long>(1 << 20))));
    return outputRingFillBudgetBytes(
        static_cast<qsizetype>(m_outputRing->readable() * sizeof(float)),
        static_cast<qsizetype>(m_outputRing->writable() * sizeof(float)),
        m_targetBufferFrames, callbackFrames,
        static_cast<qsizetype>(2 * sizeof(float)));
}

int PortAudioAsioPath::outputQueuedMs() const
{
    if (!m_outputRing || m_sampleRate <= 0) {
        return 0;
    }
    return static_cast<int>(m_outputRing->readable() * 500 / m_sampleRate);
}

qint64 PortAudioAsioPath::readData(char* data, qint64 maxSize)
{
    if (!m_inputRing || maxSize <= 0) {
        return 0;
    }
    const size_t samples = static_cast<size_t>(maxSize) / sizeof(float);
    return static_cast<qint64>(m_inputRing->read(reinterpret_cast<float*>(data), samples)
                               * sizeof(float));
}

qint64 PortAudioAsioPath::writeData(const char* data, qint64 maxSize)
{
    if (!m_outputRing || maxSize <= 0) {
        return 0;
    }
    const size_t samples = static_cast<size_t>(maxSize) / sizeof(float);
    const size_t written = m_outputRing->write(
        reinterpret_cast<const float*>(data), samples);
    m_outputFramesWritten.fetch_add(written / 2, std::memory_order_relaxed);
    return static_cast<qint64>(written * sizeof(float));
}

int PortAudioAsioPath::callback(const void* input, void* output,
                                unsigned long frames,
                                const PaStreamCallbackTimeInfo*,
                                unsigned long flags, void* userData)
{
    return static_cast<PortAudioAsioPath*>(userData)->process(
        static_cast<const float*>(input), static_cast<float*>(output), frames, flags);
}

int PortAudioAsioPath::process(const float* input, float* output,
                               unsigned long frames, unsigned long flags)
{
    const size_t samples = static_cast<size_t>(frames) * 2;
    m_actualCallbackFrames.store(frames, std::memory_order_relaxed);
    m_callbacks.fetch_add(1, std::memory_order_relaxed);
    m_statusFlags.fetch_or(flags, std::memory_order_relaxed);
    if (samples > m_resampleScratch.size()) {
        std::fill(output,
                  output + static_cast<size_t>(frames) * m_outputStreamChannels,
                  0.0f);
        m_outputUnderruns.fetch_add(1, std::memory_order_relaxed);
        m_outputPrimed = false;
        return 0;
    }
    if (input && m_captureEnabled.load(std::memory_order_relaxed) && m_inputRing) {
        const size_t inputFrames = std::min(
            static_cast<size_t>(frames), m_inputScratch.size() / 2);
        for (size_t frame = 0; frame < inputFrames; ++frame) {
            m_inputScratch[frame * 2]
                = input[frame * m_inputStreamChannels + m_inputLeft];
            m_inputScratch[frame * 2 + 1]
                = input[frame * m_inputStreamChannels + m_inputRight];
        }
        const size_t inputSamples = inputFrames * 2;
        if (inputFrames != frames
            || m_inputRing->write(m_inputScratch.data(), inputSamples) != inputSamples) {
            m_inputOverruns.fetch_add(1, std::memory_order_relaxed);
        }
    }
    if (!m_rxOutputActive.load(std::memory_order_acquire)) {
        // RX production intentionally stops while a host-modulated radio owns
        // the hardware stream for TX. Keep duplex ASIO clocking without
        // reporting that intentional silence as starvation, discard the old
        // RX tail, and require a fresh reserve after unkey.
        if (m_outputRing) {
            const size_t staleSamples = std::min(
                m_outputRing->readable(), m_clockMatchScratch.size());
            if (staleSamples > 0) {
                m_outputRing->read(m_clockMatchScratch.data(), staleSamples);
            }
        }
        m_outputPrimed = false;
        m_clockMatchAccumulator = 0.0;
        std::fill(output,
                  output + static_cast<size_t>(frames) * m_outputStreamChannels,
                  0.0f);
        return 0;
    }
    const size_t queuedFrames = m_outputRing ? m_outputRing->readable() / 2 : 0;
    if (!m_outputPrimed) {
        // The target is the reserve that should remain after this callback,
        // not the pre-callback amount that is about to be consumed.
        //
        // Cap it at what the ring can actually hold. Pa_OpenStream is called
        // with paFramesPerBufferUnspecified, so `frames` is the host's choice
        // -- an ASIO driver's own buffer, or whatever WASAPI/MME hands us --
        // and has no relationship to the configured bufferFrames the rings
        // were sized from. When targetBufferFrames + frames exceeded the ring,
        // this threshold was unreachable: the callback consumed nothing, the
        // producer filled the ring, outputBytesFree() stuck at 0 and RX went
        // permanently silent. With the shipped defaults (buffer 256, ring
        // 4096, target 2048) any host callback above 2048 frames deadlocked --
        // REAPER's ReaRoute at 4096 always did (KK68, 2026-09-21).
        const size_t capacityFrames = m_outputRing ? m_outputRing->capacity() / 2 : 0;
        // Leave a callback of headroom so the producer is never required to
        // fill the ring completely before playback can begin.
        const size_t reachableFrames = capacityFrames > static_cast<size_t>(frames)
            ? capacityFrames - static_cast<size_t>(frames)
            : capacityFrames;
        const size_t primeFrames = std::min(
            static_cast<size_t>(m_targetBufferFrames) + static_cast<size_t>(frames),
            reachableFrames);
        if (queuedFrames < primeFrames) {
            std::fill(output,
                      output + static_cast<size_t>(frames) * m_outputStreamChannels,
                      0.0f);
            return 0;
        }
        m_outputPrimed = true;
        m_smoothedQueuedFrames = static_cast<double>(queuedFrames);
        m_prebufferEvents.fetch_add(1, std::memory_order_relaxed);
    }

    // The radio/network producer clock and the ASIO hardware clock are never
    // exactly identical. Slowly slip one stereo frame when occupancy drifts
    // away from the operator's target instead of eventually emptying/filling
    // the ring. One-frame corrections are bounded and occur between callback
    // blocks; no allocation or synchronization enters the real-time thread.
    // Producer writes arrive in blocks, so instantaneous occupancy naturally
    // saws above and below the target even with perfectly matched clocks. The
    // former controller treated every high side of that sawtooth as positive
    // drift and deleted substantially more frames than it repeated, eventually
    // manufacturing its own underrun. Track the long-term queue centre and
    // ignore a callback-sized arrival band; only sustained drift earns a slip.
    constexpr double kOccupancySmoothing = 0.02;
    m_smoothedQueuedFrames += kOccupancySmoothing
        * (static_cast<double>(queuedFrames) - m_smoothedQueuedFrames);
    const double target = std::max(1.0,
        static_cast<double>(m_targetBufferFrames) + static_cast<double>(frames));
    const double lowDeadband = std::max(1.0, static_cast<double>(frames) * 0.5);
    // A bursty producer can legitimately sit several blocks above target.
    // Deleting there is destructive; the ring has ample capacity and latency
    // is still bounded. Reserve drops for sustained high-water growth, while
    // repeats engage close to the low edge to protect continuity.
    const double highDeadband = std::max(1.0, static_cast<double>(frames) * 4.0);
    const double error = m_smoothedQueuedFrames - target;
    double correction = 0.0;
    if (error > highDeadband) {
        correction = (error - highDeadband) / highDeadband;
    } else if (error < -lowDeadband) {
        correction = (error + lowDeadband) / lowDeadband;
    }
    correction = std::clamp(correction, -1.0, 1.0);
    // Integral term. The SunSDR2 DX delivers 0.25-0.27% fewer IQ samples
    // than its nominal 312.5 kS/s (measured 2026-09-24 over repeated 60 s
    // windows against the QPC clock; the device side runs at exactly
    // 48000/s), so ~0.65 frames per 256-frame callback must be repeated for
    // as long as the session lasts. A proportional controller can only
    // supply that from a standing error, which parked the ring a deadband
    // below target where the producer's block sawtooth reached the
    // low-water stretch every few seconds: the audible chop. Learn the
    // standing rate from the smoothed occupancy error itself, but only
    // near the target so the start-up drain of a full ring cannot wind it
    // up, and bound it to one frame per callback.
    const double errorCallbacks = error / static_cast<double>(frames);
    constexpr double kBiasGain = 0.0002;   // per callback per callback of error
    if (std::abs(errorCallbacks) <= 4.0) {
        m_clockMatchBias = std::clamp(m_clockMatchBias + kBiasGain * errorCallbacks,
                                      -1.0, 1.0);
    }
    // Inside the deadbands the proportional term is zero; a small gain
    // there damps the integral loop without reintroducing the sawtooth
    // chasing the deadbands exist to prevent.
    if (correction == 0.0) {
        correction = 0.1 * errorCallbacks;
    }
    constexpr double kMaxSlipFramesPerCallback = 4.0;  // 1.6% at 256 frames
    m_clockMatchAccumulator += std::clamp(correction + m_clockMatchBias,
                                          -kMaxSlipFramesPerCallback,
                                          kMaxSlipFramesPerCallback);
    // A refused slip (ring too shallow to drop from) must not bank frames to
    // be paid back in one burst later.
    m_clockMatchAccumulator = std::clamp(m_clockMatchAccumulator,
                                         -2.0 * kMaxSlipFramesPerCallback,
                                         2.0 * kMaxSlipFramesPerCallback);
    size_t framesToRead = frames;
    if (queuedFrames > 0 && queuedFrames < static_cast<size_t>(frames)) {
        // Preserve continuity through a short producer gap. The generic
        // interpolation below time-stretches this one low-water block to the
        // device callback size without fabricating zeros or losing priming.
        framesToRead = queuedFrames;
        m_clockMatchAccumulator = 0.0;
        // Reaching low water while the bias still says "drop" means the bias
        // was learned during a drain (start-up, or after a burst) and is now
        // wrong in the direction that empties the ring; forget it.
        if (m_clockMatchBias > 0.0) {
            m_clockMatchBias = 0.0;
        }
        m_lowWaterStretches.fetch_add(1, std::memory_order_relaxed);
    } else if (m_clockMatchAccumulator >= 1.0) {
        // Drop up to kMaxSlipFramesPerCallback source frames, spread over the
        // callback by the interpolation below (a 4-in-256 change is a 1.6%
        // pitch shift for 5 ms, well under what a raw discontinuity costs).
        const size_t slip = std::min(
            static_cast<size_t>(m_clockMatchAccumulator),
            static_cast<size_t>(kMaxSlipFramesPerCallback));
        if (queuedFrames > static_cast<size_t>(frames) + slip
            && (static_cast<size_t>(frames) + slip) * 2 <= m_clockMatchScratch.size()) {
            framesToRead = frames + slip;
            m_clockMatchAccumulator -= static_cast<double>(slip);
            m_clockMatchDrops.fetch_add(slip, std::memory_order_relaxed);
        }
    } else if (m_clockMatchAccumulator <= -1.0 && frames > 1
               && static_cast<size_t>(frames) * 2 <= m_clockMatchScratch.size()) {
        const size_t slip = std::min({
            static_cast<size_t>(-m_clockMatchAccumulator),
            static_cast<size_t>(kMaxSlipFramesPerCallback),
            static_cast<size_t>(frames - 1)});
        framesToRead = frames - slip;
        m_clockMatchAccumulator += static_cast<double>(slip);
        m_clockMatchRepeats.fetch_add(slip, std::memory_order_relaxed);
    }

    const size_t requestedSamples = framesToRead * 2;
    float* readTarget = m_clockMatchScratch.data();
    const size_t read = m_outputRing
        ? m_outputRing->read(readTarget, requestedSamples) : 0;
    m_outputFramesRead.fetch_add(read / 2, std::memory_order_relaxed);
    const float* playback = readTarget;
    if (framesToRead != frames && read == requestedSamples) {
        // Distribute the one-frame clock correction over the whole callback.
        // A raw drop/repeat creates a sample discontinuity (an audible click),
        // while this linear interpolation changes the block duration smoothly.
        const double sourceSpan = static_cast<double>(framesToRead - 1);
        const double outputSpan = static_cast<double>(frames - 1);
        for (size_t outputFrame = 0; outputFrame < frames; ++outputFrame) {
            const double sourcePosition = outputFrame * sourceSpan / outputSpan;
            const size_t lower = static_cast<size_t>(sourcePosition);
            const size_t upper = std::min(lower + 1, framesToRead - 1);
            const float fraction = static_cast<float>(sourcePosition - lower);
            for (size_t channel = 0; channel < 2; ++channel) {
                const float first = readTarget[lower * 2 + channel];
                const float second = readTarget[upper * 2 + channel];
                m_resampleScratch[outputFrame * 2 + channel]
                    = first + (second - first) * fraction;
            }
        }
        playback = m_resampleScratch.data();
    }
    if (read < requestedSamples) {
        // A producer wake-up can miss the callback boundary by only part of a
        // block.  Zero-filling that tail and forcing another full prebuffer
        // converted one small scheduling miss into several callbacks of hard
        // silence. Preserve continuity for a partial block with a short decay;
        // only a completely empty ring loses priming and rebuilds the reserve.
        const size_t availableFrames = std::min(read / 2,
                                                static_cast<size_t>(frames));
        float left = availableFrames > 0
            ? readTarget[(availableFrames - 1) * 2] : m_lastOutputLeft;
        float right = availableFrames > 0
            ? readTarget[(availableFrames - 1) * 2 + 1] : m_lastOutputRight;
        constexpr float kConcealmentDecay = 0.997f;
        for (size_t frame = availableFrames; frame < frames; ++frame) {
            left *= kConcealmentDecay;
            right *= kConcealmentDecay;
            readTarget[frame * 2] = left;
            readTarget[frame * 2 + 1] = right;
        }
        playback = readTarget;
        m_concealedOutputFrames.fetch_add(frames - availableFrames,
                                          std::memory_order_relaxed);
        m_outputUnderruns.fetch_add(1, std::memory_order_relaxed);
        if (availableFrames == 0) {
            m_emptyStarvations.fetch_add(1, std::memory_order_relaxed);
            m_outputPrimed = false;
        } else {
            m_partialStarvations.fetch_add(1, std::memory_order_relaxed);
        }
    }
    const float gain = m_outputGain.load(std::memory_order_relaxed);
    std::fill(output, output + static_cast<size_t>(frames) * m_outputStreamChannels,
              0.0f);
    for (size_t frame = 0; frame < frames; ++frame) {
        output[frame * m_outputStreamChannels + m_outputLeft]
            = playback[frame * 2] * gain;
        output[frame * m_outputStreamChannels + m_outputRight]
            = playback[frame * 2 + 1] * gain;
    }
    if (frames > 0) {
        m_lastOutputLeft = playback[(static_cast<size_t>(frames) - 1) * 2];
        m_lastOutputRight = playback[(static_cast<size_t>(frames) - 1) * 2 + 1];
    }
    return 0;
}

QJsonObject PortAudioAsioPath::diagnostics() const
{
    return {{QStringLiteral("running"), isRunning()},
            {QStringLiteral("hasInput"), m_hasInput},
            {QStringLiteral("sampleRate"), m_sampleRate},
            {QStringLiteral("bufferFrames"), m_bufferFrames},
            {QStringLiteral("actualCallbackFrames"), static_cast<qint64>(m_actualCallbackFrames.load())},
            {QStringLiteral("targetBufferFrames"), m_targetBufferFrames},
            {QStringLiteral("callbacks"), static_cast<qint64>(m_callbacks.load())},
            {QStringLiteral("inputOverruns"), static_cast<qint64>(m_inputOverruns.load())},
            {QStringLiteral("outputUnderruns"), static_cast<qint64>(m_outputUnderruns.load())},
            {QStringLiteral("clockMatchDrops"), static_cast<qint64>(m_clockMatchDrops.load())},
            {QStringLiteral("clockMatchRepeats"), static_cast<qint64>(m_clockMatchRepeats.load())},
            {QStringLiteral("prebufferEvents"), static_cast<qint64>(m_prebufferEvents.load())},
            {QStringLiteral("concealedOutputFrames"), static_cast<qint64>(m_concealedOutputFrames.load())},
            {QStringLiteral("outputFramesWritten"), static_cast<qint64>(m_outputFramesWritten.load())},
            {QStringLiteral("outputFramesRead"), static_cast<qint64>(m_outputFramesRead.load())},
            {QStringLiteral("partialStarvations"), static_cast<qint64>(m_partialStarvations.load())},
            {QStringLiteral("emptyStarvations"), static_cast<qint64>(m_emptyStarvations.load())},
            {QStringLiteral("lowWaterStretches"), static_cast<qint64>(m_lowWaterStretches.load())},
            {QStringLiteral("clockMatchBias"), m_clockMatchBias},
            {QStringLiteral("statusFlags"), static_cast<qint64>(m_statusFlags.load())},
            {QStringLiteral("inputQueuedBytes"), bytesAvailable()},
            {QStringLiteral("outputQueuedMs"), outputQueuedMs()}};
}

bool PortAudioAsioPath::showControlPanel(void* parentWindow)
{
#if defined(HAVE_PORTAUDIO) && defined(Q_OS_WIN)
    return m_hostApiType == paASIO && m_outputDeviceIndex >= 0
           && PaAsio_ShowControlPanel(m_outputDeviceIndex, parentWindow) == paNoError;
#else
    Q_UNUSED(parentWindow);
    return false;
#endif
}

} // namespace AetherSDR
