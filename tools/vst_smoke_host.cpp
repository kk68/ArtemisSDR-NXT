// SPDX-License-Identifier: GPL-2.0-or-later
//
// aether-vst-smoke — headless smoke host for the vendored VST2/VST3 bridge
// (third_party/aether-vst-bridge). Port of the live part of ArtemisSDR-Next
// tools/Artemis.ClearVst3SmokeHost/Program.cs.
//
// Loads one plug-in at 2 channels, pushes a 1 kHz tone through N blocks and
// reports status names, latency, parameter count and RMS in/out. With
// --state-test it also proves the save -> edit -> save -> reload -> verify
// state round trip in a fresh instance. Windows-only, no Qt, and it never
// opens an audio device. Exit code 0 on success, 1 on a bridge failure,
// 2 on a usage error.

#include "clear_vst3_bridge.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

constexpr int32_t kChannels = 2;
constexpr double kToneHz = 1000.0;
constexpr double kToneAmplitude = 0.125;
constexpr double kPi = 3.14159265358979323846;

struct Options {
    std::string plugin;
    std::string format;   // "", "vst2" or "vst3"
    std::string logPath;
    std::string classUid; // VST3: class to instantiate out of a multi-plug-in module
    bool describe = false;
    bool stateTest = false;
    bool help = false;
    bool haveParamId = false;
    uint32_t paramId = 0;
    int32_t sampleRate = 48000;
    int32_t block = 512;
    int32_t blocks = 16;
};

const char* statusName(int32_t status)
{
    switch (status) {
    case ACVST_OK:                    return "Ok";
    case ACVST_ABI_MISMATCH:          return "ABI mismatch";
    case ACVST_FILE_NOT_FOUND:        return "File not found";
    case ACVST_NOT_A_VST3:            return "Not a VST3";
    case ACVST_NO_AUDIO_EFFECT_CLASS: return "No audio effect class";
    case ACVST_ACTIVATE_FAILED:       return "Activate failed";
    case ACVST_INVALID_HANDLE:        return "Invalid handle";
    case ACVST_INVALID_ARGUMENTS:     return "Invalid arguments";
    case ACVST_NOT_IMPLEMENTED:       return "Not implemented";
    case ACVST_UNSUPPORTED_PRECISION: return "Unsupported precision";
    case ACVST_OTHER:                 return "Other";
    default:                          return "Unknown";
    }
}

std::string utf8FromWide(const wchar_t* w)
{
    if (!w || !*w)
        return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 0)
        return {};
    std::string out(static_cast<size_t>(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, out.data(), n, nullptr, nullptr);
    return out;
}

// fs::path -> UTF-8 (path::u8string() returns std::u8string under C++20).
std::string utf8Of(const fs::path& p)
{
    return utf8FromWide(p.c_str());
}

