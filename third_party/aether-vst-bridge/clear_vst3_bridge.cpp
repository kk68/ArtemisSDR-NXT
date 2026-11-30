// SPDX-License-Identifier: GPL-2.0-or-later
//
// ArtemisSDR-Next Clear VST3 host bridge.
// Adapted from OpenHPSDR-Zeus native/zeus-vst-bridge/src/bridge.cpp.
//
// Loads VST3 plugins in-process via Steinberg's MIT-licensed vst3sdk
// (vendored under native/third_party/vst3sdk/) and runs them on the .NET side's
// realtime audio thread via the C ABI in clear_vst3_bridge.h.
//
// Threading model: acvst_init / load / unload / set_param run on the .NET
// control thread; acvst_process runs on the realtime audio thread. The
// loaded-plugin state struct is owned exclusively by the handle returned
// to .NET; the .NET wrapper guarantees serialised access (no parallel
// process / unload).

#include "clear_vst3_bridge.h"
#include "artemis_vst2.h" // clean-room VST2 ABI (no Steinberg SDK code)
#ifdef _WIN32
#include "artemis_vst2_ipc.h" // 32-bit helper-process protocol
#endif
#if defined(__SSE__) || defined(_M_IX86) || defined(_M_X64)
#include <xmmintrin.h> // FTZ/DAZ denormal protection
#endif

#include "public.sdk/source/vst/hosting/module.h"
#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "public.sdk/source/vst/hosting/processdata.h"
#include "public.sdk/source/vst/hosting/parameterchanges.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/vsttypes.h"
#include "pluginterfaces/vst/ivstmessage.h" // IConnectionPoint
#include "pluginterfaces/gui/iplugview.h"
#include "pluginterfaces/base/funknown.h"
#include "pluginterfaces/base/ftypes.h"
#include "pluginterfaces/base/ibstream.h"
#include "base/source/fobject.h"
#include "public.sdk/source/common/memorystream.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <cctype>
#include <string>
#include <thread>
#include <vector>
#include <cstring>
#include <cstdio>
#include <cstdarg>
#include <ctime>
#include <algorithm>
#include <cstdint>
#include <fstream>

// Editor (IPlugView) hosting: on Windows the plug-in GUI is a native window
// we create + message-pump on a dedicated thread; on Linux it embeds into an
// X11 window driven by a Steinberg Linux::IRunLoop (see the __linux__ block).
#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#  include "control_wait.h"
#  include <objbase.h> // CoInitializeEx / CoUninitialize
#  include <ole2.h>    // OleInitialize / OleUninitialize (VSTGUI needs OLE)
#endif

// Editor (IPlugView) hosting on Linux — the plug-in GUI is embedded into an
// X11 window we own, driven by a Steinberg Linux::IRunLoop the plug-in uses to
// register its event-handler fds + timers (the X11 GUI contract). Runs on a
// dedicated editor thread per plug-in so the window + run loop never touch the
// realtime audio thread.
#if defined(__linux__)
#  include <X11/Xlib.h>
#  include <X11/Xutil.h>
#  include <poll.h>
#  include <unistd.h>
#  include <condition_variable>
#  include <chrono>
#  include <ctime>
#  include <vector>
#endif

#if defined(__APPLE__)
#  import <Cocoa/Cocoa.h>
#  import <dispatch/dispatch.h>
#endif

namespace vst = Steinberg::Vst;

namespace {

// Process-wide host application. vst3sdk hosting helpers expect the
// host to expose IHostApplication; HostApplication from hostclasses.h
// is the stock implementation.
class GlobalHost {
public:
    static vst::HostApplication& instance() {
        static GlobalHost g;
        return g.app_;
    }
private:
    GlobalHost() = default;
    vst::HostApplication app_;
};

std::atomic<int> g_init_count{0};

// ---------------------------------------------------------------------
// Diagnostics log. The bridge runs inside a GUI process whose stderr goes
// nowhere, so state-persistence failures were invisible — the exact gap
// that let "Clear settings don't restore" ship. acvst_set_log_path()
// points this at an append-mode file (persisted ACROSS app launches,
// unlike app.log which rolls over per start). Routine trace stays in that
// file; only actionable failures are mirrored to stderr so a normal launch,
// editor session, and shutdown do not flood the user's terminal.
// ---------------------------------------------------------------------
std::mutex g_log_mtx;
std::string g_log_path;

static void acvst_log(const char* fmt, ...) {
    char msg[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);

    char stamp[32] = {0};
    std::time_t now = std::time(nullptr);
    std::tm tmv{};
#ifdef _WIN32
    localtime_s(&tmv, &now);
#else
    localtime_r(&now, &tmv);
#endif
    std::strftime(stamp, sizeof stamp, "%Y-%m-%d %H:%M:%S", &tmv);

    const bool actionable =
        std::strstr(msg, "FAILED") != nullptr ||
        std::strstr(msg, "REJECTED") != nullptr ||
        std::strstr(msg, "fault") != nullptr ||
        std::strstr(msg, "error") != nullptr;

    std::lock_guard<std::mutex> lk(g_log_mtx);
    if (actionable) {
        std::fprintf(stderr, "[acvst] %s\n", msg);
        std::fflush(stderr);
    }
    if (!g_log_path.empty()) {
        if (FILE* f = std::fopen(g_log_path.c_str(), "ab")) {
            std::fprintf(f, "[%s] [acvst] %s\n", stamp, msg);
            std::fclose(f);
        }
    }
}

// Forward declarations so the editor's component handler can push GUI
// parameter edits into the per-plugin queue defined on LoadedPlugin.
struct LoadedPlugin;
static void acvst_push_param_edit(LoadedPlugin* p, uint32_t param_id, double normalized);
static void note_perform_edit(LoadedPlugin* p, uint32_t param_id, double normalized);

#if defined(_WIN32) || defined(__linux__) || defined(__APPLE__)
// ---------------------------------------------------------------------
// Editor (plug-in GUI) host support — Windows + Linux. The component
// handler has *inert* reference counting (addRef/release return a
// constant): its lifetime is owned by us (a member of LoadedPlugin that
// outlives the view), not the plug-in.
// ---------------------------------------------------------------------

// Component handler: the plug-in calls performEdit() on the UI thread
// when the operator moves a control in the editor. We forward the
// normalized value into the plug-in's thread-safe edit queue, which the
// realtime process() drains into the audio processor — so GUI knob moves
// actually change the sound (like a standalone VST host).
class ArtemisComponentHandler : public vst::IComponentHandler {
public:
    LoadedPlugin* owner{nullptr};

    Steinberg::tresult PLUGIN_API beginEdit(vst::ParamID) SMTG_OVERRIDE { return Steinberg::kResultOk; }
    Steinberg::tresult PLUGIN_API performEdit(vst::ParamID id, vst::ParamValue v) SMTG_OVERRIDE {
        if (owner) {
            note_perform_edit(owner, static_cast<uint32_t>(id), v);
            acvst_push_param_edit(owner, static_cast<uint32_t>(id), v);
        }
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API endEdit(vst::ParamID) SMTG_OVERRIDE { return Steinberg::kResultOk; }
    Steinberg::tresult PLUGIN_API restartComponent(Steinberg::int32) SMTG_OVERRIDE { return Steinberg::kResultOk; }

    Steinberg::tresult PLUGIN_API queryInterface(const Steinberg::TUID iid, void** obj) SMTG_OVERRIDE {
        if (Steinberg::FUnknownPrivate::iidEqual(iid, Steinberg::FUnknown::iid) ||
            Steinberg::FUnknownPrivate::iidEqual(iid, vst::IComponentHandler::iid)) {
            *obj = static_cast<vst::IComponentHandler*>(this);
            return Steinberg::kResultOk;
        }
        *obj = nullptr;
        return Steinberg::kNoInterface;
    }
    Steinberg::uint32 PLUGIN_API addRef() SMTG_OVERRIDE { return 1000; }
    Steinberg::uint32 PLUGIN_API release() SMTG_OVERRIDE { return 1000; }
};
#endif // _WIN32 || __linux__ || __APPLE__

#ifdef __APPLE__
class ArtemisMacPlugFrame : public Steinberg::IPlugFrame {
public:
    void* window{nullptr};

    Steinberg::tresult PLUGIN_API resizeView(
        Steinberg::IPlugView* view, Steinberg::ViewRect* size) SMTG_OVERRIDE {
        if (!view || !size || !window) return Steinberg::kResultFalse;
        NSWindow* nsWindow = (__bridge NSWindow*)window;
        NSRect content = NSMakeRect(
            0, 0, std::max(1, size->getWidth()), std::max(1, size->getHeight()));
        [nsWindow setContentSize:content.size];
        view->onSize(size);
        return Steinberg::kResultTrue;
    }

    Steinberg::tresult PLUGIN_API queryInterface(
        const Steinberg::TUID iid, void** obj) SMTG_OVERRIDE {
        if (Steinberg::FUnknownPrivate::iidEqual(iid, Steinberg::FUnknown::iid) ||
            Steinberg::FUnknownPrivate::iidEqual(iid, Steinberg::IPlugFrame::iid)) {
            *obj = static_cast<Steinberg::IPlugFrame*>(this);
            return Steinberg::kResultOk;
        }
        *obj = nullptr;
        return Steinberg::kNoInterface;
    }
    Steinberg::uint32 PLUGIN_API addRef() SMTG_OVERRIDE { return 1000; }
    Steinberg::uint32 PLUGIN_API release() SMTG_OVERRIDE { return 1000; }
};
#endif

#ifdef _WIN32
// Per-editor plug frame. Lets the plug-in ask the host to resize its
// window (IPlugFrame::resizeView). Stored by value on LoadedPlugin.
class ArtemisPlugFrame : public Steinberg::IPlugFrame {
public:
    HWND hwnd{nullptr};

    Steinberg::tresult PLUGIN_API resizeView(Steinberg::IPlugView* view,
                                             Steinberg::ViewRect* newSize) SMTG_OVERRIDE {
        std::fprintf(stderr, "[acvst-editor] resizeView %dx%d\n",
                     newSize ? newSize->getWidth() : -1, newSize ? newSize->getHeight() : -1);
        std::fflush(stderr);
        if (!view || !newSize || !hwnd) return Steinberg::kResultFalse;
        RECT r{0, 0, newSize->getWidth(), newSize->getHeight()};
        WINDOWINFO wi{}; wi.cbSize = sizeof(wi);
        GetWindowInfo(hwnd, &wi);
        AdjustWindowRectEx(&r, wi.dwStyle, FALSE, wi.dwExStyle);
        SetWindowPos(hwnd, nullptr, 0, 0, r.right - r.left, r.bottom - r.top,
                     SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        view->onSize(newSize);
        return Steinberg::kResultTrue;
    }

    Steinberg::tresult PLUGIN_API queryInterface(const Steinberg::TUID iid, void** obj) SMTG_OVERRIDE {
        if (Steinberg::FUnknownPrivate::iidEqual(iid, Steinberg::FUnknown::iid) ||
            Steinberg::FUnknownPrivate::iidEqual(iid, Steinberg::IPlugFrame::iid)) {
            *obj = static_cast<Steinberg::IPlugFrame*>(this);
            return Steinberg::kResultOk;
        }
        *obj = nullptr;
        return Steinberg::kNoInterface;
    }
    Steinberg::uint32 PLUGIN_API addRef() SMTG_OVERRIDE { return 1000; }
    Steinberg::uint32 PLUGIN_API release() SMTG_OVERRIDE { return 1000; }
};
#endif // _WIN32

#ifdef __linux__
// Combined plug frame + Linux run loop. On Linux the plug-in queries the frame
// for IRunLoop (the X11 GUI contract) and registers its own event-handler file
// descriptors + timers here; the editor thread's poll loop services them. All
// methods run on the editor thread, so the handler/timer vectors need no lock.
// Inert refcount — owned by LoadedPlugin, outlives the view.
class ArtemisLinuxFrame : public Steinberg::IPlugFrame, public Steinberg::Linux::IRunLoop {
public:
    Display* display{nullptr};
    Window   window{0};

    struct EH { Steinberg::Linux::IEventHandler* h; int fd; };
    struct TH { Steinberg::Linux::ITimerHandler* h; uint64_t intervalMs; uint64_t nextMs; };
    std::vector<EH> handlers;
    std::vector<TH> timers;

    static uint64_t now_ms() {
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        return static_cast<uint64_t>(ts.tv_sec) * 1000ull + static_cast<uint64_t>(ts.tv_nsec / 1000000ull);
    }

    // IPlugFrame: the plug-in asks us to resize its embedded window.
    Steinberg::tresult PLUGIN_API resizeView(Steinberg::IPlugView* view,
                                             Steinberg::ViewRect* r) SMTG_OVERRIDE {
        if (!view || !r || !display || !window) return Steinberg::kResultFalse;
        XResizeWindow(display, window,
                      static_cast<unsigned>(std::max(1, r->getWidth())),
                      static_cast<unsigned>(std::max(1, r->getHeight())));
        XFlush(display);
        view->onSize(r);
        return Steinberg::kResultTrue;
    }

