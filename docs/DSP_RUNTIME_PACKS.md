# Optional DSP runtime packs (Windows)

NR4 and DFNR use the same download-on-demand product model as BNR: the Aether
binary contains the feature integration and installer UI, while redistributable
native runtime files are installed into the current user's local application
data directory only when requested.

## NR4

- Source: official FFTW 3.3.5 Windows x64 archive
- URL: `https://fftw.org/pub/fftw/fftw-3.3.5-dll64.zip`
- SHA-256: `cfd88dc0e8d7001115ea79e069a2c695d52c8947f5b4f3b7ac54a192756f439f`
- Required payload: `libfftw3f-3.dll`

## DFNR

- Source: pinned ArtemisSDR-NXT DeepFilterNet Windows x64 release archive
- URL: `https://github.com/ten9876/ArtemisSDR-NXT/releases/download/dfnr-libs/libdeepfilter-windows-x86_64.tar.gz`
- SHA-256: `61541e9bb215c163d19baf91d63c24bc013850b3a502fcf7d2956595e012195a`
- Required payload: `deepfilter.dll`
- Model: DeepFilterNet3 ONNX model; this build also embeds the model resource.

## Installation contract

1. Download into a per-user temporary file.
2. Hash bytes while downloading and reject any SHA-256 mismatch.
3. Extract off the GUI thread into a staging directory.
4. Search recursively for and validate the required runtime DLL.
5. Atomically rename staging to `current` and write `receipt.json`.
6. On the next launch, prepend verified `current` directories to the process
   DLL search path before `AudioEngine` can instantiate optional DSP filters.

The Windows linker marks `libfftw3f-3.dll` and `deepfilter.dll` as delay-load
dependencies. Consequently Aether starts and exposes the installer when either
runtime is missing. NR4/DFNR selection opens the relevant page but cannot
activate processing until a pack was present at startup.
