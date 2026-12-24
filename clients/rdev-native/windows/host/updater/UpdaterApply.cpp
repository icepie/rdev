#include "Updater.h"
#include "UpdaterInternal.h"
#include "Firewall.h"
#include "HttpClient.h"
#include "I18n.h"
#include "ProtectedFs.h"
#include "WinFs.h"
#include <windows.h>
#include <bcrypt.h>
#include <wincrypt.h>
#include <softpub.h>
#include <wintrust.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <algorithm>
#include <cwchar>

namespace tv::updater {
namespace {

bool httpDownloadToFile(const std::wstring& url, const std::wstring& dest, std::string& error,
                        const std::function<void(uint64_t, uint64_t)>& onProgress = nullptr) {
    return tv::http::downloadFile(url, dest, error, L"TailRemote-Updater/1.0",
                                  512ULL * 1024ULL * 1024ULL, 10000, 15000, onProgress);
}

std::wstring trimWide(std::wstring_view s) {
    size_t start = 0;
    while (start < s.size() && (s[start] == L' ' || s[start] == L'\t' || s[start] == L'\r' || s[start] == L'\n')) {
        ++start;
    }
    size_t end = s.size();
    while (end > start && (s[end - 1] == L' ' || s[end - 1] == L'\t' || s[end - 1] == L'\r' || s[end - 1] == L'\n')) {
        --end;
    }
    return std::wstring(s.substr(start, end - start));
}

bool wideEqualsIgnoreCase(const std::wstring& a, const std::wstring& b) {
    return !a.empty() && !b.empty() && _wcsicmp(a.c_str(), b.c_str()) == 0;
}

std::wstring certNameString(PCCERT_CONTEXT cert, DWORD type, void* typePara) {
    if (!cert) return {};
    const DWORD len = CertGetNameStringW(cert, type, 0, typePara, nullptr, 0);
    if (len <= 1) return {};
    std::wstring out(len, L'\0');
    const DWORD written = CertGetNameStringW(cert, type, 0, typePara, out.data(), len);
    if (written <= 1) return {};
    out.resize(written - 1);
    return trimWide(out);
}

bool verifyPortablePayloadDirectory(const std::wstring& rootDir,
                                    bool requireSignature,
                                    const SignerIdentity& installedSelf) {
    if (rootDir.empty() || fs::isPathOrAncestorReparsePoint(rootDir) || fs::hasReparsePointInTree(rootDir)) {
        return false;
    }
    const auto hostExe = fs::join(rootDir, L"TailRemote.exe");
    if (!fs::isRegularFile(hostExe) || fs::isReparsePoint(hostExe)) return false;

    bool allValid = true;
    const bool enumOk = fs::forEachRecursive(rootDir, [&](const fs::DirEntry& entry) {
        if (entry.isReparsePoint()) {
            allValid = false;
            return false;
        }
        if (requireSignature && entry.isRegularFile() && isExecutablePayloadPath(entry.path)) {
            if (!verifyTrustedUpdateBinary(entry.path, installedSelf)) {
                allValid = false;
                return false;
            }
        }
        return true;
    });
    return enumOk && allValid;
}

std::wstring createUpdateStagingDir() {
    return fs::createProtectedStagingDir(L"TailRemoteUpdate", false);
}

bool extractZipWithTar(const std::wstring& zipPath, const std::wstring& destDir, std::string& error) {
    fs::removeAll(destDir);
    fs::createDirectories(destDir);

    wchar_t sysDir[MAX_PATH]{};
    GetSystemDirectoryW(sysDir, ARRAYSIZE(sysDir));
    auto tarExe = fs::join(sysDir, L"tar.exe");
    std::wstring cmd = L"\"" + tarExe + L"\" -xf \"" + zipPath + L"\" -C \"" + destDir + L"\"";

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(tarExe.c_str(), cmd.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        error = "Could not launch tar.exe to extract update";
        return false;
    }
    DWORD wait = WaitForSingleObject(pi.hProcess, 60000);
    DWORD exitCode = 1;
    GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (wait != WAIT_OBJECT_0 || exitCode != 0) {
        error = "Failed to extract update archive";
        return false;
    }
    return true;
}

std::wstring locateExtractedRoot(const std::wstring& stageDir) {
    if (fs::exists(fs::join(stageDir, L"TailRemote.exe"))) return stageDir;
    auto nested = fs::join(stageDir, L"TailRemote");
    if (fs::exists(fs::join(nested, L"TailRemote.exe"))) return nested;
    std::wstring found;
    fs::forEachDirEntry(stageDir, [&](const fs::DirEntry& entry) {
        if (entry.isDirectory() && fs::exists(fs::join(entry.path, L"TailRemote.exe"))) {
            found = entry.path;
            return false;
        }
        return true;
    });
    return found;
}

void waitForPid(DWORD pid, DWORD timeoutMs) {
    if (pid == 0 || pid == GetCurrentProcessId()) return;
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!h) return;
    WaitForSingleObject(h, timeoutMs);
    CloseHandle(h);
}

void waitForTargetDirProcesses(const std::wstring& targetDir, DWORD timeoutMs) {
    const DWORD selfPid = GetCurrentProcessId();
    const ULONGLONG start = GetTickCount64();
    while (GetTickCount64() - start < timeoutMs) {
        bool anyRunning = false;
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap != INVALID_HANDLE_VALUE) {
            PROCESSENTRY32W pe{};
            pe.dwSize = sizeof(pe);
            if (Process32FirstW(snap, &pe)) {
                do {
                    if (pe.th32ProcessID == selfPid) continue;
                    if (_wcsicmp(pe.szExeFile, L"TailRemote.exe") != 0 &&
                        _wcsicmp(pe.szExeFile, L"TailRemote.Panel.exe") != 0)
                        continue;
                    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
                    if (!proc) continue;
                    wchar_t pathBuf[MAX_PATH]{};
                    DWORD sz = ARRAYSIZE(pathBuf);
                    if (QueryFullProcessImageNameW(proc, 0, pathBuf, &sz)) {
                        if (detail::pathsEquivalent(fs::parentPath(std::wstring_view(pathBuf, sz)), targetDir))
                            anyRunning = true;
                    }
                    CloseHandle(proc);
                } while (Process32NextW(snap, &pe));
            }
            CloseHandle(snap);
        }
        if (!anyRunning) return;
        Sleep(200);
    }
}