    // IRunLoop: the plug-in registers the fds + timers driving its own GUI.
    Steinberg::tresult PLUGIN_API registerEventHandler(Steinberg::Linux::IEventHandler* h,
                                                       Steinberg::Linux::FileDescriptor fd) SMTG_OVERRIDE {
        if (!h) return Steinberg::kInvalidArgument;
        handlers.push_back({h, fd});
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API unregisterEventHandler(Steinberg::Linux::IEventHandler* h) SMTG_OVERRIDE {
        for (auto it = handlers.begin(); it != handlers.end();)
            it = (it->h == h) ? handlers.erase(it) : it + 1;
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API registerTimer(Steinberg::Linux::ITimerHandler* h,
                                                Steinberg::Linux::TimerInterval ms) SMTG_OVERRIDE {
        if (!h) return Steinberg::kInvalidArgument;
        if (ms == 0) ms = 1;
        timers.push_back({h, ms, now_ms() + ms});
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API unregisterTimer(Steinberg::Linux::ITimerHandler* h) SMTG_OVERRIDE {
        for (auto it = timers.begin(); it != timers.end();)
            it = (it->h == h) ? timers.erase(it) : it + 1;
        return Steinberg::kResultOk;
    }

    Steinberg::tresult PLUGIN_API queryInterface(const Steinberg::TUID iid, void** obj) SMTG_OVERRIDE {
        if (Steinberg::FUnknownPrivate::iidEqual(iid, Steinberg::FUnknown::iid) ||
            Steinberg::FUnknownPrivate::iidEqual(iid, Steinberg::IPlugFrame::iid)) {
            *obj = static_cast<Steinberg::IPlugFrame*>(this);
            return Steinberg::kResultOk;
        }
        if (Steinberg::FUnknownPrivate::iidEqual(iid, Steinberg::Linux::IRunLoop::iid)) {
            *obj = static_cast<Steinberg::Linux::IRunLoop*>(this);
            return Steinberg::kResultOk;
        }
        *obj = nullptr;
        return Steinberg::kNoInterface;
    }
    Steinberg::uint32 PLUGIN_API addRef() SMTG_OVERRIDE { return 1000; }
    Steinberg::uint32 PLUGIN_API release() SMTG_OVERRIDE { return 1000; }
};
#endif // __linux__

// Per-handle state. Owns one IComponent + IAudioProcessor, plus the
// scratch ProcessData buffers sized at load time so the realtime path
// doesn't allocate.
#ifdef _WIN32
// ---------------------------------------------------------------------
// 32-bit VST2 bridging — client side of artemis_vst2_ipc.h. A 32-bit
// plug-in cannot be LoadLibrary'd into this x64 process, so each one is
// hosted by its own artemis-vst2-x86-host.exe and every handle call is
// proxied over shared memory. One helper per plug-in = per-plugin crash
// isolation; a dead helper degrades to dry-through via the chain's
// per-entry fail-open.
// ---------------------------------------------------------------------
struct Vst2BridgeClient {
    HANDLE map{nullptr};
    av2b_shared_t* shm{nullptr};
    HANDLE areq{nullptr};
    HANDLE aresp{nullptr};
    HANDLE creq{nullptr};
    HANDLE cresp{nullptr};
    HANDLE process{nullptr};
    std::mutex ctrl_mtx; // serializes control-channel roundtrips

    // One-block audio pipeline: process() returns the PREVIOUS block's
    // result and submits the current one, so the helper has a full block
    // period (10 ms) to reply instead of a sub-millisecond turnaround.
    // Kills the enable-time clicks on hybrid (P/E-core) CPUs where a
    // fresh background process wakes late for its first seconds. Guarded
    // by the caller's process_mtx.
    bool audio_pending{false};
    int32_t pending_frames{0};

    bool alive() const {
        return process && WaitForSingleObject(process, 0) == WAIT_TIMEOUT;
    }

    // Caller fills the ctrl_* request fields under ctrl_mtx, then calls
    // this. Returns the helper's status, or ACVST_OTHER when the helper
    // died or missed the deadline (the process handle is in the wait so
    // a crash can never hang the caller).
    int32_t ctrl_roundtrip(DWORD timeout_ms) {
        if (!shm || !creq || !cresp || !process) return ACVST_INVALID_HANDLE;
        SetEvent(creq);
        DWORD r = waitForVstControlReply(cresp, process, timeout_ms);
        if (r != WAIT_OBJECT_0) return ACVST_OTHER;
        return shm->ctrl_status;
    }

    void close() {
        if (shm) { UnmapViewOfFile(shm); shm = nullptr; }
        HANDLE* handles[] = {&map, &areq, &aresp, &creq, &cresp, &process};
        for (HANDLE* h : handles) {
            if (*h) { CloseHandle(*h); *h = nullptr; }
        }
    }
    ~Vst2BridgeClient() { close(); }
};
#endif // _WIN32

struct LoadedPlugin {
    std::shared_ptr<VST3::Hosting::Module> module;
    Steinberg::IPtr<vst::IComponent>       component;
    Steinberg::IPtr<vst::IAudioProcessor>  processor;
    Steinberg::IPtr<vst::IEditController>  controller; // optional

    int32_t channels{1};          // HOST buffer geometry (what .NET passes)
    int32_t plugin_channels{1};   // arrangement the plug-in actually accepted
    int32_t sample_rate{48000};
    int32_t block_size{256};
    int32_t latency_samples{0};   // IAudioProcessor::getLatencySamples() at load
    int32_t process_grace_ms{8};  // bridged-helper reply wait (see acvst_set_process_grace_ms)
    std::string load_class_uid;   // VST3: class to instantiate; empty = first audio effect

    // Pre-sized planar buffers; .NET passes pointers into these via the
    // process callback. We don't own .NET's memory but re-point each
    // call. Sized to plugin_channels (the plug-in's view).
    std::vector<float*> in_buffer_ptrs;
    std::vector<float*> out_buffer_ptrs;

    // Bridge scratch — allocated at load ONLY when channels != plugin_channels
    // (mono host ⇄ stereo-only plug-in, or the reverse). Holds the plug-in's
    // planar I/O so acvst_process can up/down-mix to/from the host geometry
    // without allocating on the realtime thread. Empty in the matched-channel
    // fast path (the common case), where buffers point straight at .NET's.
    std::vector<float> plugin_in_scratch;
    std::vector<float> plugin_out_scratch;

    // ProcessData reused across calls. AudioBusBuffers vectors must be
    // stable storage because ProcessData stores raw pointers into them.
    vst::AudioBusBuffers              in_bus{};
    vst::AudioBusBuffers              out_bus{};
    // Every audio bus the plug-in declares, main first. ProcessData points
    // at these vectors; [0] shares in_bus/out_bus's channel-pointer storage
    // (in_buffer_ptrs/out_buffer_ptrs, refreshed per block), the rest are
    // aux buses (sidechain / key inputs, extra outputs) that the host never
    // routes: their inputs read a shared silent block, their outputs write
    // into throwaway scratch. A plug-in with a sidechain (Waves EMO-D5, any
    // gate/compressor with KEY EXT) refuses setBusArrangements unless the
    // call covers all of its buses, and expects them in ProcessData too.
    std::vector<vst::AudioBusBuffers> in_buses;
    std::vector<vst::AudioBusBuffers> out_buses;
    std::vector<float*>               aux_in_ptrs;
    std::vector<float*>               aux_out_ptrs;
    std::vector<float>                aux_silence;   // block_size zeros, read-only
    std::vector<float>                aux_trash;     // per aux output channel
    vst::ProcessData                  process_data{};
    vst::ProcessSetup                 process_setup{};
    vst::ParameterChanges             input_changes;  // for set_param queueing
    vst::ParameterChanges             output_changes; // plug-in param automation out (drained/cleared each block)
    std::mutex                         process_mtx;

    // True when `controller` is a *separate* edit-controller object we
    // created + initialized (vs. a single-component effect where the
    // component IS the controller). Governs whether teardown terminates
    // the controller independently.
    bool controller_is_separate{false};

    // --- GUI parameter edits → audio (thread-safe handoff) ---
    // performEdit() (UI thread) and acvst_set_param() (control thread)
    // append (id, value) here under param_mtx; the realtime process()
    // drains them into the processor via try_lock so it never blocks.
    // Bounded buffer — 256 pending edits between audio blocks (~5 ms) is
    // implausible, so overflow just drops the oldest excess.
    struct ParamEdit { uint32_t id; double value; };
    static constexpr int kParamCap = 256;
    std::mutex param_mtx;
    ParamEdit  param_buf[kParamCap];
    int        param_count{0};
    std::vector<char> pending_controller_state;

    // Persistence diagnostics. perform_edit_count proves whether the plug-in
    // GUI routes control changes through IComponentHandler::performEdit();
    // param_overflow_count proves whether queued edits were dropped between
    // audio blocks (e.g. GUI dragged while bypassed/disconnected).
    std::atomic<uint64_t> perform_edit_count{0};
    std::atomic<uint64_t> param_overflow_count{0};

    // Remembered from the last state load/save call so the bridge can
    // auto-save on editor close + unload even if the host forgets to.
    // Windows: touched only on the plug-in UI thread (load/save/editor
    // commands are all marshaled there). Elsewhere: control thread only.
    std::string state_path;

#ifdef _WIN32
    // The plug-in is loaded, edited, and unloaded on ONE persistent UI
    // thread (its own STA + message pump), so the component, controller,
    // and editor all share a single thread affinity — which VSTGUI/JUCE
    // editors require (a cross-thread editor deadlocks in attached()).
    // Audio process() is the sole exception: it's still called directly
    // from the realtime audio thread on the processor (VST3 permits that),
    // never marshaled onto this thread.
    std::string       load_path;                 // captured for the UI thread
    std::thread       ui_thread;
    HANDLE            ready_evt{nullptr};         // signaled when load + coordinator ready
    std::atomic<int>  load_status{ACVST_OTHER};
    std::atomic<bool> ui_exited{false};
    HWND              coordinator_hwnd{nullptr};  // message-only command sink

    // Editor sub-state — touched only on the UI thread (editor_owner is
    // written from the control thread, but always strictly before the
    // marshaled open command that reads it).
    std::string                           editor_title;
    std::atomic<bool>                     editor_open_flag{false};
    HWND                                  editor_hwnd{nullptr};
    HWND                                  editor_owner{nullptr}; // owned => always above the host window
    bool                                  has_saved_editor_pos{false};
    int                                   editor_pos_x{0};
    int                                   editor_pos_y{0};
    Steinberg::IPtr<Steinberg::IPlugView> view;
    ArtemisPlugFrame                         plug_frame;
    ArtemisComponentHandler                  component_handler;

    // --- VST2 (clean-room artemis_vst2.h; Windows-only for now) ---
    // When is_vst2 is set the VST3 members above stay null and the same
    // handle ABI (process/editor/state/params/unload) routes to AEffect.
    bool     is_vst2{false};
    HMODULE  vst2_module{nullptr};
    AEffect* vst2{nullptr};
    // processReplacing requires exactly numInputs/numOutputs channel
    // pointers. The first plugin_channels of each map to the host-view
    // buffers; extra inputs read silence, extra outputs drain to trash.
    std::vector<float*> vst2_in_ptrs;
    std::vector<float*> vst2_out_ptrs;
    std::vector<float>  vst2_silence;
    std::vector<float>  vst2_trash;

    // 32-bit plug-in hosted out-of-process (see Vst2BridgeClient above).
    // When set, is_vst2 is also set, vst2_module/vst2 stay null, and the
    // handle ABI routes over IPC on the CALLING thread — the shared STA
    // and coordinator window are not used for bridged instances.
    bool is_vst2_bridged{false};
    std::unique_ptr<Vst2BridgeClient> vst2_bridge;
#elif defined(__linux__)
    // The editor runs on a dedicated thread (lazily spawned on first open) so the
    // X11 window + run loop never touch the realtime audio thread; the audio
    // component stays loaded on the caller thread and process() is unaffected.
    std::thread                           editor_thread;
    std::atomic<bool>                     editor_thread_running{false};
    std::atomic<bool>                     editor_open_flag{false};
    std::string                           editor_title;
    int                                   cmd_pipe[2]{-1, -1}; // wake the editor loop
    std::mutex                            editor_cmd_mtx;
    std::condition_variable               editor_cmd_cv;
    int                                   editor_cmd{0};       // 1 open, 2 close, 3 unload
    bool                                  editor_cmd_done{false};
    int                                   editor_cmd_result{0};
    ArtemisComponentHandler                  component_handler;
    // X11 + view state — touched only on the editor thread.
    Display*                              x_display{nullptr};
    Window                                x_window{0};
    Atom                                  wm_delete{0};
    Steinberg::IPtr<Steinberg::IPlugView> view;
    ArtemisLinuxFrame                        linux_frame;
#elif defined(__APPLE__)
    std::string                              editor_title;
    std::atomic<bool>                        editor_open_flag{false};
    void*                                    editor_window{nullptr};
    Steinberg::IPtr<Steinberg::IPlugView>    view;
    ArtemisMacPlugFrame                      plug_frame;
    ArtemisComponentHandler                 component_handler;
#endif
};

// Producer side of the param queue — called from the UI thread
// (performEdit) and the control thread (acvst_set_param). Clamps to
// [0,1]. On overflow the OLDEST edit is dropped, never the newest: a GUI
// knob drag emits hundreds of performEdit() points, and while audio is
// bypassed/disconnected nothing drains the queue — dropping the newest
// (the previous behavior) would discard the final knob position and then
// persist a stale mid-drag value.
static void acvst_push_param_edit(LoadedPlugin* p, uint32_t param_id, double normalized) {
    if (normalized < 0.0) normalized = 0.0;
    if (normalized > 1.0) normalized = 1.0;
    std::lock_guard<std::mutex> lk(p->param_mtx);
    if (p->param_count == LoadedPlugin::kParamCap) {
        std::memmove(p->param_buf, p->param_buf + 1,
                     (LoadedPlugin::kParamCap - 1) * sizeof(LoadedPlugin::ParamEdit));
        p->param_count = LoadedPlugin::kParamCap - 1;
        p->param_overflow_count.fetch_add(1, std::memory_order_relaxed);
    }
    p->param_buf[p->param_count++] = { param_id, normalized };
}

// Count + sample-log GUI performEdit() callbacks. Logging the first few and
// then every 256th keeps knob drags from flooding the log while still
// proving whether the plug-in GUI uses performEdit at all.
static void note_perform_edit(LoadedPlugin* p, uint32_t param_id, double normalized) {
    uint64_t n = p->perform_edit_count.fetch_add(1, std::memory_order_relaxed) + 1;
    if (n <= 8 || (n & 0xFF) == 0)
        acvst_log("performEdit #%llu id=%u value=%.4f",
                  static_cast<unsigned long long>(n), param_id, normalized);
}

static bool drain_param_edits_to_input_changes(LoadedPlugin& p, bool block) {
    bool locked = block ? (p.param_mtx.lock(), true) : p.param_mtx.try_lock();
    if (!locked) return false;
    for (int i = 0; i < p.param_count; ++i) {
        int32_t qi = 0;
        auto* q = p.input_changes.addParameterData(
            static_cast<Steinberg::Vst::ParamID>(p.param_buf[i].id), qi);
        if (q) { int32_t pi = 0; q->addPoint(0, p.param_buf[i].value, pi); }
    }
    bool had_edits = p.param_count > 0;
    p.param_count = 0;
    p.param_mtx.unlock();
    return had_edits;
}

#ifdef _WIN32
// ---------------------------------------------------------------------
// VST2 hosting (clean-room artemis_vst2.h). Same LoadedPlugin handle,
// same UI-thread affinity model, same state container and param queue.
// ---------------------------------------------------------------------

// The plug-in calls the audio master DURING its entry function, before we
// have the AEffect to stamp resvd1 — this thread-local bridges that window.
static thread_local LoadedPlugin* t_vst2_loading = nullptr;

// Drain the shared param queue straight into setParameter. VST2 applies
// parameter values synchronously, so no processor block is needed to
// commit them (unlike the VST3 inputParameterChanges path).
static bool drain_param_edits_vst2(LoadedPlugin& p, bool block) {
    bool locked = block ? (p.param_mtx.lock(), true) : p.param_mtx.try_lock();
    if (!locked) return false;
    bool had_edits = p.param_count > 0;
    if (p.vst2) {
        for (int i = 0; i < p.param_count; ++i)
            p.vst2->setParameter(p.vst2, static_cast<int32_t>(p.param_buf[i].id),
                                 static_cast<float>(p.param_buf[i].value));
    }
    p.param_count = 0;
    p.param_mtx.unlock();
    return had_edits;
}

// Host callback (audioMaster). Runs on whatever thread the plug-in calls
// from — keep it allocation-free and lock-free except the param queue.
static VstIntPtr artemis_audio_master(AEffect* effect, int32_t opcode, int32_t index,
                                      VstIntPtr value, void* ptr, float opt) {
    LoadedPlugin* p = nullptr;
    if (effect && effect->resvd1)
        p = reinterpret_cast<LoadedPlugin*>(effect->resvd1);
    if (!p) p = t_vst2_loading;

    switch (opcode) {
        case audioMasterVersion: return 2400;
        case audioMasterCurrentId: return 0;
        case audioMasterAutomate:
            // The plug-in has already applied the value internally; this is
            // the host notification — count it as the VST2 performEdit()
            // equivalent so persistence diagnostics work for both formats.
            if (p) note_perform_edit(p, static_cast<uint32_t>(index), opt);
            return 0;
        case audioMasterIdle: return 0;
        case audioMasterGetTime: return 0; // no VstTimeInfo (effects-only host)
        case audioMasterProcessEvents: return 0;
        case audioMasterIOChanged:
            if (p && p->vst2) p->latency_samples = p->vst2->initialDelay;
            return 1;
        case audioMasterSizeWindow:
            if (p && p->editor_hwnd) {
                RECT r{0, 0, static_cast<LONG>(index), static_cast<LONG>(value)};
                WINDOWINFO wi{}; wi.cbSize = sizeof(wi);
                GetWindowInfo(p->editor_hwnd, &wi);
                AdjustWindowRectEx(&r, wi.dwStyle, FALSE, wi.dwExStyle);
                SetWindowPos(p->editor_hwnd, nullptr, 0, 0,
                             r.right - r.left, r.bottom - r.top,
                             SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
                return 1;
            }
            return 0;
        case audioMasterGetSampleRate: return p ? p->sample_rate : 48000;
        case audioMasterGetBlockSize:  return p ? p->block_size : 512;
        case audioMasterGetInputLatency:
        case audioMasterGetOutputLatency: return 0;
        case audioMasterGetCurrentProcessLevel: return 0;
        case audioMasterGetAutomationState: return 0;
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

// Bridged (32-bit helper) equivalents — defined after do_load_vst2.
static bool av2b_get_state(LoadedPlugin& p, std::vector<char>& out);
static bool av2b_set_state(LoadedPlugin& p, const std::vector<char>& bytes);

// VST2 state capture: chunk-based when the plug-in supports it (bank
// chunk), else the raw parameter float array. Returns false on failure.
static bool get_vst2_component_state(LoadedPlugin& p, std::vector<char>& out) {
    if (p.is_vst2_bridged) return av2b_get_state(p, out);
    AEffect* e = p.vst2;
    if (!e) return false;
    if (e->flags & effFlagsProgramChunks) {
        void* data = nullptr;
        VstIntPtr n = e->dispatcher(e, effGetChunk, 0 /*bank*/, 0, &data, 0);
        if (n <= 0 || !data) {
            acvst_log("state-save FAILED: vst2 effGetChunk returned %lld",
                      static_cast<long long>(n));
            return false;
        }
        out.assign(static_cast<char*>(data), static_cast<char*>(data) + n);
        return true;
    }
    out.resize(static_cast<size_t>(std::max(0, e->numParams)) * sizeof(float));
    float* f = reinterpret_cast<float*>(out.data());
    for (int32_t i = 0; i < e->numParams; ++i)
        f[i] = e->getParameter(e, i);
    return true;
}

// VST2 state restore, suspended around effSetChunk per host convention.
static bool apply_vst2_state(LoadedPlugin& p, const std::vector<char>& bytes) {
    if (p.is_vst2_bridged) return av2b_set_state(p, bytes);
    AEffect* e = p.vst2;
    if (!e) return false;
    if (e->flags & effFlagsProgramChunks) {
        e->dispatcher(e, effMainsChanged, 0, 0, nullptr, 0);
        VstIntPtr r = e->dispatcher(e, effSetChunk, 0 /*bank*/,
                                    static_cast<VstIntPtr>(bytes.size()),
                                    const_cast<char*>(bytes.data()), 0);
        e->dispatcher(e, effMainsChanged, 0, 1, nullptr, 0);
        acvst_log("state-load: vst2 effSetChunk %zu bytes ret=%lld",
                  bytes.size(), static_cast<long long>(r));
        return true; // plug-ins disagree on the return convention; trust the call
    }
    size_t n = bytes.size() / sizeof(float);
    const float* f = reinterpret_cast<const float*>(bytes.data());
    for (size_t i = 0; i < n && i < static_cast<size_t>(e->numParams); ++i)
        e->setParameter(e, static_cast<int32_t>(i), f[i]);
    acvst_log("state-load: vst2 restored %zu raw params", n);
    return true;
}
#endif // _WIN32

// Append `s` to `out` as a JSON string body (no surrounding quotes),
// escaping the characters JSON requires. Used by acvst_describe to emit a
// plugin-metadata array the .NET scanner parses.
static void json_escape(const std::string& s, std::string& out) {
    for (char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    char b[8];
                    std::snprintf(b, sizeof b, "\\u%04x", static_cast<unsigned>(static_cast<unsigned char>(c)));
                    out += b;
                } else {
                    out += c;
                }
        }
    }
}

static constexpr char kArtemisStateMagic[8] = {'A', 'C', 'V', 'S', 'T', 'S', 'T', '1'};

struct SavedParameter {
    uint32_t id;
    double value;
};

#ifdef _WIN32
// Bridged (32-bit helper) parameter snapshot — defined after do_load_vst2.
static bool av2b_get_params(LoadedPlugin& p, std::vector<SavedParameter>& out);
static bool av2b_set_params(LoadedPlugin& p, const std::vector<SavedParameter>& in);
#endif

static void commit_pending_param_edits_for_state(LoadedPlugin& p);
static void apply_pending_controller_state(LoadedPlugin& p);

#ifdef __APPLE__
// State restoration happens before the editor is necessarily opened, so the
// common state loader needs a controller-creation path on macOS as well. The
// previous macOS implementation lived below the `extern "C"` boundary under
// the different name mac_ensure_controller(), leaving this anonymous-
// namespace declaration unresolved at link time.
static bool ensure_controller(LoadedPlugin& p) {
    using namespace Steinberg;
    if (p.controller) return true;

    TUID cid;
    if (p.component->getControllerClassId(cid) == kResultOk) {
        auto controller = p.module->getFactory().createInstance<vst::IEditController>(
            VST3::UID::fromTUID(cid));
        if (controller && controller->initialize(&GlobalHost::instance()) == kResultOk) {
            p.controller = controller;
            p.controller_is_separate = true;
            FUnknownPtr<vst::IConnectionPoint> componentConnection(p.component);
            FUnknownPtr<vst::IConnectionPoint> controllerConnection(p.controller);
            if (componentConnection && controllerConnection) {
                componentConnection->connect(controllerConnection);
                controllerConnection->connect(componentConnection);
            }
            MemoryStream stream;
            if (p.component->getState(&stream) == kResultOk) {
                stream.seek(0, IBStream::kIBSeekSet, nullptr);
                p.controller->setComponentState(&stream);
            }
            apply_pending_controller_state(p);
            return true;
        }
    }

    vst::IEditController* raw = nullptr;
    if (p.component->queryInterface(
            vst::IEditController::iid, reinterpret_cast<void**>(&raw)) == kResultOk && raw) {
        p.controller = owned(raw);
        p.controller_is_separate = false;
        apply_pending_controller_state(p);
        return true;
    }
    return false;
}
#else
static bool ensure_controller(LoadedPlugin& p);
#endif

static bool stream_to_bytes(Steinberg::MemoryStream& stream, std::vector<char>& bytes) {
    stream.truncateToCursor();
    Steinberg::TSize size = stream.getSize();
    char* data = stream.getData();
    if (size < 0 || (size > 0 && !data)) return false;
    bytes.assign(data, data + static_cast<size_t>(size));
    return true;
}

static void write_u32(std::ofstream& out, uint32_t value) {
    char b[4] = {
        static_cast<char>(value & 0xff),
        static_cast<char>((value >> 8) & 0xff),
        static_cast<char>((value >> 16) & 0xff),
        static_cast<char>((value >> 24) & 0xff),
    };
    out.write(b, 4);
}

static void write_u64(std::ofstream& out, uint64_t value) {
    char b[8];
    for (int i = 0; i < 8; ++i)
        b[i] = static_cast<char>((value >> (i * 8)) & 0xff);
    out.write(b, 8);
}

static bool read_u32(const std::vector<char>& bytes, size_t& offset, uint32_t& value) {
    if (offset + 4 > bytes.size()) return false;
    value = static_cast<uint8_t>(bytes[offset])
        | (static_cast<uint32_t>(static_cast<uint8_t>(bytes[offset + 1])) << 8)
        | (static_cast<uint32_t>(static_cast<uint8_t>(bytes[offset + 2])) << 16)
        | (static_cast<uint32_t>(static_cast<uint8_t>(bytes[offset + 3])) << 24);
    offset += 4;
    return true;
}

static bool read_u64(const std::vector<char>& bytes, size_t& offset, uint64_t& value) {
    if (offset + 8 > bytes.size()) return false;
    value = 0;
    for (int i = 0; i < 8; ++i)
        value |= static_cast<uint64_t>(static_cast<uint8_t>(bytes[offset + i])) << (i * 8);
    offset += 8;
    return true;
}

static std::vector<SavedParameter> capture_parameter_snapshot(LoadedPlugin& p) {
    std::vector<SavedParameter> result;
#ifdef _WIN32
    if (p.is_vst2) {
        if (p.is_vst2_bridged) {
            av2b_get_params(p, result);
            return result;
        }
        if (!p.vst2) return result;
        result.reserve(static_cast<size_t>(std::max(0, p.vst2->numParams)));
        for (int32_t i = 0; i < p.vst2->numParams; ++i)
            result.push_back({static_cast<uint32_t>(i), p.vst2->getParameter(p.vst2, i)});
        return result;
    }
#endif
    if (!p.controller) return result;
    const int32_t count = p.controller->getParameterCount();
    result.reserve(static_cast<size_t>(std::max(0, count)));
    for (int32_t i = 0; i < count; ++i) {
        vst::ParameterInfo info{};
        if (p.controller->getParameterInfo(i, info) != Steinberg::kResultOk
            || (info.flags & vst::ParameterInfo::kIsReadOnly) != 0)
            continue;
        result.push_back({static_cast<uint32_t>(info.id),
                          p.controller->getParamNormalized(info.id)});
    }
    return result;
}

static bool apply_parameter_snapshot(LoadedPlugin& p,
                                     const std::vector<SavedParameter>& parameters) {
    if (parameters.empty()) return false;
#ifdef _WIN32
    if (p.is_vst2) {
        if (p.is_vst2_bridged) return av2b_set_params(p, parameters);
        if (!p.vst2) return false;
        for (const auto& parameter : parameters) {
            if (parameter.id < static_cast<uint32_t>(p.vst2->numParams))
                p.vst2->setParameter(p.vst2, static_cast<int32_t>(parameter.id),
                                     static_cast<float>(parameter.value));
        }
        return true;
    }
#endif
    if (!ensure_controller(p)) return false;
    for (const auto& parameter : parameters)
        p.controller->setParamNormalized(static_cast<vst::ParamID>(parameter.id),
                                         parameter.value);
    // Mirror the restored controller values into the audio processor before
    // the first audible block. This also covers plug-ins whose binary
    // component state cannot be restored after setupProcessing().
    commit_pending_param_edits_for_state(p);
    return true;
}

static Steinberg::tresult set_state_bytes(vst::IComponent& target, const std::vector<char>& bytes) {
    Steinberg::MemoryStream stream(
        bytes.empty() ? nullptr : const_cast<char*>(bytes.data()),
        static_cast<Steinberg::TSize>(bytes.size()));
    return target.setState(&stream);
}

static Steinberg::tresult set_controller_state_bytes(vst::IEditController& target, const std::vector<char>& bytes) {
    Steinberg::MemoryStream stream(
        bytes.empty() ? nullptr : const_cast<char*>(bytes.data()),
        static_cast<Steinberg::TSize>(bytes.size()));
    return target.setState(&stream);
}

static void apply_pending_controller_state(LoadedPlugin& p) {
    if (!p.controller || p.pending_controller_state.empty()) return;
    Steinberg::tresult res = set_controller_state_bytes(*p.controller, p.pending_controller_state);
    acvst_log("state-load: controller setState (%zu bytes) res=%d",
              p.pending_controller_state.size(), static_cast<int>(res));
}

static void commit_pending_param_edits_for_state(LoadedPlugin& p) {
#ifdef _WIN32
    if (p.is_vst2) {
        // setParameter applies immediately — no processor block needed.
        if (p.vst2 && drain_param_edits_vst2(p, true))
            acvst_log("state-save: flushed pending vst2 param edits");
        return;
    }
#endif
    if (!p.processor) return;

    // Some editors (Clear is one) update their IEditController values without
    // calling IComponentHandler::performEdit.  In that case our normal
    // automation queue is empty even though the visible knobs changed.  A VST3
    // host must copy those controller values to the processor before asking the
    // component for its state, otherwise the saved component chunk contains
    // the old/default settings and the next launch appears to forget them.
    //
    // Queue one current value for every writable controller parameter.  This
    // is intentionally done only on explicit state save, never on the realtime
    // path.
    int controller_param_count = 0;
    if (p.controller) {
        controller_param_count = p.controller->getParameterCount();
        for (int32_t i = 0; i < controller_param_count; ++i) {
            vst::ParameterInfo info{};
            if (p.controller->getParameterInfo(i, info) != Steinberg::kResultOk)
                continue;
            if ((info.flags & vst::ParameterInfo::kIsReadOnly) != 0)
                continue;
            int32_t queue_index = 0;
            auto* queue = p.input_changes.addParameterData(info.id, queue_index);
            if (!queue) continue;
            int32_t point_index = 0;
            queue->addPoint(0, p.controller->getParamNormalized(info.id), point_index);
        }
    }

    const int frames = std::max(32, std::min(p.block_size, 512));
    const int pch = std::max(1, p.plugin_channels);
    std::vector<float> input(static_cast<size_t>(pch) * static_cast<size_t>(frames), 0.0f);
    std::vector<float> output(static_cast<size_t>(pch) * static_cast<size_t>(frames), 0.0f);
    for (int c = 0; c < pch; ++c) {
        p.in_buffer_ptrs[c] = input.data() + static_cast<size_t>(c) * static_cast<size_t>(frames);
        p.out_buffer_ptrs[c] = output.data() + static_cast<size_t>(c) * static_cast<size_t>(frames);
    }

    p.process_data.numSamples = frames;
    bool had_edits = drain_param_edits_to_input_changes(p, true);
    if (!had_edits && controller_param_count == 0) return;

    acvst_log("state-save: syncing controller params=%d queuedEdits=%d through one silent block",
              controller_param_count, had_edits ? 1 : 0);
    p.processor->process(p.process_data);
    p.input_changes.clearQueue();
    p.output_changes.clearQueue();
}

static int32_t save_component_state_to_file(LoadedPlugin& p, const char* path) {
    bool has_plugin = p.component != nullptr;
#ifdef _WIN32
    if (p.is_vst2) has_plugin = p.vst2 != nullptr || p.vst2_bridge != nullptr;
#endif
    if (!path || !*path || !has_plugin) {
        acvst_log("state-save REJECTED: path=%s pluginLoaded=%d",
                  (path && *path) ? path : "(empty)", has_plugin ? 1 : 0);
        return ACVST_INVALID_ARGUMENTS;
    }

    std::unique_lock<std::mutex> process_lock(p.process_mtx);
    commit_pending_param_edits_for_state(p);

    std::vector<char> component_state;
#ifdef _WIN32
    if (p.is_vst2) {
        if (!get_vst2_component_state(p, component_state))
            return ACVST_OTHER;
    } else
#endif
    {
        Steinberg::MemoryStream component_stream;
        Steinberg::tresult comp_res = p.component->getState(&component_stream);
        if (comp_res != Steinberg::kResultOk) {
            acvst_log("state-save FAILED: component getState res=%d path=%s",
                      static_cast<int>(comp_res), path);
            return ACVST_OTHER;
        }
        if (!stream_to_bytes(component_stream, component_state)) {
            acvst_log("state-save FAILED: component stream_to_bytes path=%s", path);
            return ACVST_OTHER;
        }
    }

    std::vector<char> controller_state;
    Steinberg::tresult ctrl_res = Steinberg::kNotImplemented;
    if (p.controller) {
        Steinberg::MemoryStream controller_stream;
        ctrl_res = p.controller->getState(&controller_stream);
        if (ctrl_res == Steinberg::kResultOk)
            stream_to_bytes(controller_stream, controller_state);
    } else if (!p.pending_controller_state.empty()) {
        // No controller this session (editor never opened) — carry the
        // previously-loaded controller chunk forward instead of erasing it.
        controller_state = p.pending_controller_state;
    }

    const std::vector<SavedParameter> parameters = capture_parameter_snapshot(p);
    // The snapshot now owns its bytes; disk flush/atomic replacement need
    // not keep the audio path in dry passthrough.
    process_lock.unlock();
    const std::string temp_path = std::string(path) + ".tmp";
    std::ofstream out(temp_path, std::ios::binary | std::ios::trunc);
    if (!out) {
        acvst_log("state-save FAILED: cannot open temp file for write path=%s", temp_path.c_str());
        return ACVST_FILE_NOT_FOUND;
    }
    out.write(kArtemisStateMagic, sizeof(kArtemisStateMagic));
    write_u32(out, 2); // version 2 adds a host-side normalized parameter snapshot
    write_u32(out, static_cast<uint32_t>(component_state.size()));
    write_u32(out, static_cast<uint32_t>(controller_state.size()));
    write_u32(out, static_cast<uint32_t>(parameters.size()));
    if (!component_state.empty())
        out.write(component_state.data(), static_cast<std::streamsize>(component_state.size()));
    if (!controller_state.empty())
        out.write(controller_state.data(), static_cast<std::streamsize>(controller_state.size()));
    for (const auto& parameter : parameters) {
        write_u32(out, parameter.id);
        uint64_t bits = 0;
        static_assert(sizeof(bits) == sizeof(parameter.value));
        std::memcpy(&bits, &parameter.value, sizeof(bits));
        write_u64(out, bits);
    }
    out.flush();
    bool ok = out.good();
    out.close();
    if (ok) {
#ifdef _WIN32
        ok = MoveFileExA(temp_path.c_str(), path,
                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
#else
        ok = std::rename(temp_path.c_str(), path) == 0;
#endif
    }
    if (!ok) std::remove(temp_path.c_str());
    acvst_log("state-save %s: path=%s componentChunk=%zu controllerChunk=%zu params=%zu "
              "(controller=%s getState res=%d) performEdits=%llu overflows=%llu",
              ok ? "OK" : "FAILED(write)", path,
              component_state.size(), controller_state.size(), parameters.size(),
              p.controller ? "live" : (p.pending_controller_state.empty() ? "none" : "carried"),
              static_cast<int>(ctrl_res),
              static_cast<unsigned long long>(p.perform_edit_count.load(std::memory_order_relaxed)),
              static_cast<unsigned long long>(p.param_overflow_count.load(std::memory_order_relaxed)));
    if (ok) p.state_path = path;
    return ok ? ACVST_OK : ACVST_OTHER;
}

// Apply component state, retrying with processing/activation suspended if
// the plug-in rejects setState while live. Hosts commonly restore state
// into an already-activated effect, but some plug-ins only accept it in
// the setup phase — the retry covers both without penalizing the common
// case. Caller holds process_mtx, so the realtime thread cannot observe
// the deactivated window.
static Steinberg::tresult apply_component_state(LoadedPlugin& p, const std::vector<char>& bytes) {
    Steinberg::tresult res = set_state_bytes(*p.component, bytes);
    if (res == Steinberg::kResultOk || !p.processor) return res;

    acvst_log("state-load: component setState res=%d while active; retrying deactivated",
              static_cast<int>(res));
    p.processor->setProcessing(false);
    p.component->setActive(false);
    Steinberg::tresult retry = set_state_bytes(*p.component, bytes);
    p.component->setActive(true);
    p.processor->setProcessing(true);
    acvst_log("state-load: deactivated setState retry res=%d", static_cast<int>(retry));
    return retry;
}

// After a successful component-state restore, refresh an already-created
// controller so an open (or subsequently opened) editor shows the restored
// values. When no controller exists yet, ensure_controller's
// connect_and_sync covers this at editor-open time.
static void sync_component_state_to_controller(LoadedPlugin& p, const std::vector<char>& component_state) {
    if (!p.controller) return;
    Steinberg::MemoryStream stream(
        component_state.empty() ? nullptr : const_cast<char*>(component_state.data()),
        static_cast<Steinberg::TSize>(component_state.size()));
    Steinberg::tresult res = p.controller->setComponentState(&stream);
    acvst_log("state-load: controller setComponentState res=%d", static_cast<int>(res));
}

// Format-dispatching component-state apply (true on success).
static bool apply_saved_component_state(LoadedPlugin& p, const std::vector<char>& bytes) {
#ifdef _WIN32
    if (p.is_vst2) return apply_vst2_state(p, bytes);
#endif
    return apply_component_state(p, bytes) == Steinberg::kResultOk;
}

static int32_t load_component_state_from_file(LoadedPlugin& p, const char* path) {
    bool has_plugin = p.component != nullptr;
#ifdef _WIN32
    if (p.is_vst2) has_plugin = p.vst2 != nullptr || p.vst2_bridge != nullptr;
#endif
    if (!path || !*path || !has_plugin) {
        acvst_log("state-load REJECTED: path=%s pluginLoaded=%d",
                  (path && *path) ? path : "(empty)", has_plugin ? 1 : 0);
        return ACVST_INVALID_ARGUMENTS;
    }

    std::lock_guard<std::mutex> process_lock(p.process_mtx);

    // Remember the path even when no file exists yet: the very first session
    // has nothing to load, but the auto-save on editor close/unload needs to
    // know where the state belongs.
    p.state_path = path;

    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) {
        acvst_log("state-load: no saved state yet at path=%s", path);
        return ACVST_FILE_NOT_FOUND;
    }
    std::streamsize size = in.tellg();
    if (size < 0) return ACVST_OTHER;
    in.seekg(0, std::ios::beg);
    std::vector<char> bytes(static_cast<size_t>(size));
    if (size > 0 && !in.read(bytes.data(), size)) {
        acvst_log("state-load FAILED: cannot read %lld bytes from path=%s",
                  static_cast<long long>(size), path);
        return ACVST_OTHER;
    }

    if (bytes.size() >= sizeof(kArtemisStateMagic) + 12
        && std::memcmp(bytes.data(), kArtemisStateMagic, sizeof(kArtemisStateMagic)) == 0) {
        size_t offset = sizeof(kArtemisStateMagic);
        uint32_t version = 0;
        uint32_t component_size = 0;
        uint32_t controller_size = 0;
        uint32_t parameter_count = 0;
        if (!read_u32(bytes, offset, version)
            || !read_u32(bytes, offset, component_size)
            || !read_u32(bytes, offset, controller_size)
            || (version != 1 && version != 2)
            || (version == 2 && !read_u32(bytes, offset, parameter_count))) {
            acvst_log("state-load FAILED: bad container header path=%s", path);
            return ACVST_OTHER;
        }
        const uint64_t required = static_cast<uint64_t>(offset)
            + component_size + controller_size
            + static_cast<uint64_t>(parameter_count) * 12u;
        if (required > bytes.size()) {
            acvst_log("state-load FAILED: truncated container fileBytes=%zu componentChunk=%u controllerChunk=%u",
                      bytes.size(), component_size, controller_size);
            return ACVST_OTHER;
        }

        std::vector<char> component_state(bytes.begin() + static_cast<std::ptrdiff_t>(offset),
                                          bytes.begin() + static_cast<std::ptrdiff_t>(offset + component_size));
        offset += component_size;
        p.pending_controller_state.assign(bytes.begin() + static_cast<std::ptrdiff_t>(offset),
                                          bytes.begin() + static_cast<std::ptrdiff_t>(offset + controller_size));
        offset += controller_size;
        std::vector<SavedParameter> parameters;
        parameters.reserve(parameter_count);
        for (uint32_t i = 0; i < parameter_count; ++i) {
            uint32_t id = 0;
            uint64_t bits = 0;
            if (!read_u32(bytes, offset, id) || !read_u64(bytes, offset, bits))
                return ACVST_OTHER;
            double value = 0.0;
            std::memcpy(&value, &bits, sizeof(value));
            parameters.push_back({id, value});
        }

        const bool component_ok = apply_saved_component_state(p, component_state);
        if (!component_ok && parameters.empty()) {
            acvst_log("state-load FAILED: component state apply fileBytes=%zu componentChunk=%u controllerChunk=%u",
                      bytes.size(), component_size, controller_size);
            return ACVST_OTHER;
        }
#ifdef _WIN32
        if (!p.is_vst2)
#endif
        {
            sync_component_state_to_controller(p, component_state);
            apply_pending_controller_state(p);
        }
        const bool parameters_ok = apply_parameter_snapshot(p, parameters);
        acvst_log("state-load OK: path=%s fileBytes=%zu componentChunk=%u controllerChunk=%u params=%zu "
                  "componentApplied=%d parametersApplied=%d controller=%s",
                  path, bytes.size(), component_size, controller_size, parameters.size(),
                  component_ok ? 1 : 0, parameters_ok ? 1 : 0,
                  p.controller ? "live" : "deferred");
        return ACVST_OK;
    }

    // Legacy raw component-only state file.
    bool legacy_ok = apply_saved_component_state(p, bytes);
    acvst_log("state-load legacy %s: path=%s fileBytes=%zu",
              legacy_ok ? "OK" : "FAILED", path, bytes.size());
    if (!legacy_ok) return ACVST_OTHER;
#ifdef _WIN32
    if (!p.is_vst2)
#endif
        sync_component_state_to_controller(p, bytes);
    return ACVST_OK;
}

// Case-insensitive compare of two class-ID strings (32 hex characters as
// VST3::UID::toString() renders them).
static bool uid_equals(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        unsigned char x = static_cast<unsigned char>(a[i]);
        unsigned char y = static_cast<unsigned char>(b[i]);
        if (std::tolower(x) != std::tolower(y)) return false;
    }
    return true;
}

// Instantiate the kVstAudioEffectClass named by `class_uid`, or — when it
// is empty — the first one the factory lists. Shell modules (Waves'
// WaveShell, for one) export dozens of effects from one file, so "first"
// is only a sensible default for single-plug-in modules.
Steinberg::IPtr<vst::IComponent>
instantiate_audio_effect(const VST3::Hosting::PluginFactory& factory,
                         const std::string& class_uid,
                         int32_t* status_out)
{
    auto class_infos = factory.classInfos();
    for (const auto& ci : class_infos) {
        if (ci.category() != kVstAudioEffectClass) continue;
        if (!class_uid.empty() && !uid_equals(ci.ID().toString(), class_uid)) continue;
        auto comp = factory.createInstance<vst::IComponent>(ci.ID());
        if (comp) return comp;
        if (!class_uid.empty()) break;   // the requested class refused to instantiate
    }
    *status_out = ACVST_NO_AUDIO_EFFECT_CLASS;
    return nullptr;
}

bool wire_buses_and_activate(LoadedPlugin& p, int32_t* status_out) {
    using namespace Steinberg;

    if (p.component->setActive(false) != kResultOk) {
        // not fatal; some plugins return error here pre-init
    }

    if (p.component->setIoMode(vst::kAdvanced) != kResultOk) {
        // optional, ignore
    }

    if (p.component->initialize(&GlobalHost::instance()) != kResultOk) {
        acvst_log("activate: IComponent::initialize failed");
        *status_out = ACVST_ACTIVATE_FAILED;
        return false;
    }

    // Bus inventory, logged once per load: the shape a plug-in expects
    // (main vs aux/sidechain buses, channel counts) is the first thing to
    // check when a load ends in ACVST_ACTIVATE_FAILED.
    {
        const int32_t nin  = p.component->getBusCount(vst::kAudio, vst::kInput);
        const int32_t nout = p.component->getBusCount(vst::kAudio, vst::kOutput);
        for (int32_t dir = 0; dir < 2; ++dir) {
            const vst::BusDirection d = dir == 0 ? vst::kInput : vst::kOutput;
            const int32_t n = dir == 0 ? nin : nout;
            for (int32_t i = 0; i < n; ++i) {
                vst::BusInfo bi{};
                if (p.component->getBusInfo(vst::kAudio, d, i, bi) != kResultOk) continue;
                char name[128] = {0};
                for (int k = 0; k < 127 && bi.name[k]; ++k)
                    name[k] = bi.name[k] < 128 ? static_cast<char>(bi.name[k]) : '?';
                acvst_log("bus %s[%d]: '%s' channels=%d type=%s flags=0x%x",
                          dir == 0 ? "in" : "out", i, name, bi.channelCount,
                          bi.busType == vst::kMain ? "main" : "aux",
                          static_cast<unsigned>(bi.flags));
            }
        }
    }

    // Query the audio-processor interface from the component. A previous
    // revision ALSO called queryInterface through p.processor.get() here —
    // but p.processor is a default-constructed (null) IPtr, so that wrote
    // the result through a null void** and segfaulted the host on the first
    // real plugin load. Query into a raw pointer, then adopt it.
    vst::IAudioProcessor* raw_proc = nullptr;
    if (p.component->queryInterface(vst::IAudioProcessor::iid,
            reinterpret_cast<void**>(&raw_proc)) != kResultOk || !raw_proc) {
        *status_out = ACVST_NOT_A_VST3;
        return false;
    }
    p.processor = Steinberg::owned(raw_proc);

    // Speaker-arrangement negotiation. The host feeds `channels` (1 mono /
    // 2 stereo); some effects only accept the opposite. Try the host's
    // geometry first, then the alternate, then whatever the plug-in reports
    // it prefers — recording the count we settle on so acvst_process can
    // up/down-mix. Anything needing >2 channels can't bridge into the radio
    // path, so it fails the load. (The previous revision forced stereo for a
    // mono host but left the bus geometry at 1 channel — a latent mismatch
    // that fed stereo-arranged plug-ins a single buffer pointer.)
    //
    // The call must name every bus the plug-in declares (a sidechain-equipped
    // plug-in returns kResultFalse to a one-bus call whatever the
    // arrangement). Bus 0 gets the geometry under negotiation; every other
    // bus keeps whatever the plug-in reports as its own arrangement, falling
    // back to the main geometry when it reports nothing.
    const int32_t n_in  = std::max<int32_t>(0, p.component->getBusCount(vst::kAudio, vst::kInput));
    const int32_t n_out = std::max<int32_t>(0, p.component->getBusCount(vst::kAudio, vst::kOutput));
    auto reported = [&](vst::BusDirection dir, int32_t index, vst::SpeakerArrangement fallback) {
        vst::SpeakerArrangement a = 0;
        if (p.processor->getBusArrangement(dir, index, a) == kResultTrue && a != 0) return a;
        return fallback;
    };
    std::vector<vst::SpeakerArrangement> in_arr(static_cast<size_t>(n_in), 0);
    std::vector<vst::SpeakerArrangement> out_arr(static_cast<size_t>(n_out), 0);
    auto try_arrangement = [&](vst::SpeakerArrangement a) -> bool {
        for (int32_t i = 0; i < n_in; ++i)
            in_arr[static_cast<size_t>(i)] = i == 0 ? a : reported(vst::kInput, i, a);
        for (int32_t i = 0; i < n_out; ++i)
            out_arr[static_cast<size_t>(i)] = i == 0 ? a : reported(vst::kOutput, i, a);
        const tresult r = p.processor->setBusArrangements(
            n_in > 0 ? in_arr.data() : nullptr, n_in,
            n_out > 0 ? out_arr.data() : nullptr, n_out);
        acvst_log("activate: setBusArrangements(%d in, %d out, main %d ch) -> %d",
                  n_in, n_out, vst::SpeakerArr::getChannelCount(a), static_cast<int>(r));
        return r == kResultTrue;
    };
    const vst::SpeakerArrangement want = (p.channels == 1)
        ? vst::SpeakerArr::kMono : vst::SpeakerArr::kStereo;
    const vst::SpeakerArrangement alt = (p.channels == 1)
        ? vst::SpeakerArr::kStereo : vst::SpeakerArr::kMono;
    if (try_arrangement(want)) {
        p.plugin_channels = p.channels;
    } else if (try_arrangement(alt)) {
        p.plugin_channels = (p.channels == 1) ? 2 : 1;
    } else {
        // Honour the plug-in's own preferred input arrangement as a fallback.
        vst::SpeakerArrangement got = 0;
        int32_t got_ch = 0;
        if (p.processor->getBusArrangement(vst::kInput, 0, got) == kResultTrue)
            got_ch = vst::SpeakerArr::getChannelCount(got);
        if (got_ch >= 1 && got_ch <= 2 && try_arrangement(got)) {
            p.plugin_channels = got_ch;
        } else {
            acvst_log("activate: no accepted arrangement (plug-in reports %d ch on in[0])", got_ch);
            *status_out = ACVST_ACTIVATE_FAILED;
            return false;
        }
    }

    // Refuse plug-ins that can't process 32-bit float. The whole Artemis audio
    // path is float32; a 64-bit-only effect (vanishingly rare for audio
    // effects) would otherwise fail opaquely inside setupProcessing.
    if (p.processor->canProcessSampleSize(vst::kSample32) != kResultTrue) {
        *status_out = ACVST_UNSUPPORTED_PRECISION;
        return false;
    }

    p.process_setup.processMode = vst::kRealtime;
    p.process_setup.symbolicSampleSize = vst::kSample32;
    p.process_setup.maxSamplesPerBlock = p.block_size;
    p.process_setup.sampleRate = static_cast<double>(p.sample_rate);
    if (p.processor->setupProcessing(p.process_setup) != kResultOk) {
        acvst_log("activate: setupProcessing failed");
        *status_out = ACVST_ACTIVATE_FAILED;
        return false;
    }

    // Activate buses
    int32_t in_bus_count  = p.component->getBusCount(vst::kAudio, vst::kInput);
    int32_t out_bus_count = p.component->getBusCount(vst::kAudio, vst::kOutput);
    if (in_bus_count > 0)  p.component->activateBus(vst::kAudio, vst::kInput,  0, true);
    if (out_bus_count > 0) p.component->activateBus(vst::kAudio, vst::kOutput, 0, true);

    if (p.component->setActive(true) != kResultOk) {
        acvst_log("activate: setActive(true) failed");
        *status_out = ACVST_ACTIVATE_FAILED;
        return false;
    }
    if (p.processor->setProcessing(true) != kResultOk) {
        // Some plugins return kNotImplemented here — treat as soft success.
    }

    // Capture the plug-in's reported processing latency once, at load, so the
    // host can report total VST-insert latency (acvst_get_latency_samples).
    p.latency_samples = static_cast<int32_t>(p.processor->getLatencySamples());

    // ProcessData scratch — point bus buffers at our per-channel pointer
    // vectors, sized to the plug-in's NEGOTIATED channel count. The data
    // pointers are refreshed on every process call: straight at .NET's
    // buffers when host and plug-in channel counts match, or at the bridge
    // scratch (allocated once below) when they differ.
    const int32_t pch = p.plugin_channels;
    p.in_buffer_ptrs.assign(static_cast<size_t>(pch), nullptr);
    p.out_buffer_ptrs.assign(static_cast<size_t>(pch), nullptr);
    p.in_bus.numChannels  = pch;
    p.out_bus.numChannels = pch;
    p.in_bus.channelBuffers32  = p.in_buffer_ptrs.data();
    p.out_bus.channelBuffers32 = p.out_buffer_ptrs.data();
    p.in_bus.silenceFlags = 0;
    p.out_bus.silenceFlags = 0;

    if (pch != p.channels) {
        // Private planar staging for the plug-in's view, so the realtime path
        // can up/down-mix without allocating. Sized to the full block; any
        // frames <= block_size call fits.
        p.plugin_in_scratch.assign(static_cast<size_t>(pch) * p.block_size, 0.0f);
        p.plugin_out_scratch.assign(static_cast<size_t>(pch) * p.block_size, 0.0f);
    }

    // Aux buses (index >= 1): sized from the arrangement the plug-in settled
    // on. Inputs share one silent block; outputs each get their own scratch.
    // Pointer storage is reserved up front so the AudioBusBuffers entries
    // keep stable addresses (ProcessData holds raw pointers into them).
    {
        int32_t aux_in_ch = 0, aux_out_ch = 0;
        std::vector<int32_t> in_ch(static_cast<size_t>(in_bus_count), 0);
        std::vector<int32_t> out_ch(static_cast<size_t>(out_bus_count), 0);
        for (int32_t i = 1; i < in_bus_count; ++i) {
            vst::SpeakerArrangement a = 0;
            if (p.processor->getBusArrangement(vst::kInput, i, a) != kResultTrue) a = 0;
            in_ch[static_cast<size_t>(i)] = vst::SpeakerArr::getChannelCount(a);
            aux_in_ch += in_ch[static_cast<size_t>(i)];
        }
        for (int32_t i = 1; i < out_bus_count; ++i) {
            vst::SpeakerArrangement a = 0;
            if (p.processor->getBusArrangement(vst::kOutput, i, a) != kResultTrue) a = 0;
            out_ch[static_cast<size_t>(i)] = vst::SpeakerArr::getChannelCount(a);
            aux_out_ch += out_ch[static_cast<size_t>(i)];
        }
        p.aux_silence.assign(static_cast<size_t>(p.block_size), 0.0f);
        p.aux_trash.assign(static_cast<size_t>(std::max<int32_t>(1, aux_out_ch)) * p.block_size, 0.0f);
        p.aux_in_ptrs.assign(static_cast<size_t>(aux_in_ch), p.aux_silence.data());
        p.aux_out_ptrs.assign(static_cast<size_t>(aux_out_ch), nullptr);
        for (int32_t c = 0; c < aux_out_ch; ++c)
            p.aux_out_ptrs[static_cast<size_t>(c)] = p.aux_trash.data() + static_cast<size_t>(c) * p.block_size;

        p.in_buses.assign(static_cast<size_t>(in_bus_count), vst::AudioBusBuffers{});
        p.out_buses.assign(static_cast<size_t>(out_bus_count), vst::AudioBusBuffers{});
        if (in_bus_count > 0)  p.in_buses[0]  = p.in_bus;
        if (out_bus_count > 0) p.out_buses[0] = p.out_bus;
        size_t in_off = 0, out_off = 0;
        for (int32_t i = 1; i < in_bus_count; ++i) {
            auto& b = p.in_buses[static_cast<size_t>(i)];
            b.numChannels = in_ch[static_cast<size_t>(i)];
            b.channelBuffers32 = b.numChannels > 0 ? p.aux_in_ptrs.data() + in_off : nullptr;
            b.silenceFlags = b.numChannels > 0 ? ~uint64_t{0} : 0;   // every channel silent
            in_off += static_cast<size_t>(b.numChannels);
        }
        for (int32_t i = 1; i < out_bus_count; ++i) {
            auto& b = p.out_buses[static_cast<size_t>(i)];
            b.numChannels = out_ch[static_cast<size_t>(i)];
            b.channelBuffers32 = b.numChannels > 0 ? p.aux_out_ptrs.data() + out_off : nullptr;
            b.silenceFlags = 0;
            out_off += static_cast<size_t>(b.numChannels);
        }
        if (in_bus_count > 1 || out_bus_count > 1)
            acvst_log("activate: %d aux input channel(s) fed silence, %d aux output channel(s) discarded",
                      aux_in_ch, aux_out_ch);
    }

    p.process_data.processMode = vst::kRealtime;
    p.process_data.symbolicSampleSize = vst::kSample32;
    p.process_data.numSamples = 0; // set per call
    p.process_data.numInputs  = in_bus_count;
    p.process_data.numOutputs = out_bus_count;
    p.process_data.inputs  = (in_bus_count  > 0) ? p.in_buses.data()  : nullptr;
    p.process_data.outputs = (out_bus_count > 0) ? p.out_buses.data() : nullptr;
    p.process_data.inputParameterChanges = &p.input_changes;
    // A spec-compliant host always supplies an output queue too; some plug-ins
    // (e.g. DPF-based) assert/refuse when it is null. Cleared every block.
    p.process_data.outputParameterChanges = &p.output_changes;

    return true;
}

void teardown(LoadedPlugin& p) {
#ifdef _WIN32
    if (p.is_vst2) {
        if (p.vst2) {
            p.vst2->dispatcher(p.vst2, effStopProcess, 0, 0, nullptr, 0);
            p.vst2->dispatcher(p.vst2, effMainsChanged, 0, 0, nullptr, 0);
            p.vst2->dispatcher(p.vst2, effClose, 0, 0, nullptr, 0);
            p.vst2 = nullptr;
        }
        if (p.vst2_module) {
            FreeLibrary(p.vst2_module);
            p.vst2_module = nullptr;
        }
        return;
    }
#endif
    if (p.processor) {
        p.processor->setProcessing(false);
    }
    // A separately-created edit controller (we called initialize on it
    // when the editor was opened) must be detached + terminated on its
    // own. For single-component effects controller == component, so the
    // component's terminate() below covers it — don't double-terminate.
    if (p.controller && p.controller_is_separate) {
        p.controller->setComponentHandler(nullptr);
        p.controller->terminate();
    }
    p.controller = nullptr;
    if (p.component) {
        p.component->setActive(false);
        p.component->terminate();
    }
    p.processor = nullptr;
    p.component = nullptr;
    p.module = nullptr;
}

// Load the module, instantiate the first audio-effect component, and
// wire + activate it for processing at p's geometry. Platform-agnostic;
// on Windows this runs on the persistent UI thread, elsewhere on the
// caller's thread. Returns ACVST_OK or a failure status.
static int do_load(LoadedPlugin& p, const std::string& path) {
    std::string err;
    p.module = VST3::Hosting::Module::create(path, err);
    if (!p.module) {
        FILE* probe = fopen(path.c_str(), "rb");
        if (probe) { fclose(probe); return ACVST_NOT_A_VST3; }
        return ACVST_FILE_NOT_FOUND;
    }

    auto& factory = p.module->getFactory();
    int status = ACVST_OK;
    p.component = instantiate_audio_effect(factory, p.load_class_uid, &status);
    if (!p.component) return status;
    acvst_log("vst3 loaded: %s class=%s", path.c_str(),
              p.load_class_uid.empty() ? "(first)" : p.load_class_uid.c_str());

    if (!wire_buses_and_activate(p, &status)) {
        teardown(p);
        return status;
    }
    return ACVST_OK;
}

#ifdef _WIN32
// ---------------------------------------------------------------------
// Persistent per-plugin UI thread: loads the plug-in, then services
// editor open/close + unload commands via a message-only coordinator
// window. Everything that touches the component / controller / view
// runs here so the plug-in sees a single thread affinity.
// ---------------------------------------------------------------------

// Diagnostic logging for the editor path — routed through acvst_log so it
// reaches both stderr and the persistent diagnostics file. Low volume
// (open/close only), so unconditional.
#define ZED_LOG(...) acvst_log("editor: " __VA_ARGS__)

static std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return std::wstring();
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

static const wchar_t* kArtemisEditorWndClass = L"ArtemisClearVstEditorWindow";

// VST2 editors are driven by a periodic effEditIdle instead of a run loop.
static constexpr UINT_PTR kVst2EditIdleTimerId = 1;

// Load a VST2 module + effect on the persistent UI thread. Mirrors
// do_load()'s contract: returns ACVST_OK or a failure status, cleaning up
// its own partial state on failure.
static int do_load_vst2(LoadedPlugin& p, const std::string& path) {
    p.vst2_module = LoadLibraryW(utf8_to_wide(path).c_str());
    if (!p.vst2_module) {
        FILE* probe = fopen(path.c_str(), "rb");
        // Readable but unloadable usually means a 32-bit DLL in this x64 host.
        if (probe) { fclose(probe); return ACVST_NOT_A_VST3; }
        return ACVST_FILE_NOT_FOUND;
    }

    auto entry = reinterpret_cast<Vst2PluginEntryProc>(
        GetProcAddress(p.vst2_module, "VSTPluginMain"));
    if (!entry)
        entry = reinterpret_cast<Vst2PluginEntryProc>(GetProcAddress(p.vst2_module, "main"));
    if (!entry) {
        FreeLibrary(p.vst2_module);
        p.vst2_module = nullptr;
        return ACVST_NOT_A_VST3;
    }

    t_vst2_loading = &p;
    AEffect* e = entry(&artemis_audio_master);
    t_vst2_loading = nullptr;
    if (!e || e->magic != kArtemisVst2Magic) {
        FreeLibrary(p.vst2_module);
        p.vst2_module = nullptr;
        return ACVST_NOT_A_VST3;
    }
    e->resvd1 = reinterpret_cast<VstIntPtr>(&p);
    p.vst2 = e;

    e->dispatcher(e, effOpen, 0, 0, nullptr, 0);
    if (e->numInputs < 1 || e->numOutputs < 1) {
        acvst_log("vst2 load REJECTED: %s numInputs=%d numOutputs=%d (not an audio effect)",
                  path.c_str(), e->numInputs, e->numOutputs);
        teardown(p);
        return ACVST_NO_AUDIO_EFFECT_CLASS;
    }
    if (!(e->flags & effFlagsCanReplacing)) {
        acvst_log("vst2 load REJECTED: %s has no processReplacing", path.c_str());
        teardown(p);
        return ACVST_UNSUPPORTED_PRECISION;
    }

    e->dispatcher(e, effSetSampleRate, 0, 0, nullptr, static_cast<float>(p.sample_rate));
    e->dispatcher(e, effSetBlockSize, 0, static_cast<VstIntPtr>(p.block_size), nullptr, 0);
    e->dispatcher(e, effMainsChanged, 0, 1, nullptr, 0);
    e->dispatcher(e, effStartProcess, 0, 0, nullptr, 0);

    // Host-view channel count: stereo when the effect has >=2 ins AND outs.
    p.plugin_channels = (e->numInputs >= 2 && e->numOutputs >= 2) ? 2 : 1;

    // Full pointer arrays for processReplacing plus the silence/trash
    // scratch for channels beyond the host view. Allocated once here —
    // never on the realtime thread.
    p.vst2_in_ptrs.assign(static_cast<size_t>(e->numInputs), nullptr);
    p.vst2_out_ptrs.assign(static_cast<size_t>(e->numOutputs), nullptr);
    p.vst2_silence.assign(static_cast<size_t>(p.block_size), 0.0f);
    p.vst2_trash.assign(static_cast<size_t>(p.block_size), 0.0f);
    p.in_buffer_ptrs.assign(static_cast<size_t>(p.plugin_channels), nullptr);
    p.out_buffer_ptrs.assign(static_cast<size_t>(p.plugin_channels), nullptr);
    if (p.plugin_channels != p.channels) {
        p.plugin_in_scratch.assign(static_cast<size_t>(p.plugin_channels) * p.block_size, 0.0f);
        p.plugin_out_scratch.assign(static_cast<size_t>(p.plugin_channels) * p.block_size, 0.0f);
    }

    p.latency_samples = e->initialDelay;

    char name[80] = {0};
    e->dispatcher(e, effGetEffectName, 0, 0, name, 0);
    acvst_log("vst2 loaded: %s '%s' uniqueID=0x%08x ins=%d outs=%d params=%d chunks=%d editor=%d latency=%d",
              path.c_str(), name, static_cast<unsigned>(e->uniqueID),
              e->numInputs, e->numOutputs, e->numParams,
              (e->flags & effFlagsProgramChunks) ? 1 : 0,
              (e->flags & effFlagsHasEditor) ? 1 : 0,
              p.latency_samples);
    return ACVST_OK;
}

// ---------------------------------------------------------------------
// 32-bit VST2 bridging — client implementation (see Vst2BridgeClient).
// ---------------------------------------------------------------------

// PE machine of the DLL at `path`: 0x014c = x86, 0x8664 = x64, 0 = unreadable.
static uint16_t pe_machine_of(const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f) return 0;
    uint16_t machine = 0;
    unsigned char mz[2] = {0};
    uint32_t pe_off = 0;
    if (fread(mz, 1, 2, f) == 2 && mz[0] == 'M' && mz[1] == 'Z'
        && fseek(f, 0x3C, SEEK_SET) == 0
        && fread(&pe_off, 4, 1, f) == 1
        && fseek(f, static_cast<long>(pe_off), SEEK_SET) == 0) {
        unsigned char sig[4] = {0};
        if (fread(sig, 1, 4, f) == 4
            && sig[0] == 'P' && sig[1] == 'E' && sig[2] == 0 && sig[3] == 0) {
            fread(&machine, 2, 1, f);
        }
    }
    fclose(f);
    return machine;
}

static bool av2b_get_state(LoadedPlugin& p, std::vector<char>& out) {
    auto* c = p.vst2_bridge.get();
    if (!c || !c->shm) return false;
    std::lock_guard<std::mutex> lk(c->ctrl_mtx);
    c->shm->ctrl_op = AV2B_OP_GET_STATE;
    c->shm->ctrl_len = 0;
    if (c->ctrl_roundtrip(30000) != ACVST_OK) return false;
    out.assign(c->shm->ctrl_buf, c->shm->ctrl_buf + c->shm->ctrl_len);
    return true;
}

static bool av2b_set_state(LoadedPlugin& p, const std::vector<char>& bytes) {
    auto* c = p.vst2_bridge.get();
    if (!c || !c->shm || bytes.size() > AV2B_CTRL_BUF_BYTES) return false;
    std::lock_guard<std::mutex> lk(c->ctrl_mtx);
    std::memcpy(c->shm->ctrl_buf, bytes.data(), bytes.size());
    c->shm->ctrl_len = static_cast<uint32_t>(bytes.size());
    c->shm->ctrl_op = AV2B_OP_SET_STATE;
    return c->ctrl_roundtrip(30000) == ACVST_OK;
}

static bool av2b_get_params(LoadedPlugin& p, std::vector<SavedParameter>& out) {
    auto* c = p.vst2_bridge.get();
    if (!c || !c->shm) return false;
    std::lock_guard<std::mutex> lk(c->ctrl_mtx);
    c->shm->ctrl_op = AV2B_OP_GET_PARAMS;
    c->shm->ctrl_len = 0;
    if (c->ctrl_roundtrip(10000) != ACVST_OK) return false;
    uint32_t n = c->shm->ctrl_len / sizeof(float);
    const float* f = reinterpret_cast<const float*>(c->shm->ctrl_buf);
    out.reserve(out.size() + n);
    for (uint32_t i = 0; i < n; ++i) out.push_back({i, f[i]});
    return true;
}

static bool av2b_set_params(LoadedPlugin& p, const std::vector<SavedParameter>& in) {
    auto* c = p.vst2_bridge.get();
    if (!c || !c->shm || in.empty()) return false;
    // VST2 param ids are dense indices; snapshots are written that way.
    // Send the dense prefix as one array; anything sparse goes per-param.
    bool dense = true;
    for (size_t i = 0; i < in.size(); ++i)
        if (in[i].id != i) { dense = false; break; }
    std::lock_guard<std::mutex> lk(c->ctrl_mtx);
    if (dense && in.size() * sizeof(float) <= AV2B_CTRL_BUF_BYTES) {
        float* f = reinterpret_cast<float*>(c->shm->ctrl_buf);
        for (size_t i = 0; i < in.size(); ++i) f[i] = static_cast<float>(in[i].value);
        c->shm->ctrl_len = static_cast<uint32_t>(in.size() * sizeof(float));
        c->shm->ctrl_op = AV2B_OP_SET_PARAMS;
        return c->ctrl_roundtrip(10000) == ACVST_OK;
    }
    for (const auto& sp : in) {
        c->shm->ctrl_i32[0] = static_cast<int32_t>(sp.id);
        c->shm->ctrl_f64[0] = sp.value;
        c->shm->ctrl_op = AV2B_OP_SET_PARAM;
        if (c->ctrl_roundtrip(2000) != ACVST_OK) return false;
    }
    return true;
}

// Spawn artemis-vst2-x86-host.exe (staged next to this DLL) and drive its
// LOAD op. On success the LoadedPlugin routes everything over IPC.
static int32_t av2b_launch_and_load(LoadedPlugin& p, const std::string& path) {
    auto c = std::make_unique<Vst2BridgeClient>();

    static std::atomic<uint32_t> s_counter{0};
    char token[64];
    std::snprintf(token, sizeof(token), "av2b-%lu-%u",
                  static_cast<unsigned long>(GetCurrentProcessId()),
                  s_counter.fetch_add(1) + 1);
    std::string t(token);

    std::string mapName = "Local\\" + t + AV2B_SUFFIX_SHM;
    c->map = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
                                0, static_cast<DWORD>(sizeof(av2b_shared_t)),
                                mapName.c_str());
    if (!c->map) {
        acvst_log("vst2-x86: CreateFileMapping failed err=%lu", GetLastError());
        return ACVST_OTHER;
    }
    c->shm = static_cast<av2b_shared_t*>(
        MapViewOfFile(c->map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(av2b_shared_t)));
    if (!c->shm) {
        acvst_log("vst2-x86: MapViewOfFile failed err=%lu", GetLastError());
        return ACVST_OTHER;
    }
    std::memset(c->shm, 0, offsetof(av2b_shared_t, ctrl_buf));
    c->shm->magic = AV2B_MAGIC;
    c->shm->protocol = AV2B_PROTOCOL;

    auto make_evt = [&t](const char* suffix) -> HANDLE {
        std::string name = "Local\\" + t + suffix;
        return CreateEventA(nullptr, FALSE, FALSE, name.c_str());
    };
    c->areq = make_evt(AV2B_SUFFIX_AREQ);
    c->aresp = make_evt(AV2B_SUFFIX_ARESP);
    c->creq = make_evt(AV2B_SUFFIX_CREQ);
    c->cresp = make_evt(AV2B_SUFFIX_CRESP);
    if (!c->areq || !c->aresp || !c->creq || !c->cresp) {
        acvst_log("vst2-x86: CreateEvent failed err=%lu", GetLastError());
        return ACVST_OTHER;
    }

    // The helper exe ships next to the module that contains this function.
    // AetherSDR note: the bridge is a STATIC library, so this code lives
    // inside the executable itself (AetherSDR.exe, or aether-vst-smoke.exe
    // for the CLI). GetModuleHandleExW(FROM_ADDRESS) therefore returns the
    // exe's own HMODULE and the helper resolves to
    // <dir of AetherSDR.exe>rtemis-vst2-x86-host.exe -- i.e. it must be
    // staged next to the application binary (see README.md).
    HMODULE self = nullptr;
    GetModuleHandleExW(
        GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS
            | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCWSTR>(&av2b_launch_and_load), &self);
    wchar_t modPath[MAX_PATH] = {0};
    GetModuleFileNameW(self, modPath, MAX_PATH);
    std::wstring exe(modPath);
    size_t slash = exe.find_last_of(L"\\/");
    exe = (slash == std::wstring::npos ? std::wstring() : exe.substr(0, slash + 1))
          + L"artemis-vst2-x86-host.exe";
    if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES) {
        acvst_log("vst2-x86: helper missing: %ls", exe.c_str());
        return ACVST_FILE_NOT_FOUND;
    }

