#include "WindowsCrashHandler.h"

#ifdef Q_OS_WIN

#include <windows.h>
#include <dbghelp.h>

#include <intrin.h>

#include <algorithm>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <exception>

namespace AetherSDR {
namespace {

// Everything the handler needs is captured at install time. The handler
// itself runs after the process is already broken: no Qt, no allocation,
// no locks it does not own, and as little stack as it can manage (a stack
// overflow lands here on the exhausted stack).
wchar_t g_logDirectory[MAX_PATH] = {};
wchar_t g_activeLogPath[MAX_PATH] = {};
char g_version[64] = {};
LONG g_entered = 0;

using MiniDumpWriteDumpFn = BOOL(WINAPI*)(HANDLE, DWORD, HANDLE, MINIDUMP_TYPE,
                                          PMINIDUMP_EXCEPTION_INFORMATION,
                                          PMINIDUMP_USER_STREAM_INFORMATION,
                                          PMINIDUMP_CALLBACK_INFORMATION);

void appendToLog(const char* text, size_t length)
{
    if (g_activeLogPath[0] != L'\0') {
        HANDLE file = ::CreateFileW(g_activeLogPath, FILE_APPEND_DATA,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                    nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            ::WriteFile(file, text, static_cast<DWORD>(length), &written, nullptr);
            ::FlushFileBuffers(file);
            ::CloseHandle(file);
        }
    }
    ::fwrite(text, 1, length, stderr);
    ::fflush(stderr);
}

// Writes crash-<local time>.dmp beside the logs. Returns the path length
// (0 on failure) and leaves the path in dumpPath for the log line.
size_t writeMinidump(EXCEPTION_POINTERS* exception, wchar_t* dumpPath, size_t dumpPathSize)
{
    if (g_logDirectory[0] == L'\0') {
        return 0;
    }
    SYSTEMTIME now{};
    ::GetLocalTime(&now);
    const int n = ::_snwprintf_s(dumpPath, dumpPathSize, _TRUNCATE,
                                 L"%s\\crash-%04u%02u%02u-%02u%02u%02u.dmp",
                                 g_logDirectory, now.wYear, now.wMonth, now.wDay,
                                 now.wHour, now.wMinute, now.wSecond);
    if (n <= 0) {
        return 0;
    }
    HMODULE dbghelp = ::LoadLibraryW(L"dbghelp.dll");
    if (dbghelp == nullptr) {
        return 0;
    }
    const auto writeDump = reinterpret_cast<MiniDumpWriteDumpFn>(
        ::GetProcAddress(dbghelp, "MiniDumpWriteDump"));
    if (writeDump == nullptr) {
        return 0;
    }
    HANDLE file = ::CreateFileW(dumpPath, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return 0;
    }
    MINIDUMP_EXCEPTION_INFORMATION info{};
    info.ThreadId = ::GetCurrentThreadId();
    info.ExceptionPointers = exception;
    info.ClientPointers = FALSE;
    // Stacks of every thread plus the memory they point at: enough for a
    // stack walk with local variables, small enough to attach to a report.
    // Not the data segments: with the speech and NR runtimes loaded those
    // alone made the dump 240 MB (measured 2026-09-30).
    const auto type = static_cast<MINIDUMP_TYPE>(
        MiniDumpWithIndirectlyReferencedMemory | MiniDumpWithThreadInfo
        | MiniDumpWithUnloadedModules);
    const BOOL ok = writeDump(::GetCurrentProcess(), ::GetCurrentProcessId(), file, type,
                              exception != nullptr ? &info : nullptr, nullptr, nullptr);
    ::CloseHandle(file);
    if (!ok) {
        ::DeleteFileW(dumpPath);
        return 0;
    }
    return static_cast<size_t>(n);
}

void recordCrash(EXCEPTION_POINTERS* exception, const char* what)
{
    // One report per process. A second fault while reporting (the handler
    // itself faulting, or another thread crashing at the same time) must not
    // recurse into a half-written dump.
    if (::InterlockedCompareExchange(&g_entered, 1, 0) != 0) {
        return;
    }

    DWORD code = 0;
    const void* address = nullptr;
    if (exception != nullptr && exception->ExceptionRecord != nullptr) {
        code = exception->ExceptionRecord->ExceptionCode;
        address = exception->ExceptionRecord->ExceptionAddress;
    } else {
        address = _ReturnAddress();
    }

    char module[MAX_PATH] = {};
    unsigned long long offset = 0;
    HMODULE handle = nullptr;
    if (address != nullptr
        && ::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS
                                    | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                static_cast<LPCWSTR>(address), &handle)
        && handle != nullptr) {
        ::GetModuleFileNameA(handle, module, sizeof(module));
        offset = reinterpret_cast<unsigned long long>(address)
               - reinterpret_cast<unsigned long long>(handle);
    }
    const char* moduleName = module;
    for (const char* p = module; *p != '\0'; ++p) {
        if (*p == '\\' || *p == '/') {
            moduleName = p + 1;
        }
    }

