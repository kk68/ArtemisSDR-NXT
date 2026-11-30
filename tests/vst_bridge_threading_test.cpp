#include "control_wait.h"
#include "clear_vst3_bridge.h"
#include "artemis_vst2.h"
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>

namespace {
int failures = 0;
void check(bool ok, const char* message)
{
    std::printf("[%s] %s\n", ok ? " OK " : "FAIL", message);
    if (!ok) { ++failures; }
}
LRESULT CALLBACK ownerProc(HWND window, UINT message, WPARAM w, LPARAM l)
{
    if (message == WM_APP + 17) { return 42; }
    return DefWindowProcW(window, message, w, l);
}
}

int main(int argc, char** argv)
{
    if (argc != 2) { return 2; }
    HMODULE fixture = LoadLibraryA(argv[1]);
    if (!fixture) { return 2; }
    const auto block = reinterpret_cast<void (*)(int, HANDLE, HANDLE)>(GetProcAddress(fixture, "fixtureBlock"));
    if (!block) { return 2; }
    HANDLE started = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE resume = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE reply = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE dead = CreateEventW(nullptr, TRUE, FALSE, nullptr);

    // Simulate the helper synchronously messaging an owned editor's GUI
    // thread before it can publish the IPC reply. No queued UI is pumped.
    WNDCLASSW wc{};
    wc.lpfnWndProc = ownerProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"AetherVstWaitTest";
    RegisterClassW(&wc);
    HWND owner = CreateWindowW(wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE,
                               nullptr, wc.hInstance, nullptr);
    std::atomic<LRESULT> sentResult{0};
    std::jthread sender([&] {
        DWORD_PTR result = 0;
        SendMessageTimeoutW(owner, WM_APP + 17, 0, 0, SMTO_NORMAL, 2000, &result);
        sentResult.store(static_cast<LRESULT>(result));
        SetEvent(reply);
    });
    check(waitForVstControlReply(reply, dead, 1000) == WAIT_OBJECT_0,
          "editor IPC wait services synchronous owner messages");
    sender.join();
    check(sentResult.load() == 42, "owner reply reaches editor helper");
    ResetEvent(reply);
    check(waitForVstControlReply(reply, dead, 20) == WAIT_TIMEOUT, "IPC timeout remains bounded");
    SetEvent(dead);
    check(waitForVstControlReply(reply, dead, 1000) == WAIT_OBJECT_0 + 1, "helper death wakes IPC wait");
    DestroyWindow(owner);

    acvst_handle_t handle = nullptr;
    check(acvst_load_vst2(argv[1], 2, 48000, 256, &handle) == ACVST_OK, "load fixture through production bridge");
    if (handle) {
        char tempDir[MAX_PATH]{};
        char statePath[MAX_PATH]{};
        GetTempPathA(MAX_PATH, tempDir);
        GetTempFileNameA(tempDir, "vst", 0, statePath);
        block(effGetChunk, started, resume);
        std::atomic<int> saved{ACVST_OTHER};
        std::jthread saver([&] { saved.store(acvst_save_state_file(handle, statePath)); });
        check(WaitForSingleObject(started, 2000) == WAIT_OBJECT_0, "state save holds plug-in processing lock");
        // Release after 500 ms even on the broken implementation, so the
        // before-fix test fails rather than deadlocking the test runner.
        std::jthread watchdog([&] { Sleep(500); SetEvent(resume); });
        std::array<float, 512> input;
        std::array<float, 512> output{};
        input.fill(0.25F);
        const auto start = std::chrono::steady_clock::now();
        const int result = acvst_process(handle, input.data(), output.data(), 256);
        const auto elapsed = std::chrono::steady_clock::now() - start;
        check(result == ACVST_OK && elapsed < std::chrono::milliseconds(100),
              "audio does not wait for a stalled state save or fault the entry");
        check(output == input, "contended block passes dry audio intact");
        saver.join();
        watchdog.join();
        check(saved.load() == ACVST_OK, "state save still completes");
        block(-1, started, resume);
        check(acvst_process(handle, input.data(), output.data(), 256) == ACVST_OK
                  && output[0] == 0.125F, "wet processing resumes without toggling enable");
        acvst_unload(handle);
        DeleteFileA(statePath);
    }

    // More than the old 30 s deadline: slow startup must retain the borrowed
    // LoadedPlugin and complete both queued RX/TX loads without a toggle.
    ResetEvent(started);
    ResetEvent(resume);
    block(effOpen, started, resume);
    acvst_handle_t first = nullptr;
    acvst_handle_t second = nullptr;
    std::atomic<bool> firstDone{false};
    std::atomic<bool> secondDone{false};
    std::jthread firstLoader([&] { acvst_load_vst2(argv[1], 2, 48000, 256, &first); firstDone = true; });
    check(WaitForSingleObject(started, 2000) == WAIT_OBJECT_0, "slow startup entered shared plugin thread");
    std::jthread secondLoader([&] { acvst_load_vst2(argv[1], 2, 48000, 256, &second); secondDone = true; });
    Sleep(31000);
    check(!firstDone.load() && !secondDone.load(), "slow and queued startup loads are not cancelled");
    block(-1, started, resume);
    SetEvent(resume);
    firstLoader.join();
    secondLoader.join();
    check(first && second, "both chains load successfully after slow initialization");
    if (first) { acvst_unload(first); }
    if (second) { acvst_unload(second); }
    for (HANDLE event : {started, resume, reply, dead}) { CloseHandle(event); }
    FreeLibrary(fixture);
    return failures ? 1 : 0;
}