bool stopTailRemoteServiceIfRunning() {
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) return false;
    SC_HANDLE svc = OpenServiceW(scm, L"TailRemote", SERVICE_STOP | SERVICE_QUERY_STATUS);
    bool wasRunning = false;
    if (svc) {
        SERVICE_STATUS_PROCESS ssp{};
        DWORD needed = 0;
        if (QueryServiceStatusEx(svc, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&ssp), sizeof(ssp), &needed) &&
            ssp.dwCurrentState != SERVICE_STOPPED) {
            wasRunning = true;
            SERVICE_STATUS st{};
            ControlService(svc, SERVICE_CONTROL_STOP, &st);
            for (int i = 0; i < 40; ++i) {
                Sleep(250);
                if (QueryServiceStatusEx(svc, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&ssp), sizeof(ssp), &needed) &&
                    ssp.dwCurrentState == SERVICE_STOPPED)
                    break;
            }
        }
        CloseServiceHandle(svc);
    }
    CloseServiceHandle(scm);
    return wasRunning;
}

void startTailRemoteService() {
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) return;
    SC_HANDLE svc = OpenServiceW(scm, L"TailRemote", SERVICE_START);
    if (svc) {
        StartServiceW(svc, 0, nullptr);
        CloseServiceHandle(svc);
    }
    CloseServiceHandle(scm);
}