    wchar_t dumpPath[MAX_PATH] = {};
    const size_t dumpLength = writeMinidump(exception, dumpPath, MAX_PATH);
    char dumpNarrow[MAX_PATH] = {};
    if (dumpLength > 0) {
        ::WideCharToMultiByte(CP_UTF8, 0, dumpPath, -1, dumpNarrow, sizeof(dumpNarrow),
                              nullptr, nullptr);
    }

    SYSTEMTIME now{};
    ::GetLocalTime(&now);
    char line[1024];
    const int length = ::_snprintf_s(
        line, sizeof(line), _TRUNCATE,
        "[%02u:%02u:%02u.%03u] CRT aether.crash: %s: code 0x%08lX at %p, "
        "%s+0x%llX, thread %lu, version %s, minidump %s\n",
        now.wHour, now.wMinute, now.wSecond, now.wMilliseconds,
        what, static_cast<unsigned long>(code), address,
        moduleName[0] != '\0' ? moduleName : "(no module)", offset,
        static_cast<unsigned long>(::GetCurrentThreadId()), g_version,
        dumpLength > 0 ? dumpNarrow : "(not written)");
    if (length > 0) {
        appendToLog(line, static_cast<size_t>(length));
    }
}

LONG WINAPI unhandledExceptionFilter(EXCEPTION_POINTERS* exception)
{
    recordCrash(exception, "unhandled exception");
    // Let Windows finish the job (Event Viewer entry, WER, an attached
    // debugger) exactly as it would have without this filter.
    return EXCEPTION_CONTINUE_SEARCH;
}

// abort() on the UCRT fast-fails past the unhandled-exception filter, so
// std::terminate (an exception escaping a Qt slot or a thread), a pure
// virtual call and a CRT invalid-parameter report all need their own hook.
// None of these carries an EXCEPTION_POINTERS; the dump captures the
// current thread's stack, which is the interesting one.
[[noreturn]] void terminateHandler()
{
    recordCrash(nullptr, "std::terminate");
    ::abort();
}

void abortSignalHandler(int)
{
    recordCrash(nullptr, "abort");
}

void purecallHandler()
{
    recordCrash(nullptr, "pure virtual call");
    ::abort();
}

void invalidParameterHandler(const wchar_t*, const wchar_t*, const wchar_t*, unsigned int,
                             uintptr_t)
{
    recordCrash(nullptr, "CRT invalid parameter");
    ::abort();
}

} // namespace

void installWindowsCrashHandler(const QString& logDirectory, const QString& activeLogPath,
                                const QString& applicationVersion)
{
    // A path longer than the fixed buffer is dropped rather than truncated:
    // a truncated path would put the evidence somewhere unexpected.
    const auto capture = [](const QString& path, wchar_t* target) {
        const QString native = QString(path).replace(QLatin1Char('/'), QLatin1Char('\\'));
        if (native.isEmpty() || native.size() >= MAX_PATH) {
            target[0] = L'\0';
            return;
        }
        const qsizetype length = native.toWCharArray(target);
        target[length] = L'\0';
    };
    capture(logDirectory, g_logDirectory);
    capture(activeLogPath, g_activeLogPath);
    const QByteArray version = applicationVersion.toUtf8();
    ::strncpy_s(g_version, version.constData(), _TRUNCATE);

    ::SetUnhandledExceptionFilter(unhandledExceptionFilter);
    std::set_terminate(terminateHandler);
    ::signal(SIGABRT, abortSignalHandler);
    ::_set_purecall_handler(purecallHandler);
    ::_set_invalid_parameter_handler(invalidParameterHandler);
}

} // namespace AetherSDR

#else

namespace AetherSDR {

void installWindowsCrashHandler(const QString&, const QString&, const QString&) {}

} // namespace AetherSDR

#endif
