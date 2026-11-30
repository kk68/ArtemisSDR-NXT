# ArtemisSDR-NXT — Corresponding Source and written offer

ArtemisSDR-NXT is free software under the GNU General Public License version 3
(see `GPL-3.0.txt`). The Windows installer also contains libraries under the
GNU Lesser General Public License (Qt 6.11.1 under LGPL-3.0, FFmpeg 7.1.3 under
LGPL-2.1-or-later, and others listed in `THIRD_PARTY_LICENSES`). This file says
where the Corresponding Source for each of them is.

## ArtemisSDR-NXT

The complete Corresponding Source of every ArtemisSDR-NXT release — including
the build scripts, the installer script and the vendored third-party sources
under `third_party/` — is the GitHub repository

<https://github.com/kk68/ArtemisSDR-NXT>

at the git tag of that release (the tag named on the GitHub release page that
carries the installer).

## FFmpeg 7.1.3

The FFmpeg libraries in the installer (`avcodec-61.dll`, `avformat-61.dll`,
`avutil-59.dll`, `swresample-5.dll`, `swscale-8.dll`) are built from the
unmodified FFmpeg 7.1.3 release. That source is provided as an asset on the same
GitHub release as the installer:

- `ffmpeg-7.1.3.tar.xz` — 11,032,252 bytes
- SHA-256 `f0bf043299db9e3caacb435a712fc541fbb07df613c4b893e8b77e67baf3adbe`
- identical to <https://ffmpeg.org/releases/ffmpeg-7.1.3.tar.xz> (signature
  `ffmpeg-7.1.3.tar.xz.asc`, FFmpeg release signing key
  `FCF9 86EA 15E6 E293 A564 4F10 B432 2F04 D676 58D8`)

The configure options used for the shipped build are listed in
`FFmpeg-NOTICE.txt`.

## Qt 6.11.1

The Qt libraries and plug-ins in the installer are unmodified Qt 6.11.1. The
complete Qt 6.11.1 source is available from the official Qt archive:

<https://download.qt.io/archive/qt/6.11/6.11.1/single/>

- `qt-everywhere-src-6.11.1.tar.xz`
  (SHA-256 `252acef8c5ae68074d91cadba2ee4a83465051bbb970dd26e8f0daa0f3904e03`)
- or `qt-everywhere-src-6.11.1.zip`

## Other components

The sources of the other bundled components are in the ArtemisSDR-NXT
repository under `third_party/`, or at the upstream locations given for each
component in `THIRD_PARTY_LICENSES`.

## Written offer

For at least three (3) years after the last date on which a given version of the
ArtemisSDR-NXT installer is distributed, K0KOZ will provide, to anyone who asks,
a copy of the complete Corresponding Source for that version — the
ArtemisSDR-NXT source, the FFmpeg 7.1.3 source and the Qt 6.11.1 source named
above — on a medium customarily used for software interchange or by download, for
no more than the reasonable cost of physically performing the transfer.

To ask, open an issue at <https://github.com/kk68/ArtemisSDR-NXT/issues> naming
the ArtemisSDR-NXT version you received.
