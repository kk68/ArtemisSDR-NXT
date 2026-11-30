// Offline VST2 effect used to hold the real bridge inside plug-in callbacks.
#include "artemis_vst2.h"
#include <windows.h>
#include <atomic>
#include <memory>

namespace {
std::atomic<HANDLE> entered{nullptr};
std::atomic<HANDLE> release{nullptr};
std::atomic<int> blockedOpcode{-1};
float chunk = 0.5F;

VstIntPtr dispatch(AEffect* effect, int32_t opcode, int32_t, VstIntPtr, void* ptr, float)
{
    if (opcode == blockedOpcode.load()) {
        SetEvent(entered.load());
        WaitForSingleObject(release.load(), 40000);
    }
    if (opcode == effClose) {
        std::unique_ptr<AEffect> retiring(effect);
    } else if (opcode == effGetChunk) {
        *static_cast<void**>(ptr) = &chunk;
        return sizeof(chunk);
    }
    return 0;
}
void process(AEffect*, float** in, float** out, int32_t frames)
{
    for (int channel = 0; channel < 2; ++channel) {
        for (int frame = 0; frame < frames; ++frame) {
            out[channel][frame] = in[channel][frame] * 0.5F;
        }
    }
}
}

extern "C" __declspec(dllexport) void fixtureBlock(int opcode, HANDLE started, HANDLE resume)
{
    entered.store(started);
    release.store(resume);
    blockedOpcode.store(opcode);
}

extern "C" __declspec(dllexport) AEffect* VSTPluginMain(audioMasterCallback)
{
    auto effect = std::make_unique<AEffect>();
    effect->magic = kArtemisVst2Magic;
    effect->dispatcher = dispatch;
    effect->numInputs = 2;
    effect->numOutputs = 2;
    effect->flags = effFlagsCanReplacing | effFlagsProgramChunks;
    effect->processReplacing = process;
    return effect.release(); // VST ABI transfers ownership until effClose.
}
