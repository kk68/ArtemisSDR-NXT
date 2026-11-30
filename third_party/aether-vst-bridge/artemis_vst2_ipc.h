// SPDX-License-Identifier: GPL-2.0-or-later
//
// artemis_vst2_ipc.h — shared-memory protocol between the x64 bridge DLL
// (client) and the 32-bit VST2 helper process artemis-vst2-x86-host.exe
// (server). One helper process hosts exactly ONE plug-in instance, giving
// per-plugin crash isolation: a dead 32-bit plug-in kills only its helper,
// and the x64 side degrades to dry-through via the chain's per-entry
// fail-open.
//
// Two independent request/response channels share one file mapping:
//   audio   — the realtime block exchange. Client copies the planar input
//             into audio_in, signals <token>-areq, waits <token>-aresp,
//             copies audio_out back. The helper's audio thread never
//             touches the control channel.
//   control — everything else (load/editor/state/params/shutdown),
//             serialized by the client under a mutex.
//
// Events + mapping are Local\ kernel objects named by a per-instance
// token; the client creates them, the helper opens them.

#ifndef ARTEMIS_VST2_IPC_H
#define ARTEMIS_VST2_IPC_H

#include <stdint.h>

#define AV2B_PROTOCOL 1

#define AV2B_MAX_CHANNELS 2
#define AV2B_MAX_BLOCK    4096
/* State blobs (effGetChunk banks) ride in ctrl_buf. 8 MB covers every
 * sampler bank we have ever seen; a plug-in exceeding it fails state
 * save with AV2B_ST_TOO_BIG rather than corrupting the mapping. */
#define AV2B_CTRL_BUF_BYTES (8u * 1024u * 1024u)

/* Kernel object name suffixes (prefix: Local\<token>). */
#define AV2B_SUFFIX_SHM   "-shm"
#define AV2B_SUFFIX_AREQ  "-areq"
#define AV2B_SUFFIX_ARESP "-aresp"
#define AV2B_SUFFIX_CREQ  "-creq"
#define AV2B_SUFFIX_CRESP "-cresp"

enum av2b_op {
    AV2B_OP_NONE            = 0,
    /* ctrl_buf = UTF-8 plug-in path; i32[0]=host channels, i32[1]=rate,
     * i32[2]=max block. Resp: status=acvst_status_t, i32[0]=latency,
     * i32[1]=numParams, i32[2]=plugin flags (has editor bit0, chunks bit1). */
    AV2B_OP_LOAD            = 1,
    /* Resp: ctrl_len bytes of component state in ctrl_buf (chunk or raw
     * param float array — helper decides, same rule as in-proc VST2). */
    AV2B_OP_GET_STATE       = 2,
    /* ctrl_len bytes in ctrl_buf → effSetChunk / raw params. */
    AV2B_OP_SET_STATE       = 3,
    /* ctrl_buf = UTF-8 window title; i64[0] = owner HWND (may be 0). */
    AV2B_OP_EDITOR_OPEN     = 4,
    AV2B_OP_EDITOR_CLOSE    = 5,
    /* Resp: i32[0] = 1 when the editor window is open. */
    AV2B_OP_EDITOR_IS_OPEN  = 6,
    /* i32[0]=param index, f64[0]=value [0,1]. Applied on the helper's
     * audio thread before the next block (same queue rule as in-proc). */
    AV2B_OP_SET_PARAM       = 7,
    /* Resp: i32[0] = numParams. */
    AV2B_OP_GET_PARAM_COUNT = 8,
    /* i32[0]=index. Resp: f64[0]=current value, ctrl_buf=UTF-8 name. */
    AV2B_OP_GET_PARAM_INFO  = 9,
    /* Resp: ctrl_len = numParams * sizeof(float) current values. */
    AV2B_OP_GET_PARAMS      = 10,
    /* ctrl_len = n * sizeof(float): set params 0..n-1. */
    AV2B_OP_SET_PARAMS      = 11,
    /* Helper tears the plug-in down and exits. */
    AV2B_OP_SHUTDOWN        = 12
};

/* LOAD response flag bits (ctrl_i32[2]). */
#define AV2B_FLAG_HAS_EDITOR 0x1
#define AV2B_FLAG_CHUNKS     0x2

#if defined(_WIN32)
#pragma pack(push, 8)
#endif

typedef struct av2b_shared_t {
    uint32_t magic;      /* 'AV2B' = 0x41563242 */
    uint32_t protocol;   /* AV2B_PROTOCOL, stamped by the client */

    /* ---- audio channel (helper audio thread <-> x64 audio thread) ---- */
    int32_t  audio_frames;   /* request: frames in audio_in */
    int32_t  audio_channels; /* request: host planar channel count */
    int32_t  audio_status;   /* response: acvst_status_t */
    int32_t  audio_pad;
    float    audio_in [AV2B_MAX_CHANNELS * AV2B_MAX_BLOCK];
    float    audio_out[AV2B_MAX_CHANNELS * AV2B_MAX_BLOCK];

    /* ---- control channel (helper main thread <-> x64 control) -------- */
    int32_t  ctrl_op;        /* av2b_op */
    int32_t  ctrl_status;    /* response: acvst_status_t */
    int32_t  ctrl_i32[4];
    int64_t  ctrl_i64[2];
    double   ctrl_f64[2];
    uint32_t ctrl_len;       /* payload bytes valid in ctrl_buf */
    uint32_t ctrl_pad;
    char     ctrl_buf[AV2B_CTRL_BUF_BYTES];
} av2b_shared_t;

#define AV2B_MAGIC 0x41563242u

#if defined(_WIN32)
#pragma pack(pop)
#endif

#endif /* ARTEMIS_VST2_IPC_H */
