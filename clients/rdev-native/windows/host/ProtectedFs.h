#pragma once

#include "WinFs.h"
#include <windows.h>
#include <aclapi.h>
#include <bcrypt.h>
#include <sddl.h>
#include <wtsapi32.h>
#include <algorithm>
#include <cstdint>
#include <cwchar>
#include <string>
#include <string_view>
#include <vector>

namespace tv::fs {

inline bool isCurrentProcessElevated() {
    HANDLE tok = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return false;
    TOKEN_ELEVATION elev{};
    DWORD sz = sizeof(elev);
    const bool elevated =
        GetTokenInformation(tok, TokenElevation, &elev, sizeof(elev), &sz) && elev.TokenIsElevated != 0;
    CloseHandle(tok);
    return elevated;
}

inline std::wstring currentUserSidString() {
    HANDLE tok = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return {};
    DWORD needed = 0;
    GetTokenInformation(tok, TokenUser, nullptr, 0, &needed);
    if (needed == 0 || needed > 4096) {
        CloseHandle(tok);
        return {};
    }
    std::vector<uint8_t> buf(needed);
    std::wstring sidStr;
    if (GetTokenInformation(tok, TokenUser, buf.data(), needed, &needed)) {
        const auto* tu = reinterpret_cast<const TOKEN_USER*>(buf.data());
        LPWSTR raw = nullptr;
        if (tu && tu->User.Sid && ConvertSidToStringSidW(tu->User.Sid, &raw) && raw) {
            sidStr = raw;
            LocalFree(raw);
        }
    }
    CloseHandle(tok);
    return sidStr;
}

inline std::wstring randomHexNonce(size_t byteCount = 16) {
    if (byteCount == 0) return {};
    std::vector<uint8_t> bytes(byteCount);
    if (BCryptGenRandom(nullptr, bytes.data(), static_cast<ULONG>(bytes.size()),
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        LARGE_INTEGER qpc{};
        QueryPerformanceCounter(&qpc);
        uint64_t state = (static_cast<uint64_t>(GetCurrentProcessId()) << 32) ^
                         static_cast<uint64_t>(qpc.QuadPart) ^ static_cast<uint64_t>(GetTickCount64());
        for (size_t i = 0; i < bytes.size(); ++i) {
            state ^= state >> 12;
            state ^= state << 25;
            state ^= state >> 27;
            bytes[i] = static_cast<uint8_t>((state * 0x2545F4914F6CDD1DULL) >> 56);
        }
    }
    static constexpr wchar_t kHex[] = L"0123456789abcdef";
    std::wstring out;
    out.reserve(byteCount * 2);
    for (uint8_t b : bytes) {
        out.push_back(kHex[b >> 4]);
        out.push_back(kHex[b & 0x0f]);
    }
    return out;
}

inline bool isPathOrAncestorReparsePoint(const std::wstring& path) {
    if (path.empty()) return false;
    std::wstring cur = stripTrailingSeparators(normalize(path));
    const std::wstring root = stripTrailingSeparators(rootPath(cur));
    while (!cur.empty() && cur.size() > root.size()) {
        const DWORD attr = GetFileAttributesW(cur.c_str());
        if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
            return true;
        }
        std::wstring parent = stripTrailingSeparators(parentPath(cur));
        if (parent.empty() || parent == cur) break;
        cur = std::move(parent);
    }
    return false;
}

inline bool hasReparsePointInTree(const std::wstring& rootDir) {
    if (rootDir.empty() || isReparsePoint(rootDir)) return true;
    bool foundReparse = false;
    const bool enumOk = forEachRecursive(rootDir, [&](const DirEntry& entry) {
        if (entry.isReparsePoint()) {
            foundReparse = true;
            return false;
        }
        return true;
    });
    return !enumOk || foundReparse;
}

inline bool isValidUserAccountSid(std::wstring_view sid) {
    if (!sid.starts_with(L"S-1-5-21-") || sid.size() <= 9) return false;
    for (size_t i = 9; i < sid.size(); ++i) {
        const wchar_t c = sid[i];
        if (!((c >= L'0' && c <= L'9') || c == L'-')) return false;
    }
    return sid.back() != L'-';
}

inline void enableProcessPrivilege(const wchar_t* privName) {
    HANDLE tok = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &tok)) return;
    LUID luid{};
    if (LookupPrivilegeValueW(nullptr, privName, &luid)) {
        TOKEN_PRIVILEGES tp{};
        tp.PrivilegeCount = 1;
        tp.Privileges[0].Luid = luid;
        tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
        AdjustTokenPrivileges(tok, FALSE, &tp, sizeof(tp), nullptr, nullptr);
    }
    CloseHandle(tok);
}

