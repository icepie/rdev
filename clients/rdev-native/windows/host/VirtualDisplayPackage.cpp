#include "VirtualDisplay.h"
#include "HttpClient.h"
#include "I18n.h"
#include "ProtectedFs.h"
#include "updater/Updater.h"
#include "WinFs.h"
#include <windows.h>
#include <shellapi.h>
#include "Json.h"
#include <algorithm>
#include <cctype>
#include <utility>

#include "VirtualDisplayInternal.h"

namespace tv::vdd {
using detail::runHiddenProcess;
namespace detail {
bool runHiddenProcess(const std::wstring& exe, const std::wstring& cmdLine, DWORD timeoutMs, DWORD* exitCodeOut) {
    std::wstring mutableCmd = cmdLine;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.empty() ? nullptr : exe.c_str(), mutableCmd.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
        return false;
    DWORD wait = WaitForSingleObject(pi.hProcess, timeoutMs);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (exitCodeOut) *exitCodeOut = code;
    return wait == WAIT_OBJECT_0;
}

} // namespace detail

namespace {
std::string toLowerAscii(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string driverPlatformKey() {
    return "windows-x64-vdd";
}

bool httpGetString(const std::wstring& url, std::string& out, int timeoutMs) {
    std::string err;
    return tv::http::getString(url, out, err, L"TailRemote-VDD/1.0", nullptr, 2 * 1024 * 1024, timeoutMs, timeoutMs);
}

bool httpDownloadFile(const std::wstring& url, const std::wstring& dest, std::string& error) {
    return tv::http::downloadFile(url, dest, error, L"TailRemote-VDD/1.0", 64ULL * 1024ULL * 1024ULL, 10000, 15000);
}

std::wstring findFileRecursive(const std::wstring& root, const wchar_t* filename) {
    std::wstring found;
    fs::forEachRecursive(root, [&](const fs::DirEntry& entry) {
        if (entry.isRegularFile() && !entry.isReparsePoint() && _wcsicmp(entry.name.c_str(), filename) == 0) {
            found = entry.path;
            return false;
        }
        return true;
    });
    return found;
}

} // namespace

DriverSpec pinnedDriverSpec() {
    return {
        "26.12.3",
        {
            "https://github.com/VirtualDrivers/Virtual-Display-Driver/releases/download/26.12.3/VirtualDisplayDriver-x64.Driver.Only.zip",
            "https://dl.tailremote.com/drivers/vdd/26.12.3/VirtualDisplayDriver-x64.Driver.Only.zip"
        },
        "9238068c6288e05445381e7bfb111d71e1a554d44f5f9293d5156d181c83c066"
    };
}

bool isApprovedVddMirrorUrl(std::string_view url) {
    if (url.size() <= 8) return false;
    for (unsigned char c : url) {
        if (c <= 0x20 || c >= 0x7f) return false;
    }
    const std::string scheme = toLowerAscii(std::string(url.substr(0, 8)));
    if (scheme != "https://") return false;

    const std::string_view rest = url.substr(8);
    const size_t slash = rest.find('/');
    if (slash == std::string_view::npos || slash == 0 || slash + 1 >= rest.size()) return false;
    const std::string_view authority = rest.substr(0, slash);
    if (authority.find('@') != std::string_view::npos ||
        authority.find('\\') != std::string_view::npos ||
        authority.find('?') != std::string_view::npos ||
        authority.find('#') != std::string_view::npos) {
        return false;
    }

    std::string_view hostView = authority;
    const size_t colon = authority.find(':');
    if (colon != std::string_view::npos) {
        if (authority.substr(colon) != ":443") return false;
        hostView = authority.substr(0, colon);
    }
    if (hostView.empty()) return false;

    const std::string host = toLowerAscii(std::string(hostView));
    static constexpr std::string_view kAllowedHosts[] = {
        "github.com",
        "objects.githubusercontent.com",
        "release-assets.githubusercontent.com",
        "dl.tailremote.com",
    };
    for (const auto allowed : kAllowedHosts) {
        if (host == allowed) return true;
    }
    return false;
}

DriverSpec mergeRemoteDriverManifest(const DriverSpec& pinned, std::string_view manifestJson) {
    DriverSpec spec = pinned;
    if (manifestJson.empty()) return spec;
    auto doc = JsonDoc::parse(std::string(manifestJson));
    const auto key = driverPlatformKey();
    if (auto d = doc["drivers"][key]; d.isObject()) {
        const std::string remoteSha = toLowerAscii(d.str("sha256"));
        if (!remoteSha.empty() && remoteSha != toLowerAscii(pinned.sha256)) {
            return spec;
        }
        std::vector<std::string> urls;
        d["urls"].forEachArray([&](JsonVal u) {
            if (u.isString()) {
                auto s = u.str();
                if (isApprovedVddMirrorUrl(s)) urls.push_back(std::move(s));
            }
        });
        if (!urls.empty()) {
            spec.urls = std::move(urls);
        }
    }
    return spec;
}

DriverSpec resolveDriverSpec() {
    auto spec = pinnedDriverSpec();
    std::string body;
    if (httpGetString(updater::kManifestUrl, body, 3000)) {
        spec = mergeRemoteDriverManifest(spec, body);
    }
    return spec;
}

namespace detail {
bool extractAndVerifyDriverZip(const std::wstring& zipPath,
                               const std::wstring& extractDir,
                               std::wstring& driverDirOut,
                               std::string& errorOut,
                               std::string& detailOut) {
    driverDirOut.clear();
    if (zipPath.empty() || fs::isPathOrAncestorReparsePoint(zipPath) || !fs::isRegularFile(zipPath)) {
        errorOut = "Driver package path is invalid.";
        return false;
    }

    const std::string expectedSha = toLowerAscii(pinnedDriverSpec().sha256);
    const std::string actualSha = updater::computeFileSha256(zipPath);
    if (actualSha.empty() || toLowerAscii(actualSha) != expectedSha) {
        errorOut = "Driver SHA-256 verification failed.";
        return false;
    }

    fs::removeAll(extractDir);
    if (!fs::createDirectories(extractDir) || fs::isPathOrAncestorReparsePoint(extractDir)) {
        errorOut = "Failed to prepare Virtual Display Driver staging folder.";
        return false;
    }

    wchar_t sysDir[MAX_PATH]{};
    GetSystemDirectoryW(sysDir, ARRAYSIZE(sysDir));
    const auto tarExe = fs::join(sysDir, L"tar.exe");
    DWORD tarExit = 1;
    if (!runHiddenProcess(tarExe,
                          L"\"" + tarExe + L"\" -xf \"" + zipPath + L"\" -C \"" + extractDir + L"\"",
                          30000, &tarExit) ||
        tarExit != 0) {
        fs::removeAll(extractDir);
        errorOut = "Failed to extract Virtual Display Driver archive.";
        return false;
    }

    if (fs::hasReparsePointInTree(extractDir)) {
        fs::removeAll(extractDir);
        errorOut = "Driver package contains unsupported links.";
        return false;
    }

    const auto infPath = findFileRecursive(extractDir, L"MttVDD.inf");
    const auto dllPath = findFileRecursive(extractDir, L"MttVDD.dll");
    const auto catPath = findFileRecursive(extractDir, L"MttVDD.cat");
    if (infPath.empty() || dllPath.empty() || catPath.empty()) {
        fs::removeAll(extractDir);
        errorOut = "Driver package is missing required MttVDD files.";
        return false;
    }

    const std::pair<const std::wstring&, const char*> signedFiles[] = {
        {dllPath, "MttVDD.dll"},
        {catPath, "MttVDD.cat"},
    };
    for (const auto& [path, label] : signedFiles) {
        const long trust = updater::verifyAuthenticodeSignature(path);
        if (trust != ERROR_SUCCESS) {
            fs::removeAll(extractDir);
            const uint32_t code = static_cast<uint32_t>(trust);
            errorOut = policy::formatAuthenticodeFailureError(code);
            detailOut = policy::formatAuthenticodeFailureDetail(label, code);
            OutputDebugStringA((detailOut + "\n").c_str());
            return false;
        }
    }

    driverDirOut = fs::parentPath(infPath);
    return true;
}
} // namespace detail

namespace {
struct PreparedDriver {
    std::wstring workDir;
    std::wstring zipPath;
    std::string error;
    std::string detail;
    bool ok = false;
};

PreparedDriver prepareVerifiedDriverPackage(const std::wstring& stagePrefix,
                                            const std::function<void(const std::string&)>& onStage) {
    PreparedDriver out;
    if (onStage) onStage("downloading");
    auto spec = resolveDriverSpec();

    out.workDir = fs::createProtectedStagingDir(L"TailRemoteVDD-" + stagePrefix, isProcessElevated());
    if (out.workDir.empty()) {
        out.error = "Could not prepare Virtual Display Driver staging folder.";
        return out;
    }
    out.zipPath = fs::join(out.workDir, L"VirtualDisplayDriver-" + i18n::toWide(spec.version) + L".zip");

    bool downloaded = false;
    std::string lastErr;
    for (const auto& u : spec.urls) {
        std::string err;
        if (httpDownloadFile(i18n::toWide(u), out.zipPath, err)) {
            downloaded = true;
            break;
        }
        lastErr = err;
    }
    if (!downloaded) {
        fs::removeAll(out.workDir);
        out.error = lastErr.empty() ? "Could not download Virtual Display Driver." : lastErr;
        return out;
    }

    if (onStage) onStage("verifying");
    const auto verifyDir = fs::join(out.workDir, L"verify");
    std::wstring driverDir;
    if (!detail::extractAndVerifyDriverZip(out.zipPath, verifyDir, driverDir, out.error, out.detail)) {
        fs::removeAll(out.workDir);
        return out;
    }
    fs::removeAll(verifyDir);

    out.ok = true;
    return out;
}
} // namespace

InstallResult downloadAndInstallDriverSilent(int initialWidth, int initialHeight, bool createDisplay) {
    InstallResult res;
    if (!isProcessElevated()) {
        res.error = "Administrator privileges required.";
        return res;
    }
    auto prep = prepareVerifiedDriverPackage(L"silent", nullptr);
    if (!prep.ok) {
        res.error = prep.error;
        res.detail = prep.detail;
        return res;
    }
    int code = detail::runInstallVddDetailed({
        L"--install-vdd",
        prep.zipPath,
        createDisplay ? L"1" : L"0",
        std::to_wstring(std::clamp(initialWidth, 640, 5120)),
        std::to_wstring(std::clamp(initialHeight, 480, 2880))
    }, &res.detail);
    fs::removeAll(prep.workDir);
    if (code != 0) {
        const uint32_t ucode = static_cast<uint32_t>(code);
        res.error = policy::formatInstallExitError(ucode);
        if (res.detail.empty()) res.detail = policy::formatInstallExitDetail(ucode);
        OutputDebugStringA((res.detail + "\n").c_str());
        return res;
    }
    res.ok = isDriverInstalled();
    if (!res.ok) res.error = "Driver installed, but virtual display adapter was not detected.";
    return res;
}

InstallResult downloadAndInstallDriver(HWND parentHwnd,
                                       int initialWidth,
                                       int initialHeight,
                                       bool createDisplay,
                                       const std::function<void(const std::string&)>& onStage) {
    InstallResult res;
    auto prep = prepareVerifiedDriverPackage(L"uac", onStage);
    if (!prep.ok) {
        res.error = prep.error;
        res.detail = prep.detail;
        return res;
    }

    if (onStage) onStage("installing");
    wchar_t selfPath[MAX_PATH]{};
    GetModuleFileNameW(nullptr, selfPath, MAX_PATH);
    auto hostExe = fs::join(fs::parentPath(selfPath), L"TailRemote.exe");
    if (!fs::exists(hostExe)) {
        fs::removeAll(prep.workDir);
        res.error = "TailRemote.exe not found next to panel.";
        return res;
    }

    std::wstring params = L"--install-vdd \"" + prep.zipPath + L"\" " +
                          (createDisplay ? L"1 " : L"0 ") +
                          std::to_wstring(std::clamp(initialWidth, 640, 5120)) + L" " +
                          std::to_wstring(std::clamp(initialHeight, 480, 2880));

    SHELLEXECUTEINFOW sei{sizeof(sei)};
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.hwnd = parentHwnd;
    sei.lpVerb = L"runas";
    sei.lpFile = hostExe.c_str();
    sei.lpParameters = params.c_str();
    sei.nShow = SW_HIDE;

    if (!ShellExecuteExW(&sei)) {
        DWORD err = GetLastError();
        fs::removeAll(prep.workDir);
        if (err == ERROR_CANCELLED) {
            res.cancelled = true;
            res.error = "Administrator approval was cancelled.";
        } else {
            res.error = "Failed to launch elevated driver installer (error " + std::to_string(err) + ").";
        }
        return res;
    }
    if (sei.hProcess) {
        DWORD wait = WaitForSingleObject(sei.hProcess, 60000);
        if (wait == WAIT_TIMEOUT) {
            CloseHandle(sei.hProcess);
            fs::removeAll(prep.workDir);
            res.error = "Virtual Display Driver installation timed out.";
            return res;
        }
        DWORD code = 1;
        GetExitCodeProcess(sei.hProcess, &code);
        CloseHandle(sei.hProcess);
        fs::removeAll(prep.workDir);
        if (code != 0) {
            res.error = policy::formatInstallExitError(static_cast<uint32_t>(code));
            res.detail = policy::formatInstallExitDetail(static_cast<uint32_t>(code));
            OutputDebugStringA((res.detail + "\n").c_str());
            return res;
        }
    } else {
        fs::removeAll(prep.workDir);
    }
    res.ok = isDriverInstalled();
    if (!res.ok) res.error = "Driver installed, but virtual display adapter was not detected.";
    return res;
}

} // namespace tv::vdd
