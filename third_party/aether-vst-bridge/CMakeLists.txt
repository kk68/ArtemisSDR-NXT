# third_party/aether-vst-bridge — VST2/VST3 plug-in host bridge, vendored from
# ArtemisSDR-Next (native/clear_vst3_bridge, GPL-2.0-or-later). See README.md
# for provenance, licence and the C API summary.
#
# Built as a STATIC library that aethercore (and the aether-vst-smoke CLI)
# link directly; nothing here is exported as a DLL. The Steinberg VST3 SDK
# (MIT) comes from the git submodule at third_party/vst3sdk — only its
# base/, pluginterfaces/ and public.sdk/ sub-submodules are needed; vstgui4
# is deliberately never initialised.
#
# Windows-only in this phase: the bridge's editor hosting is the proven Win32
# STA/message-pump path. Its macOS/Linux editor code sits behind __APPLE__ /
# __linux__ guards in clear_vst3_bridge.cpp and never compiles here.

if(NOT WIN32)
    message(FATAL_ERROR "aether_vst_bridge is Windows-only in this phase; gate the add_subdirectory on WIN32")
endif()

set(AETHER_VST3SDK_DIR "${CMAKE_SOURCE_DIR}/third_party/vst3sdk"
    CACHE PATH "Path to the Steinberg VST3 SDK submodule")

if(NOT EXISTS "${AETHER_VST3SDK_DIR}/pluginterfaces/vst/ivstcomponent.h"
   OR NOT EXISTS "${AETHER_VST3SDK_DIR}/public.sdk/source/vst/hosting/module.cpp"
   OR NOT EXISTS "${AETHER_VST3SDK_DIR}/base/source/fobject.cpp")
    message(FATAL_ERROR
        "VST3 SDK not found at ${AETHER_VST3SDK_DIR}. Run:\n"
        "  git submodule update --init third_party/vst3sdk\n"
        "  git -C third_party/vst3sdk submodule update --init base pluginterfaces public.sdk")
endif()

# The exact SDK translation units the bridge needs (same list ArtemisSDR-Next
# compiles): hosting helpers, string/stream utilities and the base object
# model. Everything else in the SDK (plug-in side, vstgui, validator) stays out.
set(AETHER_VST3SDK_SOURCES
    ${AETHER_VST3SDK_DIR}/public.sdk/source/vst/hosting/module.cpp
    ${AETHER_VST3SDK_DIR}/public.sdk/source/vst/hosting/module_win32.cpp
    ${AETHER_VST3SDK_DIR}/public.sdk/source/vst/hosting/hostclasses.cpp
    ${AETHER_VST3SDK_DIR}/public.sdk/source/vst/hosting/processdata.cpp
    ${AETHER_VST3SDK_DIR}/public.sdk/source/vst/hosting/parameterchanges.cpp
    ${AETHER_VST3SDK_DIR}/public.sdk/source/vst/hosting/pluginterfacesupport.cpp
    ${AETHER_VST3SDK_DIR}/public.sdk/source/vst/hosting/eventlist.cpp
    ${AETHER_VST3SDK_DIR}/public.sdk/source/common/commonstringconvert.cpp
    ${AETHER_VST3SDK_DIR}/public.sdk/source/common/commoniids.cpp
    ${AETHER_VST3SDK_DIR}/public.sdk/source/common/memorystream.cpp
    ${AETHER_VST3SDK_DIR}/public.sdk/source/vst/vstinitiids.cpp
    ${AETHER_VST3SDK_DIR}/public.sdk/source/vst/utility/stringconvert.cpp
    ${AETHER_VST3SDK_DIR}/pluginterfaces/base/coreiids.cpp
    ${AETHER_VST3SDK_DIR}/pluginterfaces/base/conststringtable.cpp
    ${AETHER_VST3SDK_DIR}/pluginterfaces/base/funknown.cpp
    ${AETHER_VST3SDK_DIR}/pluginterfaces/base/ustring.cpp
    ${AETHER_VST3SDK_DIR}/base/source/baseiids.cpp
    ${AETHER_VST3SDK_DIR}/base/source/fobject.cpp
    ${AETHER_VST3SDK_DIR}/base/source/fbuffer.cpp
    ${AETHER_VST3SDK_DIR}/base/source/fstring.cpp
    ${AETHER_VST3SDK_DIR}/base/source/updatehandler.cpp
    ${AETHER_VST3SDK_DIR}/base/thread/source/flock.cpp
    ${AETHER_VST3SDK_DIR}/base/source/fdebug.cpp
)

add_library(aether_vst_bridge STATIC
    clear_vst3_bridge.cpp
    clear_vst3_bridge.h
    artemis_vst2.h
    artemis_vst2_ipc.h
    artemis_export.h
    ${AETHER_VST3SDK_SOURCES}
)

# The SDK is validated at C++17 (module_win32.cpp calls path::u8string(),
# whose return type changes to std::u8string under C++20 and no longer
# converts to std::string), so this target compiles at 17 regardless of the
# root's C++20 default. The public header is plain C and consumer-standard
# agnostic. No Qt in the bridge: switch off the root's global AUTOMOC/UIC/RCC.
set_target_properties(aether_vst_bridge PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    AUTOMOC OFF
    AUTOUIC OFF
    AUTORCC OFF
)

target_include_directories(aether_vst_bridge
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
    PRIVATE
        ${AETHER_VST3SDK_DIR}
)

# AETHER_VST_BRIDGE_STATIC is PUBLIC so consumers see plain (non-dllimport)
# acvst_* declarations. The SDK insists on exactly one of DEVELOPMENT/RELEASE
# (pluginterfaces/base/fplatform.h); pin it to the configuration instead of
# relying on NDEBUG leaking through.
target_compile_definitions(aether_vst_bridge
    PUBLIC
        AETHER_VST_BRIDGE_STATIC
    PRIVATE
        $<$<CONFIG:Debug>:DEVELOPMENT=1>
        $<$<NOT:$<CONFIG:Debug>>:RELEASE=1>
)

set_target_properties(aether_vst_bridge PROPERTIES
    POSITION_INDEPENDENT_CODE ON
)

if(MSVC)
    # Third-party code: keep its warnings out of the project's build log.
    set_source_files_properties(${AETHER_VST3SDK_SOURCES} PROPERTIES COMPILE_OPTIONS "/w")
endif()

# user32: editor window + message pump; ole32: OleInitialize for VSTGUI
# based plug-ins. PRIVATE is enough for a static library — CMake carries them
# to the final executable link behind $<LINK_ONLY:>.
target_link_libraries(aether_vst_bridge PRIVATE user32 ole32)
