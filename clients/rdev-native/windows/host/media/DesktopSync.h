#pragma once
#include <windows.h>
#include <wtsapi32.h>
#include <string>

namespace tv {

struct DesktopSyncState {
    bool changed = false;
    bool attachedToInput = false;
    bool isSecure = false;
    bool mismatch = false;
    DWORD lastError = ERROR_SUCCESS;
};

inline std::wstring desktopObjectName(HDESK desk, DWORD* errOut = nullptr) {
    if (errOut) *errOut = ERROR_SUCCESS;
    if (!desk) {
        if (errOut) *errOut = ERROR_INVALID_HANDLE;
        return {};
    }
    DWORD needed = 0;
    if (!GetUserObjectInformationW(desk, UOI_NAME, nullptr, 0, &needed)) {
        const DWORD err = GetLastError();
        if (err != ERROR_INSUFFICIENT_BUFFER || needed == 0) {
            if (errOut) *errOut = err != ERROR_SUCCESS ? err : ERROR_GEN_FAILURE;
            return {};
        }
    }
    if (!needed) {
        if (errOut) *errOut = ERROR_GEN_FAILURE;
        return {};
    }
    std::wstring name(needed / sizeof(wchar_t), L'\0');
    if (!GetUserObjectInformationW(desk, UOI_NAME, name.data(), needed, &needed)) {
        if (errOut) *errOut = GetLastError();
        return {};
    }
    if (!name.empty() && name.back() == L'\0') name.pop_back();
    if (name.empty() && errOut) *errOut = ERROR_INVALID_DATA;
    return name;
}

// Inspects whether the calling thread is attached to the active input desktop without switching it.
inline DesktopSyncState checkThreadInputDesktop() {
    DesktopSyncState state{};
    HDESK input = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    if (!input) {
        state.lastError = GetLastError();
        return state;
    }

    DWORD inputNameErr = ERROR_SUCCESS;
    const std::wstring inputName = desktopObjectName(input, &inputNameErr);
    CloseDesktop(input);

    HDESK current = GetThreadDesktop(GetCurrentThreadId());
    DWORD currentNameErr = ERROR_SUCCESS;
    const std::wstring currentName = desktopObjectName(current, &currentNameErr);
    if (inputName.empty() || currentName.empty()) {
        state.lastError = inputNameErr != ERROR_SUCCESS ? inputNameErr : currentNameErr;
        return state;
    }

    state.isSecure = (_wcsicmp(inputName.c_str(), L"Default") != 0);
    if (_wcsicmp(inputName.c_str(), currentName.c_str()) == 0) {
        state.attachedToInput = true;
    } else {
        state.mismatch = true;
    }
    return state;
}

// Switches the current thread to the active input desktop and retains the assigned HDESK.
// When ownedOut is provided, transfers handle ownership to the caller (to close after thread exit).
inline DesktopSyncState syncThreadInputDesktopDetailed(HDESK* ownedOut = nullptr) {
    struct Holder {
        HDESK owned = nullptr;
        ~Holder() {
            if (owned) CloseDesktop(owned);
        }
    };

    DesktopSyncState state{};
    HDESK input = OpenInputDesktop(0, FALSE, GENERIC_ALL);
    if (!input) {
        input = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS | DESKTOP_WRITEOBJECTS | DESKTOP_SWITCHDESKTOP);
    }
    if (!input) {
        state.lastError = GetLastError();
        return state;
    }

    DWORD inputNameErr = ERROR_SUCCESS;
    const std::wstring inputName = desktopObjectName(input, &inputNameErr);
    HDESK current = GetThreadDesktop(GetCurrentThreadId());
    const std::wstring currentName = desktopObjectName(current);

    if (!inputName.empty() && !currentName.empty() &&
        _wcsicmp(inputName.c_str(), currentName.c_str()) == 0) {
        CloseDesktop(input);
        state.attachedToInput = true;
        state.isSecure = (_wcsicmp(inputName.c_str(), L"Default") != 0);
        return state;
    }

    if (!SetThreadDesktop(input)) {
        state.lastError = GetLastError();
        state.mismatch = !inputName.empty() && !currentName.empty();
        state.isSecure = !inputName.empty() && (_wcsicmp(inputName.c_str(), L"Default") != 0);
        CloseDesktop(input);
        return state;
    }

    if (ownedOut) {
        if (*ownedOut && *ownedOut != input) {
            CloseDesktop(*ownedOut);
        }
        *ownedOut = input;
    } else {
        thread_local Holder holder;
        if (holder.owned && holder.owned != input) {
            CloseDesktop(holder.owned);
        }
        holder.owned = input;
    }
    state.changed = true;
    state.attachedToInput = true;
    state.isSecure = !inputName.empty() && (_wcsicmp(inputName.c_str(), L"Default") != 0);
    if (inputName.empty() && inputNameErr != ERROR_SUCCESS) {
        state.lastError = inputNameErr;
    }
    return state;
}

inline bool syncThreadInputDesktop() {
    return syncThreadInputDesktopDetailed().changed;
}

// Returns true only when Windows explicitly reports the host process's session is locked.
inline bool isCurrentProcessSessionLocked() {
    WTSINFOEXW* info = nullptr;
    DWORD bytes = 0;
    if (!WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, WTS_CURRENT_SESSION, WTSSessionInfoEx,
                                     reinterpret_cast<LPWSTR*>(&info), &bytes) || !info) {
        return false;
    }
    const bool locked = bytes >= sizeof(WTSINFOEXW) &&
                        info->Level == 1 &&
                        info->Data.WTSInfoExLevel1.SessionFlags == WTS_SESSIONSTATE_LOCK;
    WTSFreeMemory(info);
    return locked;
}

} // namespace tv
