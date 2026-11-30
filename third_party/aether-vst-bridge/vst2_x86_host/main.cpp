// SPDX-License-Identifier: GPL-2.0-or-later
//
// artemis-vst2-x86-host — 32-bit VST2 helper process for ArtemisSDR-Next.
//
// The x64 app cannot LoadLibrary a 32-bit plug-in, so the x64 bridge DLL
// spawns one instance of this x86 executable per 32-bit plug-in and
// proxies the whole acvst_* handle contract over the shared-memory
// protocol in artemis_vst2_ipc.h. Hosting rules mirror the in-process
// VST2 host in clear_vst3_bridge.cpp exactly:
//   - clean-room artemis_vst2.h ABI, VSTPluginMain then legacy "main"
//   - effects only (>=1 in and out), processReplacing required
//   - main thread owns load/editor/state/params + the message pump and a
//     30 ms effEditIdle timer; a dedicated audio thread answers process
//     requests and drains queued param edits before each block
//   - editor is an owned top-level window; the owner HWND comes from the
//     x64 app across the process boundary (owned windows may cross
//     processes; parented ones may not)
//   - exits when told to shut down, when the mapping disappears, or when
//     the parent process dies (watchdog thread), so a crashed or closed
//     app can never leak 32-bit hosts.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <float.h>
#include <xmmintrin.h>
#include <shellapi.h>

#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../artemis_vst2.h"
#include "../artemis_vst2_ipc.h"

// acvst_status_t values mirrored (cannot include the C++ bridge header's
// export machinery here; the enum is a stable ABI).
enum {
    ST_OK = 0,
    ST_FILE_NOT_FOUND = 2,
    ST_NOT_A_VST3 = 3,
    ST_NO_AUDIO_EFFECT_CLASS = 4,
    ST_INVALID_HANDLE = 6,
    ST_INVALID_ARGUMENTS = 7,
    ST_UNSUPPORTED_PRECISION = 9,
    ST_OTHER = 255
};

namespace {

FILE* g_log = nullptr;

void logf(const char* fmt, ...) {
    if (!g_log) return;
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(g_log, fmt, ap);
    std::fputc('\n', g_log);
    std::fflush(g_log);
    va_end(ap);
}

struct Host {
    av2b_shared_t* shm{nullptr};
    HANDLE map{nullptr};
    HANDLE areq{nullptr}, aresp{nullptr}, creq{nullptr}, cresp{nullptr};

    HMODULE module{nullptr};
    AEffect* effect{nullptr};

    int32_t host_channels{2};
    int32_t sample_rate{48000};
    int32_t block_size{480};
    int32_t plugin_channels{1};

    // processReplacing pointer arrays + spillover, sized at load.
    std::vector<float*> in_ptrs, out_ptrs;
    std::vector<float>  silence, trash;
    std::vector<float>  mono_in, mono_out; // host-stereo <-> plugin-mono bridge

    // Param edits queued from the control thread, applied on the audio
    // thread before the next block (same rule as the in-proc host).
    struct Edit { int32_t index; float value; };
    std::mutex edit_mtx;
    std::vector<Edit> edits;

    HWND editor_hwnd{nullptr};
    std::atomic<bool> editor_open{false};

