/* SPDX-License-Identifier: MIT
 *
 * dvcodec_abi.h - digital-voice codec plugin interface for ArtemisSDR-NXT.
 *
 * Copyright (c) 2026 ArtemisSDR-NXT contributors
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this file, to deal in it without restriction, including without
 * limitation the rights to use, copy, modify, merge, publish, distribute,
 * sublicense, and/or sell copies, and to permit persons to whom it is
 * furnished to do so, subject to the following condition: the above copyright
 * notice and this permission notice shall be included in all copies.
 * THIS FILE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND.
 *
 * This header is deliberately MIT-licensed, separate from the GPL application,
 * so that anyone can build a codec plugin under the licence of their choice.
 *
 * ArtemisSDR-NXT ships no AMBE / AMBE+2 voice codec. The DMR and Fusion (and
 * later D-STAR) receivers decode call signalling on their own; speech needs
 * a plugin built against this header. See docs/dv-codec-plugins.md.
 *
 * Plugin file name and location (first match wins):
 *   Windows  dvcodec.dll        next to ArtemisSDR-NXT.exe, then
 *                               %LOCALAPPDATA%\ArtemisSDR-NXT\codecs\
 *   Linux    libdvcodec.so      next to the binary, then <app data>/codecs/
 *   macOS    libdvcodec.dylib   next to the binary, then <app data>/codecs/
 *
 * The library must export, with C linkage, the REQUIRED functions below.
 * OPTIONAL functions may be absent; the application checks for them.
 */
#ifndef ARTEMIS_DVCODEC_ABI_H
#define ARTEMIS_DVCODEC_ABI_H

#ifdef __cplusplus
extern "C" {
#endif

/* ABI version returned by dvcodec_abi(). Bumped only for incompatible changes;
 * new optional functions do not change it. */
#define DVCODEC_ABI_VERSION 1

/* Codec modes, passed to dvcodec_open() and reported by dvcodec_modes().
 *
 * DVCODEC_MODE_DMR_AMBE2
 *   DMR (ETSI TS 102 361-1) AMBE+2 3600x2450 voice frame as carried on air:
 *   72 bits, still interleaved and FEC-protected, in transmission order,
 *   packed MSB first into 9 bytes. Frame 1 of a burst is bits 0-71, frame 2
 *   is bits 72-107 followed by 156-191, frame 3 is bits 192-263.
 *   The plugin deinterleaves, corrects and descrambles.
 *
 * DVCODEC_MODE_DSTAR_AMBE
 *   D-STAR AMBE 3600x2400 voice frame: the 72 voice bits of one D-STAR voice
 *   frame in transmission order (after the air scrambler is removed), packed
 *   MSB first into 9 bytes. Reserved: the application does not use it yet.
 *
 * DVCODEC_MODE_AMBE2_PARAMS
 *   AMBE+2 3600x2450 voice parameters with all channel coding already
 *   removed: 49 bits in the order C0 (12), C1 (12), C2 (11), C3 (14), each
 *   MSB first (mbelib's ambe_d order), packed MSB first into 7 bytes; the
 *   last 7 bits are zero. Used for Yaesu System Fusion V/D mode 2 ("DN"),
 *   whose voice channel carries these bits behind repetition and whitening
 *   that the application undoes. */
#define DVCODEC_MODE_DMR_AMBE2    1
#define DVCODEC_MODE_DSTAR_AMBE   2
#define DVCODEC_MODE_AMBE2_PARAMS 3

/* Frame sizes in bytes, by mode. dvcodec_decode() reads exactly this many. */
#define DVCODEC_FRAME_BYTES_DMR_AMBE2    9
#define DVCODEC_FRAME_BYTES_DSTAR_AMBE   9
#define DVCODEC_FRAME_BYTES_AMBE2_PARAMS 7
#define DVCODEC_FRAME_BYTES_MAX          9

#define DVCODEC_PCM_SAMPLES    160  /* one 20 ms frame of speech */
#define DVCODEC_PCM_RATE_HZ    8000 /* signed 16-bit mono */

/* Export macro for plugin authors. */
#if defined(_WIN32)
#  define DVCODEC_EXPORT __declspec(dllexport)
#else
#  define DVCODEC_EXPORT __attribute__((visibility("default")))
#endif

/* ---- REQUIRED --------------------------------------------------------- */

/* Returns DVCODEC_ABI_VERSION. */
typedef int (*dvcodec_abi_fn)(void);

/* Human-readable name shown in the application, UTF-8, static storage. */
typedef const char* (*dvcodec_name_fn)(void);

/* Opens one decoder for one voice stream. Returns NULL if the mode is not
 * supported. The application opens one handle per stream and calls it from
 * one thread at a time; different handles may be used concurrently. */
typedef void* (*dvcodec_open_fn)(int mode);

/* Decodes one 20 ms frame (DVCODEC_FRAME_BYTES_* for the handle's mode) into
 * DVCODEC_PCM_SAMPLES samples at DVCODEC_PCM_RATE_HZ. Returns the number of corrected bit errors (>= 0), or -1 if the frame was
 * unusable. On -1 the plugin should still fill pcm (silence or a repeat of
 * the previous frame); the application may discard it. */
typedef int (*dvcodec_decode_fn)(void* handle, const unsigned char* frame,
                                 short pcm[DVCODEC_PCM_SAMPLES]);

/* Releases a handle from dvcodec_open(). */
typedef void (*dvcodec_close_fn)(void* handle);

/* ---- OPTIONAL --------------------------------------------------------- */

/* Bitmask of supported modes: bit (1 << mode). If absent, the application
 * assumes DVCODEC_MODE_DMR_AMBE2 only. */
typedef unsigned (*dvcodec_modes_fn)(void);

/* Reserved for transmit: encodes DVCODEC_PCM_SAMPLES samples into one frame
 * in the same format dvcodec_decode() accepts for the handle's mode. Returns
 * 0 on success, -1 on failure. Not used by the application yet. */
typedef int (*dvcodec_encode_fn)(void* handle, const short pcm[DVCODEC_PCM_SAMPLES],
                                 unsigned char* frame);

/* Exported symbol names. */
#define DVCODEC_SYM_ABI    "dvcodec_abi"
#define DVCODEC_SYM_NAME   "dvcodec_name"
#define DVCODEC_SYM_OPEN   "dvcodec_open"
#define DVCODEC_SYM_DECODE "dvcodec_decode"
#define DVCODEC_SYM_CLOSE  "dvcodec_close"
#define DVCODEC_SYM_MODES  "dvcodec_modes"
#define DVCODEC_SYM_ENCODE "dvcodec_encode"

#ifdef __cplusplus
}
#endif

#endif /* ARTEMIS_DVCODEC_ABI_H */