    std::wstring logArg;
    {
        std::lock_guard<std::mutex> lk(g_log_mtx);
        if (!g_log_path.empty())
            logArg = L" \"" + utf8_to_wide(g_log_path) + L"\"";
    }
    std::wstring cmd = L"\"" + exe + L"\" " + utf8_to_wide(t) + L" "
        + std::to_wstring(GetCurrentProcessId()) + logArg;
    std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
    cmdBuf.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), cmdBuf.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        acvst_log("vst2-x86: CreateProcess failed err=%lu", GetLastError());
        return ACVST_OTHER;
    }
    CloseHandle(pi.hThread);
    c->process = pi.hProcess;

    int32_t st;
    {
        std::lock_guard<std::mutex> lk(c->ctrl_mtx);
        size_t len = path.size() < AV2B_CTRL_BUF_BYTES ? path.size() : AV2B_CTRL_BUF_BYTES;
        std::memcpy(c->shm->ctrl_buf, path.data(), len);
        c->shm->ctrl_len = static_cast<uint32_t>(len);
        c->shm->ctrl_i32[0] = p.channels;
        c->shm->ctrl_i32[1] = p.sample_rate;
        c->shm->ctrl_i32[2] = p.block_size;
        c->shm->ctrl_op = AV2B_OP_LOAD;
        st = c->ctrl_roundtrip(30000);
    }
    if (st != ACVST_OK) {
        acvst_log("vst2-x86: LOAD failed status=%d for %s", st, path.c_str());
        TerminateProcess(c->process, 1);
        return st;
    }