bool copyDirectoryWithRetry(const std::wstring& src, const std::wstring& dst) {
    if (fs::isPathOrAncestorReparsePoint(src) || fs::hasReparsePointInTree(src) ||
        fs::isPathOrAncestorReparsePoint(dst)) {
        return false;
    }
    bool allOk = true;
    const bool enumOk = fs::forEachRecursive(src, [&](const fs::DirEntry& entry) {
        if (entry.isReparsePoint()) {
            allOk = false;
            return false;
        }
        auto target = fs::join(dst, entry.relPath);
        if (fs::exists(target) && fs::isReparsePoint(target)) {
            allOk = false;
            return false;
        }
        if (entry.isDirectory()) {
            fs::createDirectories(target);
            return true;
        }
        fs::createDirectories(fs::parentPath(target));
        bool copied = false;
        for (int attempt = 0; attempt < 15; ++attempt) {
            if (CopyFileW(entry.path.c_str(), target.c_str(), FALSE)) {
                copied = true;
                break;
            }
            Sleep(300);
        }
        if (!copied) {
            allOk = false;
            return false;
        }
        return true;
    });
    return enumOk && allOk;
}

bool waitForInstallerProcess(HANDLE proc, std::string& error) {
    if (!proc) {
        error = "Installer process handle unavailable";
        return false;
    }
    DWORD wait = WaitForSingleObject(proc, 180000);
    DWORD exitCode = 1;
    BOOL gotCode = GetExitCodeProcess(proc, &exitCode);
    CloseHandle(proc);
    if (wait == WAIT_TIMEOUT) {
        error = "Update installer timed out";
        return false;
    }
    if (wait != WAIT_OBJECT_0 || !gotCode || exitCode != 0) {
        error = "Update installer failed or was cancelled (exit code " + std::to_string(exitCode) + ")";
        return false;
    }
    return true;
}

} // namespace

std::string computeFileSha256(const std::wstring& filePath) {
    HANDLE f = CreateFileW(filePath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (f == INVALID_HANDLE_VALUE) return {};

    BCRYPT_ALG_HANDLE hAlg = nullptr;
    BCRYPT_HASH_HANDLE hHash = nullptr;
    if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) {
        CloseHandle(f);
        return {};
    }

    DWORD hashObjSize = 0, cbData = 0, hashLen = 0;
    bool ok = (BCryptGetProperty(hAlg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&hashObjSize), sizeof(hashObjSize), &cbData, 0) == 0) &&
              (BCryptGetProperty(hAlg, BCRYPT_HASH_LENGTH, reinterpret_cast<PUCHAR>(&hashLen), sizeof(hashLen), &cbData, 0) == 0);
    std::vector<uint8_t> hashObj(hashObjSize);
    std::vector<uint8_t> digest(hashLen);

    if (ok && BCryptCreateHash(hAlg, &hHash, hashObj.data(), hashObjSize, nullptr, 0, 0) == 0) {
        char buf[65536];
        for (;;) {
            DWORD got = 0;
            if (!ReadFile(f, buf, sizeof(buf), &got, nullptr)) {
                ok = false;
                break;
            }
            if (got == 0) break;
            if (BCryptHashData(hHash, reinterpret_cast<PUCHAR>(buf), got, 0) != 0) {
                ok = false;
                break;
            }
        }
        if (ok) ok = (BCryptFinishHash(hHash, digest.data(), hashLen, 0) == 0);
    } else {
        ok = false;
    }
    CloseHandle(f);

    if (hHash) BCryptDestroyHash(hHash);
    if (hAlg) BCryptCloseAlgorithmProvider(hAlg, 0);
    if (!ok || digest.size() != 32) return {};

    static constexpr char hex[] = "0123456789abcdef";
    std::string out;
    out.reserve(64);
    for (uint8_t b : digest) {
        out.push_back(hex[b >> 4]);
        out.push_back(hex[b & 0x0f]);
    }
    return out;
}

