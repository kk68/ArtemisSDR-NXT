/* artemis_export.h — symbol-visibility macro for the WDSP / ChannelMaster
 * shared libraries. ABI-stable name and signature across Win/Mac/Linux.
 *
 * On MSVC: __declspec(dllexport) when WDSP_EXPORTS / CHANNELMASTER_EXPORTS
 * is defined (i.e. when building the lib), __declspec(dllimport) when
 * consuming. On GCC/Clang: __attribute__((visibility("default"))) on export;
 * imports need no annotation.
 *
 * AetherSDR: the VST bridge is linked as a STATIC library straight into the
 * executable (aethercore / aether-vst-smoke), so the acvst_* functions must
 * carry neither dllexport nor dllimport. third_party/aether-vst-bridge/
 * CMakeLists.txt defines AETHER_VST_BRIDGE_STATIC PUBLIC on the target, which
 * collapses ARTEMIS_EXPORT to nothing for the library and every consumer.
 * The original ArtemisSDR-Next branch below is kept so the header stays a
 * drop-in for the upstream sources.
 */
#ifndef ARTEMIS_EXPORT_H
#define ARTEMIS_EXPORT_H

#if defined(AETHER_VST_BRIDGE_STATIC)
#  define ARTEMIS_EXPORT
#elif defined(_WIN32) || defined(__CYGWIN__)
#  if defined(WDSP_EXPORTS) || defined(CHANNELMASTER_EXPORTS) || defined(CLEARVST3_EXPORTS)
#    define ARTEMIS_EXPORT __declspec(dllexport)
#  else
#    define ARTEMIS_EXPORT __declspec(dllimport)
#  endif
#else
#  if __GNUC__ >= 4
#    define ARTEMIS_EXPORT __attribute__((visibility("default")))
#  else
#    define ARTEMIS_EXPORT
#  endif
#endif

#endif /* ARTEMIS_EXPORT_H */