inline std::wstring lookupSessionUserSid(DWORD sessionId) {
    LPWSTR userName = nullptr;
    DWORD userBytes = 0;
    if (!WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, sessionId, WTSUserName, &userName, &userBytes) ||
        !userName || !*userName) {
        if (userName) WTSFreeMemory(userName);
        return {};
    }
    LPWSTR domainName = nullptr;
    DWORD domainBytes = 0;
    WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, sessionId, WTSDomainName, &domainName, &domainBytes);

    std::wstring account = (domainName && *domainName)
        ? (std::wstring(domainName) + L"\\" + std::wstring(userName))
        : std::wstring(userName);
    WTSFreeMemory(userName);
    if (domainName) WTSFreeMemory(domainName);

    DWORD sidSize = 0;
    DWORD domSize = 0;
    SID_NAME_USE use = SidTypeUnknown;
    LookupAccountNameW(nullptr, account.c_str(), nullptr, &sidSize, nullptr, &domSize, &use);
    if (sidSize == 0 || sidSize > 4096) return {};
    std::vector<uint8_t> sidBuf(sidSize);
    std::wstring domBuf(domSize + 1, L'\0');
    if (!LookupAccountNameW(nullptr, account.c_str(), sidBuf.data(), &sidSize, domBuf.data(), &domSize, &use)) {
        return {};
    }
    LPWSTR raw = nullptr;
    std::wstring sidStr;
    if (ConvertSidToStringSidW(sidBuf.data(), &raw) && raw) {
        sidStr = raw;
        LocalFree(raw);
    }
    return isValidUserAccountSid(sidStr) ? sidStr : std::wstring{};
}

inline std::wstring activeInteractiveUserSidString() {
    DWORD currentSession = 0;
    if (ProcessIdToSessionId(GetCurrentProcessId(), &currentSession) && currentSession != 0) {
        if (auto sid = lookupSessionUserSid(currentSession); !sid.empty()) return sid;
    }
    const DWORD consoleSession = WTSGetActiveConsoleSessionId();
    if (consoleSession != 0xFFFFFFFF && consoleSession != 0) {
        if (auto sid = lookupSessionUserSid(consoleSession); !sid.empty()) return sid;
    }
    const std::wstring selfSid = currentUserSidString();
    return isValidUserAccountSid(selfSid) ? selfSid : std::wstring{};
}

inline std::wstring buildVddConfigDirSddl(const std::wstring& authorizedUserSid) {
    std::wstring sddl = L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;0x1200a9;;;LS)(A;OICI;0x1200a9;;;BU)";
    if (isValidUserAccountSid(authorizedUserSid)) {
        sddl += L"(A;OICI;0x1301bf;;;";
        sddl += authorizedUserSid;
        sddl += L")";
    }
    return sddl;
}

inline std::wstring buildProtectedStagingSddl(bool adminOnly, const std::wstring& userSid) {
    if (adminOnly) {
        return L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)";
    }
    if (userSid.empty()) return {};
    return L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;FA;;;" + userSid + L")";
}

inline std::wstring protectedMachineTempRoot() {
    wchar_t winDir[MAX_PATH]{};
    const UINT n = GetWindowsDirectoryW(winDir, ARRAYSIZE(winDir));
    if (n == 0 || n >= ARRAYSIZE(winDir)) return {};
    std::wstring dir = join(std::wstring_view(winDir, n), L"Temp");
    if (!isDirectory(dir) || isPathOrAncestorReparsePoint(dir)) return {};
    return dir;
}