    p.latency_samples = c->shm->ctrl_i32[0];
    // The helper owns all channel mapping; the x64 side forwards the host
    // view untouched.
    p.plugin_channels = p.channels;
    p.is_vst2_bridged = true;
    p.vst2_bridge = std::move(c);
    acvst_log("vst2-x86: bridged load OK %s latency=%d params=%d flags=0x%x",
              path.c_str(), p.latency_samples,
              p.vst2_bridge->shm->ctrl_i32[1], p.vst2_bridge->shm->ctrl_i32[2]);
    return ACVST_OK;
}

// Defined below; closing the editor window tears the view down but keeps
// the plug-in loaded (the UI thread stays alive for a later re-open).
static void editor_close_on_ui(LoadedPlugin& p);
static void save_editor_pos(LoadedPlugin& p);

static LRESULT CALLBACK artemis_editor_wndproc(HWND h, UINT msg, WPARAM w, LPARAM l) {
    if (msg == WM_CLOSE) {
        auto* p = reinterpret_cast<LoadedPlugin*>(GetWindowLongPtrW(h, GWLP_USERDATA));
        if (p) editor_close_on_ui(*p); // view->removed() + DestroyWindow
        else   DestroyWindow(h);
        return 0;
    }
    if (msg == WM_EXITSIZEMOVE) {
        // Persist the position the moment the operator finishes dragging,
        // so even a later crash can't lose where the window lives.
        auto* p = reinterpret_cast<LoadedPlugin*>(GetWindowLongPtrW(h, GWLP_USERDATA));
        if (p) save_editor_pos(*p);
        return 0;
    }
    if (msg == WM_TIMER && w == kVst2EditIdleTimerId) {
        auto* p = reinterpret_cast<LoadedPlugin*>(GetWindowLongPtrW(h, GWLP_USERDATA));
        if (p && p->is_vst2 && p->vst2)
            p->vst2->dispatcher(p->vst2, effEditIdle, 0, 0, nullptr, 0);
        return 0;
    }
    if (msg == WM_ERASEBKGND) return 1; // plug-in paints its own background
    return DefWindowProcW(h, msg, w, l);
}

static void register_editor_wndclass() {
    static std::once_flag once;
    std::call_once(once, [] {
        WNDCLASSEXW wc{};
        wc.cbSize        = sizeof(wc);
        wc.style         = CS_DBLCLKS;
        wc.lpfnWndProc   = artemis_editor_wndproc;
        wc.hInstance     = GetModuleHandleW(nullptr);
        wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = nullptr;
        wc.lpszClassName = kArtemisEditorWndClass;
        RegisterClassExW(&wc);
    });
}

// Wire a freshly-created SEPARATE edit controller to its component:
// open the bidirectional connection-point message channel and push the
// component's current state into the controller. Both are required by
// many plug-ins before they will create their editor view (TDR Nova
// among them — without this, createView() returns null). For a
// single-component effect (controller == component) neither step
// applies, so this is only called on the two-object path.
static void connect_and_sync(LoadedPlugin& p) {
    using namespace Steinberg;
    FUnknownPtr<vst::IConnectionPoint> ccp(p.component);
    FUnknownPtr<vst::IConnectionPoint> ecp(p.controller);
    if (ccp && ecp) {
        ccp->connect(ecp);
        ecp->connect(ccp);
        ZED_LOG("connected component<->controller");
    } else {
        ZED_LOG("connection points missing (component=%d controller=%d)",
                ccp ? 1 : 0, ecp ? 1 : 0);
    }

    MemoryStream stream;
    if (p.component->getState(&stream) == kResultOk) {
        stream.seek(0, IBStream::kIBSeekSet, nullptr);
        tresult sr = p.controller->setComponentState(&stream);
        ZED_LOG("setComponentState res=%d", static_cast<int>(sr));
    } else {
        ZED_LOG("component getState failed");
    }
}

// Lazily create (or adopt) the edit controller. Prefer a dedicated
// controller class (the common 2-object plug-in design); fall back to a
// single-component effect where the component itself is the controller.
static bool ensure_controller(LoadedPlugin& p) {
    using namespace Steinberg;
    if (p.controller) return true;

    TUID cid;
    tresult cidRes = p.component->getControllerClassId(cid);
    ZED_LOG("getControllerClassId res=%d", static_cast<int>(cidRes));
    if (cidRes == kResultOk) {
        auto& factory = p.module->getFactory();
        auto ctrl = factory.createInstance<vst::IEditController>(VST3::UID::fromTUID(cid));
        ZED_LOG("createInstance(controller) -> %p", static_cast<void*>(ctrl.get()));
        if (ctrl) {
            tresult initRes = ctrl->initialize(&GlobalHost::instance());
            ZED_LOG("controller->initialize res=%d", static_cast<int>(initRes));
            if (initRes == kResultOk) {
                p.controller = ctrl;
                p.controller_is_separate = true;
                connect_and_sync(p);
                apply_pending_controller_state(p);
                return true;
            }
        }
    }

    // Single-component effect: the component implements IEditController.
    vst::IEditController* raw = nullptr;
    tresult qiRes = p.component->queryInterface(vst::IEditController::iid,
            reinterpret_cast<void**>(&raw));
    ZED_LOG("component QI IEditController res=%d raw=%p", static_cast<int>(qiRes), static_cast<void*>(raw));
    if (qiRes == kResultOk && raw) {
        p.controller = owned(raw);
        p.controller_is_separate = false;
        apply_pending_controller_state(p);
        return true;
    }
    return false;
}

// ---- Editor window position memory + raise-above-host ----------------
// The editor position persists per plug-in in a tiny sidecar next to the
// plug-in's state file, so a re-opened editor (same session or after an
// app restart) lands where the operator left it.

static std::string editor_pos_sidecar_path(const LoadedPlugin& p) {
    return p.state_path.empty() ? std::string() : p.state_path + ".editorpos";
}

static void load_editor_pos(LoadedPlugin& p) {
    if (p.has_saved_editor_pos) return;
    std::string path = editor_pos_sidecar_path(p);
    if (path.empty()) return;
    if (FILE* f = fopen(path.c_str(), "rb")) {
        int x = 0;
        int y = 0;
        if (std::fscanf(f, "%d %d", &x, &y) == 2) {
            p.editor_pos_x = x;
            p.editor_pos_y = y;
            p.has_saved_editor_pos = true;
        }
        fclose(f);
    }
}

static void save_editor_pos(LoadedPlugin& p) {
    if (!p.editor_hwnd) return;
    RECT r{};
    if (!GetWindowRect(p.editor_hwnd, &r)) return;
    p.editor_pos_x = r.left;
    p.editor_pos_y = r.top;
    p.has_saved_editor_pos = true;
    std::string path = editor_pos_sidecar_path(p);
    if (path.empty()) return;
    if (FILE* f = fopen(path.c_str(), "wb")) {
        std::fprintf(f, "%d %d", r.left, r.top);
        fclose(f);
    }
}

// Remembered position for a new editor window, validated against the
// CURRENT monitor layout (a stale position on an unplugged monitor falls
// back to CW_USEDEFAULT instead of opening off-screen).
static void resolve_editor_pos(LoadedPlugin& p, int w, int h, int* out_x, int* out_y) {
    *out_x = CW_USEDEFAULT;
    *out_y = CW_USEDEFAULT;
    load_editor_pos(p);
    if (!p.has_saved_editor_pos) {
        acvst_log("editor-pos: no saved position (sidecar=%s)",
                  editor_pos_sidecar_path(p).empty() ? "(no state path)" : editor_pos_sidecar_path(p).c_str());
        return;
    }
    RECT probe{p.editor_pos_x, p.editor_pos_y,
               p.editor_pos_x + std::max(100, w), p.editor_pos_y + std::max(100, h)};
    if (MonitorFromRect(&probe, MONITOR_DEFAULTTONULL) == nullptr) {
        acvst_log("editor-pos: saved %d,%d is off-screen, using default",
                  p.editor_pos_x, p.editor_pos_y);
        return;
    }
    *out_x = p.editor_pos_x;
    *out_y = p.editor_pos_y;
    acvst_log("editor-pos: restoring %d,%d", p.editor_pos_x, p.editor_pos_y);
}

// Bring an editor window in front of the host UI and give it focus.
// Editors are created from this background UI thread, so without this the
// window opens BEHIND the already-focused host main window.
static void raise_editor_window(HWND hwnd) {
    if (!hwnd) return;
    if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
    SetWindowPos(hwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    SetForegroundWindow(hwnd);
}

// Auto-save the plug-in state to the last-known state path. Safety net so
// closing the editor or unloading persists the operator's GUI changes even
// if the managed host never issues an explicit save (e.g. a shutdown path
// that faults before reaching SaveState). UI thread only.
static void autosave_state_on_ui(LoadedPlugin& p) {
    bool has_plugin = p.is_vst2 ? (p.vst2 != nullptr) : (p.component != nullptr);
    if (p.state_path.empty() || !has_plugin) return;
    acvst_log("auto-save -> %s", p.state_path.c_str());
    save_component_state_to_file(p, p.state_path.c_str());
}

// Close the editor window (if open) and detach the view. Runs on the UI
// thread — from the window's WM_CLOSE, the CLOSE command, or final
// teardown. Idempotent. The plug-in stays loaded so the editor can be
// reopened. State is auto-saved first (while controller + view are still
// live) so GUI edits survive even without a host-driven save.
static void editor_close_on_ui(LoadedPlugin& p) {
    if (!p.editor_open_flag.load() && !p.editor_hwnd && !p.view) return;
    save_editor_pos(p); // remember where the operator left the window
    autosave_state_on_ui(p);
    if (p.is_vst2) {
        if (p.editor_hwnd) KillTimer(p.editor_hwnd, kVst2EditIdleTimerId);
        if (p.vst2 && p.editor_open_flag.load())
            p.vst2->dispatcher(p.vst2, effEditClose, 0, 0, nullptr, 0);
    }
    if (p.view) {
        p.view->setFrame(nullptr);
        p.view->removed();
        p.view = nullptr;
    }
    p.plug_frame.hwnd = nullptr;
    if (p.editor_hwnd) {
        HWND h = p.editor_hwnd;
        p.editor_hwnd = nullptr;
        DestroyWindow(h);
    }
    p.editor_open_flag.store(false);
    ZED_LOG("editor closed");
}

// VST2 editor: plain effEditGetRect/effEditOpen into our window plus a
// 30 ms effEditIdle timer. Same window class + WM_CLOSE flow as VST3.
static int editor_open_vst2_on_ui(LoadedPlugin& p) {
    AEffect* e = p.vst2;
    if (!e) return 0;
    if (!(e->flags & effFlagsHasEditor)) {
        ZED_LOG("vst2 plug-in has no editor");
        return 0;
    }

    ERect* rect = nullptr;
    e->dispatcher(e, effEditGetRect, 0, 0, &rect, 0);
    int w = (rect && rect->right > rect->left) ? rect->right - rect->left : 640;
    int h = (rect && rect->bottom > rect->top) ? rect->bottom - rect->top : 480;

    register_editor_wndclass();
    DWORD style = WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN | WS_CLIPSIBLINGS;
    DWORD exStyle = WS_EX_APPWINDOW;
    RECT wr{0, 0, w, h};
    AdjustWindowRectEx(&wr, style, FALSE, exStyle);

    int px = 0;
    int py = 0;
    resolve_editor_pos(p, wr.right - wr.left, wr.bottom - wr.top, &px, &py);

    std::wstring title = utf8_to_wide(p.editor_title.empty() ? std::string("VST2 Plug-in")
                                                             : p.editor_title);
    // Owned top-level window — see the VST3 path.
    HWND hwnd = CreateWindowExW(
        exStyle, kArtemisEditorWndClass, title.c_str(), style,
        px, py, wr.right - wr.left, wr.bottom - wr.top,
        p.editor_owner, nullptr, GetModuleHandleW(nullptr), nullptr);
    ZED_LOG("vst2 CreateWindowExW %dx%d at %d,%d owner=%p -> hwnd=%p err=%lu",
            w, h, px, py, static_cast<void*>(p.editor_owner),
            static_cast<void*>(hwnd), GetLastError());
    if (!hwnd) return 0;
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&p));
    p.editor_hwnd = hwnd;