long verifyAuthenticodeSignature(const std::wstring& filePath) {
    auto verifyWithFlags = [&](DWORD provFlags) -> LONG {
        WINTRUST_FILE_INFO fileInfo{};
        fileInfo.cbStruct = sizeof(fileInfo);
        fileInfo.pcwszFilePath = filePath.c_str();

        WINTRUST_DATA wt{};
        wt.cbStruct = sizeof(wt);
        wt.dwUIChoice = WTD_UI_NONE;
        wt.fdwRevocationChecks = WTD_REVOKE_NONE;
        wt.dwUnionChoice = WTD_CHOICE_FILE;
        wt.pFile = &fileInfo;
        wt.dwStateAction = WTD_STATEACTION_VERIFY;
        wt.dwProvFlags = provFlags;

        GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
        LONG status = WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &action, &wt);

        wt.dwStateAction = WTD_STATEACTION_CLOSE;
        WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &action, &wt);
        return status;
    };

    // Verify signature without WTD_SAFER_FLAG; try cache-only first, then allow AIA/root retrieval.
    LONG status = verifyWithFlags(WTD_CACHE_ONLY_URL_RETRIEVAL);
    if (status == CERT_E_UNTRUSTEDROOT || status == CERT_E_CHAINING) {
        status = verifyWithFlags(0);
    }
    return status;
}

bool isAuthenticodeSigned(const std::wstring& filePath) {
    return verifyAuthenticodeSignature(filePath) == ERROR_SUCCESS;
}

SignerIdentity queryAuthenticodeSigner(const std::wstring& filePath) {
    SignerIdentity id;
    if (filePath.empty() || fs::isReparsePoint(filePath)) return id;

    HCERTSTORE hStore = nullptr;
    HCRYPTMSG hMsg = nullptr;
    if (!CryptQueryObject(CERT_QUERY_OBJECT_FILE, filePath.c_str(),
                          CERT_QUERY_CONTENT_FLAG_PKCS7_SIGNED_EMBED,
                          CERT_QUERY_FORMAT_FLAG_BINARY, 0, nullptr, nullptr, nullptr,
                          &hStore, &hMsg, nullptr)) {
        return id;
    }

    DWORD signerInfoSize = 0;
    if (CryptMsgGetParam(hMsg, CMSG_SIGNER_INFO_PARAM, 0, nullptr, &signerInfoSize) &&
        signerInfoSize > 0 && signerInfoSize <= 1024 * 1024) {
        std::vector<uint8_t> buf(signerInfoSize);
        if (CryptMsgGetParam(hMsg, CMSG_SIGNER_INFO_PARAM, 0, buf.data(), &signerInfoSize)) {
            const auto* signerInfo = reinterpret_cast<const CMSG_SIGNER_INFO*>(buf.data());
            CERT_INFO certInfo{};
            certInfo.Issuer = signerInfo->Issuer;
            certInfo.SerialNumber = signerInfo->SerialNumber;
            PCCERT_CONTEXT cert = CertFindCertificateInStore(
                hStore, X509_ASN_ENCODING | PKCS_7_ASN_ENCODING, 0, CERT_FIND_SUBJECT_CERT, &certInfo, nullptr);
            if (cert) {
                id.organization = certNameString(cert, CERT_NAME_ATTR_TYPE, const_cast<char*>(szOID_ORGANIZATION_NAME));
                id.commonName = certNameString(cert, CERT_NAME_ATTR_TYPE, const_cast<char*>(szOID_COMMON_NAME));
                id.displayName = certNameString(cert, CERT_NAME_SIMPLE_DISPLAY_TYPE, nullptr);
                CertFreeCertificateContext(cert);
            }
        }
    }

    if (hStore) CertCloseStore(hStore, 0);
    if (hMsg) CryptMsgClose(hMsg);
    return id;
}

