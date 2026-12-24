#include "Transfer.h"
#include "TransferInternal.h"
#include "I18n.h"
#include "WinFs.h"
#include <objbase.h>
#include <shlobj.h>
#include <wtsapi32.h>
#include <algorithm>
#include <chrono>
#include <cwctype>

namespace tv {
namespace {

// Returns: 1 = LocalSystem, 0 = normal user, -1 = error.
int queryLocalSystemProcess() {
    static const int cached = []() -> int {
        HANDLE tok = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return -1;
        DWORD needed = 0;
        GetTokenInformation(tok, TokenUser, nullptr, 0, &needed);
        int state = -1;
        if (needed > 0) {
            std::vector<BYTE> buf(needed);
            if (GetTokenInformation(tok, TokenUser, buf.data(), needed, &needed)) {
                auto* user = reinterpret_cast<TOKEN_USER*>(buf.data());
                state = IsWellKnownSid(user->User.Sid, WinLocalSystemSid) ? 1 : 0;
            }
        }
        CloseHandle(tok);
        return state;
    }();
    return cached;
}

bool knownFolder(REFKNOWNFOLDERID id, std::wstring& out, std::string* err = nullptr) {
    bool isSys = false;
    if (!transfer_detail::isLocalSystemProcess(isSys, err)) return false;
    HANDLE userToken = transfer_detail::querySessionUserToken();
    if (isSys && !userToken) {
        if (err) *err = "Could not resolve session user folder";
        return false;
    }

    PWSTR p = nullptr;
    HRESULT hr = SHGetKnownFolderPath(id, 0, userToken, &p);
    if (FAILED(hr) && userToken && !isSys)
        hr = SHGetKnownFolderPath(id, 0, nullptr, &p);
    if (userToken) CloseHandle(userToken);
    if (FAILED(hr) || !p) {
        if (err) *err = "Could not resolve destination folder";
        return false;
    }
    out.assign(p);
    CoTaskMemFree(p);
    return true;
}

} // namespace

namespace transfer_detail {

bool isLocalSystemProcess(bool& out, std::string* err) {
    int state = queryLocalSystemProcess();
    if (state < 0) {
        if (err) *err = "Could not determine process identity.";
        return false;
    }
    out = (state == 1);
    return true;
}

HANDLE querySessionUserToken() {
    DWORD sessionId = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &sessionId))
        sessionId = WTSGetActiveConsoleSessionId();
    if (sessionId == 0xFFFFFFFF) return nullptr;
    HANDLE userToken = nullptr;
    if (!WTSQueryUserToken(sessionId, &userToken)) return nullptr;
    return userToken;
}

SessionUserImpersonation::SessionUserImpersonation(bool requireInService) {
    bool isSys = false;
    if (!isLocalSystemProcess(isSys, &error)) {
        ok = false;
        return;
    }
    if (!isSys) return;
    HANDLE tok = querySessionUserToken();
    if (!tok) {
        ok = false;
        if (requireInService) error = "Active user session unavailable for clipboard file access.";
        return;
    }
    impersonating = ImpersonateLoggedOnUser(tok) != FALSE;
    CloseHandle(tok);
    if (!impersonating) {
        ok = false;
        if (requireInService) error = "Failed to impersonate session user.";
    }
}

SessionUserImpersonation::~SessionUserImpersonation() {
    if (impersonating && !RevertToSelf()) {
        __fastfail(FAST_FAIL_FATAL_APP_EXIT);
    }
}

bool clipboardTempDir(std::wstring& out, std::string* err) {
    bool isSys = false;
    if (!isLocalSystemProcess(isSys, err)) return false;
    std::wstring base;
    if (isSys) {
        // Require a resolved user temp directory in service mode.
        if (!knownFolder(FOLDERID_LocalAppData, base, err)) return false;
        out = fs::join(fs::join(base, L"Temp"), L"TailRemoteClipboard");
        return true;
    }
    if (knownFolder(FOLDERID_LocalAppData, base)) {
        out = fs::join(fs::join(base, L"Temp"), L"TailRemoteClipboard");
        return true;
    }
    out = fs::join(fs::tempDirectory(), L"TailRemoteClipboard");
    return true;
}