    e->dispatcher(e, effEditOpen, 0, 0, hwnd, 0);

    // Some plug-ins finalize their size during effEditOpen.
    rect = nullptr;
    e->dispatcher(e, effEditGetRect, 0, 0, &rect, 0);
    if (rect && rect->right > rect->left && rect->bottom > rect->top
        && (rect->right - rect->left != w || rect->bottom - rect->top != h)) {
        RECT rr{0, 0, rect->right - rect->left, rect->bottom - rect->top};
        AdjustWindowRectEx(&rr, style, FALSE, exStyle);
        SetWindowPos(hwnd, nullptr, 0, 0, rr.right - rr.left, rr.bottom - rr.top,
                     SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    }

    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);
    raise_editor_window(hwnd);
    SetTimer(hwnd, kVst2EditIdleTimerId, 30, nullptr);
    p.editor_open_flag.store(true);
    ZED_LOG("vst2 editor shown hwnd=%p", static_cast<void*>(hwnd));
    return 1;
}

// Create the plug-in's editor window + attach its view. Runs on the UI
// thread (same thread that loaded the plug-in — that single affinity is
// what lets VSTGUI/JUCE editors complete attached() without deadlocking).
// Returns 1 on success (window shown), 0 on failure.
static int editor_open_on_ui(LoadedPlugin& p) {
    using namespace Steinberg;
    if (p.editor_open_flag.load()) {
        // Re-open of a live editor = "bring it to me" (it may be buried
        // behind the host window or minimized).
        raise_editor_window(p.editor_hwnd);
        return 1;
    }
    if (p.is_vst2) return editor_open_vst2_on_ui(p);
    if (!ensure_controller(p)) { ZED_LOG("ensure_controller FAILED"); return 0; }
    p.component_handler.owner = &p;
    p.controller->setComponentHandler(&p.component_handler);

    IPlugView* rawView = p.controller->createView(vst::ViewType::kEditor);
    ZED_LOG("createView(editor) -> %p", static_cast<void*>(rawView));
    if (!rawView) return 0;
    p.view = owned(rawView);

    if (p.view->isPlatformTypeSupported(kPlatformTypeHWND) != kResultTrue) {
        p.view = nullptr;
        return 0;
    }

    ViewRect rect{};
    p.view->getSize(&rect);
    int w = rect.getWidth()  > 0 ? rect.getWidth()  : 800;
    int h = rect.getHeight() > 0 ? rect.getHeight() : 600;

    register_editor_wndclass();
    DWORD style = WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN | WS_CLIPSIBLINGS;
    if (p.view->canResize() == kResultTrue) style |= WS_SIZEBOX | WS_MAXIMIZEBOX;
    DWORD exStyle = WS_EX_APPWINDOW;
    RECT wr{0, 0, w, h};
    AdjustWindowRectEx(&wr, style, FALSE, exStyle);

    int px = 0;
    int py = 0;
    resolve_editor_pos(p, wr.right - wr.left, wr.bottom - wr.top, &px, &py);

    std::wstring title = utf8_to_wide(p.editor_title.empty() ? std::string("VST3 Plug-in")
                                                             : p.editor_title);
    // p.editor_owner as hWndParent makes this an OWNED top-level window:
    // it can never fall behind the host main window.
    HWND hwnd = CreateWindowExW(
        exStyle, kArtemisEditorWndClass, title.c_str(), style,
        px, py, wr.right - wr.left, wr.bottom - wr.top,
        p.editor_owner, nullptr, GetModuleHandleW(nullptr), nullptr);
    ZED_LOG("CreateWindowExW %dx%d at %d,%d owner=%p -> hwnd=%p err=%lu",
            w, h, px, py, static_cast<void*>(p.editor_owner),
            static_cast<void*>(hwnd), GetLastError());
    if (!hwnd) { p.view->setFrame(nullptr); p.view = nullptr; return 0; }
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&p));

    p.editor_hwnd     = hwnd;
    p.plug_frame.hwnd = hwnd;
    p.view->setFrame(&p.plug_frame);

    tresult att = p.view->attached(hwnd, kPlatformTypeHWND);
    ZED_LOG("attached res=%d", static_cast<int>(att));
    if (att != kResultOk) {
        p.view->setFrame(nullptr);
        DestroyWindow(hwnd);
        p.editor_hwnd = nullptr;
        p.plug_frame.hwnd = nullptr;
        p.view = nullptr;
        return 0;
    }

    // The plug-in may have requested a different size during attached().
    ViewRect cur{};
    if (p.view->getSize(&cur) == kResultOk &&
        cur.getWidth() > 0 && cur.getHeight() > 0 &&
        (cur.getWidth() != w || cur.getHeight() != h)) {
        RECT rr{0, 0, cur.getWidth(), cur.getHeight()};
        AdjustWindowRectEx(&rr, style, FALSE, exStyle);
        SetWindowPos(hwnd, nullptr, 0, 0, rr.right - rr.left, rr.bottom - rr.top,
                     SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    }

    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);
    raise_editor_window(hwnd);
    ZED_LOG("editor shown hwnd=%p", static_cast<void*>(hwnd));
    p.editor_open_flag.store(true);
    return 1;
}

