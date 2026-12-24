#pragma once
#include <string>
#include <string_view>
#include <vector>

namespace tv::i18n {

struct LanguageOption {
    const char* code;       // "system", "en", "zh-Hans", "zh-Hant", "ja", "ko", "de", "fr", "es", "pt"
    const wchar_t* label;   // Native display name (for "system", use localized followSystem label)
};

enum class Key {
    // Tray & general
    AppTitle,
    TrayOpen,
    TrayUpdateAvailableFmt, // "Update Available (v{version})…"
    TrayQuit,

    // Panel header & status
    StatusStarting,
    StatusOffline,
    StatusNoDisplay,
    StatusReady,
    StatusConnectedFmt, // "{n} connected"

    // Share This PC card
    SectionShareThisPc,
    ThisPc,
    HintStartingHost,
    HintWaitingHost,
    HintScanOrCopy,
    HintConnectingTailscale,
    HintConnectDisplay,
    BtnCopyLink,
    BtnCopied,

    // Direct Network pill & inline card & port popover
    DirectCardTitle,
    DirectSubtitleInactive,
    DirectSubtitleActive,
    DirectPortTooltip,
    DirectPortPopoverTitle,
    DirectPortHint,
    DirectApplyBtn,
    DirectRotateTooltip,
    DirectInvalidPort,

    // My Devices section
    SectionMyDevices,
    DevicesLooking,
    DevicesEmpty,
    DeviceOnline,
    DeviceLastSeenOnline,
    DeviceConnectBtn,
    DeviceConnected,
    DeviceControlling,
    DeviceShowBtn,
    DeviceAccessibleOnlineFmt,   // "Connect to {name}, online"
    DeviceAccessibleLastSeenFmt, // "Connect to {name}, last seen online"

    // Footer & settings
    RemoteUnlockLabel,
    RemoteUnlockTooltip,
    LaunchAtLoginLabel,
    LanguageFollowSystem,

    // Auto-update UI
    UpdateCheckMenu,
    UpdateAvailableTitle,
    UpdateUpToDateTitle,
    UpdateUpToDateBodyFmt, // "You're up to date! TailRemote {version} is the latest version."
    UpdateDownloading,
    UpdateVerifying,
    UpdateInstalling,
    UpdateNowBtn,
    UpdateLaterBtn,

    // Virtual Display UI
    VddAddMenu,
    VddRemoveMenu,
    VddDialogTitle,
    VddDialogBody,
    VddInstallBtn,
    VddCancelBtn,
    VddDownloading,
    VddVerifying,
    VddInstalling,

    // Native Installer UI
    InstSubtitle,
    InstRemoteUnlockOpt,
    InstDesktopShortcutOpt,
    InstChangeFolder,
    InstPrivacyLink,
    InstInstallBtn,
    InstInstalling,
    InstDoneTitle,
    InstOpenBtn,
    InstUninstallTitle,
    InstUninstallBody,
    InstUninstallBtn,
    InstUninstalling,
    InstUninstallDone,
    InstCloseBtn,

    // Tailscale HTTPS guide
    TailscaleHttpsRequired,
    TailscaleOpenConsole,

    // AI troubleshooting
    AiCopyBtn,
    AiCopiedBtn,

    // Wake-on-LAN
    DeviceOffline,
    DeviceWakeBtn,
    DeviceWakeSentViaFmt,
    DeviceWakeNoRelay,
    DeviceWakeFailed,

    TimeJustNow,
    TimeMinAgoFmt,
    TimeHourAgoFmt,
    TimeDayAgoFmt,

    // English-only technical errors (non-English tables omit these and fall back to kEn)
    DirectStatusNoInterface,
    DevicesLoadFailed,
    ErrClipboardBusy,
    ErrOpenBrowser,
    ErrUpdateLogin,
    ErrEnableRemoteUnlock,
    ErrDisableRemoteUnlock,
    UpdateCheckFailedTitle,
    UpdateCheckFailedBodyFmt, // "Could not check for updates: {error}"
    VddFailedTitle,
    VddFailedBodyFmt, // "Could not set up virtual display: {error}"
    AiDirectFailed,
    AiTailscaleFailed,

    Count
};

// Returns all 9 selector options: "system" followed by the 8 supported languages.
const std::vector<LanguageOption>& allOptions();

// Returns true if code is one of the 8 concrete language codes ("en", "zh-Hans", ...).
bool isSupportedLanguage(std::string_view code);

// Normalizes a saved preference ("system" or one of the 8 codes). Unknown values fall back to "system".
std::string normalizePreference(std::string_view pref);

// Detects the Windows UI language and maps it to one of the 8 concrete codes (fallback "en").
std::string detectSystemLanguage();

// Resolves a preference ("system" or concrete code) into one of the 8 concrete codes. Never returns "system".
std::string resolveLanguage(std::string_view pref);

// Looks up a localized wide string for the given concrete (or preference) language code.
std::wstring tr(std::string_view lang, Key key);

// Replaces {token} in template string with replacement value.
std::wstring format(std::wstring tmpl, std::wstring_view token, std::wstring_view value);

// UTF-8 / UTF-16 helpers
std::wstring toWide(std::string_view utf8);
std::string toUtf8(std::wstring_view wide);

} // namespace tv::i18n