std::wstring wideFromUtf8(const std::string& s)
{
    if (s.empty())
        return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    if (n <= 0)
        return {};
    std::wstring out(static_cast<size_t>(n - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, out.data(), n);
    return out;
}

bool iequals(const std::string& a, const char* b)
{
    return _stricmp(a.c_str(), b) == 0;
}

void usage(FILE* to)
{
    std::fprintf(to,
        "usage: aether-vst-smoke --plugin <path> [--format vst2|vst3] [--state-test]\n"
        "                        [--class-uid <uid>] [--describe]\n"
        "                        [--param-id <id>] [--sample-rate <hz>] [--block <frames>]\n"
        "                        [--blocks <n>] [--log <file>]\n"
        "\n"
        "  --plugin       .vst3 file/bundle or VST2 .dll (required)\n"
        "  --format       vst2 or vst3; inferred from a .dll extension when omitted\n"
        "  --describe     list the module's audio-effect classes (VST3) and exit\n"
        "  --class-uid    VST3 class ID to instantiate (a plug-in out of a shell module)\n"
        "  --state-test   save -> edit -> save -> reload -> verify in a fresh instance\n"
        "  --param-id     parameter id to edit in the state test (default: first automatable)\n"
        "  --sample-rate  default 48000\n"
        "  --block        frames per block, default 512\n"
        "  --blocks       blocks to process, default 16\n"
        "  --log          bridge diagnostics file (default: %%TEMP%%\\aether-vst-smoke\\bridge.log)\n");
}

bool parseInt(const std::string& text, long& out)
{
    if (text.empty())
        return false;
    char* end = nullptr;
    const long v = std::strtol(text.c_str(), &end, 10);
    if (!end || *end != '\0')
        return false;
    out = v;
    return true;
}

// Accepts "--name value" and "--name=value"; option names are case-insensitive.
bool parseArgs(const std::vector<std::string>& args, Options& o, std::string& error)
{
    auto takeValue = [&](size_t& i, const std::string& name, std::string& value) -> bool {
        const std::string& a = args[i];
        const std::string prefix = name + "=";
        if (a.size() > prefix.size() && _strnicmp(a.c_str(), prefix.c_str(), prefix.size()) == 0) {
            value = a.substr(prefix.size());
            return true;
        }
        if (iequals(a, name.c_str())) {
            if (i + 1 >= args.size()) {
                error = name + " needs a value";
                return false;
            }
            value = args[++i];
            return true;
        }
        return false;
    };
    auto matches = [&](const std::string& a, const char* name) {
        return iequals(a, name) || _strnicmp(a.c_str(), (std::string(name) + "=").c_str(), std::strlen(name) + 1) == 0;
    };

    for (size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        std::string v;
        if (iequals(a, "--help") || iequals(a, "-h") || iequals(a, "/?")) {
            o.help = true;
        } else if (iequals(a, "--state-test")) {
            o.stateTest = true;
        } else if (iequals(a, "--describe")) {
            o.describe = true;
        } else if (matches(a, "--class-uid")) {
            if (!takeValue(i, "--class-uid", o.classUid)) return false;
        } else if (matches(a, "--plugin")) {
            if (!takeValue(i, "--plugin", o.plugin)) return false;
        } else if (matches(a, "--format")) {
            if (!takeValue(i, "--format", o.format)) return false;
            if (!iequals(o.format, "vst2") && !iequals(o.format, "vst3")) {
                error = "--format must be vst2 or vst3";
                return false;
            }
        } else if (matches(a, "--log")) {
            if (!takeValue(i, "--log", o.logPath)) return false;
        } else if (matches(a, "--param-id")) {
            if (!takeValue(i, "--param-id", v)) return false;
            long n = 0;
            if (!parseInt(v, n) || n < 0) { error = "--param-id must be a non-negative integer"; return false; }
            o.haveParamId = true;
            o.paramId = static_cast<uint32_t>(n);
        } else if (matches(a, "--sample-rate")) {
            if (!takeValue(i, "--sample-rate", v)) return false;
            long n = 0;
            if (!parseInt(v, n) || n < 8000 || n > 384000) { error = "--sample-rate out of range"; return false; }
            o.sampleRate = static_cast<int32_t>(n);
        } else if (matches(a, "--block")) {
            if (!takeValue(i, "--block", v)) return false;
            long n = 0;
            if (!parseInt(v, n) || n < 1 || n > 65536) { error = "--block out of range"; return false; }
            o.block = static_cast<int32_t>(n);
        } else if (matches(a, "--blocks")) {
            if (!takeValue(i, "--blocks", v)) return false;
            long n = 0;
            if (!parseInt(v, n) || n < 1 || n > 1000000) { error = "--blocks out of range"; return false; }
            o.blocks = static_cast<int32_t>(n);
        } else {
            error = "unknown argument: " + a;
            return false;
        }
    }
    return true;
}

// Planar stereo tone: [ch0 frames][ch1 frames], right channel phase-shifted.
void generateTone(std::vector<float>& planar, int32_t frames, int32_t sampleRate, int64_t sampleOffset)
{
    for (int32_t i = 0; i < frames; ++i) {
        const double phase = 2.0 * kPi * kToneHz * static_cast<double>(sampleOffset + i) / sampleRate;
        planar[static_cast<size_t>(i)] = static_cast<float>(std::sin(phase) * kToneAmplitude);
        planar[static_cast<size_t>(frames + i)] = static_cast<float>(std::sin(phase + kPi / 7.0) * kToneAmplitude);
    }
}

double rms(const std::vector<float>& s)
{
    if (s.empty())
        return 0.0;
    double sum = 0.0;
    for (float v : s)
        sum += static_cast<double>(v) * v;
    return std::sqrt(sum / static_cast<double>(s.size()));
}

double maxDelta(const std::vector<float>& a, const std::vector<float>& b)
{
    double m = 0.0;
    for (size_t i = 0; i < a.size() && i < b.size(); ++i)
        m = std::max(m, std::fabs(static_cast<double>(b[i]) - a[i]));
    return m;
}

int32_t loadPlugin(const Options& o, bool isVst2, acvst_handle_t* out)
{
    return isVst2
        ? acvst_load_vst2(o.plugin.c_str(), kChannels, o.sampleRate, o.block, out)
        : acvst_load_clear_vst3_class(o.plugin.c_str(),
                                      o.classUid.empty() ? nullptr : o.classUid.c_str(),
                                      kChannels, o.sampleRate, o.block, out);
}

// --describe: print the module's audio-effect classes as the bridge reports
// them (one JSON array) and stop. Exit 0 on success, 1 on a bridge error.
int describeModule(const Options& o)
{
    std::string buf(64 * 1024, '\0');
    int32_t len = 0;
    int32_t st = acvst_describe(o.plugin.c_str(), buf.data(), static_cast<int32_t>(buf.size()), &len);
    if (st == ACVST_OK && len >= static_cast<int32_t>(buf.size())) {
        buf.assign(static_cast<size_t>(len) + 1, '\0');
        st = acvst_describe(o.plugin.c_str(), buf.data(), static_cast<int32_t>(buf.size()), &len);
    }
    if (st != ACVST_OK) {
        std::fprintf(stderr, "ERROR: describe failed: %s\n", statusName(st));
        std::printf("RESULT status=\"%s\" classes=n/a\n", statusName(st));
        return 1;
    }
    std::printf("%s\n", buf.c_str());
    int classes = 0;
    for (size_t pos = buf.find("\"uid\""); pos != std::string::npos; pos = buf.find("\"uid\"", pos + 1))
        ++classes;
    std::printf("RESULT status=\"Ok\" classes=%d\n", classes);
    return 0;
}

// Runs `blocks` tone blocks; returns the first non-OK status (and its index).
int32_t processToneBlocks(acvst_handle_t h, const Options& o, int32_t blocks,
                          std::vector<float>& in, std::vector<float>& out, int32_t* failedBlock)
{
    in.assign(static_cast<size_t>(o.block) * kChannels, 0.0f);
    out.assign(static_cast<size_t>(o.block) * kChannels, 0.0f);
    for (int32_t b = 0; b < blocks; ++b) {
        generateTone(in, o.block, o.sampleRate, static_cast<int64_t>(b) * o.block);
        const int32_t st = acvst_process(h, in.data(), out.data(), o.block);
        if (st != ACVST_OK) {
            if (failedBlock) *failedBlock = b;
            return st;
        }
    }
    return ACVST_OK;
}

std::vector<char> readAll(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    return std::vector<char>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

std::string titleOf(const acvst_param_info_t& info)
{
    size_t n = 0;
    while (n < sizeof(info.title) && info.title[n] != '\0')
        ++n;
    return std::string(info.title, n);
}

// Prints the parameter count (creates the edit controller on first use) and
// returns it, or -1 when the bridge could not enumerate.
int32_t reportParamCount(acvst_handle_t h)
{
    int32_t count = 0;
    const int32_t rc = acvst_get_param_count(h, &count);
    if (rc != ACVST_OK) {
        std::printf("Parameters: n/a (%s)\n", statusName(rc));
        return -1;
    }
    std::printf("Parameters: %d\n", count);
    return count;
}

// Offline persistence proof (mirrors Program.cs RunStateTest): baseline save
// -> real parameter edit -> edited save (bytes MUST change) -> unload ->
// fresh instance -> load edited state -> the fresh controller MUST report the
// edited value.
int runStateTest(acvst_handle_t& h, const Options& o, bool isVst2, const fs::path& stateDir)
{
    const fs::path basePath = stateDir / "smoke-base.vststate";
    const fs::path editedPath = stateDir / "smoke-edited.vststate";
    const fs::path roundtripPath = stateDir / "smoke-roundtrip.vststate";
    std::printf("State test artifacts: %s\n", utf8Of(stateDir).c_str());

    int32_t paramCount = 0;
    int32_t rc = acvst_get_param_count(h, &paramCount);
    if (rc != ACVST_OK) {
        std::fprintf(stderr, "ERROR: param count failed: %s\n", statusName(rc));
        return 1;
    }
    std::printf("Parameters exposed by controller: %d\n", paramCount);

    std::vector<acvst_param_info_t> infos;
    for (int32_t i = 0; i < paramCount; ++i) {
        acvst_param_info_t info{};
        if (acvst_get_param_info(h, i, &info) != ACVST_OK)
            continue;
        infos.push_back(info);
        if (i < 32) {
            std::printf("  [%d] id=%u flags=0x%X current=%.4f default=%.4f title='%s'\n",
                        i, info.id, static_cast<unsigned>(info.flags),
                        info.current_normalized, info.default_normalized, titleOf(info).c_str());
        }
    }

    // Pick the edit target: --param-id override, else the first automatable,
    // writable, non-bypass, non-program-change parameter.
    constexpr int32_t kCanAutomate = 1 << 0;
    constexpr int32_t kIsReadOnly = 1 << 1;
    constexpr int32_t kIsProgramChange = 1 << 15;
    constexpr int32_t kIsBypass = 1 << 16;
    const acvst_param_info_t* chosen = nullptr;
    if (o.haveParamId) {
        for (const auto& info : infos)
            if (info.id == o.paramId) { chosen = &info; break; }
        if (!chosen) {
            std::fprintf(stderr, "ERROR: --param-id %u not found.\n", o.paramId);
            return 1;
        }
    } else {
        for (const auto& info : infos) {
            if ((info.flags & kCanAutomate) != 0
                && (info.flags & (kIsReadOnly | kIsProgramChange | kIsBypass)) == 0) {
                chosen = &info;
                break;
            }
        }
    }
    if (!chosen) {
        std::fprintf(stderr, "ERROR: no writable automatable parameter found to edit.\n");
        return 1;
    }

    const double target = chosen->current_normalized > 0.5 ? 0.25 : 0.75;
    const uint32_t chosenId = chosen->id;
    std::printf("Edit target: id=%u '%s' %.4f -> %.4f\n",
                chosenId, titleOf(*chosen).c_str(), chosen->current_normalized, target);

    rc = acvst_save_state_file(h, utf8Of(basePath).c_str());
    if (rc != ACVST_OK) {
        std::fprintf(stderr, "ERROR: baseline state save failed: %s\n", statusName(rc));
        return 1;
    }
    const std::vector<char> baseBytes = readAll(basePath);
    std::printf("Baseline state saved: %zu bytes\n", baseBytes.size());

    acvst_set_param(h, chosenId, target);
    std::vector<float> in, out;
    processToneBlocks(h, o, 4, in, out, nullptr);

    rc = acvst_save_state_file(h, utf8Of(editedPath).c_str());
    if (rc != ACVST_OK) {
        std::fprintf(stderr, "ERROR: edited state save failed: %s\n", statusName(rc));
        return 1;
    }
    const std::vector<char> editedBytes = readAll(editedPath);
    const bool bytesChanged = editedBytes != baseBytes;
    std::printf("Edited state saved: %zu bytes, differsFromBaseline=%s\n",
                editedBytes.size(), bytesChanged ? "true" : "false");
    if (!bytesChanged) {
        std::fprintf(stderr, "ERROR: state file bytes did not change after the parameter edit "
                             "- save is not capturing edits.\n");
        return 1;
    }

    acvst_unload(h);
    h = nullptr;
    rc = loadPlugin(o, isVst2, &h);
    if (rc != ACVST_OK || !h) {
        std::fprintf(stderr, "ERROR: fresh instance load failed: %s\n", statusName(rc));
        return 1;
    }

    rc = acvst_load_state_file(h, utf8Of(editedPath).c_str());
    if (rc != ACVST_OK) {
        std::fprintf(stderr, "ERROR: state load into fresh instance failed: %s\n", statusName(rc));
        return 1;
    }

    // Query through a freshly-created controller - the same view a reopened
    // plug-in GUI would show after an app restart.
    int32_t freshCount = 0;
    rc = acvst_get_param_count(h, &freshCount);
    if (rc != ACVST_OK) {
        std::fprintf(stderr, "ERROR: fresh param count failed: %s\n", statusName(rc));
        return 1;
    }
    double restored = std::nan("");
    for (int32_t i = 0; i < freshCount; ++i) {
        acvst_param_info_t info{};
        if (acvst_get_param_info(h, i, &info) == ACVST_OK && info.id == chosenId) {
            restored = info.current_normalized;
            break;
        }
    }
    const bool restoredOk = std::fabs(restored - target) < 0.02;
    std::printf("Restored value in fresh instance: %.4f (target %.4f) ok=%s\n",
                restored, target, restoredOk ? "true" : "false");
    if (!restoredOk) {
        std::fprintf(stderr, "ERROR: restored controller value does not match the edited value "
                             "- load/controller-sync path is broken.\n");
        return 1;
    }

    rc = acvst_save_state_file(h, utf8Of(roundtripPath).c_str());
    if (rc == ACVST_OK) {
        const bool stable = readAll(roundtripPath) == editedBytes;
        std::printf("Round-trip save matches edited bytes: %s (informational)\n", stable ? "true" : "false");
    }
    return 0;
}

int run(const Options& o, acvst_handle_t& h)
{
    const bool isVst2 = iequals(o.format, "vst2")
        || (o.format.empty() && iequals(fs::path(wideFromUtf8(o.plugin)).extension().string(), ".dll"));

    std::printf("AetherSDR VST bridge smoke host\n");
    std::printf("Process: %s\n", sizeof(void*) == 8 ? "x64" : "x86");
    std::printf("Plugin: %s\n", o.plugin.c_str());
    std::printf("Format: %s\n", isVst2 ? "VST2" : "VST3");
    std::printf("Engine: sample_rate=%d block=%d channels=%d\n", o.sampleRate, o.block, kChannels);

    const fs::path pluginPath(wideFromUtf8(o.plugin));
    std::error_code ec;
    if (!fs::exists(pluginPath, ec)) {
        std::fprintf(stderr, "ERROR: plugin path does not exist.\n");
        return 2;
    }

    const int32_t init = acvst_init(ACVST_ABI);
    if (init != ACVST_OK) {
        std::fprintf(stderr, "ERROR: bridge init failed: %s\n", statusName(init));
        return 1;
    }

    fs::path stateDir = fs::temp_directory_path(ec) / "aether-vst-smoke";
    fs::create_directories(stateDir, ec);
    const std::string logPath = o.logPath.empty() ? utf8Of(stateDir / "bridge.log") : o.logPath;
    acvst_set_log_path(logPath.c_str());
    std::printf("Bridge log: %s\n", logPath.c_str());

    if (o.describe) {
        return describeModule(o);
    }
    if (!o.classUid.empty()) {
        std::printf("Class: %s\n", o.classUid.c_str());
    }

    const int32_t load = loadPlugin(o, isVst2, &h);
    if (load != ACVST_OK || !h) {
        std::fprintf(stderr, "ERROR: plugin load failed: %s\n", statusName(load));
        std::printf("RESULT status=\"%s\" latency=n/a params=n/a rms_in=n/a rms_out=n/a\n", statusName(load));
        return 1;
    }

    const int32_t latency = acvst_get_latency_samples(h);
    std::printf("Loaded: %s. Latency: %d samples\n", statusName(load), latency);
    const int32_t paramCount = reportParamCount(h);

    if (o.stateTest) {
        const int result = runStateTest(h, o, isVst2, stateDir);
        std::printf(result == 0
            ? "STATE TEST: PASS - edited state saved, reloaded, and restored into a fresh instance.\n"
            : "STATE TEST: FAIL - see messages above.\n");
        std::printf("RESULT status=\"%s\" latency=%d params=%d state_test=%s\n",
                    result == 0 ? "Ok" : "State test failed", latency, paramCount,
                    result == 0 ? "pass" : "fail");
        return result;
    }

    std::vector<float> in, out;
    int32_t failedBlock = -1;
    const int32_t proc = processToneBlocks(h, o, o.blocks, in, out, &failedBlock);
    if (proc != ACVST_OK) {
        std::fprintf(stderr, "ERROR: process failed at block %d: %s\n", failedBlock + 1, statusName(proc));
        std::printf("RESULT status=\"%s\" latency=%d params=%d rms_in=n/a rms_out=n/a\n",
                    statusName(proc), latency, paramCount);
        return 1;
    }

    const double inRms = rms(in);
    const double outRms = rms(out);
    const double delta = maxDelta(in, out);
    std::printf("Process result:\n");
    std::printf("  blocks=%d, frames_per_block=%d, channels=%d, layout=planar-float32\n",
                o.blocks, o.block, kChannels);
    std::printf("  input_rms=%.8f\n", inRms);
    std::printf("  output_rms=%.8f\n", outRms);
    std::printf("  max_abs_delta=%.8f\n", delta);
    std::printf("%s\n", delta > 0.000001
        ? "STATUS: processed, output differs from input."
        : "STATUS: processed, output matches input within tolerance.");
    std::printf("RESULT status=\"Ok\" latency=%d params=%d rms_in=%.6f rms_out=%.6f\n",
                latency, paramCount, inRms, outRms);
    return 0;
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i)
        args.push_back(utf8FromWide(argv[i]));

    Options o;
    std::string error;
    if (!parseArgs(args, o, error)) {
        std::fprintf(stderr, "ERROR: %s\n", error.c_str());
        usage(stderr);
        return 2;
    }
    if (o.help) {
        usage(stdout);
        return 0;
    }
    if (o.plugin.empty()) {
        std::fprintf(stderr, "ERROR: --plugin is required.\n");
        usage(stderr);
        return 2;
    }

    // Unbuffered stdout/stderr: the report must survive whatever a third-party
    // plug-in does at unload (some tear down threads or the process itself
    // without a CRT flush), and the driver reads us through a pipe.
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::setvbuf(stderr, nullptr, _IONBF, 0);

    acvst_handle_t h = nullptr;
    const int rc = run(o, h);
    std::fflush(stdout);
    std::fflush(stderr);
    if (h)
        acvst_unload(h);
    acvst_shutdown();
    return rc;
}
