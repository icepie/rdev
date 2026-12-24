#pragma once

#include <windows.h>
#include <algorithm>
#include <cstdint>
#include <cwctype>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace tv::fs {

inline bool isSep(wchar_t c) { return c == L'\\' || c == L'/'; }

inline bool isDriveLetter(wchar_t c) {
    return (c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z');
}

inline bool isAbsolute(std::wstring_view p) {
    if (p.size() >= 3 && isDriveLetter(p[0]) && p[1] == L':' && isSep(p[2])) return true;
    if (p.size() >= 2 && isSep(p[0]) && isSep(p[1])) return true;
    return false;
}

inline std::wstring rootPath(std::wstring_view p) {
    if (p.size() >= 2 && isDriveLetter(p[0]) && p[1] == L':') {
        if (p.size() >= 3 && isSep(p[2])) {
            std::wstring r;
            r.push_back(p[0]);
            r.push_back(L':');
            r.push_back(L'\\');
            return r;
        }
        return std::wstring(p.substr(0, 2));
    }
    if (p.size() >= 2 && isSep(p[0]) && isSep(p[1])) {
        // UNC: \\server\share\ or \\?\C:\...
        size_t i = 2;
        if (p.size() >= 4 && (p[2] == L'?' || p[2] == L'.') && isSep(p[3])) {
            if (p.size() >= 7 && isDriveLetter(p[4]) && p[5] == L':' && isSep(p[6])) {
                return std::wstring(p.substr(0, 7));
            }
            return std::wstring(p.substr(0, 4));
        }
        while (i < p.size() && !isSep(p[i])) ++i;
        if (i < p.size()) {
            ++i;
            while (i < p.size() && !isSep(p[i])) ++i;
            std::wstring r = L"\\\\";
            for (size_t k = 2; k < i; ++k) r.push_back(isSep(p[k]) ? L'\\' : p[k]);
            r.push_back(L'\\');
            return r;
        }
        return L"\\\\";
    }
    if (!p.empty() && isSep(p[0])) return L"\\";
    return {};
}

inline std::wstring normalize(std::wstring_view p) {
    if (p.empty()) return {};
    std::wstring root = rootPath(p);
    size_t pos = root.size();
    // Advance past any extra slashes immediately after root
    if (!root.empty() && root.back() == L'\\') {
        while (pos < p.size() && isSep(p[pos])) ++pos;
    } else if (root.size() == 2 && root[1] == L':') {
        // Drive-relative like C:foo
    }

    std::vector<std::wstring_view> segs;
    const bool rooted = !root.empty() && root.back() == L'\\';
    while (pos < p.size()) {
        while (pos < p.size() && isSep(p[pos])) ++pos;
        if (pos >= p.size()) break;
        size_t end = pos;
        while (end < p.size() && !isSep(p[end])) ++end;
        std::wstring_view seg = p.substr(pos, end - pos);
        pos = end;
        if (seg == L".") continue;
        if (seg == L"..") {
            if (!segs.empty() && segs.back() != L"..") {
                segs.pop_back();
            } else if (!rooted) {
                segs.push_back(seg);
            }
        } else {
            segs.push_back(seg);
        }
    }

    std::wstring out = root;
    for (size_t i = 0; i < segs.size(); ++i) {
        if (!out.empty() && !isSep(out.back()) && !(out.size() == 2 && out[1] == L':')) {
            out.push_back(L'\\');
        }
        out.append(segs[i]);
    }
    if (out.empty()) return L".";
    return out;
}

inline std::wstring join(std::wstring_view a, std::wstring_view b) {
    if (a.empty()) return std::wstring(b);
    if (b.empty()) return std::wstring(a);
    if (isAbsolute(b)) return std::wstring(b);
    std::wstring out(a);
    while (!out.empty() && isSep(out.back()) && out.size() > rootPath(out).size()) {
        out.pop_back();
    }
    if (!out.empty() && !isSep(out.back())) out.push_back(L'\\');
    size_t start = 0;
    while (start < b.size() && isSep(b[start])) ++start;
    out.append(b.substr(start));
    return out;
}

inline std::wstring parentPath(std::wstring_view p) {
    if (p.empty()) return {};
    std::wstring root = rootPath(p);
    // Strip trailing separators past root
    size_t end = p.size();
    while (end > root.size() && isSep(p[end - 1])) --end;
    if (end <= root.size()) return root;
    size_t slash = end;
    while (slash > root.size() && !isSep(p[slash - 1])) --slash;
    if (slash <= root.size()) return root;
    while (slash > root.size() && isSep(p[slash - 1])) --slash;
    return std::wstring(p.substr(0, slash));
}

inline std::wstring filename(std::wstring_view p) {
    if (p.empty()) return {};
    size_t pos = p.find_last_of(L"\\/");
    if (pos == std::wstring_view::npos) return std::wstring(p);
    return std::wstring(p.substr(pos + 1));
}

inline std::wstring extension(std::wstring_view p) {
    std::wstring fn = filename(p);
    if (fn.empty() || fn == L"." || fn == L"..") return {};
    size_t dot = fn.rfind(L'.');
    if (dot == std::wstring::npos || dot == 0) return {};
    return fn.substr(dot);
}

inline std::wstring stem(std::wstring_view p) {
    std::wstring fn = filename(p);
    if (fn.empty() || fn == L"." || fn == L"..") return fn;
    size_t dot = fn.rfind(L'.');
    if (dot == std::wstring::npos || dot == 0) return fn;
    return fn.substr(0, dot);
}

inline bool isRootPath(std::wstring_view p) {
    if (p.empty()) return false;
    std::wstring norm = normalize(p);
    std::wstring root = rootPath(norm);
    return !root.empty() && _wcsicmp(norm.c_str(), root.c_str()) == 0;
}

inline bool isSafeRelative(std::wstring_view rel) {
    if (rel.empty() || isAbsolute(rel) || isSep(rel[0])) return false;
    if (rel.size() >= 2 && rel[1] == L':') return false;
    size_t pos = 0;
    while (pos < rel.size()) {
        while (pos < rel.size() && isSep(rel[pos])) ++pos;
        if (pos >= rel.size()) break;
        size_t end = pos;
        while (end < rel.size() && !isSep(rel[end])) ++end;
        std::wstring_view seg = rel.substr(pos, end - pos);
        if (seg == L"." || seg == L"..") return false;
        pos = end;
    }
    return true;
}

inline std::wstring stripTrailingSeparators(std::wstring_view p) {
    std::wstring s(p);
    std::wstring root = rootPath(s);
    while (s.size() > root.size() && isSep(s.back())) s.pop_back();
    return s;
}

inline bool exists(const std::wstring& p) {
    if (p.empty()) return false;
    return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES;
}

inline bool isDirectory(const std::wstring& p) {
    if (p.empty()) return false;
    DWORD attr = GetFileAttributesW(p.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

inline bool isRegularFile(const std::wstring& p) {
    if (p.empty()) return false;
    DWORD attr = GetFileAttributesW(p.c_str());
    return attr != INVALID_FILE_ATTRIBUTES &&
           (attr & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_DEVICE)) == 0;
}

inline bool isReparsePoint(const std::wstring& p) {
    if (p.empty()) return false;
    DWORD attr = GetFileAttributesW(p.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

inline bool fileSize(const std::wstring& p, uint64_t& out) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &data)) return false;
    if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) return false;
    out = (static_cast<uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
    return true;
}

inline bool isEmptyDir(const std::wstring& dir) {
    if (!isDirectory(dir)) return false;
    std::wstring pattern = join(dir, L"*");
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, 0);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool empty = true;
    do {
        if (wcscmp(fd.cFileName, L".") != 0 && wcscmp(fd.cFileName, L"..") != 0) {
            empty = false;
            break;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return empty;
}

inline bool createDirectories(const std::wstring& dir, bool* createdAny = nullptr) {
    if (createdAny) *createdAny = false;
    if (dir.empty()) return false;
    std::wstring norm = stripTrailingSeparators(normalize(dir));
    if (norm.empty()) return false;
    if (isDirectory(norm)) return true;

    std::wstring root = rootPath(norm);
    size_t pos = root.size();
    while (pos <= norm.size()) {
        size_t slash = norm.find(L'\\', pos);
        std::wstring sub = (slash == std::wstring::npos) ? norm : norm.substr(0, slash);
        if (sub.size() > root.size() && !isDirectory(sub)) {
            if (CreateDirectoryW(sub.c_str(), nullptr)) {
                if (createdAny) *createdAny = true;
            } else {
                DWORD err = GetLastError();
                if (err != ERROR_ALREADY_EXISTS || !isDirectory(sub)) return false;
            }
        }
        if (slash == std::wstring::npos) break;
        pos = slash + 1;
    }
    return isDirectory(norm);
}

inline bool removePath(const std::wstring& p) {
    if (p.empty()) return false;
    DWORD attr = GetFileAttributesW(p.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) return false;
    if (attr & FILE_ATTRIBUTE_DIRECTORY) return RemoveDirectoryW(p.c_str()) != FALSE;
    return DeleteFileW(p.c_str()) != FALSE;
}

inline bool removeAll(const std::wstring& p) {
    if (p.empty()) return false;
    DWORD attr = GetFileAttributesW(p.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) return true;
    if ((attr & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        if (attr & FILE_ATTRIBUTE_READONLY) SetFileAttributesW(p.c_str(), attr & ~FILE_ATTRIBUTE_READONLY);
        return DeleteFileW(p.c_str()) != FALSE;
    }
    // Never recurse into symlinks/junctions; just unlink the reparse point itself.
    if ((attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        return RemoveDirectoryW(p.c_str()) != FALSE;
    }
    bool ok = true;
    std::wstring pattern = join(p, L"*");
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, 0);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            std::wstring child = join(p, fd.cFileName);
            if (!removeAll(child)) ok = false;
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    if (attr & FILE_ATTRIBUTE_READONLY) SetFileAttributesW(p.c_str(), attr & ~FILE_ATTRIBUTE_READONLY);
    if (!RemoveDirectoryW(p.c_str())) ok = false;
    return ok;
}

inline std::wstring tempDirectory() {
    wchar_t buf[MAX_PATH + 2]{};
    DWORD n = GetTempPathW(ARRAYSIZE(buf), buf);
    if (n == 0) return {};
    if (n < ARRAYSIZE(buf)) return stripTrailingSeparators(std::wstring_view(buf, n));
    std::wstring big(n + 1, L'\0');
    n = GetTempPathW(static_cast<DWORD>(big.size()), big.data());
    if (n == 0 || n >= big.size()) return {};
    big.resize(n);
    return stripTrailingSeparators(big);
}

inline std::wstring canonicalPath(const std::wstring& p) {
    if (p.empty()) return {};
    HANDLE h = CreateFileW(p.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return {};
    wchar_t stackBuf[MAX_PATH + 16]{};
    DWORD n = GetFinalPathNameByHandleW(h, stackBuf, ARRAYSIZE(stackBuf), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    std::wstring result;
    if (n > 0 && n < ARRAYSIZE(stackBuf)) {
        result.assign(stackBuf, n);
    } else if (n >= ARRAYSIZE(stackBuf)) {
        result.resize(n + 1);
        DWORD n2 = GetFinalPathNameByHandleW(h, result.data(), static_cast<DWORD>(result.size()),
                                             FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
        if (n2 > 0 && n2 < result.size()) result.resize(n2);
        else result.clear();
    }
    CloseHandle(h);
    if (result.starts_with(L"\\\\?\\UNC\\")) {
        result = L"\\\\" + result.substr(8);
    } else if (result.starts_with(L"\\\\?\\") && result.size() >= 6 &&
               isDriveLetter(result[4]) && result[5] == L':') {
        result.erase(0, 4);
    }
    return stripTrailingSeparators(result);
}

inline std::wstring weaklyCanonical(const std::wstring& p) {
    if (p.empty()) return {};
    if (auto c = canonicalPath(p); !c.empty()) return c;
    wchar_t fullBuf[MAX_PATH + 16]{};
    DWORD n = GetFullPathNameW(p.c_str(), ARRAYSIZE(fullBuf), fullBuf, nullptr);
    std::wstring full;
    if (n > 0 && n < ARRAYSIZE(fullBuf)) {
        full.assign(fullBuf, n);
    } else if (n >= ARRAYSIZE(fullBuf)) {
        full.resize(n + 1);
        DWORD n2 = GetFullPathNameW(p.c_str(), static_cast<DWORD>(full.size()), full.data(), nullptr);
        if (n2 > 0 && n2 < full.size()) full.resize(n2);
    }
    std::wstring cur = full.empty() ? normalize(p) : normalize(full);
    std::vector<std::wstring> tail;
    for (;;) {
        if (auto c = canonicalPath(cur); !c.empty()) {
            std::wstring out = c;
            for (auto it = tail.rbegin(); it != tail.rend(); ++it) out = join(out, *it);
            return out;
        }
        std::wstring parent = parentPath(cur);
        if (parent.empty() || parent == cur) break;
        tail.push_back(filename(cur));
        cur = std::move(parent);
    }
    return full.empty() ? normalize(p) : normalize(full);
}

inline bool isPathWithinRoot(const std::wstring& canonicalFile, const std::wstring& canonicalRoot) {
    if (canonicalRoot.empty() || canonicalFile.size() <= canonicalRoot.size()) return false;
    if (_wcsnicmp(canonicalFile.c_str(), canonicalRoot.c_str(), canonicalRoot.size()) != 0) return false;
    if (canonicalRoot.back() == L'\\') return true;
    return canonicalFile[canonicalRoot.size()] == L'\\';
}

inline bool equivalent(const std::wstring& a, const std::wstring& b) {
    if (a.empty() || b.empty()) return false;
    HANDLE ha = CreateFileW(a.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                            OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (ha == INVALID_HANDLE_VALUE) return false;
    HANDLE hb = CreateFileW(b.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                            OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (hb == INVALID_HANDLE_VALUE) {
        CloseHandle(ha);
        return false;
    }
    BY_HANDLE_FILE_INFORMATION ia{}, ib{};
    bool ok = GetFileInformationByHandle(ha, &ia) && GetFileInformationByHandle(hb, &ib) &&
              ia.dwVolumeSerialNumber == ib.dwVolumeSerialNumber &&
              ia.nFileIndexHigh == ib.nFileIndexHigh &&
              ia.nFileIndexLow == ib.nFileIndexLow;
    CloseHandle(hb);
    CloseHandle(ha);
    return ok;
}

struct DirEntry {
    std::wstring path;
    std::wstring relPath;
    std::wstring name;
    DWORD attrs = 0;
    FILETIME lastWriteTime{};

    bool isDirectory() const { return (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0; }
    bool isRegularFile() const { return (attrs & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_DEVICE)) == 0; }
    bool isReparsePoint() const { return (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0; }
};

template <class Fn>
inline bool forEachDirEntry(const std::wstring& dir, Fn&& fn) {
    std::wstring pattern = join(dir, L"*");
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, 0);
    if (h == INVALID_HANDLE_VALUE) return false;
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        DirEntry e;
        e.name = fd.cFileName;
        e.relPath = e.name;
        e.path = join(dir, e.name);
        e.attrs = fd.dwFileAttributes;
        e.lastWriteTime = fd.ftLastWriteTime;
        if constexpr (std::is_same_v<decltype(fn(e)), bool>) {
            if (!fn(e)) break;
        } else {
            fn(e);
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return true;
}

template <class Fn>
inline bool forEachRecursive(const std::wstring& root, Fn&& fn, DWORD* winErrOut = nullptr) {
    if (winErrOut) *winErrOut = 0;
    struct Frame {
        std::wstring dir;
        std::wstring relPrefix;
    };
    std::vector<Frame> stack;
    stack.push_back({root, {}});
    bool keepGoing = true;
    while (!stack.empty() && keepGoing) {
        Frame cur = std::move(stack.back());
        stack.pop_back();
        std::wstring pattern = join(cur.dir, L"*");
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, 0);
        if (h == INVALID_HANDLE_VALUE) {
            const DWORD err = GetLastError();
            if (err == ERROR_FILE_NOT_FOUND || err == ERROR_NO_MORE_FILES) continue;
            if (winErrOut) *winErrOut = err;
            return false;
        }
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            DirEntry e;
            e.name = fd.cFileName;
            e.relPath = cur.relPrefix.empty() ? e.name : join(cur.relPrefix, e.name);
            e.path = join(cur.dir, e.name);
            e.attrs = fd.dwFileAttributes;
            e.lastWriteTime = fd.ftLastWriteTime;
            if constexpr (std::is_same_v<decltype(fn(e)), bool>) {
                if (!fn(e)) {
                    keepGoing = false;
                    break;
                }
            } else {
                fn(e);
            }
            if (e.isDirectory() && !e.isReparsePoint()) {
                stack.push_back({e.path, e.relPath});
            }
        } while (FindNextFileW(h, &fd));
        const DWORD nextErr = keepGoing ? GetLastError() : ERROR_NO_MORE_FILES;
        FindClose(h);
        if (keepGoing && nextErr != ERROR_NO_MORE_FILES) {
            if (winErrOut) *winErrOut = nextErr;
            return false;
        }
    }
    return true;
}

} // namespace tv::fs
