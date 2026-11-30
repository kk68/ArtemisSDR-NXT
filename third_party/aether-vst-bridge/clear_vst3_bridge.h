#ifndef ARTEMIS_CLEAR_VST3_BRIDGE_H
#define ARTEMIS_CLEAR_VST3_BRIDGE_H

#include <stdint.h>
#include "artemis_export.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ACVST_ABI 1

typedef enum acvst_status_t {
    ACVST_OK                    = 0,
    ACVST_ABI_MISMATCH          = 1,
    ACVST_FILE_NOT_FOUND        = 2,
    ACVST_NOT_A_VST3            = 3,
    ACVST_NO_AUDIO_EFFECT_CLASS = 4,
    ACVST_ACTIVATE_FAILED       = 5,
    ACVST_INVALID_HANDLE        = 6,
    ACVST_INVALID_ARGUMENTS     = 7,
    ACVST_NOT_IMPLEMENTED       = 8,
    ACVST_UNSUPPORTED_PRECISION = 9,
    ACVST_OTHER                 = 255
} acvst_status_t;

typedef void* acvst_handle_t;

/* Parameter metadata snapshot for host-side diagnostics/smoke tests.
 * Fixed layout — append-only if it ever grows (the .NET side mirrors it). */
typedef struct acvst_param_info_t {
    uint32_t id;
    int32_t  flags;               /* Steinberg::Vst::ParameterInfo::flags */
    double   default_normalized;
    double   current_normalized;  /* controller->getParamNormalized at query time */
    char     title[128];          /* UTF-8, NUL-terminated, truncated */
} acvst_param_info_t;

ARTEMIS_EXPORT int32_t acvst_init(int32_t abi);
ARTEMIS_EXPORT int32_t acvst_load_clear_vst3(
    const char* path,
    int32_t channels,
    int32_t sample_rate,
    int32_t max_block_size,
    acvst_handle_t* out_handle);

/* Load one specific audio-effect class out of a VST3 module. `class_uid`
 * is the 32-hex-character class ID as acvst_describe reports it (case
 * insensitive); NULL or empty falls back to the first audio-effect class,
 * exactly like acvst_load_clear_vst3. Shell modules such as Waves'
 * WaveShell expose dozens of plug-ins from one file, so this is the only
 * way to pick one of them deliberately. */
ARTEMIS_EXPORT int32_t acvst_load_clear_vst3_class(
    const char* path,
    const char* class_uid,
    int32_t channels,
    int32_t sample_rate,
    int32_t max_block_size,
    acvst_handle_t* out_handle);

/* Enumerate the audio-effect classes a VST3 module exports, without
 * activating any of them. Writes a UTF-8 JSON array of
 * {"uid","name","category","vendor"} objects into out_json (NUL-terminated,
 * truncated to out_cap-1 bytes; *out_len receives the untruncated length so
 * a caller can retry with a bigger buffer). Loads and unloads the module on
 * the calling thread. */
ARTEMIS_EXPORT int32_t acvst_describe(
    const char* path,
    char* out_json,
    int32_t out_cap,
    int32_t* out_len);

/* Load a VST 2.x effect DLL (clean-room hosting, Windows-only for now).
 * The returned handle supports the same process/editor/state/param/unload
 * calls as a VST3 handle. */
ARTEMIS_EXPORT int32_t acvst_load_vst2(
    const char* path,
    int32_t channels,
    int32_t sample_rate,
    int32_t max_block_size,
    acvst_handle_t* out_handle);
ARTEMIS_EXPORT int32_t acvst_process(
    acvst_handle_t handle,
    const float* input,
    float* output,
    int32_t frames);
ARTEMIS_EXPORT int32_t acvst_editor_open(acvst_handle_t handle, const char* title);
ARTEMIS_EXPORT int32_t acvst_editor_close(acvst_handle_t handle);
ARTEMIS_EXPORT int32_t acvst_editor_is_open(acvst_handle_t handle);
ARTEMIS_EXPORT int32_t acvst_load_state_file(acvst_handle_t handle, const char* path);
ARTEMIS_EXPORT int32_t acvst_save_state_file(acvst_handle_t handle, const char* path);
ARTEMIS_EXPORT int32_t acvst_get_latency_samples(acvst_handle_t handle);
ARTEMIS_EXPORT int32_t acvst_unload(acvst_handle_t handle);
ARTEMIS_EXPORT int32_t acvst_shutdown(void);

/* Queue a normalized [0,1] parameter edit into the plug-in; applied by the
 * next processed block (same queue the editor's performEdit() feeds). */
ARTEMIS_EXPORT int32_t acvst_set_process_grace_ms(
    acvst_handle_t handle,
    int32_t ms);

ARTEMIS_EXPORT int32_t acvst_set_param(
    acvst_handle_t handle,
    uint32_t param_id,
    double normalized);

/* Parameter enumeration (Windows: marshaled to the plug-in UI thread; creates
 * the edit controller on first use). Diagnostics/smoke-test surface. */
ARTEMIS_EXPORT int32_t acvst_get_param_count(acvst_handle_t handle, int32_t* out_count);
ARTEMIS_EXPORT int32_t acvst_get_param_info(
    acvst_handle_t handle,
    int32_t index,
    acvst_param_info_t* out_info);

/* Process-wide diagnostics log. Pass an absolute file path to append
 * state-persistence + editor diagnostics there (in addition to stderr);
 * NULL or empty disables the file sink. */
ARTEMIS_EXPORT int32_t acvst_set_log_path(const char* path);

/* Owner window (HWND) for subsequently-opened editors. An owned window
 * always stays above its owner, so editors opened with the host main
 * window as owner can never fall behind the host UI — without being
 * system-wide topmost. NULL clears. Windows-only. */
ARTEMIS_EXPORT int32_t acvst_set_editor_owner(acvst_handle_t handle, void* owner_hwnd);

#ifdef __cplusplus
}
#endif

#endif /* ARTEMIS_CLEAR_VST3_BRIDGE_H */