bool isReparsePoint(const std::wstring& p) {
    DWORD attrs = GetFileAttributesW(p.c_str());
    return attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

std::string randomToken() {
    GUID g{};
    CoCreateGuid(&g);
    wchar_t buf[40]{};
    StringFromGUID2(g, buf, 40);
    std::string out;
    for (auto c : std::wstring_view(buf).substr(1, 36)) out.push_back(static_cast<char>(c));
    return out;
}

} // namespace transfer_detail

using namespace transfer_detail;

namespace {

void cleanupStaleClipboardTempFilesInDir(const std::wstring& dir) {
    if (!fs::exists(dir) || isReparsePoint(dir)) return;
    FILETIME nowFt{};
    GetSystemTimeAsFileTime(&nowFt);
    const uint64_t now100ns = (static_cast<uint64_t>(nowFt.dwHighDateTime) << 32) | nowFt.dwLowDateTime;
    constexpr uint64_t kMaxAge100ns = 24ULL * 3600ULL * 10'000'000ULL;
    fs::forEachDirEntry(dir, [&](const fs::DirEntry& entry) {
        if (entry.isReparsePoint() || (!entry.isRegularFile() && !entry.isDirectory())) return;
        const uint64_t mtime100ns = (static_cast<uint64_t>(entry.lastWriteTime.dwHighDateTime) << 32) |
                                    entry.lastWriteTime.dwLowDateTime;
        if (now100ns > mtime100ns && (now100ns - mtime100ns) > kMaxAge100ns) {
            if (entry.isDirectory()) {
                fs::removeAll(entry.path);
            } else {
                fs::removePath(entry.path);
            }
        }
    });
}

void cleanupStaleClipboardTempFiles() {
    std::wstring dir;
    if (!clipboardTempDir(dir)) return;
    SessionUserImpersonation impersonate(/*requireInService=*/false);
    if (!impersonate.ok) return;
    cleanupStaleClipboardTempFilesInDir(dir);
}

bool isBidiControlWide(wchar_t ch) {
    return ch == 0x061C ||
           ch == 0x200E || ch == 0x200F ||
           (ch >= 0x202A && ch <= 0x202E) ||
           (ch >= 0x2066 && ch <= 0x2069);
}

std::wstring stripBidiControlWide(std::wstring s) {
    s.erase(std::remove_if(s.begin(), s.end(), isBidiControlWide), s.end());
    return s;
}

std::wstring sanitizeFilename(const std::string& raw) {
    auto decoded = i18n::toWide(transfer_path::percentDecodeLenient(raw));
    // Extract leaf component after any '/' or '\\'
    auto pos = decoded.find_last_of(L"/\\");
    if (pos != std::wstring::npos) decoded = decoded.substr(pos + 1);
    decoded = stripBidiControlWide(std::move(decoded));
    for (auto& ch : decoded) {
        if (ch < 32 || wcschr(L"<>:\"/\\|?*", ch) != nullptr) ch = L'_';
    }
    while (!decoded.empty() && (decoded.front() == L' ' || decoded.front() == L'\t')) decoded.erase(decoded.begin());
    while (!decoded.empty() && (decoded.back() == L' ' || decoded.back() == L'\t' || decoded.back() == L'.')) decoded.pop_back();
    if (decoded.empty() || decoded == L"." || decoded == L"..") {
        auto secs = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        return L"file-" + std::to_wstring(secs);
    }
    if (transfer_path::isWindowsReservedDeviceName(i18n::toUtf8(decoded))) {
        decoded.insert(decoded.begin(), L'_');
    }
    return decoded;
}

bool ensureSafeSubdirectories(const std::wstring& rootDir, const std::vector<std::string>& dirSegments,
                              std::wstring& outDir, std::string* err) {
    std::wstring cur = rootDir;
    for (const auto& seg : dirSegments) {
        cur = fs::join(cur, i18n::toWide(seg));
        DWORD attrs = GetFileAttributesW(cur.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES) {
            if (!CreateDirectoryW(cur.c_str(), nullptr)) {
                const DWORD createErr = GetLastError();
                if (createErr != ERROR_ALREADY_EXISTS) {
                    if (err) *err = "Could not create destination subdirectory";
                    return false;
                }
            }
            attrs = GetFileAttributesW(cur.c_str());
        }
        if (attrs == INVALID_FILE_ATTRIBUTES ||
            (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ||
            (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            if (err) *err = "Invalid destination directory";
            return false;
        }
    }
    outDir = std::move(cur);
    return true;
}

bool createExclusiveFile(const std::wstring& dir, const std::wstring& filename,
                         Transfer::UploadFile& out, std::string* err) {
    auto tryCreate = [](const std::wstring& candidate) -> HANDLE {
        return CreateFileW(
            candidate.c_str(),
            GENERIC_WRITE | DELETE,
            FILE_SHARE_READ,
            nullptr,
            CREATE_NEW,
            FILE_ATTRIBUTE_NORMAL,
            nullptr);
    };
    auto fail = [&]() {
        if (err) *err = "Could not create destination file";
        return false;
    };
    auto candidate = fs::join(dir, filename);
    HANDLE h = tryCreate(candidate);
    if (h != INVALID_HANDLE_VALUE) { out = {h, std::move(candidate)}; return true; }
    if (GetLastError() != ERROR_FILE_EXISTS) return fail();

    auto stem = fs::stem(candidate);
    auto ext = fs::extension(candidate);
    for (int i = 1; i <= 999; ++i) {
        auto next = fs::join(dir, stem + L" (" + std::to_wstring(i) + L")" + ext);
        h = tryCreate(next);
        if (h != INVALID_HANDLE_VALUE) { out = {h, std::move(next)}; return true; }
        if (GetLastError() != ERROR_FILE_EXISTS) return fail();
    }
    auto fallback = fs::join(dir, i18n::toWide(randomToken()) + L"-" + filename);
    h = tryCreate(fallback);
    if (h == INVALID_HANDLE_VALUE) return fail();
    out = {h, std::move(fallback)};
    return true;
}

bool hasWinParentTraversal(const std::wstring& path) {
    size_t i = 0;
    while (i < path.size()) {
        while (i < path.size() && (path[i] == L'\\' || path[i] == L'/')) ++i;
        size_t start = i;
        while (i < path.size() && path[i] != L'\\' && path[i] != L'/') ++i;
        if (i > start && (i - start) == 2 && path[start] == L'.' && path[start + 1] == L'.') {
            return true;
        }
    }
    return false;
}

std::wstring lowercasePath(std::wstring s) {
    for (auto& ch : s) ch = static_cast<wchar_t>(std::towlower(ch));
    while (s.size() > 3 && (s.back() == L'\\' || s.back() == L'/')) s.pop_back();
    return s;
}

bool canonicalizeRealDirectory(const std::wstring& raw, std::wstring& outCanonical) {
    if (raw.size() < 3) return false;
    const wchar_t drive = raw[0];
    if (!((drive >= L'A' && drive <= L'Z') || (drive >= L'a' && drive <= L'z')) || raw[1] != L':' ||
        (raw[2] != L'\\' && raw[2] != L'/')) {
        return false;
    }
    if (hasWinParentTraversal(raw)) return false;

    HANDLE h = CreateFileW(
        raw.c_str(),
        FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,
        nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;

    BY_HANDLE_FILE_INFORMATION info{};
    const BOOL gotInfo = GetFileInformationByHandle(h, &info);
    if (!gotInfo || (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
        (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        CloseHandle(h);
        return false;
    }

    wchar_t finalBuf[MAX_PATH * 4]{};
    const DWORD len = GetFinalPathNameByHandleW(h, finalBuf, static_cast<DWORD>(std::size(finalBuf)), FILE_NAME_NORMALIZED);
    CloseHandle(h);
    if (len == 0 || len >= std::size(finalBuf)) return false;

    std::wstring canon(finalBuf, len);
    if (canon.rfind(L"\\\\?\\", 0) == 0) canon.erase(0, 4);
    while (canon.size() > 3 && canon.back() == L'\\') canon.pop_back();
    outCanonical = std::move(canon);
    return true;
}

} // namespace

Transfer::Transfer(const std::wstring& fixtureDirectory)
    : fixtureDirectory_(fixtureDirectory), lastSeq_(GetClipboardSequenceNumber()) {
    if (!fixtureDirectory_.empty()) {
        downloads_.emplace_back("known", DownloadEntry{fs::join(fixtureDirectory_, L"文件 café.png"), "文件 café.png"});
    } else cleanupStaleClipboardTempFiles();
}

bool Transfer::registerProbedFolder(const std::string& utf8Path) const {
    if (utf8Path.empty() || utf8Path.size() > 2048) return false;
    std::wstring canonical;
    {
        SessionUserImpersonation impersonate(/*requireInService=*/false);
        if (!impersonate.ok) return false;
        if (!canonicalizeRealDirectory(i18n::toWide(utf8Path), canonical)) return false;
    }
    const std::wstring key = lowercasePath(canonical);
    const uint64_t nowMs = GetTickCount64();
    constexpr uint64_t kTtlMs = 15ULL * 60ULL * 1000ULL;
    std::lock_guard lock(probedFoldersMutex_);
    probedFolders_.erase(
        std::remove_if(probedFolders_.begin(), probedFolders_.end(),
                       [&](const ProbedFolderEntry& item) {
                           return item.activeCount <= 0 && item.expiresAtMs <= nowMs;
                       }),
        probedFolders_.end());
    for (auto& item : probedFolders_) {
        if (item.key == key) {
            item.expiresAtMs = nowMs + kTtlMs;
            return true;
        }
    }
    if (probedFolders_.size() >= 64) {
        auto it = std::find_if(probedFolders_.begin(), probedFolders_.end(),
                               [](const ProbedFolderEntry& item) { return item.activeCount <= 0; });
        if (it != probedFolders_.end()) probedFolders_.erase(it);
    }
    probedFolders_.push_back(ProbedFolderEntry{key, nowMs + kTtlMs, 0});
    return true;
}

void Transfer::releaseProbedFolderLease(const std::wstring& leaseKey) const {
    if (leaseKey.empty()) return;
    const uint64_t nowMs = GetTickCount64();
    constexpr uint64_t kTtlMs = 15ULL * 60ULL * 1000ULL;
    std::lock_guard lock(probedFoldersMutex_);
    for (auto& entry : probedFolders_) {
        if (entry.key == leaseKey) {
            entry.activeCount = std::max(0, entry.activeCount - 1);
            entry.expiresAtMs = nowMs + kTtlMs;
            break;
        }
    }
}

bool Transfer::validateFolderDestination(const std::string& rawDestinationPath, std::wstring& outCanonical,
                                         std::string* err, int* httpStatus,
                                         bool acquireLease, std::wstring* outLeaseKey) const {
    auto fail = [&](int status, const char* msg) {
        if (httpStatus) *httpStatus = status;
        if (err) *err = msg;
        return false;
    };
    if (rawDestinationPath.empty() || rawDestinationPath.size() > 2048) {
        return fail(400, "Invalid destination folder.");
    }
    const std::string decoded = transfer_path::percentDecodeLenient(rawDestinationPath);
    if (decoded.empty() || decoded.size() > 2048) {
        return fail(400, "Invalid destination folder.");
    }
    for (unsigned char c : decoded) {
        if (c < 0x20 || c == 0x7F) return fail(400, "Invalid destination folder.");
    }
    const std::wstring wide = i18n::toWide(decoded);
    if (!canonicalizeRealDirectory(wide, outCanonical)) {
        return fail(400, "Invalid destination folder.");
    }

    const std::wstring key = lowercasePath(outCanonical);
    const uint64_t nowMs = GetTickCount64();
    constexpr uint64_t kTtlMs = 15ULL * 60ULL * 1000ULL;
    bool isProbed = false;
    {
        std::lock_guard lock(probedFoldersMutex_);
        for (auto& entry : probedFolders_) {
            if (entry.key == key && (entry.activeCount > 0 || entry.expiresAtMs > nowMs)) {
                entry.expiresAtMs = nowMs + kTtlMs;
                if (acquireLease) {
                    ++entry.activeCount;
                    if (outLeaseKey) *outLeaseKey = key;
                }
                isProbed = true;
                break;
            }
        }
    }
    if (!isProbed) {
        return fail(403, "Destination folder is not permitted.");
    }
    return true;
}

bool Transfer::createUploadFile(const std::string& rawFilename, const std::string& destination,
                                UploadFile& out, std::string* err,
                                const std::string& rawRelativePath,
                                const std::string& transferId,
                                int* httpStatus,
                                const std::string& rawDestinationPath) const {
    return createUploadEntry(/*isDirectory=*/false, rawFilename, destination, out, err, rawRelativePath, transferId, httpStatus, rawDestinationPath);
}

bool Transfer::createUploadDirectory(const std::string& rawFilename, const std::string& destination,
                                     UploadFile& out, std::string* err,
                                     const std::string& rawRelativePath,
                                     const std::string& transferId,
                                     int* httpStatus,
                                     const std::string& rawDestinationPath) const {
    return createUploadEntry(/*isDirectory=*/true, rawFilename, destination, out, err, rawRelativePath, transferId, httpStatus, rawDestinationPath);
}

bool Transfer::createUploadEntry(bool isDirectory, const std::string& rawFilename, const std::string& destination,
                                 UploadFile& out, std::string* err,
                                 const std::string& rawRelativePath,
                                 const std::string& transferId,
                                 int* httpStatus,
                                 const std::string& rawDestinationPath) const {
    auto fail = [&](int status, const char* msg) {
        if (httpStatus) *httpStatus = status;
        if (err) *err = msg;
        return false;
    };
    if (!transferId.empty() && !transfer_path::isValidTransferId(transferId)) {
        return fail(400, "Invalid transfer ID.");
    }

    std::vector<std::string> dirSegments;
    std::wstring leafWide;
    if (!rawRelativePath.empty()) {
        auto parsed = transfer_path::parseSafeRelativePath(rawRelativePath, /*percentDecode=*/true);
        if (!parsed) return fail(400, "Invalid relative path.");
        for (auto& seg : *parsed) {
            seg = i18n::toUtf8(stripBidiControlWide(i18n::toWide(seg)));
            if (!transfer_path::isValidWindowsSegment(seg)) {
                return fail(400, "Invalid relative path.");
            }
        }
        if (isDirectory) {
            dirSegments = std::move(*parsed);
        } else {
            leafWide = i18n::toWide(parsed->back());
            parsed->pop_back();
            dirSegments = std::move(*parsed);
        }
    } else {
        leafWide = sanitizeFilename(rawFilename);
        if (isDirectory) {
            dirSegments.push_back(i18n::toUtf8(leafWide));
        }
    }

    const bool reserveTopDir =
        destination != "clipboard" &&
        !transferId.empty() &&
        !dirSegments.empty();

    if (destination == "clipboard" && !transferId.empty()) {
        dirSegments.insert(dirSegments.begin(), transferId);
    }

    auto resolveBaseAndCreate = [&](const std::wstring& baseDir) -> bool {
        if (reserveTopDir) {
            std::lock_guard lock(dirReservationMutex_);
            auto resolved = dirReservations_.resolveOrReserve(
                destination,
                transferId,
                dirSegments[0],
                [&](const std::string& candidate) -> transfer_path::DirReserveResult {
                    std::wstring full = fs::join(baseDir, i18n::toWide(candidate));
                    if (CreateDirectoryW(full.c_str(), nullptr)) {
                        return transfer_path::DirReserveResult::Created;
                    }
                    const DWORD createErr = GetLastError();
                    if (createErr == ERROR_ALREADY_EXISTS) {
                        return transfer_path::DirReserveResult::Exists;
                    }
                    return transfer_path::DirReserveResult::Error;
                });
            if (!resolved) {
                return fail(500, "Could not reserve destination directory");
            }
            dirSegments[0] = std::move(*resolved);
        }

        std::wstring targetDir;
        if (!ensureSafeSubdirectories(baseDir, dirSegments, targetDir, err)) {
            if (httpStatus) *httpStatus = 400;
            return false;
        }
        if (isDirectory) {
            out.handle = INVALID_HANDLE_VALUE;
            out.path = std::move(targetDir);
            out.relativePath = transfer_path::joinPosixRelativePath(dirSegments);
            return true;
        }
        if (!createExclusiveFile(targetDir, leafWide, out, err)) {
            if (httpStatus) *httpStatus = 500;
            return false;
        }
        dirSegments.push_back(i18n::toUtf8(fs::filename(out.path)));
        out.relativePath = transfer_path::joinPosixRelativePath(dirSegments);
        return true;
    };

    if (!fixtureDirectory_.empty()) {
        return resolveBaseAndCreate(fixtureDirectory_);
    }

    std::wstring baseDir;
    if (destination == "folder") {
        // Validation runs after SessionUserImpersonation below.
    } else if (destination == "desktop") {
        if (!knownFolder(FOLDERID_Desktop, baseDir, err)) {
            if (httpStatus) *httpStatus = 500;
            return false;
        }
    } else if (destination == "clipboard") {
        if (!clipboardTempDir(baseDir, err)) {
            if (httpStatus) *httpStatus = 500;
            return false;
        }
    } else {
        if (!knownFolder(FOLDERID_Downloads, baseDir, err)) {
            if (httpStatus) *httpStatus = 500;
            return false;
        }
    }

    SessionUserImpersonation impersonate(/*requireInService=*/true);
    if (!impersonate.ok) {
        if (httpStatus) *httpStatus = 500;
        if (err) *err = impersonate.error.empty() ? "Active user session unavailable for clipboard file access." : impersonate.error;
        return false;
    }
    std::wstring acquiredLeaseKey;
    if (destination == "folder") {
        if (!validateFolderDestination(rawDestinationPath, baseDir, err, httpStatus,
                                       /*acquireLease=*/!isDirectory, &acquiredLeaseKey)) {
            return false;
        }
    }
    if (destination == "clipboard") {
        if (!fs::createDirectories(baseDir) || isReparsePoint(baseDir)) {
            return fail(500, "Could not create clipboard directory");
        }
    }

    if (!resolveBaseAndCreate(baseDir)) {
        if (!acquiredLeaseKey.empty()) releaseProbedFolderLease(acquiredLeaseKey);
        return false;
    }
    out.folderLeaseKey = std::move(acquiredLeaseKey);
    if (destination == "clipboard") {
        cleanupStaleClipboardTempFilesInDir(baseDir);
    }
    return true;
}

std::optional<Transfer::OpenedDownload> Transfer::openDownload(const std::string& token) const {
    std::optional<DownloadEntry> found;
    {
        std::lock_guard lock(mutex_);
        for (const auto& [key, entry] : downloads_) {
            if (key == token) {
                found = entry;
                break;
            }
        }
    }
    if (!found || found->path.empty()) return std::nullopt;

    SessionUserImpersonation impersonate(/*requireInService=*/fixtureDirectory_.empty());
    if (!impersonate.ok) return std::nullopt;

    constexpr DWORD kShare = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
    constexpr DWORD kBaseFlags = FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN;
    HANDLE h = CreateFileW(found->path.c_str(), GENERIC_READ, kShare, nullptr, OPEN_EXISTING,
                           kBaseFlags | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) return std::nullopt;

    auto closeAndFail = [&]() -> std::optional<OpenedDownload> {
        CloseHandle(h);
        return std::nullopt;
    };

    BY_HANDLE_FILE_INFORMATION info{};
    if (GetFileType(h) != FILE_TYPE_DISK || !GetFileInformationByHandle(h, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_DEVICE)) != 0) {
        return closeAndFail();
    }

    if ((info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        FILE_ATTRIBUTE_TAG_INFO tagInfo{};
        if (!GetFileInformationByHandleEx(h, FileAttributeTagInfo, &tagInfo, sizeof(tagInfo))) {
            return closeAndFail();
        }
        const bool isCloudPlaceholder = (tagInfo.ReparseTag & 0xFFFF0FFFUL) == 0x9000001AUL;
        if (!isCloudPlaceholder) return closeAndFail();
        HANDLE hydrated = CreateFileW(found->path.c_str(), GENERIC_READ, kShare, nullptr, OPEN_EXISTING, kBaseFlags,
                                      nullptr);
        if (hydrated == INVALID_HANDLE_VALUE) return closeAndFail();
        BY_HANDLE_FILE_INFORMATION hydratedInfo{};
        const bool sameIdentity =
            GetFileType(hydrated) == FILE_TYPE_DISK &&
            GetFileInformationByHandle(hydrated, &hydratedInfo) &&
            (hydratedInfo.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_DEVICE)) == 0 &&
            hydratedInfo.dwVolumeSerialNumber == info.dwVolumeSerialNumber &&
            hydratedInfo.nFileIndexHigh == info.nFileIndexHigh &&
            hydratedInfo.nFileIndexLow == info.nFileIndexLow;
        if (!sameIdentity) {
            CloseHandle(hydrated);
            return closeAndFail();
        }
        CloseHandle(h);
        h = hydrated;
        info = hydratedInfo;
    }

    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 0) return closeAndFail();
    return OpenedDownload{h, found->name, static_cast<uint64_t>(sz.QuadPart)};
}

} // namespace tv
