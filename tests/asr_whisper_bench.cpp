// Decode-latency benchmark for the whisper.cpp path used by Copy Assist.
//
// Not a test: it needs a real ggml model and a real speech clip, so it is never
// registered with ctest. It replays the exact whisper_full_params that
// WhisperAsrBackend::transcribe() builds, then varies the knobs that decide how
// much work one decode costs (language auto-detect, temperature fallback,
// audio_ctx) across several clip lengths, printing wall-clock per decode plus
// whisper's own encode/decode/fallback accounting.
//
//   asr_whisper_bench <ggml-model.bin> <clip.f32 16k mono> [start-s] [gpu 0|1]
//
// Produce the clip with: ffmpeg -i clip.wav -f f32le -ac 1 -ar 16000 clip.pcm

#include "whisper.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace {

std::string g_log;

void logCapture(ggml_log_level, const char* text, void*)
{
    g_log += text;
}

// Print only the interesting lines from whisper_print_timings()'s output.
void printTimingLines(const std::string& log)
{
    size_t pos = 0;
    while (pos < log.size()) {
        size_t nl = log.find('\n', pos);
        if (nl == std::string::npos) {
            nl = log.size();
        }
        const std::string line = log.substr(pos, nl - pos);
        pos = nl + 1;
        if (line.find("fallbacks") != std::string::npos
            || line.find("encode time") != std::string::npos
            || line.find("decode time") != std::string::npos
            || line.find("batchd time") != std::string::npos
            || line.find("prompt time") != std::string::npos
            || line.find("mel time") != std::string::npos
            || line.find("auto-detected") != std::string::npos) {
            std::printf("      %s\n", line.c_str());
        }
    }
}

struct Variant {
    const char* name;
    bool autoLang;
    bool translate;
    bool fallback;
    bool fitCtx;
};

} // namespace

int main(int argc, char** argv)
{
    if (argc < 3) {
        std::fprintf(stderr, "usage: %s <model> <pcm f32 16k mono> [start-s] [gpu]\n", argv[0]);
        return 2;
    }
    const char* modelPath = argv[1];
    const char* pcmPath = argv[2];
    const double startS = argc > 3 ? std::atof(argv[3]) : 5.0;
    const bool useGpu = argc > 4 ? std::atoi(argv[4]) != 0 : true;

    std::vector<float> samples;
    {
        std::ifstream in(pcmPath, std::ios::binary);
        if (!in) {
            std::fprintf(stderr, "cannot open %s\n", pcmPath);
            return 1;
        }
        in.seekg(0, std::ios::end);
        const std::streamsize bytes = in.tellg();
        in.seekg(0);
        samples.resize(static_cast<size_t>(bytes / 4));
        in.read(reinterpret_cast<char*>(samples.data()), bytes);
    }
    std::printf("clip: %.1f s of 16 kHz audio, start offset %.1f s, gpu=%d\n",
                samples.size() / 16000.0, startS, useGpu ? 1 : 0);

    whisper_log_set(logCapture, nullptr);

    whisper_context_params cparams = whisper_context_default_params();
    cparams.use_gpu = useGpu;
    cparams.gpu_device = 0;
    auto t0 = std::chrono::steady_clock::now();
    whisper_context* ctx = whisper_init_from_file_with_params(modelPath, cparams);
    auto t1 = std::chrono::steady_clock::now();
    if (ctx == nullptr) {
        std::fprintf(stderr, "model load failed\n%s", g_log.c_str());
        return 1;
    }
    std::printf("model load: %.0f ms\n",
                std::chrono::duration<double, std::milli>(t1 - t0).count());
    g_log.clear();

    static const char* kPrompt =
        "Amateur radio contact. CQ, QRZ, QSL, QTH, QSB, QRM, QRN, QSY, QSO, "
        "RST, DX, portable, mobile, callsign, signal report.";

    const Variant variants[] = {
        {"A app-now: auto+translate, fallback on", true, true, true, false},
        {"B auto+translate, NO fallback", true, true, false, false},
        {"C en transcribe, fallback on", false, false, true, false},
        {"D en transcribe, NO fallback", false, false, false, false},
        {"E en transcribe, NO fallback, audio_ctx fitted", false, false, false, true},
        {"F auto+translate, NO fallback, audio_ctx fitted", true, true, false, true},
    };
    const double clipSeconds[] = {3.0, 6.0, 10.0, 20.0};

    auto makeParams = [&](const Variant& v, double sec) {
        whisper_full_params p = whisper_full_default_params(WHISPER_SAMPLING_GREEDY);
        p.n_threads = 4;
        p.translate = v.translate;
        p.no_context = true;
        p.single_segment = true;
        p.no_timestamps = true;
        p.print_progress = false;
        p.print_realtime = false;
        p.print_timestamps = false;
        p.print_special = false;
        p.suppress_blank = true;
        p.initial_prompt = kPrompt;
        p.language = v.autoLang ? "auto" : "en";
        p.detect_language = false;
        if (!v.fallback) {
            p.temperature_inc = 0.0f;
        }
        if (v.fitCtx) {
            p.audio_ctx = std::min(1500, static_cast<int>(std::ceil(sec * 50.0)) + 64);
        }
        return p;
    };

    // One warm-up decode so first-touch GPU allocation isn't charged to a variant.
    {
        const size_t n = std::min(samples.size(), static_cast<size_t>(16000 * 5));
        whisper_full_params p = makeParams(variants[3], 5.0);
        whisper_full(ctx, p, samples.data(), static_cast<int>(n));
        g_log.clear();
    }

    for (const double sec : clipSeconds) {
        const size_t off = static_cast<size_t>(startS * 16000);
        const size_t n = std::min(samples.size() - off, static_cast<size_t>(sec * 16000));
        std::printf("\n=== clip %.0f s (offset %.1f s) ===\n", sec, startS);
        for (const Variant& v : variants) {
            whisper_full_params p = makeParams(v, sec);
            std::vector<double> ms;
            std::string text;
            whisper_reset_timings(ctx);
            g_log.clear();
            for (int run = 0; run < 3; ++run) {
                auto a = std::chrono::steady_clock::now();
                const int st = whisper_full(ctx, p, samples.data() + off, static_cast<int>(n));
                auto b = std::chrono::steady_clock::now();
                if (st != 0) {
                    std::printf("  %-52s FAILED (%d)\n", v.name, st);
                    break;
                }
                ms.push_back(std::chrono::duration<double, std::milli>(b - a).count());
                text.clear();
                for (int i = 0; i < whisper_full_n_segments(ctx); ++i) {
                    text += whisper_full_get_segment_text(ctx, i);
                }
            }
            if (ms.empty()) {
                continue;
            }
            std::sort(ms.begin(), ms.end());
            std::printf("  %-52s min %6.0f ms  med %6.0f ms  (%.2fx realtime)\n", v.name,
                        ms.front(), ms[ms.size() / 2], ms[ms.size() / 2] / (sec * 1000.0));
            std::printf("      text: %s\n", text.c_str());
            whisper_print_timings(ctx);
            printTimingLines(g_log);
            g_log.clear();
        }
    }

    whisper_free(ctx);
    return 0;
}
