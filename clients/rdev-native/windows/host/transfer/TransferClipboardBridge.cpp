#include "Transfer.h"
#include "TransferInternal.h"
#include "I18n.h"
#include <algorithm>
#include <vector>

namespace tv {
namespace transfer_detail {

void extractDropPaths(HDROP drop, std::vector<std::wstring>& out, UINT maxEntries) {
    const UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
    const UINT scanCount = std::min(count, maxEntries);
    out.reserve(scanCount);
    for (UINT i = 0; i < scanCount; ++i) {
        const UINT len = DragQueryFileW(drop, i, nullptr, 0);
        if (len == 0 || len >= 32768) continue;
        std::wstring pathBuf(len + 1, L'\0');
        if (!DragQueryFileW(drop, i, pathBuf.data(), len + 1)) continue;
        pathBuf.resize(len);
        out.push_back(std::move(pathBuf));
    }
}

std::vector<std::wstring> parseClipboardFileLines(std::string_view utf8Payload, size_t maxEntries) {
    std::vector<std::wstring> out;
    size_t pos = 0;
    while (pos < utf8Payload.size() && out.size() < maxEntries) {
        const size_t nl = utf8Payload.find('\n', pos);
        std::string_view line = (nl == std::string_view::npos)
            ? utf8Payload.substr(pos)
            : utf8Payload.substr(pos, nl - pos);
        pos = (nl == std::string_view::npos) ? utf8Payload.size() : nl + 1;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (line.empty()) continue;
        bool valid = true;
        for (unsigned char c : line) {
            if (c < 0x20 || c == 0x7F) { valid = false; break; }
        }
        if (!valid) continue;
        std::wstring wide = i18n::toWide(line);
        if (!wide.empty() && wide.size() < 32768) out.push_back(std::move(wide));
    }
    return out;
}

UserClipboardProbeResult readUserSessionClipboardFiles() {
    UserClipboardProbeResult result;
    HANDLE userTok = querySessionUserToken();
    if (!userTok) return result;
    struct HandleGuard { HANDLE h = nullptr; ~HandleGuard() { if (h) CloseHandle(h); } };
    HandleGuard tokGuard{userTok};

    std::wstring exePath(MAX_PATH, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(nullptr, exePath.data(), static_cast<DWORD>(exePath.size()));
        if (n == 0) return result;
        if (n < exePath.size()) { exePath.resize(n); break; }
        if (exePath.size() >= 32768) return result;
        exePath.resize(exePath.size() * 2);
    }

    SECURITY_ATTRIBUTES pipeSa{sizeof(pipeSa), nullptr, TRUE};
    HANDLE rPipe = nullptr, wPipe = nullptr;
    if (!CreatePipe(&rPipe, &wPipe, &pipeSa, 0)) return result;
    HandleGuard rGuard{rPipe}, wGuard{wPipe};
    if (!SetHandleInformation(rPipe, HANDLE_FLAG_INHERIT, 0)) return result;

    SIZE_T attrSize = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attrSize);
    if (attrSize == 0) return result;
    std::vector<BYTE> attrBuf(attrSize);
    auto* attrList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrBuf.data());
    if (!InitializeProcThreadAttributeList(attrList, 1, 0, &attrSize)) return result;
    struct AttrGuard { LPPROC_THREAD_ATTRIBUTE_LIST p; ~AttrGuard() { DeleteProcThreadAttributeList(p); } } attrGuard{attrList};

    HANDLE inheritHandles[1] = {wPipe};
    if (!UpdateProcThreadAttribute(attrList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                   inheritHandles, sizeof(inheritHandles), nullptr, nullptr)) {
        return result;
    }

    std::wstring cmd = L"\"" + exePath + L"\" --read-clipboard-files";
    wchar_t desk[] = L"winsta0\\default";
    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof(si);
    si.StartupInfo.lpDesktop = desk;
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.StartupInfo.wShowWindow = SW_HIDE;
    si.StartupInfo.hStdOutput = wPipe;
    si.lpAttributeList = attrList;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessAsUserW(userTok, exePath.c_str(), cmd.data(), nullptr, nullptr, TRUE,
                              CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr,
                              &si.StartupInfo, &pi)) {
        return result;
    }
    CloseHandle(wPipe);
    wGuard.h = nullptr;
    HandleGuard procGuard{pi.hProcess}, threadGuard{pi.hThread};

    std::string payload;
    constexpr size_t kMaxPayloadBytes = 256 * 1024;
    const ULONGLONG deadline = GetTickCount64() + 1500;
    bool exited = false;
    auto drainPipe = [&]() {
        DWORD avail = 0;
        while (PeekNamedPipe(rPipe, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
            char buf[4096];
            DWORD got = 0;
            const DWORD want = static_cast<DWORD>(std::min<DWORD>(avail, sizeof(buf)));
            if (!ReadFile(rPipe, buf, want, &got, nullptr) || got == 0) break;
            if (payload.size() < kMaxPayloadBytes) {
                payload.append(buf, std::min<size_t>(got, kMaxPayloadBytes - payload.size()));
            }
        }
    };
    while (GetTickCount64() < deadline) {
        drainPipe();
        if (WaitForSingleObject(pi.hProcess, 20) == WAIT_OBJECT_0) {
            exited = true;
            break;
        }
    }
    if (!exited) {
        TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 500);
        return result;
    }
    drainPipe();
    DWORD exitCode = 1;
    if (!GetExitCodeProcess(pi.hProcess, &exitCode)) return result;
    if (exitCode == 0) {
        result.paths = parseClipboardFileLines(payload, 64);
    } else if (exitCode == 2) {
        result.hasRichFormats = true;
    }
    return result;
}

} // namespace transfer_detail

int Transfer::runReadClipboardFilesHelper() {
    bool opened = false;
    for (int i = 0; i < 6; ++i) {
        if (OpenClipboard(nullptr)) { opened = true; break; }
        if (i + 1 < 6) Sleep(10);
    }
    if (!opened) return 1;
    struct ClipGuard { ~ClipGuard() { CloseClipboard(); } } guard;

    if (IsClipboardFormatAvailable(CF_HDROP)) {
        if (HANDLE h = GetClipboardData(CF_HDROP)) {
            std::vector<std::wstring> paths;
            transfer_detail::extractDropPaths(static_cast<HDROP>(h), paths, 64);
            HANDLE stdoutHandle = GetStdHandle(STD_OUTPUT_HANDLE);
            bool wroteAny = false;
            for (const auto& p : paths) {
                std::string u8 = i18n::toUtf8(p);
                if (u8.empty() || u8.find_first_of("\r\n\0", 0, 3) != std::string::npos) continue;
                u8.push_back('\n');
                DWORD written = 0;
                if (stdoutHandle && stdoutHandle != INVALID_HANDLE_VALUE &&
                    WriteFile(stdoutHandle, u8.data(), static_cast<DWORD>(u8.size()), &written, nullptr) &&
                    written == u8.size()) {
                    wroteAny = true;
                }
            }
            if (wroteAny) return 0;
        }
    }
    return CountClipboardFormats() > 0 ? 2 : 1;
}

} // namespace tv