bool isTrustedUpdatePublisher(const SignerIdentity& candidate, const SignerIdentity& installedSelf) {
    const std::wstring candOrg = trimWide(candidate.organization);
    const std::wstring candCn = trimWide(candidate.commonName);
    const std::wstring candDisplay = trimWide(candidate.displayName);
    if (candOrg.empty() && candCn.empty() && candDisplay.empty()) return false;

    static constexpr const wchar_t* kOfficialPublishers[] = {
        L"SignPath Foundation",
        L"Red Dawn Digital LLC",
    };
    for (const wchar_t* official : kOfficialPublishers) {
        const std::wstring expected(official);
        if (wideEqualsIgnoreCase(candOrg, expected) ||
            wideEqualsIgnoreCase(candCn, expected) ||
            wideEqualsIgnoreCase(candDisplay, expected)) {
            return true;
        }
    }

    const std::wstring selfOrg = trimWide(installedSelf.organization);
    const std::wstring selfCn = trimWide(installedSelf.commonName);
    const std::wstring selfDisplay = trimWide(installedSelf.displayName);
    if (wideEqualsIgnoreCase(candOrg, selfOrg)) return true;
    if (wideEqualsIgnoreCase(candCn, selfCn)) return true;
    if (selfOrg.empty() && selfCn.empty() && wideEqualsIgnoreCase(candDisplay, selfDisplay)) return true;
    return false;
}

bool isExecutablePayloadPath(const std::wstring& filePath) {
    const std::wstring ext = fs::extension(filePath);
    return _wcsicmp(ext.c_str(), L".exe") == 0 ||
           _wcsicmp(ext.c_str(), L".com") == 0 ||
           _wcsicmp(ext.c_str(), L".dll") == 0;
}

bool verifyTrustedUpdateBinary(const std::wstring& filePath, const SignerIdentity& installedSelf) {
    if (filePath.empty() || fs::isReparsePoint(filePath) || !fs::isRegularFile(filePath)) return false;
    if (verifyAuthenticodeSignature(filePath) != ERROR_SUCCESS) return false;
    return isTrustedUpdatePublisher(queryAuthenticodeSigner(filePath), installedSelf);
}