    std::atomic<bool> running{true};
};

Host g_host;
thread_local bool t_loading = false;

// ---- audioMaster ---------------------------------------------------------

enum { kIdleTimer = 1 };

VstIntPtr audio_master(AEffect* effect, int32_t opcode, int32_t index,
                       VstIntPtr value, void* ptr, float opt) {
    (void)effect; (void)index; (void)value; (void)opt;
    Host& h = g_host;
    switch (opcode) {
        case audioMasterVersion: return 2400;
        case audioMasterCurrentId: return 0;
        case audioMasterAutomate: return 0; // applied internally by the plug-in
        case audioMasterIdle: return 0;
        case audioMasterGetTime: return 0;  // effects-only host, no transport
        case audioMasterIOChanged: return 1;
        case audioMasterSizeWindow:
            if (h.editor_hwnd) {
                RECT r{0, 0, static_cast<LONG>(index), static_cast<LONG>(value)};
                WINDOWINFO wi{}; wi.cbSize = sizeof(wi);
                GetWindowInfo(h.editor_hwnd, &wi);
                AdjustWindowRectEx(&r, wi.dwStyle, FALSE, wi.dwExStyle);
                SetWindowPos(h.editor_hwnd, nullptr, 0, 0,
                             r.right - r.left, r.bottom - r.top,
                             SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
                return 1;
            }
            return 0;
        case audioMasterGetSampleRate: return h.sample_rate;
        case audioMasterGetBlockSize:  return h.block_size;
        case audioMasterGetVendorString:
            if (ptr) std::snprintf(static_cast<char*>(ptr), 64, "Artemis");
            return 1;
        case audioMasterGetProductString:
            if (ptr) std::snprintf(static_cast<char*>(ptr), 64, "ArtemisSDR-Next");
            return 1;
        case audioMasterGetVendorVersion: return 1000;
        case audioMasterCanDo:
            if (ptr && std::strcmp(static_cast<const char*>(ptr), "sizeWindow") == 0) return 1;
            return 0;
        case audioMasterUpdateDisplay: return 1;
        default: return 0;
    }
}

// ---- load / state / params ----------------------------------------------

std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(static_cast<size_t>(n > 0 ? n - 1 : 0), L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return w;
}

int32_t do_load(const std::string& path) {
    Host& h = g_host;
    h.module = LoadLibraryW(utf8_to_wide(path).c_str());
    if (!h.module) {
        DWORD err = GetLastError();
        logf("LoadLibrary failed err=%lu for %s", err, path.c_str());
        FILE* probe = nullptr;
        fopen_s(&probe, path.c_str(), "rb");
        if (probe) { fclose(probe); return ST_NOT_A_VST3; }
        return ST_FILE_NOT_FOUND;
    }
    auto entry = reinterpret_cast<Vst2PluginEntryProc>(
        GetProcAddress(h.module, "VSTPluginMain"));
    if (!entry)
        entry = reinterpret_cast<Vst2PluginEntryProc>(GetProcAddress(h.module, "main"));
    if (!entry) { FreeLibrary(h.module); h.module = nullptr; return ST_NOT_A_VST3; }

    t_loading = true;
    AEffect* e = entry(&audio_master);
    t_loading = false;
    if (!e || e->magic != kArtemisVst2Magic) {
        FreeLibrary(h.module); h.module = nullptr;
        return ST_NOT_A_VST3;
    }
    h.effect = e;

    e->dispatcher(e, effOpen, 0, 0, nullptr, 0);
    if (e->numInputs < 1 || e->numOutputs < 1) {
        logf("REJECTED: numInputs=%d numOutputs=%d", e->numInputs, e->numOutputs);
        return ST_NO_AUDIO_EFFECT_CLASS;
    }
    if (!(e->flags & effFlagsCanReplacing)) {
        logf("REJECTED: no processReplacing");
        return ST_UNSUPPORTED_PRECISION;
    }

    e->dispatcher(e, effSetSampleRate, 0, 0, nullptr, static_cast<float>(h.sample_rate));
    e->dispatcher(e, effSetBlockSize, 0, static_cast<VstIntPtr>(h.block_size), nullptr, 0);
    e->dispatcher(e, effMainsChanged, 0, 1, nullptr, 0);
    e->dispatcher(e, effStartProcess, 0, 0, nullptr, 0);

    h.plugin_channels = (e->numInputs >= 2 && e->numOutputs >= 2) ? 2 : 1;
    h.in_ptrs.assign(static_cast<size_t>(e->numInputs), nullptr);
    h.out_ptrs.assign(static_cast<size_t>(e->numOutputs), nullptr);
    h.silence.assign(static_cast<size_t>(h.block_size), 0.0f);
    h.trash.assign(static_cast<size_t>(h.block_size), 0.0f);
    h.mono_in.assign(static_cast<size_t>(h.block_size), 0.0f);
    h.mono_out.assign(static_cast<size_t>(h.block_size), 0.0f);

    char name[80] = {0};
    e->dispatcher(e, effGetEffectName, 0, 0, name, 0);
    logf("loaded '%s' uniqueID=0x%08x ins=%d outs=%d params=%d chunks=%d editor=%d latency=%d",
         name, static_cast<unsigned>(e->uniqueID), e->numInputs, e->numOutputs,
         e->numParams, (e->flags & effFlagsProgramChunks) ? 1 : 0,
         (e->flags & effFlagsHasEditor) ? 1 : 0, e->initialDelay);

    // Warm-up: push silent blocks through the plug-in BEFORE the load
    // reports complete, so live audio never routes through a cold plug-in.
    // SynthEdit-era plug-ins do heavy lazy init inside their first process
    // calls, and Defender's first-execute scan of freshly mapped 32-bit
    // pages lands there too — each early block then overruns the host's
    // 10 ms budget and the first seconds after enable are audibly choppy.
    // Time-boxed: up to 256 blocks or 1.5 s, whichever comes first.
    {
        std::vector<float> zin(static_cast<size_t>(e->numInputs) * h.block_size, 0.0f);
        std::vector<float> zout(static_cast<size_t>(e->numOutputs) * h.block_size, 0.0f);
        std::vector<float*> zi(static_cast<size_t>(e->numInputs));
        std::vector<float*> zo(static_cast<size_t>(e->numOutputs));
        for (int32_t i = 0; i < e->numInputs; ++i)
            zi[static_cast<size_t>(i)] = zin.data() + static_cast<size_t>(i) * h.block_size;
        for (int32_t i = 0; i < e->numOutputs; ++i)
            zo[static_cast<size_t>(i)] = zout.data() + static_cast<size_t>(i) * h.block_size;
        ULONGLONG t0 = GetTickCount64();
        ULONGLONG worst = 0;
        int blocks = 0;
        for (; blocks < 256 && GetTickCount64() - t0 < 1500; ++blocks) {
            ULONGLONG b0 = GetTickCount64();
            e->processReplacing(e, zi.data(), zo.data(), h.block_size);
            ULONGLONG dt = GetTickCount64() - b0;
            if (dt > worst) worst = dt;
        }
        logf("warmup: %d silent blocks in %llu ms (worst block %llu ms)",
             blocks, GetTickCount64() - t0, worst);
    }
    return ST_OK;
}

bool get_state(std::vector<char>& out) {
    AEffect* e = g_host.effect;
    if (!e) return false;
    if (e->flags & effFlagsProgramChunks) {
        void* data = nullptr;
        VstIntPtr n = e->dispatcher(e, effGetChunk, 0 /*bank*/, 0, &data, 0);
        if (n <= 0 || !data) { logf("effGetChunk returned %ld", static_cast<long>(n)); return false; }
        out.assign(static_cast<char*>(data), static_cast<char*>(data) + n);
        return true;
    }
    out.resize(static_cast<size_t>(e->numParams > 0 ? e->numParams : 0) * sizeof(float));
    float* f = reinterpret_cast<float*>(out.data());
    for (int32_t i = 0; i < e->numParams; ++i) f[i] = e->getParameter(e, i);
    return true;
}

void set_state(const char* bytes, uint32_t len) {
    AEffect* e = g_host.effect;
    if (!e) return;
    if (e->flags & effFlagsProgramChunks) {
        e->dispatcher(e, effMainsChanged, 0, 0, nullptr, 0);
        e->dispatcher(e, effSetChunk, 0 /*bank*/, static_cast<VstIntPtr>(len),
                      const_cast<char*>(bytes), 0);
        e->dispatcher(e, effMainsChanged, 0, 1, nullptr, 0);
        logf("effSetChunk %u bytes", len);
        return;
    }
    size_t n = len / sizeof(float);
    const float* f = reinterpret_cast<const float*>(bytes);
    for (size_t i = 0; i < n && i < static_cast<size_t>(e->numParams); ++i)
        e->setParameter(e, static_cast<int32_t>(i), f[i]);
    logf("restored %zu raw params", n);
}

// ---- editor --------------------------------------------------------------

const wchar_t* kWndClass = L"ArtemisVst2X86EditorWindow";

void editor_close();

LRESULT CALLBACK editor_wndproc(HWND h, UINT msg, WPARAM w, LPARAM l) {
    switch (msg) {
        case WM_CLOSE:
            editor_close();
            return 0;
        case WM_TIMER:
            if (w == kIdleTimer && g_host.effect)
                g_host.effect->dispatcher(g_host.effect, effEditIdle, 0, 0, nullptr, 0);
            return 0;
        default:
            return DefWindowProcW(h, msg, w, l);
    }
}

void register_wndclass() {
    static bool done = false;
    if (done) return;
    WNDCLASSW wc{};
    wc.lpfnWndProc = editor_wndproc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kWndClass;
    RegisterClassW(&wc);
    done = true;
}

void editor_close() {
    Host& h = g_host;
    if (!h.editor_open.load() && !h.editor_hwnd) return;
    if (h.editor_hwnd) KillTimer(h.editor_hwnd, kIdleTimer);
    if (h.effect && h.editor_open.load())
        h.effect->dispatcher(h.effect, effEditClose, 0, 0, nullptr, 0);
    if (h.editor_hwnd) {
        HWND hw = h.editor_hwnd;
        h.editor_hwnd = nullptr;
        DestroyWindow(hw);
    }
    h.editor_open.store(false);
    logf("editor closed");
}

int editor_open(const std::string& title, HWND owner) {
    Host& h = g_host;
    AEffect* e = h.effect;
    if (!e) return 0;
    if (h.editor_open.load()) {
        if (h.editor_hwnd) {
            SetForegroundWindow(h.editor_hwnd);
            ShowWindow(h.editor_hwnd, SW_SHOWNORMAL);
        }
        return 1;
    }
    if (!(e->flags & effFlagsHasEditor)) { logf("plug-in has no editor"); return 0; }

    ERect* rect = nullptr;
    e->dispatcher(e, effEditGetRect, 0, 0, &rect, 0);
    int w = (rect && rect->right > rect->left) ? rect->right - rect->left : 640;
    int hh = (rect && rect->bottom > rect->top) ? rect->bottom - rect->top : 480;

    register_wndclass();
    DWORD style = WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN | WS_CLIPSIBLINGS;
    DWORD exStyle = WS_EX_APPWINDOW;
    RECT wr{0, 0, w, hh};
    AdjustWindowRectEx(&wr, style, FALSE, exStyle);

    HWND hwnd = CreateWindowExW(
        exStyle, kWndClass, utf8_to_wide(title.empty() ? "VST2 Plug-in" : title).c_str(),
        style, CW_USEDEFAULT, CW_USEDEFAULT,
        wr.right - wr.left, wr.bottom - wr.top,
        owner, nullptr, GetModuleHandleW(nullptr), nullptr);
    logf("CreateWindowExW %dx%d owner=%p -> hwnd=%p err=%lu",
         w, hh, static_cast<void*>(owner), static_cast<void*>(hwnd), GetLastError());
    if (!hwnd) return 0;
    h.editor_hwnd = hwnd;

    e->dispatcher(e, effEditOpen, 0, 0, hwnd, 0);

    // Some plug-ins finalize their size during effEditOpen.
    rect = nullptr;
    e->dispatcher(e, effEditGetRect, 0, 0, &rect, 0);
    if (rect && rect->right > rect->left && rect->bottom > rect->top
        && (rect->right - rect->left != w || rect->bottom - rect->top != hh)) {
        RECT rr{0, 0, rect->right - rect->left, rect->bottom - rect->top};
        AdjustWindowRectEx(&rr, style, FALSE, exStyle);
        SetWindowPos(hwnd, nullptr, 0, 0, rr.right - rr.left, rr.bottom - rr.top,
                     SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    }

    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);
    SetForegroundWindow(hwnd);
    SetTimer(hwnd, kIdleTimer, 30, nullptr);
    h.editor_open.store(true);
    return 1;
}

// ---- audio thread --------------------------------------------------------

void audio_thread_main() {
    // DAW-standard denormal protection: a compressor/reverb decay tail
    // reaching denormal range can inflate a 64f block from ~40 us to ~8 ms
    // (bench 2026-08-24: Compressor Box v1.2 missing the IPC grace window
    // ~3 s into first MOX). Flush-to-zero on both the x87 control word
    // (many 32-bit VST2s are x87 builds) and the SSE CSR.
    {
        unsigned int prev = 0;
        _controlfp_s(&prev, _DN_FLUSH, _MCW_DN);
    }
    _mm_setcsr(_mm_getcsr() | 0x8040); // FTZ | DAZ
    Host& h = g_host;
    av2b_shared_t* s = h.shm;
    // The x64 audio writer waits synchronously on our reply. A normal-
    // priority thread in a fresh background process gets preempted enough
    // to smear audio; schedule like the audio thread we effectively are.
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    while (h.running.load()) {
        DWORD wait = WaitForSingleObject(h.areq, 250);
        if (wait == WAIT_TIMEOUT) continue;
        if (wait != WAIT_OBJECT_0) break;
        if (!h.running.load()) break;

        int32_t frames = s->audio_frames;
        int32_t host_ch = s->audio_channels;
        AEffect* e = h.effect;
        int32_t status = ST_OK;
        if (!e || frames < 1 || frames > h.block_size
            || host_ch < 1 || host_ch > AV2B_MAX_CHANNELS) {
            // Fail soft: dry-through.
            std::memcpy(s->audio_out, s->audio_in,
                        sizeof(float) * static_cast<size_t>(
                            (frames > 0 && frames <= AV2B_MAX_BLOCK ? frames : 0)
                            * (host_ch >= 1 && host_ch <= AV2B_MAX_CHANNELS ? host_ch : 0)));
            status = e ? ST_INVALID_ARGUMENTS : ST_INVALID_HANDLE;
            s->audio_status = status;
            SetEvent(h.aresp);
            continue;
        }

        // Queued param edits first (control thread never touches the effect).
        {
            std::lock_guard<std::mutex> lk(h.edit_mtx);
            for (const auto& ed : h.edits)
                if (ed.index >= 0 && ed.index < e->numParams)
                    e->setParameter(e, ed.index, ed.value);
            h.edits.clear();
        }

        float* inL = s->audio_in;
        float* inR = s->audio_in + frames;
        float* outL = s->audio_out;
        float* outR = s->audio_out + frames;

        // Host view -> plugin view.
        float* pin0;
        float* pin1 = nullptr;
        if (h.plugin_channels == 2) {
            pin0 = inL;
            pin1 = host_ch >= 2 ? inR : inL; // mono host duplicates
        } else {
            if (host_ch >= 2) {
                for (int32_t i = 0; i < frames; ++i)
                    h.mono_in[static_cast<size_t>(i)] = 0.5f * (inL[i] + inR[i]);
                pin0 = h.mono_in.data();
            } else {
                pin0 = inL;
            }
        }

        for (size_t i = 0; i < h.in_ptrs.size(); ++i)
            h.in_ptrs[i] = i == 0 ? pin0 : (i == 1 && pin1) ? pin1 : h.silence.data();
        float* pout0 = h.plugin_channels == 1 && host_ch >= 2 ? h.mono_out.data() : outL;
        float* pout1 = h.plugin_channels >= 2 ? outR : nullptr;
        for (size_t i = 0; i < h.out_ptrs.size(); ++i)
            h.out_ptrs[i] = i == 0 ? pout0 : (i == 1 && pout1) ? pout1 : h.trash.data();

        e->processReplacing(e, h.in_ptrs.data(), h.out_ptrs.data(), frames);

        // Plugin view -> host view.
        if (h.plugin_channels == 1 && host_ch >= 2) {
            for (int32_t i = 0; i < frames; ++i) {
                outL[i] = h.mono_out[static_cast<size_t>(i)];
                outR[i] = h.mono_out[static_cast<size_t>(i)];
            }
        } else if (h.plugin_channels == 2 && host_ch == 1) {
            // pout1 wrote outR which the host will ignore; fold to mono.
            for (int32_t i = 0; i < frames; ++i)
                outL[i] = 0.5f * (outL[i] + outR[i]);
        }

        s->audio_status = ST_OK;
        SetEvent(h.aresp);
    }
}

// ---- control dispatch (main thread) --------------------------------------

void handle_control() {
    Host& h = g_host;
    av2b_shared_t* s = h.shm;
    int32_t op = s->ctrl_op;
    int32_t status = ST_OK;
    switch (op) {
        case AV2B_OP_LOAD: {
            std::string path(s->ctrl_buf, s->ctrl_buf + s->ctrl_len);
            h.host_channels = s->ctrl_i32[0];
            h.sample_rate = s->ctrl_i32[1];
            h.block_size = s->ctrl_i32[2];
            status = do_load(path);
            if (status == ST_OK && h.effect) {
                s->ctrl_i32[0] = h.effect->initialDelay;
                s->ctrl_i32[1] = h.effect->numParams;
                s->ctrl_i32[2] =
                    ((h.effect->flags & effFlagsHasEditor) ? AV2B_FLAG_HAS_EDITOR : 0)
                    | ((h.effect->flags & effFlagsProgramChunks) ? AV2B_FLAG_CHUNKS : 0);
            }
            break;
        }
        case AV2B_OP_GET_STATE: {
            std::vector<char> bytes;
            if (!h.effect || !get_state(bytes)) { status = ST_OTHER; s->ctrl_len = 0; break; }
            if (bytes.size() > AV2B_CTRL_BUF_BYTES) { status = ST_OTHER; s->ctrl_len = 0; break; }
            std::memcpy(s->ctrl_buf, bytes.data(), bytes.size());
            s->ctrl_len = static_cast<uint32_t>(bytes.size());
            break;
        }
        case AV2B_OP_SET_STATE:
            if (!h.effect) { status = ST_INVALID_HANDLE; break; }
            set_state(s->ctrl_buf, s->ctrl_len);
            break;
        case AV2B_OP_EDITOR_OPEN: {
            std::string title(s->ctrl_buf, s->ctrl_buf + s->ctrl_len);
            HWND owner = reinterpret_cast<HWND>(static_cast<intptr_t>(s->ctrl_i64[0]));
            status = editor_open(title, owner) ? ST_OK : ST_OTHER;
            break;
        }
        case AV2B_OP_EDITOR_CLOSE:
            editor_close();
            break;
        case AV2B_OP_EDITOR_IS_OPEN:
            s->ctrl_i32[0] = h.editor_open.load() ? 1 : 0;
            break;
        case AV2B_OP_SET_PARAM: {
            std::lock_guard<std::mutex> lk(h.edit_mtx);
            if (h.edits.size() < 256)
                h.edits.push_back({s->ctrl_i32[0], static_cast<float>(s->ctrl_f64[0])});
            break;
        }
        case AV2B_OP_GET_PARAM_COUNT:
            s->ctrl_i32[0] = h.effect ? h.effect->numParams : 0;
            break;
        case AV2B_OP_GET_PARAM_INFO: {
            AEffect* e = h.effect;
            int32_t index = s->ctrl_i32[0];
            if (!e || index < 0 || index >= e->numParams) { status = ST_INVALID_ARGUMENTS; break; }
            char name[128] = {0};
            e->dispatcher(e, effGetParamName, index, 0, name, 0);
            s->ctrl_f64[0] = e->getParameter(e, index);
            s->ctrl_i32[1] =
                e->dispatcher(e, effCanBeAutomated, index, 0, nullptr, 0) ? 1 : 0;
            size_t len = strnlen(name, sizeof(name) - 1);
            std::memcpy(s->ctrl_buf, name, len);
            s->ctrl_len = static_cast<uint32_t>(len);
            break;
        }
        case AV2B_OP_GET_PARAMS: {
            AEffect* e = h.effect;
            if (!e) { status = ST_INVALID_HANDLE; s->ctrl_len = 0; break; }
            uint32_t n = static_cast<uint32_t>(e->numParams > 0 ? e->numParams : 0);
            float* f = reinterpret_cast<float*>(s->ctrl_buf);
            for (uint32_t i = 0; i < n; ++i) f[i] = e->getParameter(e, static_cast<int32_t>(i));
            s->ctrl_len = n * sizeof(float);
            break;
        }
        case AV2B_OP_SET_PARAMS: {
            AEffect* e = h.effect;
            if (!e) { status = ST_INVALID_HANDLE; break; }
            uint32_t n = s->ctrl_len / sizeof(float);
            const float* f = reinterpret_cast<const float*>(s->ctrl_buf);
            for (uint32_t i = 0; i < n && i < static_cast<uint32_t>(e->numParams); ++i)
                e->setParameter(e, static_cast<int32_t>(i), f[i]);
            break;
        }
        case AV2B_OP_SHUTDOWN:
            h.running.store(false);
            break;
        default:
            status = ST_INVALID_ARGUMENTS;
            break;
    }
    s->ctrl_status = status;
    SetEvent(h.cresp);
}

// ---- entry ---------------------------------------------------------------

HANDLE open_evt(const std::string& token, const char* suffix) {
    std::string name = "Local\\" + token + suffix;
    return OpenEventA(EVENT_ALL_ACCESS, FALSE, name.c_str());
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR cmdline, int) {
    // Args: <token> <parentPid> [logPath]
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv || argc < 3) return 1;
    char token[128] = {0};
    WideCharToMultiByte(CP_UTF8, 0, argv[1], -1, token, sizeof(token) - 1, nullptr, nullptr);
    DWORD parent_pid = static_cast<DWORD>(_wtoi(argv[2]));
    if (argc >= 4) {
        char logPath[MAX_PATH * 2] = {0};
        WideCharToMultiByte(CP_UTF8, 0, argv[3], -1, logPath, sizeof(logPath) - 1, nullptr, nullptr);
        fopen_s(&g_log, logPath, "a");
    }
    logf("=== artemis-vst2-x86-host start token=%s parent=%lu ===", token, parent_pid);
    // Above-normal class so the audio thread's TIME_CRITICAL priority
    // competes fairly with the foreground x64 app; the editor/message
    // thread stays at normal priority within the class.
    SetPriorityClass(GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS);
    // Opt out of power throttling (EcoQoS): hybrid P/E-core CPUs park a
    // fresh background process on efficiency cores and its wake latency
    // smears the first seconds of audio.
    {
        PROCESS_POWER_THROTTLING_STATE throttling{};
        throttling.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
        throttling.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
        throttling.StateMask = 0; // 0 = never throttle (HighQoS)
        SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling,
                              &throttling, sizeof(throttling));
    }