// ---- Coordinator: a message-only window the control thread posts
//      commands to, so they execute on the plug-in's UI thread. ----

enum {
    WM_ACVST_OPEN_EDITOR  = WM_APP + 1,
    WM_ACVST_CLOSE_EDITOR = WM_APP + 2,
    WM_ACVST_UNLOAD       = WM_APP + 3,
    WM_ACVST_LOAD_STATE   = WM_APP + 4,
    WM_ACVST_SAVE_STATE   = WM_APP + 5,
    WM_ACVST_PARAM_COUNT  = WM_APP + 6, // lParam = int32_t* out_count
    WM_ACVST_PARAM_INFO   = WM_APP + 7, // wParam = index, lParam = acvst_param_info_t*
    WM_ACVST_LOAD_PLUGIN  = WM_APP + 8, // lParam = LoadedPlugin*
    WM_ACVST_SET_PARAM    = WM_APP + 9, // lParam = UiParameterEdit*
};

struct UiParameterEdit {
    uint32_t id;
    double value;
};

// Parameter metadata query — UI thread (creates the controller on first
// use, same as editor open). Diagnostics/smoke-test surface.
static int32_t param_info_on_ui(LoadedPlugin& p, int32_t index, acvst_param_info_t* out) {
    if (!out) return ACVST_INVALID_ARGUMENTS;
    if (p.is_vst2) {
        AEffect* e = p.vst2;
        if (!e || index < 0 || index >= e->numParams) return ACVST_INVALID_ARGUMENTS;
        out->id = static_cast<uint32_t>(index); // VST2 params are index-addressed
        out->flags = e->dispatcher(e, effCanBeAutomated, index, 0, nullptr, 0) ? 1 : 0;
        out->current_normalized = e->getParameter(e, index);
        out->default_normalized = out->current_normalized; // VST2 has no default query
        char name[80] = {0};
        e->dispatcher(e, effGetParamName, index, 0, name, 0);
        std::snprintf(out->title, sizeof out->title, "%s", name);
        return ACVST_OK;
    }
    if (!ensure_controller(p)) return ACVST_OTHER;
    Steinberg::Vst::ParameterInfo info{};
    if (p.controller->getParameterInfo(index, info) != Steinberg::kResultOk)
        return ACVST_INVALID_ARGUMENTS;
    out->id = static_cast<uint32_t>(info.id);
    out->flags = static_cast<int32_t>(info.flags);
    out->default_normalized = info.defaultNormalizedValue;
    out->current_normalized = p.controller->getParamNormalized(info.id);
    out->title[0] = '\0';
    WideCharToMultiByte(CP_UTF8, 0,
                        reinterpret_cast<const wchar_t*>(info.title), -1,
                        out->title, static_cast<int>(sizeof out->title) - 1, nullptr, nullptr);
    out->title[sizeof out->title - 1] = '\0';
    return ACVST_OK;
}

static const wchar_t* kAcvstCoordWndClass = L"ArtemisClearVstCoordinator";

static LRESULT CALLBACK acvst_coord_wndproc(HWND h, UINT msg, WPARAM w, LPARAM l) {
    auto* p = reinterpret_cast<LoadedPlugin*>(GetWindowLongPtrW(h, GWLP_USERDATA));
    switch (msg) {
        case WM_ACVST_OPEN_EDITOR:  return p ? editor_open_on_ui(*p) : 0;
        case WM_ACVST_CLOSE_EDITOR: if (p) editor_close_on_ui(*p); return 0;
        case WM_ACVST_LOAD_STATE:
            return p ? load_component_state_from_file(*p, reinterpret_cast<const char*>(l)) : ACVST_INVALID_HANDLE;
        case WM_ACVST_SAVE_STATE:
            return p ? save_component_state_to_file(*p, reinterpret_cast<const char*>(l)) : ACVST_INVALID_HANDLE;
        case WM_ACVST_PARAM_COUNT: {
            if (!p) return ACVST_INVALID_HANDLE;
            auto* out = reinterpret_cast<int32_t*>(l);
            if (!out) return ACVST_INVALID_ARGUMENTS;
            if (p->is_vst2) {
                *out = p->vst2 ? p->vst2->numParams : 0;
                return ACVST_OK;
            }
            if (!ensure_controller(*p)) return ACVST_OTHER;
            *out = p->controller->getParameterCount();
            return ACVST_OK;
        }
        case WM_ACVST_PARAM_INFO:
            return p ? param_info_on_ui(*p, static_cast<int32_t>(w),
                                        reinterpret_cast<acvst_param_info_t*>(l))
                     : ACVST_INVALID_HANDLE;
        case WM_ACVST_SET_PARAM: {
            auto* edit = reinterpret_cast<UiParameterEdit*>(l);
            if (!p || !edit) return ACVST_INVALID_ARGUMENTS;
            if (p->is_vst2) return ACVST_OK;
            if (!ensure_controller(*p)) return ACVST_OTHER;
            return p->controller->setParamNormalized(
                       static_cast<vst::ParamID>(edit->id), edit->value) == Steinberg::kResultOk
                ? ACVST_OK : ACVST_OTHER;
        }
        case WM_ACVST_UNLOAD:
            if (p) {
                bool editor_was_open = p->editor_open_flag.load();
                editor_close_on_ui(*p); // auto-saves state if the editor was open
                // Only instances that ever hosted a controller/GUI edits
                // auto-save on unload: a stale never-edited runtime (e.g. a
                // superseded background load) must not clobber the state file
                // the live edited instance just saved.
                if (!editor_was_open
                    && (p->controller || p->perform_edit_count.load(std::memory_order_relaxed) > 0))
                    autosave_state_on_ui(*p);
                teardown(*p);
                p->coordinator_hwnd = nullptr;
                p->ui_exited.store(true);
            }
            DestroyWindow(h);
            return 0;
        default: return DefWindowProcW(h, msg, w, l);
    }
}

static void register_coord_wndclass() {
    static std::once_flag once;
    std::call_once(once, [] {
        WNDCLASSEXW wc{};
        wc.cbSize        = sizeof(wc);
        wc.lpfnWndProc   = acvst_coord_wndproc;
        wc.hInstance     = GetModuleHandleW(nullptr);
        wc.lpszClassName = kAcvstCoordWndClass;
        RegisterClassExW(&wc);
    });
}

static HWND create_plugin_coordinator(LoadedPlugin* p) {
    HWND coord = CreateWindowExW(0, kAcvstCoordWndClass, L"", 0,
                                 0, 0, 0, 0, HWND_MESSAGE, nullptr,
                                 GetModuleHandleW(nullptr), nullptr);
    if (coord)
        SetWindowLongPtrW(coord, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(p));
    return coord;
}

static const wchar_t* kAcvstGlobalWndClass = L"ArtemisClearVstGlobalUi";
static HWND g_acvst_global_hwnd = nullptr;
static HANDLE g_acvst_global_ready = nullptr;

static LRESULT CALLBACK acvst_global_wndproc(HWND h, UINT msg, WPARAM w, LPARAM l) {
    if (msg == WM_ACVST_LOAD_PLUGIN) {
        auto* p = reinterpret_cast<LoadedPlugin*>(l);
        if (!p) return ACVST_INVALID_ARGUMENTS;
        int st = p->is_vst2 ? do_load_vst2(*p, p->load_path)
                            : do_load(*p, p->load_path);
        if (st == ACVST_OK) {
            p->coordinator_hwnd = create_plugin_coordinator(p);
            if (!p->coordinator_hwnd) {
                teardown(*p);
                st = ACVST_OTHER;
            }
        }
        p->load_status.store(st);
        if (st == ACVST_OK) {
            ZED_LOG("loaded %s hostCh=%d pluginCh=%d rate=%d maxBlock=%d latency=%d coordinator=%p",
                    p->load_path.c_str(), p->channels, p->plugin_channels, p->sample_rate,
                    p->block_size, p->latency_samples,
                    static_cast<void*>(p->coordinator_hwnd));
        } else {
            ZED_LOG("load failed status=%d", st);
        }
        return st;
    }
    return DefWindowProcW(h, msg, w, l);
}

// JUCE has one process-wide MessageManager. Hosting each plug-in instance on
// a separate STA makes a duplicate RX2 editor hang in IPlugView::attached().
// A shared STA also preserves each component/controller/editor's affinity.
static void global_ui_thread_main() {
    OleInitialize(nullptr); // STA + OLE (VSTGUI registers OLE drag/drop)
    register_coord_wndclass();
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = acvst_global_wndproc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kAcvstGlobalWndClass;
    RegisterClassExW(&wc);
    g_acvst_global_hwnd = CreateWindowExW(
        0, kAcvstGlobalWndClass, L"", 0, 0, 0, 0, 0, HWND_MESSAGE,
        nullptr, GetModuleHandleW(nullptr), nullptr);
    SetEvent(g_acvst_global_ready);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    OleUninitialize();
}

static bool ensure_global_ui_thread() {
    static std::once_flag once;
    std::call_once(once, [] {
        g_acvst_global_ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!g_acvst_global_ready) return;
        try {
            std::thread(global_ui_thread_main).detach();
            WaitForSingleObject(g_acvst_global_ready, INFINITE);
        } catch (...) {
            g_acvst_global_hwnd = nullptr;
        }
    });
    return g_acvst_global_hwnd != nullptr;
}

static int load_on_global_ui_thread(LoadedPlugin* p) {
    if (!ensure_global_ui_thread()) return ACVST_OTHER;
    // The RX and TX loaders share this STA. A slow initialize in either
    // chain must not cancel the other's queued load as "hung". In addition,
    // p is borrowed: returning on timeout could free it while the UI thread
    // is still constructing the plug-in. Loads already run off the GUI and
    // audio threads, just like the synchronous state-restore command.
    return static_cast<int>(SendMessageW(
        g_acvst_global_hwnd, WM_ACVST_LOAD_PLUGIN, 0,
        reinterpret_cast<LPARAM>(p)));
}
#endif // _WIN32

#if defined(__linux__)
// ---------------------------------------------------------------------
// Editor (plug-in GUI) host support — Linux / X11. The plug-in's editor view
// embeds in an X11 window we own, driven by ArtemisLinuxFrame's IRunLoop. The
// controller, view, window and run loop all live on a dedicated per-plugin
// editor thread (lazily spawned on first open), so none of it ever touches the
// realtime audio thread; audio still calls the processor directly.
// ---------------------------------------------------------------------

#define ZEDL_LOG(...) do { std::fprintf(stderr, "[acvst-editor:linux] " __VA_ARGS__); std::fprintf(stderr, "\n"); std::fflush(stderr); } while (0)

// Connect component<->controller + push component state into the controller.
// Parity with the Windows path; many plug-ins need this before createView()
// succeeds. Only used on the separate-controller (2-object) path.
static void linux_connect_and_sync(LoadedPlugin& p) {
    using namespace Steinberg;
    FUnknownPtr<vst::IConnectionPoint> ccp(p.component);
    FUnknownPtr<vst::IConnectionPoint> ecp(p.controller);
    if (ccp && ecp) { ccp->connect(ecp); ecp->connect(ccp); }
    MemoryStream stream;
    if (p.component->getState(&stream) == kResultOk) {
        stream.seek(0, IBStream::kIBSeekSet, nullptr);
        p.controller->setComponentState(&stream);
    }
}

// Lazily create (or adopt) the edit controller — prefer the dedicated
// controller class, fall back to a single-component effect.
static bool linux_ensure_controller(LoadedPlugin& p) {
    using namespace Steinberg;
    if (p.controller) return true;
    TUID cid;
    if (p.component->getControllerClassId(cid) == kResultOk) {
        auto& factory = p.module->getFactory();
        auto ctrl = factory.createInstance<vst::IEditController>(VST3::UID::fromTUID(cid));
        if (ctrl && ctrl->initialize(&GlobalHost::instance()) == kResultOk) {
            p.controller = ctrl;
            p.controller_is_separate = true;
            linux_connect_and_sync(p);
            apply_pending_controller_state(p);
            return true;
        }
    }
    vst::IEditController* raw = nullptr;
    if (p.component->queryInterface(vst::IEditController::iid, reinterpret_cast<void**>(&raw)) == kResultOk && raw) {
        p.controller = owned(raw);
        p.controller_is_separate = false;
        apply_pending_controller_state(p);
        return true;
    }
    return false;
}

static void editor_close_on_thread(LoadedPlugin& p) {
    if (!p.editor_open_flag.load() && !p.x_window && !p.view) return;
    if (p.view) { p.view->setFrame(nullptr); p.view->removed(); p.view = nullptr; }
    p.linux_frame.handlers.clear();
    p.linux_frame.timers.clear();
    p.linux_frame.window = 0;
    if (p.x_window && p.x_display) { XDestroyWindow(p.x_display, p.x_window); XFlush(p.x_display); }
    p.x_window = 0;
    p.editor_open_flag.store(false);
    ZEDL_LOG("editor closed");
}

static int editor_open_on_thread(LoadedPlugin& p) {
    using namespace Steinberg;
    if (p.editor_open_flag.load()) return 1;
    if (!linux_ensure_controller(p)) { ZEDL_LOG("ensure_controller FAILED"); return 0; }
    p.component_handler.owner = &p;
    p.controller->setComponentHandler(&p.component_handler);

    IPlugView* raw = p.controller->createView(vst::ViewType::kEditor);
    if (!raw) { ZEDL_LOG("createView returned null"); return 0; }
    p.view = owned(raw);
    if (p.view->isPlatformTypeSupported(kPlatformTypeX11EmbedWindowID) != kResultTrue) {
        ZEDL_LOG("plug-in does not support X11 embedding");
        p.view = nullptr;
        return 0;
    }

    ViewRect rect{};
    p.view->getSize(&rect);
    int w = rect.getWidth()  > 0 ? rect.getWidth()  : 800;
    int h = rect.getHeight() > 0 ? rect.getHeight() : 600;

    int screen = DefaultScreen(p.x_display);
    Window root = RootWindow(p.x_display, screen);
    p.x_window = XCreateSimpleWindow(p.x_display, root, 0, 0,
                                     static_cast<unsigned>(w), static_cast<unsigned>(h), 0,
                                     BlackPixel(p.x_display, screen), BlackPixel(p.x_display, screen));
    if (!p.x_window) { p.view = nullptr; return 0; }
    if (!p.editor_title.empty()) XStoreName(p.x_display, p.x_window, p.editor_title.c_str());
    p.wm_delete = XInternAtom(p.x_display, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(p.x_display, p.x_window, &p.wm_delete, 1);
    XSelectInput(p.x_display, p.x_window, StructureNotifyMask);

    p.linux_frame.display = p.x_display;
    p.linux_frame.window  = p.x_window;
    p.view->setFrame(&p.linux_frame);

    XMapWindow(p.x_display, p.x_window);
    XFlush(p.x_display);

    tresult att = p.view->attached(reinterpret_cast<void*>(static_cast<uintptr_t>(p.x_window)),
                                   kPlatformTypeX11EmbedWindowID);
    ZEDL_LOG("attached res=%d win=%lu %dx%d", static_cast<int>(att), static_cast<unsigned long>(p.x_window), w, h);
    if (att != kResultOk) {
        p.view->setFrame(nullptr);
        XDestroyWindow(p.x_display, p.x_window);
        p.x_window = 0; p.linux_frame.window = 0;
        p.view = nullptr;
        return 0;
    }

    // The plug-in may have resized itself during attached().
    ViewRect cur{};
    if (p.view->getSize(&cur) == kResultOk && cur.getWidth() > 0 && cur.getHeight() > 0)
        XResizeWindow(p.x_display, p.x_window,
                      static_cast<unsigned>(cur.getWidth()), static_cast<unsigned>(cur.getHeight()));
    XFlush(p.x_display);
    p.editor_open_flag.store(true);
    ZEDL_LOG("editor shown");
    return 1;
}

static void editor_teardown_on_thread(LoadedPlugin& p) {
    editor_close_on_thread(p);
    if (p.controller && p.controller_is_separate) {
        p.controller->setComponentHandler(nullptr);
        p.controller->terminate();
    }
    p.controller = nullptr;
}

// The persistent per-plugin editor thread: owns the X11 connection, services
// open/close/unload commands, and pumps X events + the plug-in's registered
// run-loop fds and timers.
static void editor_thread_main(LoadedPlugin* p) {
    p->x_display = XOpenDisplay(nullptr);
    if (!p->x_display) {
        ZEDL_LOG("XOpenDisplay failed (no DISPLAY?) — editor unavailable");
        std::lock_guard<std::mutex> lk(p->editor_cmd_mtx);
        p->editor_cmd_done = true;
        p->editor_cmd_result = 0;
        p->editor_cmd_cv.notify_all();
        p->editor_thread_running.store(false);
        return;
    }
    int xfd = ConnectionNumber(p->x_display);

    for (;;) {
        int cmd = 0;
        { std::lock_guard<std::mutex> lk(p->editor_cmd_mtx); cmd = p->editor_cmd; p->editor_cmd = 0; }
        if (cmd == 3) break; // unload
        if (cmd == 1) {
            int r = editor_open_on_thread(*p);
            std::lock_guard<std::mutex> lk(p->editor_cmd_mtx);
            p->editor_cmd_result = r; p->editor_cmd_done = true; p->editor_cmd_cv.notify_all();
        } else if (cmd == 2) {
            editor_close_on_thread(*p);
            std::lock_guard<std::mutex> lk(p->editor_cmd_mtx);
            p->editor_cmd_result = 1; p->editor_cmd_done = true; p->editor_cmd_cv.notify_all();
        }

        std::vector<struct pollfd> pfds;
        pfds.push_back({p->cmd_pipe[0], POLLIN, 0});
        pfds.push_back({xfd, POLLIN, 0});
        for (auto& eh : p->linux_frame.handlers) pfds.push_back({eh.fd, POLLIN, 0});

        int timeout = 1000;
        uint64_t nowms = ArtemisLinuxFrame::now_ms();
        for (auto& t : p->linux_frame.timers) {
            long d = static_cast<long>(t.nextMs - nowms);
            if (d < 0) d = 0;
            if (d < timeout) timeout = static_cast<int>(d);
        }

        poll(pfds.data(), static_cast<nfds_t>(pfds.size()), timeout);

        if (pfds[0].revents & POLLIN) {
            char b[64];
            while (read(p->cmd_pipe[0], b, sizeof b) > 0) { }
            continue; // re-read the command at the loop top
        }

        while (XPending(p->x_display)) {
            XEvent ev; XNextEvent(p->x_display, &ev);
            if (ev.type == ClientMessage &&
                static_cast<Atom>(ev.xclient.data.l[0]) == p->wm_delete) {
                editor_close_on_thread(*p);
            }
        }
        for (size_t i = 2; i < pfds.size(); ++i) {
            if (pfds[i].revents & POLLIN) {
                int fd = pfds[i].fd;
                for (auto& eh : p->linux_frame.handlers)
                    if (eh.fd == fd) { eh.h->onFDIsSet(fd); break; }
            }
        }
        nowms = ArtemisLinuxFrame::now_ms();
        for (auto& t : p->linux_frame.timers)
            if (static_cast<long>(t.nextMs - nowms) <= 0) { t.h->onTimer(); t.nextMs = nowms + t.intervalMs; }
    }

    editor_teardown_on_thread(*p);
    if (p->x_display) { XCloseDisplay(p->x_display); p->x_display = nullptr; }
    p->editor_thread_running.store(false);
}

// Post a command to the editor thread and (except for unload) wait for it. Spawns
// the thread on the first 'open'. Returns the command result (open: 1 shown / 0
// failed). Control thread only.
static int post_editor_cmd(LoadedPlugin& p, int cmd, int timeoutMs) {
    if (!p.editor_thread_running.load()) {
        if (cmd != 1) return 0; // only 'open' starts the thread
        if (pipe(p.cmd_pipe) != 0) return 0;
        p.editor_thread_running.store(true);
        try { p.editor_thread = std::thread(editor_thread_main, &p); }
        catch (...) {
            p.editor_thread_running.store(false);
            close(p.cmd_pipe[0]); close(p.cmd_pipe[1]);
            p.cmd_pipe[0] = p.cmd_pipe[1] = -1;
            return 0;
        }
    }
    std::unique_lock<std::mutex> lk(p.editor_cmd_mtx);
    p.editor_cmd = cmd; p.editor_cmd_done = false; p.editor_cmd_result = 0;
    if (p.cmd_pipe[1] >= 0) { char c = 1; ssize_t n = write(p.cmd_pipe[1], &c, 1); (void)n; }
    if (cmd == 3) return 1; // unload: the join in acvst_unload waits for exit
    bool ok = p.editor_cmd_cv.wait_for(lk, std::chrono::milliseconds(timeoutMs),
                                       [&] { return p.editor_cmd_done; });
    return ok ? p.editor_cmd_result : 0;
}
#endif // __linux__

} // namespace