inline std::wstring createProtectedStagingDir(const std::wstring& prefix,
                                              bool adminOnly,
                                              DWORD* winErrOut = nullptr) {
    if (winErrOut) *winErrOut = 0;
    const bool useAdminOnly = adminOnly || isCurrentProcessElevated();
    const std::wstring parentRoot = useAdminOnly ? protectedMachineTempRoot() : tempDirectory();
    if (parentRoot.empty() || !isDirectory(parentRoot) || isPathOrAncestorReparsePoint(parentRoot)) {
        if (winErrOut) *winErrOut = ERROR_PATH_NOT_FOUND;
        return {};
    }

    const std::wstring sddl =
        buildProtectedStagingSddl(useAdminOnly, useAdminOnly ? std::wstring{} : currentUserSidString());
    if (sddl.empty()) {
        if (winErrOut) *winErrOut = ERROR_ACCESS_DENIED;
        return {};
    }

    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr)) {
        if (winErrOut) *winErrOut = GetLastError();
        return {};
    }

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = sd;
    sa.bInheritHandle = FALSE;

    DWORD lastErr = ERROR_ALREADY_EXISTS;
    std::wstring created;
    for (int attempt = 0; attempt < 16; ++attempt) {
        std::wstring candidate = join(parentRoot, prefix + L"-" + randomHexNonce(16));
        if (CreateDirectoryW(candidate.c_str(), &sa)) {
            if (isReparsePoint(candidate)) {
                RemoveDirectoryW(candidate.c_str());
                lastErr = ERROR_REPARSE_TAG_INVALID;
                break;
            }
            created = std::move(candidate);
            break;
        }
        lastErr = GetLastError();
        if (lastErr != ERROR_ALREADY_EXISTS) break;
    }

    LocalFree(sd);
    if (created.empty() && winErrOut) *winErrOut = lastErr;
    return created;
}

inline bool ensureProtectedDirectory(const std::wstring& dirPath,
                                     const wchar_t* sddl,
                                     DWORD* winErrOut = nullptr) {
    if (winErrOut) *winErrOut = 0;
    if (dirPath.empty() || !sddl || !*sddl || isPathOrAncestorReparsePoint(dirPath)) {
        if (winErrOut) *winErrOut = ERROR_ACCESS_DENIED;
        return false;
    }

    enableProcessPrivilege(SE_TAKE_OWNERSHIP_NAME);
    enableProcessPrivilege(SE_RESTORE_NAME);

    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &sd, nullptr)) {
        if (winErrOut) *winErrOut = GetLastError();
        return false;
    }

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = sd;
    sa.bInheritHandle = FALSE;

    if (CreateDirectoryW(dirPath.c_str(), &sa)) {
        LocalFree(sd);
        return !isReparsePoint(dirPath);
    }

    DWORD err = GetLastError();
    if (err != ERROR_ALREADY_EXISTS) {
        LocalFree(sd);
        if (winErrOut) *winErrOut = err;
        return false;
    }

    HANDLE dirHandle = CreateFileW(dirPath.c_str(), READ_CONTROL | WRITE_DAC | WRITE_OWNER,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                   FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (dirHandle == INVALID_HANDLE_VALUE) {
        err = GetLastError();
        LocalFree(sd);
        if (winErrOut) *winErrOut = err;
        return false;
    }

    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(dirHandle, &info) ||
        (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
        (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        CloseHandle(dirHandle);
        LocalFree(sd);
        if (winErrOut) *winErrOut = ERROR_ACCESS_DENIED;
        return false;
    }

    PSID ownerSid = nullptr;
    BOOL ownerDefaulted = FALSE;
    PACL dacl = nullptr;
    BOOL present = FALSE;
    BOOL defaulted = FALSE;
    bool ok = false;
    if (GetSecurityDescriptorDacl(sd, &present, &dacl, &defaulted) && present && dacl) {
        SECURITY_INFORMATION secInfo = DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION;
        if (GetSecurityDescriptorOwner(sd, &ownerSid, &ownerDefaulted) && ownerSid != nullptr) {
            secInfo |= OWNER_SECURITY_INFORMATION;
        }
        err = SetSecurityInfo(dirHandle, SE_FILE_OBJECT, secInfo, ownerSid, nullptr, dacl, nullptr);
        ok = (err == ERROR_SUCCESS);
    } else {
        err = GetLastError();
    }
    CloseHandle(dirHandle);
    LocalFree(sd);
    if (!ok && winErrOut) *winErrOut = err;
    return ok;
}

inline bool copyFileNoReparse(const std::wstring& src, const std::wstring& dst) {
    if (src.empty() || dst.empty() || isPathOrAncestorReparsePoint(src) || isPathOrAncestorReparsePoint(dst)) {
        return false;
    }
    HANDLE in = CreateFileW(src.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN,
                            nullptr);
    if (in == INVALID_HANDLE_VALUE) return false;

    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(in, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) != 0) {
        CloseHandle(in);
        return false;
    }

    HANDLE out = CreateFileW(dst.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                             FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (out == INVALID_HANDLE_VALUE) {
        CloseHandle(in);
        return false;
    }

    char buf[65536];
    bool ok = true;
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(in, buf, sizeof(buf), &got, nullptr)) {
            ok = false;
            break;
        }
        if (got == 0) break;
        DWORD written = 0;
        if (!WriteFile(out, buf, got, &written, nullptr) || written != got) {
            ok = false;
            break;
        }
    }
    CloseHandle(out);
    CloseHandle(in);
    if (!ok) DeleteFileW(dst.c_str());
    return ok;
}

