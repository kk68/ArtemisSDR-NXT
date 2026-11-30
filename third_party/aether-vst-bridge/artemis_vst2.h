// SPDX-License-Identifier: GPL-2.0-or-later
//
// artemis_vst2.h — clean-room declaration of the minimal VST 2.x plug-in ABI
// used by the Artemis VST bridge to host third-party VST2 effects.
//
// This header is written from public knowledge of the binary interface (the
// same approach used by other GPL hosts via "vestige"-style headers). It
// contains no Steinberg SDK code and only declares the subset the bridge
// actually uses: the AEffect entry structure, the host/plug-in dispatcher
// call convention, and the opcode numbers for open/close, sample-rate/block
// setup, float replacing processing, chunk-based state, the editor, and
// basic string queries.

#ifndef ARTEMIS_VST2_H
#define ARTEMIS_VST2_H

#include <stdint.h>

#if defined(_WIN32)
#pragma pack(push, 8)
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef intptr_t VstIntPtr;

// 'VstP' — value of AEffect::magic for a valid plug-in.
#define kArtemisVst2Magic 0x56737450

struct AEffect;

// Host callback the plug-in uses to talk to us.
typedef VstIntPtr (*audioMasterCallback)(
    struct AEffect* effect, int32_t opcode, int32_t index,
    VstIntPtr value, void* ptr, float opt);

// Plug-in entry points reached through AEffect.
typedef VstIntPtr (*AEffectDispatcherProc)(
    struct AEffect* effect, int32_t opcode, int32_t index,
    VstIntPtr value, void* ptr, float opt);
typedef void (*AEffectProcessProc)(
    struct AEffect* effect, float** inputs, float** outputs, int32_t frames);
typedef void (*AEffectProcessDoubleProc)(
    struct AEffect* effect, double** inputs, double** outputs, int32_t frames);
typedef void (*AEffectSetParameterProc)(
    struct AEffect* effect, int32_t index, float value);
typedef float (*AEffectGetParameterProc)(struct AEffect* effect, int32_t index);

// The plug-in instance record returned by the module entry point.
struct AEffect {
    int32_t                 magic;          // kArtemisVst2Magic
    AEffectDispatcherProc   dispatcher;
    AEffectProcessProc      process;        // legacy accumulating process
    AEffectSetParameterProc setParameter;
    AEffectGetParameterProc getParameter;
    int32_t                 numPrograms;
    int32_t                 numParams;
    int32_t                 numInputs;
    int32_t                 numOutputs;
    int32_t                 flags;
    VstIntPtr               resvd1;         // host-reserved (we store LoadedPlugin*)
    VstIntPtr               resvd2;
    int32_t                 initialDelay;   // plug-in latency in samples
    int32_t                 realQualities;  // legacy, unused
    int32_t                 offQualities;   // legacy, unused
    float                   ioRatio;        // legacy, unused
    void*                   object;         // plug-in internal
    void*                   user;
    int32_t                 uniqueID;
    int32_t                 version;
    AEffectProcessProc       processReplacing;
    AEffectProcessDoubleProc processDoubleReplacing;
    char                    future[56];
};

// Module entry point: "VSTPluginMain" (legacy fallback export name: "main").
typedef struct AEffect* (*Vst2PluginEntryProc)(audioMasterCallback host);

// AEffect::flags bits the bridge inspects.
enum {
    effFlagsHasEditor     = 1 << 0,
    effFlagsCanReplacing  = 1 << 4,
    effFlagsProgramChunks = 1 << 5,
    effFlagsIsSynth       = 1 << 8,
    effFlagsCanDoubleReplacing = 1 << 12,
};

// Plug-in dispatcher opcodes used by the bridge.
enum {
    effOpen            = 0,
    effClose           = 1,
    effSetProgram      = 2,
    effGetProgram      = 3,
    effGetParamName    = 8,   // ptr: char buffer (>= 32 bytes)
    effSetSampleRate   = 10,  // opt: rate
    effSetBlockSize    = 11,  // value: max frames
    effMainsChanged    = 12,  // value: 0 suspend / 1 resume
    effEditGetRect     = 13,  // ptr: ERect** out
    effEditOpen        = 14,  // ptr: platform window handle (HWND)
    effEditClose       = 15,
    effEditIdle        = 19,
    effGetChunk        = 23,  // index: 0 bank / 1 program; ptr: void** out; ret: size
    effSetChunk        = 24,  // index: 0 bank / 1 program; value: size; ptr: data
    effCanBeAutomated  = 26,  // index: param
    effGetEffectName   = 45,  // ptr: char buffer (>= 32 bytes)
    effGetVendorString = 47,  // ptr: char buffer (>= 64 bytes)
    effGetProductString= 48,  // ptr: char buffer (>= 64 bytes)
    effGetVendorVersion= 49,
    effGetVstVersion   = 58,
    effStartProcess    = 71,
    effStopProcess     = 72,
};

// Host (audioMaster) opcodes the bridge answers.
enum {
    audioMasterAutomate     = 0,  // index: param, opt: value — GUI edit notification
    audioMasterVersion      = 1,  // ret: 2400
    audioMasterCurrentId    = 2,
    audioMasterIdle         = 3,
    audioMasterGetTime      = 7,  // ret: VstTimeInfo* — we return 0 (none)
    audioMasterProcessEvents= 8,
    audioMasterIOChanged    = 13, // plug-in latency/io changed
    audioMasterSizeWindow   = 15, // index: width, value: height
    audioMasterGetSampleRate= 16,
    audioMasterGetBlockSize = 17,
    audioMasterGetInputLatency  = 18,
    audioMasterGetOutputLatency = 19,
    audioMasterGetCurrentProcessLevel = 23,
    audioMasterGetAutomationState     = 24,
    audioMasterGetVendorString  = 32, // ptr: char buffer (>= 64 bytes)
    audioMasterGetProductString = 33, // ptr: char buffer (>= 64 bytes)
    audioMasterGetVendorVersion = 34,
    audioMasterCanDo            = 37, // ptr: capability string
    audioMasterUpdateDisplay    = 42,
};

// Editor rectangle returned by effEditGetRect.
typedef struct ERect {
    int16_t top;
    int16_t left;
    int16_t bottom;
    int16_t right;
} ERect;

#ifdef __cplusplus
}
#endif

#if defined(_WIN32)
#pragma pack(pop)
#endif

#endif /* ARTEMIS_VST2_H */
