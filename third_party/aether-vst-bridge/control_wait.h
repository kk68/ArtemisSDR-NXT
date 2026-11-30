// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

// A helper's editor creates a window owned by the host GUI thread. Windows
// sends synchronous messages to that owner during creation/activation. A plain
// kernel wait on the GUI thread deadlocks the helper until the IPC timeout.
// Dispatch only sent messages, never queued input/timers (no reentrant rack
// edits or unloads while the control request owns its shared-memory buffer).
inline DWORD waitForVstControlReply(HANDLE reply, HANDLE process, DWORD timeoutMs)
{
    const HANDLE handles[] = {reply, process};
    const ULONGLONG start = GetTickCount64();
    for (;;) {
        const ULONGLONG elapsed = GetTickCount64() - start;
        const DWORD remaining = elapsed >= timeoutMs ? 0 : timeoutMs - static_cast<DWORD>(elapsed);
        const DWORD result = MsgWaitForMultipleObjectsEx(
            2, handles, remaining, QS_SENDMESSAGE, MWMO_INPUTAVAILABLE);
        if (result != WAIT_OBJECT_0 + 2) {
            return result;
        }
        MSG message;
        PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
        if (GetTickCount64() - start >= timeoutMs) {
            return WAIT_TIMEOUT;
        }
    }
}
