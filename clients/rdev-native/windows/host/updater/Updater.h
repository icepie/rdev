#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace tv::updater {

inline constexpr const wchar_t* kManifestUrl = L"https://updates.tailremote.com/latest.json";

struct UpdateInfo {
    std::string version;
    std::string notes; // localized for requested language, fallback to English notes
    std::vector<std::string> urls;
    std::string sha256;
    bool isSetup = false;
};

struct CheckResult {
    bool ok = false;
    bool updateAvailable = false;
    std::string currentVersion;
    std::string error;
    UpdateInfo info;
};

enum class ApplyStage {
    Downloading,
    Verifying,
    Installing
};

struct ApplyResult {
    bool ok = false;
    std::string error;
};

enum class RemotePhase {
    Idle,
    Available,
    Downloading,
    Verifying,
    Installing,
    Error
};

struct RemoteSnapshot {
    std::string current;
    std::string available;
    std::string notes;
    RemotePhase phase = RemotePhase::Idle;
    double progress = 0.0;
    std::string error;
};

// Thread-safe host update coordinator for Web remote 1-click updates.
class RemoteManager {
public:
    using StateCallback = std::function<void(const RemoteSnapshot&)>;

    RemoteManager();
    ~RemoteManager();

    void setOnStateChanged(StateCallback cb);
    RemoteSnapshot snapshot() const;

    // Triggers a non-blocking check if not currently checking/installing.
    void checkAsync(const std::string& resolvedLang, const std::string& skippedVersion);

    // Triggers a non-blocking silent check if at least minIntervalMs has elapsed since the last check.
    void checkIfStale(const std::string& resolvedLang, const std::string& skippedVersion,
                      uint64_t minIntervalMs = 30ULL * 60ULL * 1000ULL);

    // Synchronously checks for updates and updates host-owned state (unless an install is in flight).
    CheckResult checkNow(const std::string& resolvedLang, bool manual, const std::string& skippedVersion);

    // Starts install if available (or retrying after error); idempotent if already in flight.
    // When manualRefreshLang is non-empty and no cached release exists, refreshes manually first.
    // Returns false if no update is available.
    bool installAvailable(bool relaunchPanel = false,
                          unsigned long panelPid = 0,
                          const std::string& manualRefreshLang = {});

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

// Reads FILEVERSION from the current executable's version resource (fallback "1.0.0").
std::string currentVersion();

// Compares two semver strings; returns true if remote > current.
bool isNewerVersion(const std::string& remote, const std::string& current);

// Returns true if this executable appears to be an installed build (vs portable zip).
bool isInstalledBuild();

// Computes lowercase 64-hex SHA-256 of a file using Windows CNG (BCrypt).
std::string computeFileSha256(const std::wstring& filePath);

struct SignerIdentity {
    std::wstring organization;
    std::wstring commonName;
    std::wstring displayName;
};

// Returns the raw WinVerifyTrust status for a file (ERROR_SUCCESS on valid signature).
long verifyAuthenticodeSignature(const std::wstring& filePath);

// Checks whether a PE file has a valid Authenticode signature via WinVerifyTrust.
bool isAuthenticodeSigned(const std::wstring& filePath);

// Extracts the Authenticode signer subject fields from a signed PE file.
SignerIdentity queryAuthenticodeSigner(const std::wstring& filePath);

// Returns true if the candidate signer matches an official release publisher or the installed binary's signer.
bool isTrustedUpdatePublisher(const SignerIdentity& candidate, const SignerIdentity& installedSelf);

// Returns true if the path has an executable payload extension (.exe, .com, .dll).
bool isExecutablePayloadPath(const std::wstring& filePath);

// Verifies WinVerifyTrust signature and publisher pinning for an update binary.
bool verifyTrustedUpdateBinary(const std::wstring& filePath, const SignerIdentity& installedSelf);

// Checks https://updates.tailremote.com/latest.json for an update.
CheckResult checkForUpdates(const std::string& resolvedLang, bool manual,
                            const std::string& skippedVersion,
                            const std::wstring& manifestUrlOverride = L"");

// Downloads (with URL fallback), verifies SHA-256 (+ Authenticode if current binary is signed),
// and launches either the silent setup installer or the portable --apply-update helper.
ApplyResult downloadAndApplyUpdate(const UpdateInfo& info,
                                   bool relaunchPanel,
                                   unsigned long panelPid,
                                   const std::function<void(ApplyStage)>& onStage = nullptr,
                                   const std::function<void(double)>& onProgress = nullptr);

// Entry point for `TailRemote.exe --apply-update <sourceDir> <targetDir> <relaunchPanel> <panelPid>`.
int runApplyUpdate(const std::vector<std::wstring>& args);

} // namespace tv::updater
