/* SPDX-License-Identifier: MIT
 *
 * Test-only dvcodec plugin: no vocoder. Each "decoded" frame is a 1 kHz tone
 * whose amplitude is the frame's first byte times 64, so the loader test can
 * check that frames and samples pass through the ABI intact. It also serves
 * as a minimal example of the interface in sdk/dvcodec/dvcodec_abi.h.
 */
#include "dvcodec/dvcodec_abi.h"

#include <stdlib.h>

typedef struct { int mode; unsigned phase; } ToneDecoder;

/* One period of a 1 kHz sine at 8 kHz, scaled to +/-1000. */
static const short kSine[8] = { 0, 707, 1000, 707, 0, -707, -1000, -707 };

DVCODEC_EXPORT int dvcodec_abi(void) { return DVCODEC_ABI_VERSION; }

DVCODEC_EXPORT const char* dvcodec_name(void) { return "Test tone plugin"; }

DVCODEC_EXPORT unsigned dvcodec_modes(void) { return 1u << DVCODEC_MODE_DMR_AMBE2; }

DVCODEC_EXPORT void* dvcodec_open(int mode)
{
    if (mode != DVCODEC_MODE_DMR_AMBE2)
        return NULL;
    ToneDecoder* d = (ToneDecoder*)calloc(1, sizeof(ToneDecoder));
    if (d)
        d->mode = mode;
    return d;
}

DVCODEC_EXPORT int dvcodec_decode(void* handle, const unsigned char* frame,
                                  short pcm[DVCODEC_PCM_SAMPLES])
{
    ToneDecoder* d = (ToneDecoder*)handle;
    const int scale = frame[0];
    for (int i = 0; i < DVCODEC_PCM_SAMPLES; ++i)
        pcm[i] = (short)(kSine[(d->phase + (unsigned)i) & 7u] * scale / 16);
    d->phase += DVCODEC_PCM_SAMPLES;
    return frame[8] == 0xFF ? -1 : 0;
}

DVCODEC_EXPORT void dvcodec_close(void* handle) { free(handle); }