ApplyResult downloadAndApplyUpdate(const UpdateInfo& info,
                                   bool relaunchPanel,
                                   unsigned long panelPid,
                                   const std::function<void(ApplyStage)>& onStage,
                                   const std::function<void(double)>& onProgress) {
    ApplyResult res;
    if (info.urls.empty() || !detail::isValidSha256Hex(info.sha256)) {
        res.error = "Invalid update metadata";
        return res;
    }

    const auto updateDir = createUpdateStagingDir();
    if (updateDir.empty()) {
        res.error = "Could not prepare update folder";
        return res;
    }
    const std::wstring filename = info.isSetup
        ? (L"TailRemote-" + i18n::toWide(info.version) + L"-setup.exe")
        : (L"TailRemote-" + i18n::toWide(info.version) + L"-portable.zip");
    const auto downloadPath = fs::join(updateDir, filename);

    if (onStage) onStage(ApplyStage::Downloading);
    bool downloaded = false;
    std::string lastErr;
    for (const auto& u : info.urls) {
        std::string err;
        ULONGLONG lastEmit = 0;
        auto progCb = [&](uint64_t got, uint64_t total) {
            if (!onProgress) return;
            const ULONGLONG now = GetTickCount64();
            if (now - lastEmit < 120 && (total == 0 || got < total)) return;
            lastEmit = now;
            double p = total > 0 ? std::clamp(static_cast<double>(got) / static_cast<double>(total), 0.0, 1.0) : 0.0;
            onProgress(p);
        };
        if (httpDownloadToFile(i18n::toWide(u), downloadPath, err, progCb)) {
            if (onProgress) onProgress(1.0);
            downloaded = true;
            break;
        }
        lastErr = err;
    }
    if (!downloaded) {
        fs::removeAll(updateDir);
        res.error = lastErr.empty() ? "All download mirrors failed" : lastErr;
        return res;
    }

    if (onStage) onStage(ApplyStage::Verifying);
    if (fs::isReparsePoint(downloadPath) || !fs::isRegularFile(downloadPath)) {
        fs::removeAll(updateDir);
        res.error = "Downloaded update file is invalid";
        return res;
    }
    const std::string actualSha = computeFileSha256(downloadPath);
    if (actualSha.empty() || detail::toLowerAscii(actualSha) != detail::toLowerAscii(info.sha256)) {
        fs::removeAll(updateDir);
        res.error = "SHA-256 verification failed";
        return res;
    }

    const std::wstring selfPath = detail::selfExecutablePath();
    const bool requireSignature = isAuthenticodeSigned(selfPath);
    const SignerIdentity installedSelf = requireSignature ? queryAuthenticodeSigner(selfPath) : SignerIdentity{};
    if (info.isSetup) {
        if (requireSignature && !verifyTrustedUpdateBinary(downloadPath, installedSelf)) {
            fs::removeAll(updateDir);
            res.error = "Authenticode signature verification failed";
            return res;
        }
        if (onStage) onStage(ApplyStage::Installing);
        const std::wstring setupParams = relaunchPanel ? L"/VERYSILENT --open-panel" : L"/VERYSILENT";
        std::wstring setupCmd = L"\"" + downloadPath + L"\" " + setupParams;
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        HANDLE childProc = nullptr;
        if (CreateProcessW(downloadPath.c_str(), setupCmd.data(), nullptr, nullptr, FALSE,
                           DETACHED_PROCESS | CREATE_NO_WINDOW, nullptr, updateDir.c_str(), &si, &pi)) {
            CloseHandle(pi.hThread);
            childProc = pi.hProcess;
        } else {
            SHELLEXECUTEINFOW sei{sizeof sei};
            sei.fMask = SEE_MASK_NOCLOSEPROCESS;
            sei.lpVerb = L"open";
            sei.lpFile = downloadPath.c_str();
            sei.lpParameters = setupParams.c_str();
            sei.lpDirectory = updateDir.c_str();
            sei.nShow = SW_SHOWNORMAL;
            if (!ShellExecuteExW(&sei)) {
                fs::removeAll(updateDir);
                res.error = GetLastError() == ERROR_CANCELLED ? "Update cancelled." : "Failed to launch installer";
                return res;
            }
            childProc = sei.hProcess;
        }
        const bool ok = waitForInstallerProcess(childProc, res.error);
        fs::removeAll(updateDir);
        if (!ok) return res;
        res.ok = true;
        return res;
    }

    // Portable zip update flow
    const auto stageDir = fs::join(updateDir, L"stage-" + std::to_wstring(GetCurrentProcessId()));
    std::string extractErr;
    if (!extractZipWithTar(downloadPath, stageDir, extractErr)) {
        fs::removeAll(updateDir);
        res.error = extractErr;
        return res;
    }
    if (fs::hasReparsePointInTree(stageDir)) {
        fs::removeAll(updateDir);
        res.error = "Extracted update archive contains unsupported links";
        return res;
    }
    const auto sourceRoot = locateExtractedRoot(stageDir);
    if (sourceRoot.empty()) {
        fs::removeAll(updateDir);
        res.error = "Extracted archive does not contain TailRemote.exe";
        return res;
    }
    if (!verifyPortablePayloadDirectory(sourceRoot, requireSignature, installedSelf)) {
        fs::removeAll(updateDir);
        res.error = "Authenticode signature verification failed";
        return res;
    }

    if (onStage) onStage(ApplyStage::Installing);
    const auto targetDir = detail::selfExecutableDir();
    const auto hostExe = fs::join(targetDir, L"TailRemote.exe");
    const auto helperExe = fs::join(updateDir, L"TailRemote-updater.exe");
    if (!fs::copyFileNoReparse(hostExe, helperExe)) {
        fs::removeAll(updateDir);
        res.error = "Could not prepare update helper";
        return res;
    }

    std::wstring cmd = L"\"" + helperExe + L"\" --apply-update \"" +
                       sourceRoot + L"\" \"" + targetDir + L"\" " +
                       (relaunchPanel ? L"1 " : L"0 ") + std::to_wstring(panelPid);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(helperExe.c_str(), cmd.data(), nullptr, nullptr, FALSE,
                        DETACHED_PROCESS | CREATE_NO_WINDOW, nullptr, updateDir.c_str(), &si, &pi)) {
        fs::removeAll(updateDir);
        res.error = "Could not launch update helper";
        return res;
    }
    CloseHandle(pi.hThread);
    if (!waitForInstallerProcess(pi.hProcess, res.error)) {
        fs::removeAll(updateDir);
        return res;
    }
    res.ok = true;
    return res;
}

