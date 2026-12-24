#include "Firewall.h"
#include "ProtectedFs.h"
#include "VirtualDisplay.h"
#include "updater/Updater.h"
#include "../installer/InstallerInternal.h"
#include <winioctl.h>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace tv;

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "FAIL: %s (%s:%d)\n", #cond, __FILE__, __LINE__); \
            return 1;                                                            \
        }                                                                        \
    } while (0)

namespace {

bool createDirectoryJunction(const std::wstring& junctionDir, const std::wstring& targetDir) {
    if (!CreateDirectoryW(junctionDir.c_str(), nullptr)) return false;
    HANDLE h = CreateFileW(junctionDir.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        RemoveDirectoryW(junctionDir.c_str());
        return false;
    }

    const std::wstring subst = L"\\??\\" + targetDir;
    const WORD substBytes = static_cast<WORD>(subst.size() * sizeof(wchar_t));
    const WORD printBytes = static_cast<WORD>(targetDir.size() * sizeof(wchar_t));
    const WORD pathBytes = static_cast<WORD>(substBytes + sizeof(wchar_t) + printBytes + sizeof(wchar_t));

    struct MountPointHeader {
        DWORD reparseTag;
        WORD reparseDataLength;
        WORD reserved;
        WORD substituteNameOffset;
        WORD substituteNameLength;
        WORD printNameOffset;
        WORD printNameLength;
    };
    static_assert(sizeof(MountPointHeader) == 16);

    std::vector<uint8_t> buf(sizeof(MountPointHeader) + pathBytes, 0);
    MountPointHeader hdr{};
    hdr.reparseTag = IO_REPARSE_TAG_MOUNT_POINT;
    hdr.reparseDataLength = static_cast<WORD>(8 + pathBytes);
    hdr.substituteNameOffset = 0;
    hdr.substituteNameLength = substBytes;
    hdr.printNameOffset = static_cast<WORD>(substBytes + sizeof(wchar_t));
    hdr.printNameLength = printBytes;
    std::memcpy(buf.data(), &hdr, sizeof(hdr));
    std::memcpy(buf.data() + sizeof(hdr), subst.c_str(), substBytes);
    std::memcpy(buf.data() + sizeof(hdr) + hdr.printNameOffset, targetDir.c_str(), printBytes);

    DWORD returned = 0;
    const BOOL ok = DeviceIoControl(h, FSCTL_SET_REPARSE_POINT, buf.data(), static_cast<DWORD>(buf.size()),
                                    nullptr, 0, &returned, nullptr);
    CloseHandle(h);
    if (!ok) {
        RemoveDirectoryW(junctionDir.c_str());
        return false;
    }
    return true;
}

int testServiceDirectoryTrust() {
    CHECK(!fs::isTrustedServiceDirectory(L""));
    CHECK(!fs::isTrustedServiceExecutable(L""));

    wchar_t sysDirBuf[MAX_PATH]{};
    const UINT sysLen = GetSystemDirectoryW(sysDirBuf, ARRAYSIZE(sysDirBuf));
    CHECK(sysLen > 0 && sysLen < ARRAYSIZE(sysDirBuf));
    const std::wstring sysDir(sysDirBuf, sysLen);
    CHECK(fs::isTrustedServiceDirectory(sysDir));
    CHECK(!fs::isTrustedServiceExecutable(sysDir));

    const std::wstring cmdExe = fs::join(sysDir, L"cmd.exe");
    CHECK(fs::isTrustedServiceExecutable(cmdExe));

    wchar_t pfBuf[MAX_PATH]{};
    const DWORD pfLen = GetEnvironmentVariableW(L"ProgramFiles", pfBuf, ARRAYSIZE(pfBuf));
    if (pfLen > 0 && pfLen < ARRAYSIZE(pfBuf)) {
        CHECK(fs::isTrustedServiceDirectory(std::wstring(pfBuf, pfLen)));
    }

    const std::wstring tempRoot = fs::tempDirectory();
    CHECK(!tempRoot.empty());
    const std::wstring scratch = fs::join(tempRoot, L"TailRemoteSvcTrust-" + fs::randomHexNonce(8));
    CHECK(CreateDirectoryW(scratch.c_str(), nullptr) != FALSE);

    const std::wstring writableDir = fs::join(scratch, L"user-writable");
    PSECURITY_DESCRIPTOR writableSd = nullptr;
    CHECK(ConvertStringSecurityDescriptorToSecurityDescriptorW(
              L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;0x1301bf;;;BU)", SDDL_REVISION_1, &writableSd, nullptr) !=
          FALSE);
    SECURITY_ATTRIBUTES writableSa{sizeof(SECURITY_ATTRIBUTES), writableSd, FALSE};
    const BOOL createdWritable = CreateDirectoryW(writableDir.c_str(), &writableSa);
    LocalFree(writableSd);
    CHECK(createdWritable != FALSE);
    CHECK(!fs::isTrustedServiceDirectory(writableDir));

    const std::wstring writableExe = fs::join(writableDir, L"fake.exe");
    HANDLE f = CreateFileW(writableExe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(f != INVALID_HANDLE_VALUE);
    CloseHandle(f);
    CHECK(!fs::isTrustedServiceExecutable(writableExe));

    const std::wstring junctionDir = fs::join(scratch, L"trusted-junction");
    CHECK(createDirectoryJunction(junctionDir, sysDir));
    CHECK(fs::isReparsePoint(junctionDir));
    CHECK(!fs::isTrustedServiceDirectory(junctionDir));
    CHECK(!fs::isTrustedServiceExecutable(fs::join(junctionDir, L"cmd.exe")));
    RemoveDirectoryW(junctionDir.c_str());

    const std::wstring symlinkExe = fs::join(scratch, L"cmd-link.exe");
    bool symlinkCreated = CreateSymbolicLinkW(symlinkExe.c_str(), cmdExe.c_str(),
                                              SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE) != 0;
    if (!symlinkCreated && GetLastError() == ERROR_INVALID_PARAMETER) {
        symlinkCreated = CreateSymbolicLinkW(symlinkExe.c_str(), cmdExe.c_str(), 0) != 0;
    }
    if (symlinkCreated) {
        CHECK(fs::isReparsePoint(symlinkExe));
        CHECK(!fs::isTrustedServiceExecutable(symlinkExe));
        DeleteFileW(symlinkExe.c_str());
    } else if (fs::isCurrentProcessElevated()) {
        CHECK(false);
    }

    if (fs::isCurrentProcessElevated()) {
        const std::wstring protectedUnderWritable = fs::join(writableDir, L"admin-protected-leaf");
        CHECK(fs::ensureProtectedDirectory(protectedUnderWritable,
                                           L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;0x1200a9;;;BU)"));
        CHECK(!fs::isTrustedServiceDirectory(protectedUnderWritable));

        if (pfLen > 0 && pfLen < ARRAYSIZE(pfBuf)) {
            const std::wstring trustedDir =
                fs::join(std::wstring(pfBuf, pfLen), L"TailRemoteSvcTrust-" + fs::randomHexNonce(8));
            CHECK(fs::ensureProtectedDirectory(trustedDir,
                                               L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;0x1200a9;;;BU)"));
            CHECK(fs::isTrustedServiceDirectory(trustedDir));

            const std::wstring trustedExe = fs::join(trustedDir, L"trusted.exe");
            HANDLE tf = CreateFileW(trustedExe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL,
                                    nullptr);
            CHECK(tf != INVALID_HANDLE_VALUE);
            CloseHandle(tf);
            CHECK(fs::isTrustedServiceExecutable(trustedExe));

            const std::wstring writableExeInTrusted = fs::join(trustedDir, L"writable.exe");
            PSECURITY_DESCRIPTOR fileWritableSd = nullptr;
            CHECK(ConvertStringSecurityDescriptorToSecurityDescriptorW(
                      L"D:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;0x1301bf;;;BU)", SDDL_REVISION_1, &fileWritableSd, nullptr) !=
                  FALSE);
            SECURITY_ATTRIBUTES fileWritableSa{sizeof(SECURITY_ATTRIBUTES), fileWritableSd, FALSE};
            HANDLE wf = CreateFileW(writableExeInTrusted.c_str(), GENERIC_WRITE, 0, &fileWritableSa, CREATE_NEW,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
            LocalFree(fileWritableSd);
            CHECK(wf != INVALID_HANDLE_VALUE);
            CloseHandle(wf);
            CHECK(!fs::isTrustedServiceExecutable(writableExeInTrusted));

            const std::wstring symlinkExeInTrusted = fs::join(trustedDir, L"symlink.exe");
            const BOOL symOk = CreateSymbolicLinkW(symlinkExeInTrusted.c_str(), cmdExe.c_str(), 0);
            CHECK(symOk != 0);
            CHECK(fs::isReparsePoint(symlinkExeInTrusted));
            CHECK(!fs::isTrustedServiceExecutable(symlinkExeInTrusted));

            CHECK(fs::removeAll(trustedDir));
        }
    }

    CHECK(fs::removeAll(scratch));
    return 0;
}

} // namespace

int main() {
    // 1. Updater publisher allowlist pinning
    {
        const updater::SignerIdentity evSelf{L"Red Dawn Digital LLC", L"Red Dawn Digital LLC", L"Red Dawn Digital LLC"};
        const updater::SignerIdentity signPath{L"SignPath Foundation", L"SignPath Foundation", L"SignPath Foundation"};
        const updater::SignerIdentity customSelf{L"Custom Dev Org", L"Custom Dev CN", L"Custom Dev CN"};
        const updater::SignerIdentity attacker{L"Other Corp", L"Other Corp", L"Other Corp"};
        const updater::SignerIdentity emptyId{};

        CHECK(updater::isTrustedUpdatePublisher(evSelf, evSelf));
        CHECK(updater::isTrustedUpdatePublisher(signPath, evSelf));
        CHECK(updater::isTrustedUpdatePublisher(evSelf, signPath));
        CHECK(updater::isTrustedUpdatePublisher(customSelf, customSelf));
        CHECK(updater::isTrustedUpdatePublisher(updater::SignerIdentity{L"Custom Dev Org", L"New CN", L"New CN"}, customSelf));
        CHECK(updater::isTrustedUpdatePublisher(updater::SignerIdentity{L"Other Org", L"Custom Dev CN", L"Custom Dev CN"}, customSelf));
        CHECK(!updater::isTrustedUpdatePublisher(attacker, evSelf));
        CHECK(!updater::isTrustedUpdatePublisher(attacker, signPath));
        CHECK(!updater::isTrustedUpdatePublisher(attacker, customSelf));
        CHECK(!updater::isTrustedUpdatePublisher(emptyId, evSelf));
        CHECK(!updater::isTrustedUpdatePublisher(emptyId, emptyId));

        CHECK(updater::isExecutablePayloadPath(L"C:\\stage\\TailRemote.exe"));
        CHECK(updater::isExecutablePayloadPath(L"C:\\stage\\TAILREMOTE.COM"));
        CHECK(updater::isExecutablePayloadPath(L"C:\\stage\\sub\\helper.dll"));
        CHECK(!updater::isExecutablePayloadPath(L"C:\\stage\\Web\\index.html"));
        CHECK(!updater::isExecutablePayloadPath(L"C:\\stage\\README.txt"));
        CHECK(!updater::isExecutablePayloadPath(L"C:\\stage\\LICENSE"));
    }

    // 2. VDD manifest URL & SHA-256 pinning
    {
        CHECK(vdd::isApprovedVddMirrorUrl("https://github.com/VirtualDrivers/Virtual-Display-Driver/releases/download/26.12.3/VirtualDisplayDriver-x64.Driver.Only.zip"));
        CHECK(vdd::isApprovedVddMirrorUrl("https://objects.githubusercontent.com/github-production-release-asset/foo.zip"));
        CHECK(vdd::isApprovedVddMirrorUrl("https://release-assets.githubusercontent.com/foo.zip"));
        CHECK(vdd::isApprovedVddMirrorUrl("https://dl.tailremote.com/drivers/vdd/26.12.3/driver.zip"));
        CHECK(vdd::isApprovedVddMirrorUrl("HTTPS://DL.TAILREMOTE.COM:443/drivers/vdd/driver.zip"));

        CHECK(!vdd::isApprovedVddMirrorUrl("http://github.com/VirtualDrivers/driver.zip"));
        CHECK(!vdd::isApprovedVddMirrorUrl("http://dl.tailremote.com/driver.zip"));
        CHECK(!vdd::isApprovedVddMirrorUrl("https://evil.example/driver.zip"));
        CHECK(!vdd::isApprovedVddMirrorUrl("https://github.com.evil.example/driver.zip"));
        CHECK(!vdd::isApprovedVddMirrorUrl("https://github.com@evil.example/driver.zip"));
        CHECK(!vdd::isApprovedVddMirrorUrl("https://github.com\\@evil.example/driver.zip"));
        CHECK(!vdd::isApprovedVddMirrorUrl("https://github.com:8443/driver.zip"));
        CHECK(!vdd::isApprovedVddMirrorUrl("https://github.com"));
        CHECK(!vdd::isApprovedVddMirrorUrl("https://github.com/"));

        const auto pinned = vdd::pinnedDriverSpec();

        // Attempt to override SHA-256 must be rejected completely
        const std::string overrideHashJson = R"({
            "drivers": {
                "windows-x64-vdd": {
                    "version": "99.0.0",
                    "sha256": "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
                    "urls": ["https://dl.tailremote.com/drivers/vdd/99.0.0/evil.zip"]
                }
            }
        })";
        const auto mergedBadHash = vdd::mergeRemoteDriverManifest(pinned, overrideHashJson);
        CHECK(mergedBadHash.sha256 == pinned.sha256);
        CHECK(mergedBadHash.urls == pinned.urls);

        // Foreign / HTTP URLs must be rejected, falling back to pinned URLs
        const std::string badUrlsJson = std::string(R"({"drivers":{"windows-x64-vdd":{"sha256":")") +
                                        pinned.sha256 +
                                        R"(","urls":["http://dl.tailremote.com/a.zip","https://evil.example/b.zip"]}}})";
        const auto mergedBadUrls = vdd::mergeRemoteDriverManifest(pinned, badUrlsJson);
        CHECK(mergedBadUrls.sha256 == pinned.sha256);
        CHECK(mergedBadUrls.urls == pinned.urls);

        // Mixed URLs with matching SHA-256 keep only approved HTTPS mirrors and pinned SHA-256
        const std::string mixedUrlsJson = std::string(R"({"drivers":{"windows-x64-vdd":{"sha256":")") +
                                          pinned.sha256 +
                                          R"(","urls":["http://github.com/a.zip","https://evil.example/b.zip","https://dl.tailremote.com/drivers/vdd/26.12.3/mirror.zip"]}}})";
        const auto mergedMixed = vdd::mergeRemoteDriverManifest(pinned, mixedUrlsJson);
        CHECK(mergedMixed.sha256 == pinned.sha256);
        CHECK(mergedMixed.urls.size() == 1);
        CHECK(mergedMixed.urls[0] == "https://dl.tailremote.com/drivers/vdd/26.12.3/mirror.zip");
    }

    // 3. Firewall scope helpers
    {
        CHECK(isOwnedFirewallRuleName(L"TailRemote"));
        CHECK(isOwnedFirewallRuleName(L"TailRemote (UDP)"));
        CHECK(isOwnedFirewallRuleName(L"tailremote (tcp)"));
        CHECK(!isOwnedFirewallRuleName(L"Block TailRemote"));
        CHECK(!isOwnedFirewallRuleName(L"Corporate Policy"));
        CHECK(!isOwnedFirewallRuleName(L""));

        CHECK(formatDirectTcpLocalPorts(7444) == L"7444");
        CHECK(formatDirectTcpLocalPorts(0).empty());
        CHECK(formatDirectTcpLocalPorts(80).empty());

        CHECK(firewallLocalPortsMatch(L"7444", L"7444"));
        CHECK(!firewallLocalPortsMatch(L"*", L"7444"));
        CHECK(!firewallLocalPortsMatch(L"7445", L"7444"));
        CHECK(firewallLocalPortsMatch(L"*", L"*"));
        CHECK(firewallLocalPortsMatch(L"", L"*"));
        CHECK(!firewallLocalPortsMatch(L"7444", L"*"));
    }

    // 4. Protected staging SDDL & atomic file helpers
    {
        const std::wstring adminSddl = fs::buildProtectedStagingSddl(true, L"");
        CHECK(adminSddl.find(L"D:P") == 0);
        CHECK(adminSddl.find(L";;;SY)") != std::wstring::npos);
        CHECK(adminSddl.find(L";;;BA)") != std::wstring::npos);
        CHECK(adminSddl.find(L";;;BU)") == std::wstring::npos);
        CHECK(adminSddl.find(L";;;AU)") == std::wstring::npos);
        CHECK(adminSddl.find(L";;;WD)") == std::wstring::npos);

        const std::wstring userSddl = fs::buildProtectedStagingSddl(false, L"S-1-5-21-1-2-3-1001");
        CHECK(userSddl.find(L"D:P") == 0);
        CHECK(userSddl.find(L";;;S-1-5-21-1-2-3-1001)") != std::wstring::npos);
        CHECK(userSddl.find(L";;;BU)") == std::wstring::npos);
        CHECK(userSddl.find(L";;;AU)") == std::wstring::npos);

        CHECK(fs::buildProtectedStagingSddl(false, L"").empty());

        CHECK(fs::isValidUserAccountSid(L"S-1-5-21-123456-789012-345678-1001"));
        CHECK(!fs::isValidUserAccountSid(L"S-1-5-32-545"));
        CHECK(!fs::isValidUserAccountSid(L"S-1-5-18"));
        CHECK(!fs::isValidUserAccountSid(L"S-1-5-21-1234)(A;;FA;;;WD"));

        const std::wstring vddSddl = fs::buildVddConfigDirSddl(L"S-1-5-21-1-2-3-1001");
        CHECK(vddSddl.find(L"O:BAD:P") == 0);
        CHECK(vddSddl.find(L"(A;OICI;FA;;;SY)") != std::wstring::npos);
        CHECK(vddSddl.find(L"(A;OICI;FA;;;BA)") != std::wstring::npos);
        CHECK(vddSddl.find(L"(A;OICI;0x1200a9;;;BU)") != std::wstring::npos);
        CHECK(vddSddl.find(L"(A;OICI;0x1301bf;;;S-1-5-21-1-2-3-1001)") != std::wstring::npos);
        CHECK(vddSddl.find(L"(A;OICI;0x1301bf;;;BU)") == std::wstring::npos);
        CHECK(fs::buildVddConfigDirSddl(L"S-1-5-32-545").find(L"0x1301bf") == std::wstring::npos);

        const std::wstring stage = fs::createProtectedStagingDir(L"TailRemoteTest", false);
        CHECK(!stage.empty());
        CHECK(fs::isDirectory(stage));
        CHECK(!fs::hasReparsePointInTree(stage));

        const std::wstring target = fs::join(stage, L"vdd_settings.xml");
        const std::string payload = "<vdd_settings/>";
        CHECK(fs::writeFileAtomicExclusive(target, L"vdd_settings", payload.data(), payload.size()));
        CHECK(fs::isRegularFile(target));

        const std::wstring copied = fs::join(stage, L"copied.xml");
        CHECK(fs::copyFileNoReparse(target, copied));
        CHECK(fs::isRegularFile(copied));
        CHECK(!fs::copyFileNoReparse(target, copied));

        CHECK(fs::removeAll(stage));
    }

    // 5. Uninstaller deferred PowerShell cleanup isolation
    {
        const std::wstring stage = fs::createProtectedStagingDir(L"TailRemoteUninstallTest", false);
        CHECK(!stage.empty());

        const std::wstring specialDirName =
            L"tr'a\u2018b\u2019c\u201Ad\u201Be$(Set-Content injected.txt 1)`f;g";
        const std::wstring targetDir = fs::join(stage, specialDirName);
        CHECK(CreateDirectoryW(targetDir.c_str(), nullptr) != 0);

        const std::wstring hostExe = fs::join(targetDir, L"TailRemote.exe");
        const std::wstring legacyExe = fs::join(targetDir, L"Uninstall.exe");
        const std::wstring markerFile = fs::join(stage, L"injected.txt");
        const char dummy[] = "x";
        CHECK(fs::writeFileAtomicExclusive(hostExe, L"host", dummy, 1));
        CHECK(fs::writeFileAtomicExclusive(legacyExe, L"legacy", dummy, 1));
        CHECK(fs::isRegularFile(hostExe));
        CHECK(fs::isRegularFile(legacyExe));

        wchar_t sysDir[MAX_PATH]{};
        CHECK(GetSystemDirectoryW(sysDir, ARRAYSIZE(sysDir)) > 0);
        const std::wstring psExe =
            fs::join(fs::join(fs::join(sysDir, L"WindowsPowerShell"), L"v1.0"), L"powershell.exe");

        const wchar_t fakeParentEnv[] =
            L"PATH=C:\\Windows\0TR_UNINSTALL_DIR=C:\\stale\0TR_UNINSTALL_HOST=C:\\stale.exe\0";
        auto unitCleanup = installer::buildDeferredUninstallCleanup(
            psExe, 4242, hostExe, legacyExe, targetDir, fakeParentEnv, 0);
        CHECK(unitCleanup.commandLine.find(specialDirName) == std::wstring::npos);
        CHECK(unitCleanup.commandLine.find(L"Set-Content") == std::wstring::npos);
        CHECK(unitCleanup.commandLine.find(L'\u2018') == std::wstring::npos);
        CHECK(unitCleanup.commandLine.find(L'\u2019') == std::wstring::npos);
        CHECK(unitCleanup.commandLine.find(L'\u201A') == std::wstring::npos);
        CHECK(unitCleanup.commandLine.find(L'\u201B') == std::wstring::npos);
        CHECK(unitCleanup.commandLine.find(L"$env:TR_UNINSTALL_HOST") != std::wstring::npos);
        CHECK(unitCleanup.commandLine.find(L"$env:TR_UNINSTALL_LEGACY") != std::wstring::npos);
        CHECK(unitCleanup.commandLine.find(L"$env:TR_UNINSTALL_DIR") != std::wstring::npos);
        CHECK(unitCleanup.environmentBlock.size() >= 2);
        CHECK(unitCleanup.environmentBlock[unitCleanup.environmentBlock.size() - 1] == L'\0');
        CHECK(unitCleanup.environmentBlock[unitCleanup.environmentBlock.size() - 2] == L'\0');

        bool foundHost = false, foundLegacy = false, foundDir = false, foundStale = false;
        for (const wchar_t* p = unitCleanup.environmentBlock.data(); *p != L'\0'; p += wcslen(p) + 1) {
            std::wstring entry(p);
            if (entry == L"TR_UNINSTALL_HOST=" + hostExe) foundHost = true;
            if (entry == L"TR_UNINSTALL_LEGACY=" + legacyExe) foundLegacy = true;
            if (entry == L"TR_UNINSTALL_DIR=" + targetDir) foundDir = true;
            if (entry.find(L"C:\\stale") != std::wstring::npos) foundStale = true;
        }
        CHECK(foundHost);
        CHECK(foundLegacy);
        CHECK(foundDir);
        CHECK(!foundStale);

        wchar_t* parentEnv = GetEnvironmentStringsW();
        auto liveCleanup = installer::buildDeferredUninstallCleanup(
            psExe, 0, hostExe, legacyExe, targetDir, parentEnv, 0);
        if (parentEnv) FreeEnvironmentStringsW(parentEnv);

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        CHECK(CreateProcessW(psExe.c_str(), liveCleanup.commandLine.data(), nullptr, nullptr, FALSE,
                             CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,
                             liveCleanup.environmentBlock.data(), stage.c_str(), &si, &pi) != 0);
        DWORD waitRc = WaitForSingleObject(pi.hProcess, 15000);
        DWORD exitCode = 1;
        GetExitCodeProcess(pi.hProcess, &exitCode);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        CHECK(waitRc == WAIT_OBJECT_0);
        CHECK(exitCode == 0);
        CHECK(!fs::exists(hostExe));
        CHECK(!fs::exists(legacyExe));
        CHECK(!fs::exists(targetDir));
        CHECK(!fs::exists(markerFile));

        CHECK(fs::removeAll(stage));
    }

    // 6. Service install path & executable trust
    if (int rc = testServiceDirectoryTrust(); rc != 0) return rc;

    std::printf("PASS: test_privileged_boundaries\n");
    return 0;
}
