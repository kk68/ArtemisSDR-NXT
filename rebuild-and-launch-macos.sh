#!/usr/bin/env bash
set -euo pipefail

repo_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
build_dir="$repo_dir/build"
qt_root="${AETHER_QT_ROOT:-$HOME/Qt/6.8.3/macos}"
mode="build-and-run"
target="AetherSDR"
build_type="RelWithDebInfo"
jobs="$(sysctl -n hw.logicalcpu)"

usage() {
    cat <<'EOF'
Usage: ./rebuild-and-launch-macos.sh [options]

Modes (choose at most one):
  --build-only            Configure and build without launching
  --run-only              Launch the existing app without building
  --build-and-run         Configure, build, and launch (default)

Build options:
  --setup-dfnr            Download/verify DFNR before configuring
  --target NAME           Build a CMake target (default: AetherSDR)
  --jobs NUMBER           Parallel build jobs (default: logical CPU count)
  --build-type TYPE       CMake build type (default: RelWithDebInfo)
  --qt-root PATH          Qt kit root (default: ~/Qt/6.8.3/macos)
  -h, --help              Show this help

Environment:
  AETHER_QT_ROOT          Alternative default Qt kit root
EOF
}

setup_dfnr=false

while (($# > 0)); do
    case "$1" in
        --build-only)
            mode="build-only"
            shift
            ;;
        --run-only)
            mode="run-only"
            shift
            ;;
        --build-and-run)
            mode="build-and-run"
            shift
            ;;
        --target)
            target="${2:?--target requires a value}"
            shift 2
            ;;
        --setup-dfnr)
            setup_dfnr=true
            shift
            ;;
        --jobs)
            jobs="${2:?--jobs requires a value}"
            shift 2
            ;;
        --build-type)
            build_type="${2:?--build-type requires a value}"
            shift 2
            ;;
        --qt-root)
            qt_root="${2:?--qt-root requires a value}"
            shift 2
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            echo "Unknown option: $1" >&2
            usage >&2
            exit 2
            ;;
    esac
done

app_path="$build_dir/AetherSDR.app"

if [[ "$mode" != "run-only" ]]; then
    if [[ ! -x "$qt_root/bin/qmake" ]]; then
        echo "Qt was not found at $qt_root" >&2
        echo "Pass --qt-root PATH or set AETHER_QT_ROOT." >&2
        exit 1
    fi

    export CMAKE_PREFIX_PATH="$qt_root${CMAKE_PREFIX_PATH:+:$CMAKE_PREFIX_PATH}"
    export PATH="$qt_root/bin:$PATH"

    if [[ "$setup_dfnr" == true ]]; then
        (
            cd "$repo_dir"
            MACOSX_DEPLOYMENT_TARGET=15.4 bash scripts/setup/setup-deepfilter.sh
        )
    fi

    # Qt 6.8.3 still links Apple's legacy AGL framework. macOS 26's SDK
    # removed it, but Command Line Tools retains a compatible 15.4 SDK.
    legacy_sdk="/Library/Developer/CommandLineTools/SDKs/MacOSX15.4.sdk"
    linker_flags=""
    if [[ -d "$legacy_sdk/System/Library/Frameworks/AGL.framework" ]]; then
        linker_flags="-isysroot $legacy_sdk"
    fi

    cmake -S "$repo_dir" -B "$build_dir" -G Ninja \
        -DCMAKE_BUILD_TYPE="$build_type" \
        -DCMAKE_EXE_LINKER_FLAGS="$linker_flags" \
        -DENABLE_ASR=OFF
    cmake --build "$build_dir" --target "$target" --parallel "$jobs"
fi

if [[ "$mode" != "build-only" ]]; then
    if [[ "$target" != "AetherSDR" && "$mode" == "build-and-run" ]]; then
        echo "Built target '$target'; not launching because it is not AetherSDR."
        exit 0
    fi
    if [[ ! -d "$app_path" ]]; then
        echo "No built application found at $app_path" >&2
        echo "Run this script with --build-only or --build-and-run first." >&2
        exit 1
    fi
    open "$app_path"
fi