extern "C" {

#ifdef __APPLE__
static void mac_editor_close(LoadedPlugin& p);
static void mac_editor_close_on_main(LoadedPlugin& p);
#endif

int32_t acvst_init(int32_t abi) {
    if (abi != ACVST_ABI) return ACVST_ABI_MISMATCH;
    // Touch the global host to ensure construction happens deterministically.
    (void)GlobalHost::instance();
    g_init_count.fetch_add(1);
    return ACVST_OK;
}

static int32_t load_vst3_impl(
    const char* path,
    const char* class_uid,
    int32_t channels,
    int32_t sample_rate,
    int32_t block_size,
    acvst_handle_t* out_handle)
{
    if (!path || !out_handle) return ACVST_INVALID_ARGUMENTS;
    if (channels < 1 || channels > 2) return ACVST_INVALID_ARGUMENTS;
    if (sample_rate < 44100 || sample_rate > 192000) return ACVST_INVALID_ARGUMENTS;
    if (block_size < 32 || block_size > 4096) return ACVST_INVALID_ARGUMENTS;

    auto p = std::make_unique<LoadedPlugin>();
    p->channels = channels;
    p->sample_rate = sample_rate;
    p->block_size = block_size;
    p->load_class_uid = class_uid ? class_uid : "";

#ifdef _WIN32
    // Load on the shared Windows plug-in STA. acvst_process still calls the
    // processor directly on the realtime audio thread.
    p->load_path = path;
    int st = load_on_global_ui_thread(p.get());
    if (st != ACVST_OK) return st;
    *out_handle = static_cast<void*>(p.release());
    return ACVST_OK;
#elif defined(__APPLE__)
    // JUCE-based macOS plug-ins bind their MessageManager to whichever
    // thread initializes the component.  Loading on Artemis's connection
    // worker and only opening the editor on the Cocoa thread leaves async UI
    // work (notably Clear's license activation completion) queued to a thread
    // with no AppKit run loop.  Construct the complete plug-in on the main
    // thread; process() remains legal on the realtime audio thread.
    __block int status = ACVST_OTHER;
    std::string load_path(path);
    LoadedPlugin* plugin = p.get();
    void (^load_work)(void) = ^{
        status = do_load(*plugin, load_path);
        acvst_log("macOS component initialized on main thread=%d status=%d",
                  [NSThread isMainThread] ? 1 : 0, status);
    };
    if ([NSThread isMainThread]) load_work();
    else dispatch_sync(dispatch_get_main_queue(), load_work);
    if (status != ACVST_OK) return status;
    *out_handle = static_cast<void*>(p.release());
    return ACVST_OK;
#else
    int status = do_load(*p, path);
    if (status != ACVST_OK) return status;
    *out_handle = static_cast<void*>(p.release());
    return ACVST_OK;
#endif
}

int32_t acvst_load_clear_vst3(
    const char* path,
    int32_t channels,
    int32_t sample_rate,
    int32_t block_size,
    acvst_handle_t* out_handle)
{
    return load_vst3_impl(path, nullptr, channels, sample_rate, block_size, out_handle);
}

int32_t acvst_load_clear_vst3_class(
    const char* path,
    const char* class_uid,
    int32_t channels,
    int32_t sample_rate,
    int32_t block_size,
    acvst_handle_t* out_handle)
{
    return load_vst3_impl(path, class_uid, channels, sample_rate, block_size, out_handle);
}

int32_t acvst_load_vst2(
    const char* path,
    int32_t channels,
    int32_t sample_rate,
    int32_t block_size,
    acvst_handle_t* out_handle)
{
#ifdef _WIN32
    if (!path || !out_handle) return ACVST_INVALID_ARGUMENTS;
    if (channels < 1 || channels > 2) return ACVST_INVALID_ARGUMENTS;
    if (sample_rate < 44100 || sample_rate > 192000) return ACVST_INVALID_ARGUMENTS;
    if (block_size < 32 || block_size > 4096) return ACVST_INVALID_ARGUMENTS;

    auto p = std::make_unique<LoadedPlugin>();
    p->is_vst2 = true;
    p->channels = channels;
    p->sample_rate = sample_rate;
    p->block_size = block_size;

    // 32-bit plug-in → out-of-process x86 helper (this x64 process cannot
    // LoadLibrary it). Runs on the calling thread; no STA involvement.
    if (pe_machine_of(path) == 0x014c) {
        int st = av2b_launch_and_load(*p, path);
        if (st != ACVST_OK) return st;
        *out_handle = static_cast<void*>(p.release());
        return ACVST_OK;
    }

    // VST2 shares the process-wide plug-in UI thread with VST3.
    p->load_path = path;
    int st = load_on_global_ui_thread(p.get());
    if (st != ACVST_OK) return st;
    *out_handle = static_cast<void*>(p.release());
    return ACVST_OK;
#else
    (void)path; (void)channels; (void)sample_rate; (void)block_size; (void)out_handle;
    return ACVST_NOT_IMPLEMENTED;
#endif
}

// Per-plug-in reply-wait budget for the bridged x86 path. The 8 ms default
// suits the synchronous RX insert (10 ms block budget). An ASYNC consumer
// (the TX chain worker behind a deep ring) can afford to WAIT for a late
// helper instead of splicing dry chunks into the wet stream (bench
// 2026-08-24: Compressor Box v1.2 wake-miss bursts -> audible wet/dry
// chatter at chunk rate). In-proc plug-ins ignore this.
int32_t acvst_set_process_grace_ms(acvst_handle_t handle, int32_t ms)
{
    if (!handle) return ACVST_INVALID_HANDLE;
    if (ms < 1 || ms > 200) return ACVST_INVALID_ARGUMENTS;
    static_cast<LoadedPlugin*>(handle)->process_grace_ms = ms;
    return ACVST_OK;
}

int32_t acvst_process(
    acvst_handle_t handle,
    const float* input,
    float* output,
    int32_t frames)
{
    if (!handle) return ACVST_INVALID_HANDLE;
    // DAW-standard denormal protection on the calling audio thread: a
    // compressor/reverb decay tail in denormal range can inflate a block
    // from ~40 us to ~8 ms (bench 2026-08-24: Compressor Box v1.2). Set
    // per call — the managed worker thread cannot set MXCSR itself.
#if defined(__SSE__) || defined(_M_IX86) || defined(_M_X64)
    _mm_setcsr(_mm_getcsr() | 0x8040); // FTZ | DAZ
#endif
    if (!input || !output) return ACVST_INVALID_ARGUMENTS;
    auto* p = static_cast<LoadedPlugin*>(handle);
    if (frames < 1 || frames > p->block_size) return ACVST_INVALID_ARGUMENTS;

    // State capture/restore may call arbitrary plug-in code and do disk I/O.
    // Never make the audio thread wait for it. Temporary contention is dry
    // passthrough, NOT a fault (which would permanently disable the entry).
    std::unique_lock<std::mutex> process_lock(p->process_mtx, std::try_to_lock);
    if (!process_lock.owns_lock()) {
        std::copy_n(input, static_cast<size_t>(frames) * p->channels, output);
        return ACVST_OK;
    }

#ifdef _WIN32
    // Bridged 32-bit plug-in: forward the host-view planar block to the
    // helper and wait (bounded — the process handle is in the wait so a
    // crashed helper can never stall the audio thread). Any failure is
    // soft: dry-through plus a non-OK status, which the managed chain
    // treats as a per-entry fault.
    if (p->is_vst2_bridged) {
        auto* c = p->vst2_bridge.get();
        const size_t total = static_cast<size_t>(p->channels) * frames;
        if (!c || !c->shm || !c->alive()) {
            std::memcpy(output, input, total * sizeof(float));
            return ACVST_OTHER;
        }

        // One-block pipeline (see Vst2BridgeClient): collect the previous
        // block's result, then submit this block. The helper thus gets a
        // whole block period to reply; an in-flight block only has to beat
        // THIS call, with an 8 ms grace on top.
        bool have_prev = false;
        if (c->audio_pending) {
            HANDLE hs[2] = {c->aresp, c->process};
            DWORD r = WaitForMultipleObjects(2, hs, FALSE, static_cast<DWORD>(p->process_grace_ms));
            if (r == WAIT_OBJECT_0) {
                c->audio_pending = false;
                have_prev = c->shm->audio_status == ACVST_OK
                            && c->pending_frames == frames;
            } else if (r == WAIT_OBJECT_0 + 1) {
                // Helper died mid-block.
                std::memcpy(output, input, total * sizeof(float));
                return ACVST_OTHER;
            } else {
                // Helper still busy: the shm block is in use, so skip this
                // submission and pass dry. Soft — no fault, retry next call.
                std::memcpy(output, input, total * sizeof(float));
                return ACVST_OK;
            }
        }

        if (have_prev)
            std::memcpy(output, c->shm->audio_out, total * sizeof(float));
        else
            std::memcpy(output, input, total * sizeof(float)); // pipeline priming

        std::memcpy(c->shm->audio_in, input, total * sizeof(float));
        c->shm->audio_frames = frames;
        c->shm->audio_channels = p->channels;
        c->pending_frames = frames;
        c->audio_pending = true;
        SetEvent(c->areq);
        return ACVST_OK;
    }
#endif

    // Wire the plug-in's planar I/O for this block. When host and plug-in
    // channel counts match (the common case) the bus buffers point straight
    // at the caller's planar buffers (channel 0's frames first, then channel
    // 1's). When they differ we up/down-mix through the pre-allocated scratch
    // — no allocation, no lock, realtime-safe.
    const int hch = p->channels;
    const int pch = p->plugin_channels;
    const size_t n = static_cast<size_t>(frames);
    if (pch == hch) {
        for (int c = 0; c < hch; c++) {
            p->in_buffer_ptrs[c]  = const_cast<float*>(input  + static_cast<size_t>(c) * frames);
            p->out_buffer_ptrs[c] = output + static_cast<size_t>(c) * frames;
        }
    } else if (hch == 1 && pch == 2) {
        // Mono host -> stereo plug-in: duplicate mono to both sides (unity).
        float* il = p->plugin_in_scratch.data();
        float* ir = il + frames;
        std::memcpy(il, input, n * sizeof(float));
        std::memcpy(ir, input, n * sizeof(float));
        p->in_buffer_ptrs[0]  = il;
        p->in_buffer_ptrs[1]  = ir;
        p->out_buffer_ptrs[0] = p->plugin_out_scratch.data();
        p->out_buffer_ptrs[1] = p->plugin_out_scratch.data() + frames;
    } else { // hch == 2 && pch == 1
        // Stereo host -> mono plug-in: downmix (L+R)/2 in.
        float* im = p->plugin_in_scratch.data();
        const float* il = input;
        const float* ir = input + frames;
        for (size_t i = 0; i < n; i++) im[i] = 0.5f * (il[i] + ir[i]);
        p->in_buffer_ptrs[0]  = im;
        p->out_buffer_ptrs[0] = p->plugin_out_scratch.data();
    }
#ifdef _WIN32
    if (p->is_vst2) {
        AEffect* e = p->vst2;
        if (!e) return ACVST_INVALID_HANDLE;
        // Map the host-view pointers (pch entries, wired above) onto the
        // plug-in's full channel arrays: extra inputs read pre-zeroed
        // silence, extra outputs drain to trash scratch.
        for (int32_t c = 0; c < e->numInputs; ++c)
            p->vst2_in_ptrs[static_cast<size_t>(c)] =
                (c < pch) ? p->in_buffer_ptrs[static_cast<size_t>(c)] : p->vst2_silence.data();
        for (int32_t c = 0; c < e->numOutputs; ++c)
            p->vst2_out_ptrs[static_cast<size_t>(c)] =
                (c < pch) ? p->out_buffer_ptrs[static_cast<size_t>(c)] : p->vst2_trash.data();

        // Apply queued control-thread param edits directly (VST2 semantics).
        drain_param_edits_vst2(*p, false);

        e->processReplacing(e, p->vst2_in_ptrs.data(), p->vst2_out_ptrs.data(), frames);

        if (pch != hch) {
            if (hch == 1 && pch == 2) {
                const float* ol  = p->plugin_out_scratch.data();
                const float* orr = ol + frames;
                for (size_t i = 0; i < n; i++) output[i] = 0.5f * (ol[i] + orr[i]);
            } else { // hch == 2 && pch == 1
                const float* om = p->plugin_out_scratch.data();
                std::memcpy(output,          om, n * sizeof(float));
                std::memcpy(output + frames, om, n * sizeof(float));
            }
        }
        return ACVST_OK;
    }
#endif

    p->process_data.numSamples = frames;

    // Drain GUI / control-thread parameter edits into the processor's input
    // changes for this block. try_lock keeps the realtime path from waiting
    // on a producer; a contended block applies the edit one block later.
    drain_param_edits_to_input_changes(*p, false);

    if (p->processor->process(p->process_data) != Steinberg::kResultOk) {
        // Soft fail — copy input to output (host geometry) and signal status.
        // The .NET wrapper will downgrade the chain to pass-through.
        std::memcpy(output, input,
            static_cast<size_t>(p->channels) * static_cast<size_t>(frames) * sizeof(float));
        return ACVST_OTHER;
    }

    // Bridge the plug-in's output back to the host geometry (no-op on the
    // matched fast path, where the plug-in wrote straight to `output`).
    if (pch != hch) {
        if (hch == 1 && pch == 2) {
            const float* ol  = p->plugin_out_scratch.data();
            const float* orr = ol + frames;
            for (size_t i = 0; i < n; i++) output[i] = 0.5f * (ol[i] + orr[i]);
        } else { // hch == 2 && pch == 1
            const float* om = p->plugin_out_scratch.data();
            std::memcpy(output,          om, n * sizeof(float));
            std::memcpy(output + frames, om, n * sizeof(float));
        }
    }

    // Clear any queued parameter changes — they've been applied. The output
    // queue is drained the same way: we don't surface plug-in automation back
    // to the host yet, so reset it so it can't grow unbounded across blocks.
    p->input_changes.clearQueue();
    p->output_changes.clearQueue();

    return ACVST_OK;
}

int32_t acvst_set_param(
    acvst_handle_t handle,
    uint32_t param_id,
    double normalized)
{
    if (!handle) return ACVST_INVALID_HANDLE;
    auto* p = static_cast<LoadedPlugin*>(handle);
#ifdef _WIN32
    // Bridged: the helper queues the edit and applies it on its audio
    // thread before the next block (the local queue is never drained for
    // bridged handles, so don't push into it).
    if (p->is_vst2_bridged) {
        auto* c = p->vst2_bridge.get();
        if (!c || !c->shm || !c->alive()) return ACVST_OTHER;
        std::lock_guard<std::mutex> lk(c->ctrl_mtx);
        c->shm->ctrl_i32[0] = static_cast<int32_t>(param_id);
        c->shm->ctrl_f64[0] = normalized;
        c->shm->ctrl_op = AV2B_OP_SET_PARAM;
        return c->ctrl_roundtrip(2000) == ACVST_OK ? ACVST_OK : ACVST_OTHER;
    }
#endif
    // Route through the same thread-safe queue as GUI edits — the prior
    // direct input_changes write raced with the audio thread's process().
    acvst_push_param_edit(p, param_id, normalized);
#ifdef _WIN32
    // Keep the edit controller in step with host-originated automation too.
    // State snapshots and a subsequently opened editor both read controller
    // values, and VST3 controllers must be touched on their owning UI thread.
    if (!p->is_vst2 && p->coordinator_hwnd) {
        UiParameterEdit edit{param_id, std::clamp(normalized, 0.0, 1.0)};
        DWORD_PTR result = 0;
        SendMessageTimeoutW(p->coordinator_hwnd, WM_ACVST_SET_PARAM, 0,
                            reinterpret_cast<LPARAM>(&edit),
                            SMTO_ABORTIFHUNG, 5000, &result);
    }
#endif
    return ACVST_OK;
}

int32_t acvst_get_latency_samples(acvst_handle_t handle) {
    if (!handle) return 0;
    auto* p = static_cast<LoadedPlugin*>(handle);
    return p->latency_samples;
}

int32_t acvst_unload(acvst_handle_t handle) {
    if (!handle) return ACVST_OK;
    auto* p = static_cast<LoadedPlugin*>(handle);
#ifdef _WIN32
    // Bridged 32-bit plug-in: autosave, tell the helper to exit, and give
    // it a bounded grace period before terminating. Nothing here touches
    // the shared STA.
    if (p->is_vst2_bridged) {
        auto* c = p->vst2_bridge.get();
        if (c && c->shm && c->alive()) {
            if (!p->state_path.empty())
                save_component_state_to_file(*p, p->state_path.c_str());
            std::lock_guard<std::mutex> lk(c->ctrl_mtx);
            c->shm->ctrl_op = AV2B_OP_SHUTDOWN;
            c->ctrl_roundtrip(2000);
        }
        if (c && c->process
            && WaitForSingleObject(c->process, 3000) == WAIT_TIMEOUT) {
            acvst_log("vst2-x86: helper did not exit — terminating");
            TerminateProcess(c->process, 1);
        }
        delete p;
        return ACVST_OK;
    }
    // Close and destroy this instance on the shared UI thread. The global
    // message pump remains alive for all other RX1/RX2 instances.
    if (p->coordinator_hwnd) {
        DWORD_PTR res = 0;
        SendMessageTimeoutW(p->coordinator_hwnd, WM_ACVST_UNLOAD, 0, 0,
                            SMTO_ABORTIFHUNG, 5000, &res);
    }
    for (int i = 0; i < 500 && !p->ui_exited.load(); ++i) Sleep(10);
    if (!p->ui_exited.load())
        return ACVST_OK; // wedged plug-in still references p: leak safely
    delete p; // teardown() already ran on the shared UI thread
    return ACVST_OK;
#elif defined(__linux__)
    // Stop the editor thread first: it owns the controller + X11 window and
    // terminates the controller itself (editor_teardown_on_thread), so the
    // component teardown() below sees controller == null and won't double-free.
    if (p->editor_thread_running.load()) {
        post_editor_cmd(*p, 3, 0);
        // Wait (bounded) for the editor thread to retire on its own. If a plug-in
        // wedged it -- e.g. view->removed() never returns on this thread -- a plain
        // join() would hang the host forever, so we never join unconditionally.
        // Detach + leak instead: memory-safe, never blocks the server. Mirrors the
        // Windows ui_thread guard above.
        for (int i = 0; i < 500 && p->editor_thread_running.load(); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        if (p->editor_thread.joinable()) {
            if (!p->editor_thread_running.load()) {
                p->editor_thread.join();
            } else {
                // Editor thread still wedged in the plug-in. It references *p, so
                // freeing p would be use-after-free -- detach + leak. Rare,
                // memory-safe, never blocks the host.
                p->editor_thread.detach();
                return ACVST_OK;
            }
        }
    }
    if (p->cmd_pipe[0] >= 0) { close(p->cmd_pipe[0]); close(p->cmd_pipe[1]); }
    teardown(*p);
    delete p;
    return ACVST_OK;
#elif defined(__APPLE__)
    // Match construction affinity.  JUCE tears its MessageManager and other
    // Cocoa-owned objects down on the initializing thread.
    void (^unload_work)(void) = ^{
        mac_editor_close_on_main(*p);
        teardown(*p);
    };
    if ([NSThread isMainThread]) unload_work();
    else dispatch_sync(dispatch_get_main_queue(), unload_work);
    delete p;
    return ACVST_OK;
#else
    teardown(*p);
    delete p;
    return ACVST_OK;
#endif
}

int32_t acvst_shutdown(void) {
    if (g_init_count.load() > 0) g_init_count.fetch_sub(1);
    return ACVST_OK;
}

#ifdef __APPLE__
static void mac_editor_close_on_main(LoadedPlugin& p) {
    if (p.view) {
        p.view->setFrame(nullptr);
        p.view->removed();
        p.view = nullptr;
    }
    if (p.editor_window) {
        void* retainedWindow = p.editor_window;
        NSWindow* window = (__bridge NSWindow*)retainedWindow;
        p.editor_window = nullptr;
        p.plug_frame.window = nullptr;
        [window orderOut:nil];
        [window close];
        // AppKit may still have show/close bookkeeping queued for this
        // externally-hosted window. Release our retained ownership on the
        // next main-loop turn rather than during that callback stack.
        dispatch_async(dispatch_get_main_queue(), ^{
            CFRelease(retainedWindow);
        });
    }
    p.editor_open_flag.store(false);
}

static int mac_editor_open_on_main(LoadedPlugin& p) {
    using namespace Steinberg;
    if (p.editor_open_flag.load() && p.editor_window) {
        NSWindow* existing = (__bridge NSWindow*)p.editor_window;
        [existing makeKeyAndOrderFront:nil];
        [NSApp activateIgnoringOtherApps:YES];
        return 1;
    }
    if (!ensure_controller(p)) return 0;

    p.component_handler.owner = &p;
    p.controller->setComponentHandler(&p.component_handler);
    IPlugView* raw = p.controller->createView(vst::ViewType::kEditor);
    if (!raw) return 0;
    p.view = owned(raw);
    if (p.view->isPlatformTypeSupported(kPlatformTypeNSView) != kResultTrue) {
        p.view = nullptr;
        return 0;
    }

    ViewRect rect{};
    p.view->getSize(&rect);
    int width = rect.getWidth() > 0 ? rect.getWidth() : 800;
    int height = rect.getHeight() > 0 ? rect.getHeight() : 600;
    NSUInteger style = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                       NSWindowStyleMaskMiniaturizable;
    if (p.view->canResize() == kResultTrue)
        style |= NSWindowStyleMaskResizable;
    NSWindow* window = [[NSWindow alloc]
        initWithContentRect:NSMakeRect(0, 0, width, height)
                  styleMask:style
                    backing:NSBackingStoreBuffered
                      defer:NO];
    [window setReleasedWhenClosed:NO];
    [window setAnimationBehavior:NSWindowAnimationBehaviorNone];
    NSString* title = p.editor_title.empty()
        ? @"VST3 Plug-in"
        : [NSString stringWithUTF8String:p.editor_title.c_str()];
    [window setTitle:title];
    [window center];

    NSView* content = [window contentView];
    p.editor_window = (__bridge_retained void*)window;
    p.plug_frame.window = p.editor_window;
    p.view->setFrame(&p.plug_frame);
    tresult attached = p.view->attached((__bridge void*)content, kPlatformTypeNSView);
    if (attached != kResultOk) {
        p.view->setFrame(nullptr);
        p.view = nullptr;
        NSWindow* retained = (__bridge_transfer NSWindow*)p.editor_window;
        p.editor_window = nullptr;
        p.plug_frame.window = nullptr;
        [retained close];
        return 0;
    }

    [window makeKeyAndOrderFront:nil];
    [window makeFirstResponder:content];
    [NSApp activateIgnoringOtherApps:YES];
    p.editor_open_flag.store(true);
    acvst_log("editor: macOS editor shown %dx%d", width, height);
    return 1;
}

static int mac_editor_open(LoadedPlugin& p) {
    __block int result = 0;
    void (^work)(void) = ^{ result = mac_editor_open_on_main(p); };
    if ([NSThread isMainThread]) work();
    else dispatch_sync(dispatch_get_main_queue(), work);
    return result;
}

static void mac_editor_close(LoadedPlugin& p) {
    void (^work)(void) = ^{ mac_editor_close_on_main(p); };
    if ([NSThread isMainThread]) work();
    else dispatch_sync(dispatch_get_main_queue(), work);
}
#endif

int32_t acvst_describe(const char* path, char* out_json, int32_t out_cap, int32_t* out_len) {
    if (out_len) *out_len = 0;
    if (!path || !out_json || out_cap < 1) return ACVST_INVALID_ARGUMENTS;

    std::string err;
    auto module = VST3::Hosting::Module::create(path, err);
    if (!module) {
        // Mirror do_load's distinction: a readable file that isn't a valid
        // VST3 is NOT_A_VST3; an unreadable path is FILE_NOT_FOUND.
        FILE* probe = std::fopen(path, "rb");
        if (probe) { std::fclose(probe); return ACVST_NOT_A_VST3; }
        return ACVST_FILE_NOT_FOUND;
    }

    std::string json = "[";
    bool first = true;
    for (const auto& ci : module->getFactory().classInfos()) {
        if (ci.category() != kVstAudioEffectClass) continue; // hosts effects only
        if (!first) json += ",";
        first = false;
        std::string esc;
        json += "{\"uid\":\"";      esc.clear(); json_escape(ci.ID().toString(), esc);    json += esc;
        json += "\",\"name\":\"";   esc.clear(); json_escape(ci.name(), esc);             json += esc;
        json += "\",\"category\":\""; esc.clear(); json_escape(ci.subCategoriesString(), esc); json += esc;
        json += "\",\"vendor\":\"";  esc.clear(); json_escape(ci.vendor(), esc);           json += esc;
        json += "\"}";
    }
    json += "]";

    if (out_len) *out_len = static_cast<int32_t>(json.size());
    int32_t n = static_cast<int32_t>(std::min<size_t>(json.size(), static_cast<size_t>(out_cap) - 1));
    std::memcpy(out_json, json.data(), static_cast<size_t>(n));
    out_json[n] = '\0';
    return ACVST_OK;
}

int32_t acvst_editor_open(acvst_handle_t handle, const char* title) {
#ifdef _WIN32
    if (!handle) return ACVST_INVALID_HANDLE;
    auto* p = static_cast<LoadedPlugin*>(handle);
    if (p->is_vst2_bridged) {
        auto* c = p->vst2_bridge.get();
        if (!c || !c->shm || !c->alive()) return ACVST_OTHER;
        std::string t = title ? title : "";
        std::lock_guard<std::mutex> lk(c->ctrl_mtx);
        size_t len = t.size() < 512 ? t.size() : 512;
        std::memcpy(c->shm->ctrl_buf, t.data(), len);
        c->shm->ctrl_len = static_cast<uint32_t>(len);
        c->shm->ctrl_i64[0] =
            static_cast<int64_t>(reinterpret_cast<intptr_t>(p->editor_owner));
        c->shm->ctrl_op = AV2B_OP_EDITOR_OPEN;
        return c->ctrl_roundtrip(20000) == ACVST_OK ? ACVST_OK : ACVST_OTHER;
    }
    if (!p->coordinator_hwnd) return ACVST_OTHER; // not loaded on the UI thread
    p->editor_title = title ? title : "";
    // Run the open synchronously ON the UI thread via the coordinator.
    // Timeout so a misbehaving plug-in can never hang the caller; with the
    // load + editor on one thread, attached() should complete promptly.
    DWORD_PTR res = 0;
    LRESULT ok = SendMessageTimeoutW(p->coordinator_hwnd, WM_ACVST_OPEN_EDITOR,
                                     0, 0, SMTO_NORMAL, 20000, &res);
    if (!ok) return ACVST_OTHER;            // timed out / UI thread hung
    return res ? ACVST_OK : ACVST_OTHER;     // res = editor_open_on_ui() result
#elif defined(__linux__)
    if (!handle) return ACVST_INVALID_HANDLE;
    auto* p = static_cast<LoadedPlugin*>(handle);
    p->editor_title = title ? title : "";
    // Open synchronously on the editor thread (spawned on first call). 20 s budget
    // mirrors the Windows path; a plug-in without a display or X11 support returns 0.
    return post_editor_cmd(*p, 1, 20000) ? ACVST_OK : ACVST_OTHER;
#elif defined(__APPLE__)
    if (!handle) return ACVST_INVALID_HANDLE;
    auto* p = static_cast<LoadedPlugin*>(handle);
    p->editor_title = title ? title : "";
    return mac_editor_open(*p) ? ACVST_OK : ACVST_OTHER;
#else
    (void)handle; (void)title;
    return ACVST_NOT_IMPLEMENTED;
#endif
}

int32_t acvst_editor_close(acvst_handle_t handle) {
#ifdef _WIN32
    if (!handle) return ACVST_OK;
    auto* p = static_cast<LoadedPlugin*>(handle);
    if (p->is_vst2_bridged) {
        auto* c = p->vst2_bridge.get();
        if (c && c->shm && c->alive()) {
            {
                std::lock_guard<std::mutex> lk(c->ctrl_mtx);
                c->shm->ctrl_op = AV2B_OP_EDITOR_CLOSE;
                c->ctrl_roundtrip(5000);
            }
            // Mirror the in-proc autosave-on-editor-close so GUI-only
            // edits persist for bridged plug-ins too.
            if (!p->state_path.empty())
                save_component_state_to_file(*p, p->state_path.c_str());
        }
        return ACVST_OK;
    }
    if (p->coordinator_hwnd) {
        DWORD_PTR res = 0;
        SendMessageTimeoutW(p->coordinator_hwnd, WM_ACVST_CLOSE_EDITOR, 0, 0,
                            SMTO_ABORTIFHUNG, 5000, &res);
    }
    return ACVST_OK;
#elif defined(__linux__)
    if (!handle) return ACVST_OK;
    auto* p = static_cast<LoadedPlugin*>(handle);
    if (p->editor_thread_running.load()) post_editor_cmd(*p, 2, 5000);
    return ACVST_OK;
#elif defined(__APPLE__)
    if (!handle) return ACVST_OK;
    mac_editor_close(*static_cast<LoadedPlugin*>(handle));
    return ACVST_OK;
#else
    (void)handle;
    return ACVST_OK;
#endif
}

int32_t acvst_editor_is_open(acvst_handle_t handle) {
#ifdef _WIN32
    if (!handle) return 0;
    auto* p = static_cast<LoadedPlugin*>(handle);
    if (p->is_vst2_bridged) {
        auto* c = p->vst2_bridge.get();
        if (!c || !c->shm || !c->alive()) return 0;
        std::lock_guard<std::mutex> lk(c->ctrl_mtx);
        c->shm->ctrl_op = AV2B_OP_EDITOR_IS_OPEN;
        if (c->ctrl_roundtrip(2000) != ACVST_OK) return 0;
        return c->shm->ctrl_i32[0] ? 1 : 0;
    }
    return p->editor_open_flag.load() ? 1 : 0;
#elif defined(__linux__)
    if (!handle) return 0;
    return static_cast<LoadedPlugin*>(handle)->editor_open_flag.load() ? 1 : 0;
#elif defined(__APPLE__)
    if (!handle) return 0;
    return static_cast<LoadedPlugin*>(handle)->editor_open_flag.load() ? 1 : 0;
#else
    (void)handle;
    return 0;
#endif
}

int32_t acvst_load_state_file(acvst_handle_t handle, const char* path) {
#ifdef _WIN32
    if (!handle) return ACVST_INVALID_HANDLE;
    if (!path || !*path) return ACVST_INVALID_ARGUMENTS;
    auto* p = static_cast<LoadedPlugin*>(handle);
    // Bridged: state flows over IPC; safe on the calling thread.
    if (p->is_vst2_bridged)
        return load_component_state_from_file(*p, path);
    if (!p->coordinator_hwnd) return ACVST_OTHER;
    // State restore is serialized with plug-in creation on the shared VST UI
    // thread. A fixed timeout is incorrect here: while another VST is doing a
    // slow initialize(), Windows can classify the thread as hung and cancel
    // this message before it is ever delivered. Besides reporting a false
    // failure, the old call passed a borrowed path pointer that became invalid
    // if a delivered command outlived the timeout. Wait for the command to
    // complete; startup already performs this work off the realtime thread.
    return static_cast<int32_t>(
        SendMessageW(p->coordinator_hwnd, WM_ACVST_LOAD_STATE,
                     0, reinterpret_cast<LPARAM>(path)));
#elif defined(__APPLE__)
    if (!handle) return ACVST_INVALID_HANDLE;
    if (!path || !*path) return ACVST_INVALID_ARGUMENTS;
    auto* p = static_cast<LoadedPlugin*>(handle);
    __block int32_t status = ACVST_OTHER;
    std::string state_path(path);
    void (^load_work)(void) = ^{
        status = load_component_state_from_file(*p, state_path.c_str());
    };
    if ([NSThread isMainThread]) load_work();
    else dispatch_sync(dispatch_get_main_queue(), load_work);
    return status;
#else
    if (!handle) return ACVST_INVALID_HANDLE;
    return load_component_state_from_file(*static_cast<LoadedPlugin*>(handle), path);
#endif
}

int32_t acvst_save_state_file(acvst_handle_t handle, const char* path) {
#ifdef _WIN32
    if (!handle) return ACVST_INVALID_HANDLE;
    if (!path || !*path) return ACVST_INVALID_ARGUMENTS;
    auto* p = static_cast<LoadedPlugin*>(handle);
    // Bridged: state flows over IPC; safe on the calling thread.
    if (p->is_vst2_bridged)
        return save_component_state_to_file(*p, path);
    if (!p->coordinator_hwnd) return ACVST_OTHER;
    // See load above. Saving also owns a borrowed path pointer and must not
    // return until the UI-thread command has consumed it and atomically
    // replaced the state file.
    return static_cast<int32_t>(
        SendMessageW(p->coordinator_hwnd, WM_ACVST_SAVE_STATE,
                     0, reinterpret_cast<LPARAM>(path)));
#elif defined(__APPLE__)
    if (!handle) return ACVST_INVALID_HANDLE;
    if (!path || !*path) return ACVST_INVALID_ARGUMENTS;
    auto* p = static_cast<LoadedPlugin*>(handle);
    __block int32_t status = ACVST_OTHER;
    std::string state_path(path);
    void (^save_work)(void) = ^{
        status = save_component_state_to_file(*p, state_path.c_str());
    };
    if ([NSThread isMainThread]) save_work();
    else dispatch_sync(dispatch_get_main_queue(), save_work);
    return status;
#else
    if (!handle) return ACVST_INVALID_HANDLE;
    return save_component_state_to_file(*static_cast<LoadedPlugin*>(handle), path);
#endif
}

int32_t acvst_get_param_count(acvst_handle_t handle, int32_t* out_count) {
#ifdef _WIN32
    if (!handle) return ACVST_INVALID_HANDLE;
    if (!out_count) return ACVST_INVALID_ARGUMENTS;
    auto* p = static_cast<LoadedPlugin*>(handle);
    if (p->is_vst2_bridged) {
        auto* c = p->vst2_bridge.get();
        if (!c || !c->shm || !c->alive()) return ACVST_OTHER;
        std::lock_guard<std::mutex> lk(c->ctrl_mtx);
        c->shm->ctrl_op = AV2B_OP_GET_PARAM_COUNT;
        if (c->ctrl_roundtrip(5000) != ACVST_OK) return ACVST_OTHER;
        *out_count = c->shm->ctrl_i32[0];
        return ACVST_OK;
    }
    if (!p->coordinator_hwnd) return ACVST_OTHER;
    DWORD_PTR res = 0;
    LRESULT ok = SendMessageTimeoutW(p->coordinator_hwnd, WM_ACVST_PARAM_COUNT,
                                     0, reinterpret_cast<LPARAM>(out_count),
                                     SMTO_ABORTIFHUNG, 10000, &res);
    return ok ? static_cast<int32_t>(res) : ACVST_OTHER;
#else
    (void)handle; (void)out_count;
    return ACVST_NOT_IMPLEMENTED;
#endif
}

int32_t acvst_get_param_info(acvst_handle_t handle, int32_t index, acvst_param_info_t* out_info) {
#ifdef _WIN32
    if (!handle) return ACVST_INVALID_HANDLE;
    if (!out_info || index < 0) return ACVST_INVALID_ARGUMENTS;
    auto* p = static_cast<LoadedPlugin*>(handle);
    if (p->is_vst2_bridged) {
        auto* c = p->vst2_bridge.get();
        if (!c || !c->shm || !c->alive()) return ACVST_OTHER;
        std::lock_guard<std::mutex> lk(c->ctrl_mtx);
        c->shm->ctrl_i32[0] = index;
        c->shm->ctrl_len = 0;
        c->shm->ctrl_op = AV2B_OP_GET_PARAM_INFO;
        int32_t st = c->ctrl_roundtrip(5000);
        if (st != ACVST_OK) return st;
        std::memset(out_info, 0, sizeof(*out_info));
        out_info->id = static_cast<uint32_t>(index);
        out_info->flags = c->shm->ctrl_i32[1]; // effCanBeAutomated, in-proc parity
        out_info->current_normalized = c->shm->ctrl_f64[0];
        out_info->default_normalized = c->shm->ctrl_f64[0]; // VST2 has no default query
        size_t len = c->shm->ctrl_len < sizeof(out_info->title) - 1
                         ? c->shm->ctrl_len
                         : sizeof(out_info->title) - 1;
        std::memcpy(out_info->title, c->shm->ctrl_buf, len);
        return ACVST_OK;
    }
    if (!p->coordinator_hwnd) return ACVST_OTHER;
    DWORD_PTR res = 0;
    LRESULT ok = SendMessageTimeoutW(p->coordinator_hwnd, WM_ACVST_PARAM_INFO,
                                     static_cast<WPARAM>(index), reinterpret_cast<LPARAM>(out_info),
                                     SMTO_ABORTIFHUNG, 10000, &res);
    return ok ? static_cast<int32_t>(res) : ACVST_OTHER;
#else
    (void)handle; (void)index; (void)out_info;
    return ACVST_NOT_IMPLEMENTED;
#endif
}

int32_t acvst_set_log_path(const char* path) {
    {
        std::lock_guard<std::mutex> lk(g_log_mtx);
        g_log_path = (path && *path) ? path : "";
    }
    if (path && *path)
        acvst_log("diagnostics log attached (bridge abi=%d)", ACVST_ABI);
    return ACVST_OK;
}

int32_t acvst_set_editor_owner(acvst_handle_t handle, void* owner_hwnd) {
#ifdef _WIN32
    if (!handle) return ACVST_INVALID_HANDLE;
    // Written on the control thread strictly before the marshaled editor
    // OPEN command that reads it on the UI thread (SendMessage orders the
    // two), so no lock is needed.
    static_cast<LoadedPlugin*>(handle)->editor_owner = reinterpret_cast<HWND>(owner_hwnd);
    return ACVST_OK;
#else
    (void)handle; (void)owner_hwnd;
    return ACVST_NOT_IMPLEMENTED;
#endif
}

} // extern "C"