inline bool writeFileAtomicExclusive(const std::wstring& targetPath,
                                     const std::wstring& tempPrefix,
                                     const void* data,
                                     size_t size) {
    const std::wstring dir = parentPath(targetPath);
    if (dir.empty() || isPathOrAncestorReparsePoint(dir)) return false;
    if (exists(targetPath) && isReparsePoint(targetPath)) return false;

    std::wstring tmpPath;
    HANDLE f = INVALID_HANDLE_VALUE;
    for (int attempt = 0; attempt < 16; ++attempt) {
        tmpPath = join(dir, tempPrefix + L"-" + randomHexNonce(8) + L".tmp");
        f = CreateFileW(tmpPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (f != INVALID_HANDLE_VALUE) break;
        if (GetLastError() != ERROR_FILE_EXISTS) return false;
    }
    if (f == INVALID_HANDLE_VALUE) return false;

    const auto* bytes = static_cast<const char*>(data);
    size_t done = 0;
    bool ok = true;
    while (done < size) {
        DWORD written = 0;
        const DWORD want = static_cast<DWORD>(std::min<size_t>(size - done, 1024u * 1024u));
        if (!WriteFile(f, bytes + done, want, &written, nullptr) || written == 0) {
            ok = false;
            break;
        }
        done += written;
    }
    CloseHandle(f);
    if (!ok) {
        DeleteFileW(tmpPath.c_str());
        return false;
    }
    if (exists(targetPath) && isReparsePoint(targetPath)) {
        DeleteFileW(tmpPath.c_str());
        return false;
    }
    if (!MoveFileExW(tmpPath.c_str(), targetPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmpPath.c_str());
        return false;
    }
    return true;
}

inline bool isTrustedServicePrincipal(PSID sid) {
    if (!sid || !IsValidSid(sid)) return false;
    if (IsWellKnownSid(sid, WinLocalSystemSid) || IsWellKnownSid(sid, WinBuiltinAdministratorsSid)) return true;
    LPWSTR sidStr = nullptr;
    bool trusted = false;
    if (ConvertSidToStringSidW(sid, &sidStr) && sidStr) {
        trusted = _wcsicmp(sidStr, L"S-1-5-80-956008885-3418522649-1831038044-1853292631-2271478464") == 0;
        LocalFree(sidStr);
    }
    return trusted;
}

inline bool isTrustedSecurityObject(const std::wstring& path,
                                    bool expectDirectory,
                                    ACCESS_MASK forbiddenWriteMask,
                                    bool allowInheritOnly) {
    if (path.empty()) return false;
    const DWORD flags = (expectDirectory ? FILE_FLAG_BACKUP_SEMANTICS : 0u) | FILE_FLAG_OPEN_REPARSE_POINT;
    HANDLE raw = CreateFileW(path.c_str(), READ_CONTROL,
                             FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                             flags, nullptr);
    if (raw == INVALID_HANDLE_VALUE) return false;
    struct HandleGuard {
        HANDLE h = INVALID_HANDLE_VALUE;
        ~HandleGuard() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
    } handleGuard{raw};

    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(raw, &info) ||
        (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ||
        ((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) != expectDirectory) {
        return false;
    }

    PSID ownerSid = nullptr;
    PACL dacl = nullptr;
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (GetSecurityInfo(raw, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
                        &ownerSid, nullptr, &dacl, nullptr, &sd) != ERROR_SUCCESS) {
        return false;
    }
    struct LocalFreeGuard {
        PSECURITY_DESCRIPTOR p = nullptr;
        ~LocalFreeGuard() { if (p) LocalFree(p); }
    } sdGuard{sd};

    if (!ownerSid || !dacl || !IsValidAcl(dacl) || !isTrustedServicePrincipal(ownerSid)) return false;
    ACL_SIZE_INFORMATION aclInfo{};
    if (!GetAclInformation(dacl, &aclInfo, sizeof(aclInfo), AclSizeInformation) || aclInfo.AceCount == 0) return false;

    for (DWORD i = 0; i < aclInfo.AceCount; ++i) {
        LPVOID rawAce = nullptr;
        if (!GetAce(dacl, i, &rawAce) || !rawAce) return false;
        const auto* hdr = static_cast<const ACE_HEADER*>(rawAce);
        if (hdr->AceType == ACCESS_DENIED_ACE_TYPE || hdr->AceType == ACCESS_DENIED_OBJECT_ACE_TYPE) continue;
        if (hdr->AceType != ACCESS_ALLOWED_ACE_TYPE) return false;
        if (allowInheritOnly && (hdr->AceFlags & INHERIT_ONLY_ACE) != 0) continue;
        const auto* ace = static_cast<const ACCESS_ALLOWED_ACE*>(rawAce);
        if ((ace->Mask & forbiddenWriteMask) == 0) continue;
        PSID sid = reinterpret_cast<PSID>(const_cast<DWORD*>(&ace->SidStart));
        if ((hdr->AceFlags & INHERIT_ONLY_ACE) != 0 && IsWellKnownSid(sid, WinCreatorOwnerSid)) continue;
        if (!isTrustedServicePrincipal(sid)) return false;
    }
    return true;
}

inline bool isTrustedServiceDirectory(const std::wstring& dir) {
    if (dir.empty() || !isAbsolute(dir)) return false;
    const std::wstring norm = stripTrailingSeparators(normalize(dir));
    const std::wstring root = rootPath(norm);
    const bool isLocalDrive =
        (root.size() == 3 && isDriveLetter(root[0]) && root[1] == L':' && root[2] == L'\\') ||
        (root.size() == 7 && root[0] == L'\\' && root[1] == L'\\' && (root[2] == L'?' || root[2] == L'.') &&
         root[3] == L'\\' && isDriveLetter(root[4]) && root[5] == L':' && root[6] == L'\\');
    if (!isLocalDrive) return false;

    constexpr ACCESS_MASK kLeafWriteMask =
        GENERIC_ALL | GENERIC_WRITE | DELETE | WRITE_DAC | WRITE_OWNER |
        FILE_WRITE_DATA | FILE_APPEND_DATA | FILE_WRITE_EA | FILE_DELETE_CHILD | FILE_WRITE_ATTRIBUTES;
    constexpr ACCESS_MASK kAncestorWriteMask =
        GENERIC_ALL | GENERIC_WRITE | DELETE | WRITE_DAC | WRITE_OWNER | FILE_DELETE_CHILD;

    if (!isTrustedSecurityObject(norm, true, kLeafWriteMask, false)) return false;

    std::wstring cur = norm;
    for (;;) {
        const std::wstring parent = parentPath(cur);
        if (parent.empty() || _wcsicmp(parent.c_str(), cur.c_str()) == 0) break;
        if (!isTrustedSecurityObject(parent, true, kAncestorWriteMask, true)) return false;
        if (_wcsicmp(parent.c_str(), root.c_str()) == 0) break;
        cur = parent;
    }
    return true;
}

inline bool isTrustedServiceExecutable(const std::wstring& exePath) {
    if (exePath.empty() || !isAbsolute(exePath)) return false;
    const std::wstring norm = stripTrailingSeparators(normalize(exePath));
    const std::wstring dir = parentPath(norm);
    if (dir.empty() || _wcsicmp(dir.c_str(), norm.c_str()) == 0) return false;
    if (!isTrustedServiceDirectory(dir)) return false;

    constexpr ACCESS_MASK kFileWriteMask =
        GENERIC_ALL | GENERIC_WRITE | DELETE | WRITE_DAC | WRITE_OWNER |
        FILE_WRITE_DATA | FILE_APPEND_DATA | FILE_WRITE_EA | FILE_DELETE_CHILD | FILE_WRITE_ATTRIBUTES;
    return isTrustedSecurityObject(norm, false, kFileWriteMask, false);
}

} // namespace tv::fs