int runApplyUpdate(const std::vector<std::wstring>& args) {
    // args: ["--apply-update", sourceDir, targetDir, relaunchPanel, panelPid]
    if (args.size() < 5) return 1;
    std::wstring sourceDir = args[1];
    std::wstring targetDir = args[2];
    bool relaunchPanel = (args[3] == L"1");
    DWORD panelPid = 0;
    {
        wchar_t* end = nullptr;
        unsigned long parsed = std::wcstoul(args[4].c_str(), &end, 10);
        if (end && end != args[4].c_str()) panelPid = static_cast<DWORD>(parsed);
    }

    const std::wstring selfPath = detail::selfExecutablePath();
    const bool requireSignature = isAuthenticodeSigned(selfPath);
    const SignerIdentity installedSelf = requireSignature ? queryAuthenticodeSigner(selfPath) : SignerIdentity{};
    if (!verifyPortablePayloadDirectory(sourceDir, requireSignature, installedSelf)) {
        return 1;
    }

    // Ask running TailRemoteHost tray window to close gracefully
    if (HWND hostWnd = FindWindowW(L"TailRemoteHost", nullptr)) {
        PostMessageW(hostWnd, WM_CLOSE, 0, 0);
    }
    if (HWND panelWnd = FindWindowW(L"TailRemote.NativePanel", nullptr)) {
        PostMessageW(panelWnd, WM_CLOSE, 0, 0);
    }

    waitForPid(panelPid, 10000);
    waitForTargetDirProcesses(targetDir, 15000);

    bool serviceWasRunning = stopTailRemoteServiceIfRunning();
    bool ok = copyDirectoryWithRetry(sourceDir, targetDir);
    if (ok) ensureFirewallRules(fs::join(targetDir, L"TailRemote.exe"));

    if (serviceWasRunning) {
        startTailRemoteService();
        if (relaunchPanel) {
            auto hostExe = fs::join(targetDir, L"TailRemote.exe");
            if (fs::exists(hostExe))
                ShellExecuteW(nullptr, L"open", hostExe.c_str(), L"--panel", targetDir.c_str(), SW_SHOWNORMAL);
        }
    } else {
        auto hostExe = fs::join(targetDir, L"TailRemote.exe");
        if (fs::exists(hostExe)) {
            ShellExecuteW(nullptr, L"open", hostExe.c_str(), relaunchPanel ? nullptr : L"--tray",
                          targetDir.c_str(), SW_SHOWNORMAL);
        }
    }

    // Best-effort cleanup of staging directory
    auto parent = fs::parentPath(sourceDir);
    if (fs::filename(parent).starts_with(L"stage-"))
        fs::removeAll(parent);
    else if (fs::filename(sourceDir).starts_with(L"stage-"))
        fs::removeAll(sourceDir);

    return ok ? 0 : 1;
}

} // namespace tv::updater
