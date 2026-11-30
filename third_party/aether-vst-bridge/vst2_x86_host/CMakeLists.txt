# artemis-vst2-x86-host — 32-bit VST2 helper process.
#
# Vendored from ArtemisSDR-Next native/vst2_x86_host (GPL-2.0-or-later).
# NOT built by the AetherSDR root CMake in this phase: it MUST be configured
# as a separate 32-bit build (the whole point is hosting x86 plug-ins the x64
# app cannot load), e.g. under a vcvars32 prompt:
#   cmake -S third_party/aether-vst-bridge/vst2_x86_host -B build-vst2-x86 -G Ninja
#   cmake --build build-vst2-x86
# The bridge looks for the exe next to the executable that contains it
# (AetherSDR.exe / aether-vst-smoke.exe) — see av2b_launch_and_load in
# ../clear_vst3_bridge.cpp — so stage artemis-vst2-x86-host.exe beside it.
cmake_minimum_required(VERSION 3.20)
project(artemis_vst2_x86_host CXX)

if(NOT WIN32)
    message(FATAL_ERROR "artemis-vst2-x86-host is Windows-only")
endif()
if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "artemis-vst2-x86-host must be built 32-bit (use vcvars32 / -A Win32)")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(artemis-vst2-x86-host WIN32 main.cpp)
target_compile_definitions(artemis-vst2-x86-host PRIVATE UNICODE _UNICODE)
# Static CRT so the exe has zero runtime deps on target machines.
set_property(TARGET artemis-vst2-x86-host PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
target_link_libraries(artemis-vst2-x86-host PRIVATE user32 shell32)