    Host& h = g_host;
    std::string t(token);
    std::string mapName = "Local\\" + t + AV2B_SUFFIX_SHM;
    h.map = OpenFileMappingA(FILE_MAP_ALL_ACCESS, FALSE, mapName.c_str());
    if (!h.map) { logf("OpenFileMapping failed err=%lu", GetLastError()); return 2; }
    h.shm = static_cast<av2b_shared_t*>(
        MapViewOfFile(h.map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(av2b_shared_t)));
    if (!h.shm || h.shm->magic != AV2B_MAGIC || h.shm->protocol != AV2B_PROTOCOL) {
        logf("mapping invalid (magic/protocol)");
        return 3;
    }
    h.areq = open_evt(t, AV2B_SUFFIX_AREQ);
    h.aresp = open_evt(t, AV2B_SUFFIX_ARESP);
    h.creq = open_evt(t, AV2B_SUFFIX_CREQ);
    h.cresp = open_evt(t, AV2B_SUFFIX_CRESP);
    if (!h.areq || !h.aresp || !h.creq || !h.cresp) { logf("OpenEvent failed"); return 4; }

    // Parent watchdog: if the x64 app dies, exit with it.
    std::thread watchdog([parent_pid] {
        HANDLE parent = OpenProcess(SYNCHRONIZE, FALSE, parent_pid);
        if (!parent) return;
        WaitForSingleObject(parent, INFINITE);
        logf("parent died — exiting");
        g_host.running.store(false);
        ExitProcess(0);
    });
    watchdog.detach();

    std::thread audio(audio_thread_main);

    // Main loop: control requests + window messages (editor + effEditIdle).
    while (h.running.load()) {
        DWORD wait = MsgWaitForMultipleObjects(1, &h.creq, FALSE, INFINITE, QS_ALLINPUT);
        if (wait == WAIT_OBJECT_0) {
            handle_control();
        } else if (wait == WAIT_OBJECT_0 + 1) {
            MSG msg;
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        } else {
            break;
        }
    }

    editor_close();
    if (h.effect) {
        h.effect->dispatcher(h.effect, effStopProcess, 0, 0, nullptr, 0);
        h.effect->dispatcher(h.effect, effMainsChanged, 0, 0, nullptr, 0);
        h.effect->dispatcher(h.effect, effClose, 0, 0, nullptr, 0);
        h.effect = nullptr;
    }
    if (h.module) FreeLibrary(h.module);
    h.running.store(false);
    SetEvent(h.areq); // unblock the audio thread if idle
    if (audio.joinable()) audio.join();
    logf("=== clean exit ===");
    return 0;
}
