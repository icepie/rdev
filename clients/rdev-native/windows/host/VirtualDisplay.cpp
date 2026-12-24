#include "VirtualDisplayInternal.h"
#include "VirtualDisplay.h"
#include "media/VirtualDisplayPolicy.h"
#include "ProtectedFs.h"
#include "WinFs.h"
#include <windows.h>
#include <winhttp.h>
#include <setupapi.h>
#include <cfgmgr32.h>
#include <devguid.h>
#include <newdev.h>
#include <shellapi.h>
#include <algorithm>
#include <cctype>
#include <cwchar>
#include <memory>

namespace tv::vdd {
using detail::runHiddenProcess;
namespace {

constexpr wchar_t kConfigDir[] = L"C:\\VirtualDisplayDriver";
constexpr wchar_t kConfigFile[] = L"C:\\VirtualDisplayDriver\\vdd_settings.xml";
constexpr wchar_t kPipeName[] = L"\\\\.\\pipe\\MTTVirtualDisplayPipe";

std::wstring toLowerWide(std::wstring s) {
    for (auto& c : s) c = towlower(c);
    return s;
}

std::wstring findVirtualDisplayDeviceName(bool attachedOnly = true) {
    DISPLAY_DEVICEW dd{};
    dd.cb = sizeof(dd);
    for (DWORD i = 0; EnumDisplayDevicesW(nullptr, i, &dd, 0); ++i) {
        if (attachedOnly && !(dd.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP)) continue;
        std::wstring str = toLowerWide(dd.DeviceString);
        std::wstring id = toLowerWide(dd.DeviceID);
        if (str.find(L"virtual display driver") != std::wstring::npos ||
            id.find(L"mttvdd") != std::wstring::npos) {
            return dd.DeviceName;
        }
    }
    return {};
}

bool applyModeToDevice(const std::wstring& deviceName, int targetW, int targetH, DWORD preferredHz = 0);

DWORD currentDisplayFrequency(const std::wstring& deviceName) {
    if (deviceName.empty()) return 0;
    DEVMODEW cur{};
    cur.dmSize = sizeof(cur);
    if (!EnumDisplaySettingsExW(deviceName.c_str(), ENUM_CURRENT_SETTINGS, &cur, 0))
        return 0;
    return cur.dmDisplayFrequency > 1 ? cur.dmDisplayFrequency : 0;
}

struct SavedMode {
    std::wstring name;
    DEVMODEW mode{};
};

std::vector<SavedMode> snapshotPhysicalModes() {
    std::vector<SavedMode> saved;
    DISPLAY_DEVICEW dd{};
    dd.cb = sizeof(dd);
    for (DWORD i = 0; EnumDisplayDevicesW(nullptr, i, &dd, 0); ++i) {
        if (!(dd.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP)) continue;
        if (isVirtualOutput(dd.DeviceName)) continue;
        DEVMODEW cur{};
        cur.dmSize = sizeof(cur);
        if (EnumDisplaySettingsExW(dd.DeviceName, ENUM_CURRENT_SETTINGS, &cur, 0)) {
            saved.push_back({dd.DeviceName, cur});
        }
    }
    return saved;
}

void restorePhysicalModes(const std::vector<SavedMode>& saved) {
    for (const auto& phys : saved) {
        DEVMODEW cur{};
        cur.dmSize = sizeof(cur);
        if (!EnumDisplaySettingsExW(phys.name.c_str(), ENUM_CURRENT_SETTINGS, &cur, 0))
            continue;
        if (cur.dmPelsWidth == phys.mode.dmPelsWidth &&
            cur.dmPelsHeight == phys.mode.dmPelsHeight &&
            cur.dmDisplayFrequency == phys.mode.dmDisplayFrequency &&
            cur.dmBitsPerPel == phys.mode.dmBitsPerPel &&
            cur.dmDisplayOrientation == phys.mode.dmDisplayOrientation &&
            cur.dmDisplayFlags == phys.mode.dmDisplayFlags) {
            continue;
        }
        DEVMODEW target = phys.mode;
        target.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY |
                          DM_BITSPERPEL | DM_DISPLAYORIENTATION | DM_DISPLAYFLAGS;
        if (ChangeDisplaySettingsExW(phys.name.c_str(), &target, nullptr, CDS_TEST, nullptr) == DISP_CHANGE_SUCCESSFUL) {
            ChangeDisplaySettingsExW(phys.name.c_str(), &target, nullptr, 0, nullptr);
        }
    }
}

bool isVirtualDisplayCloned(const std::wstring& virtDeviceName) {
    DEVMODEW vcur{};
    vcur.dmSize = sizeof(vcur);
    if (!EnumDisplaySettingsExW(virtDeviceName.c_str(), ENUM_CURRENT_SETTINGS, &vcur, 0))
        return false;
    DISPLAY_DEVICEW dd{};
    dd.cb = sizeof(dd);
    for (DWORD i = 0; EnumDisplayDevicesW(nullptr, i, &dd, 0); ++i) {
        if (!(dd.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP)) continue;
        if (_wcsicmp(dd.DeviceName, virtDeviceName.c_str()) == 0) continue;
        DEVMODEW cur{};
        cur.dmSize = sizeof(cur);
        if (EnumDisplaySettingsExW(dd.DeviceName, ENUM_CURRENT_SETTINGS, &cur, 0)) {
            if (cur.dmPosition.x == vcur.dmPosition.x && cur.dmPosition.y == vcur.dmPosition.y)
                return true;
        }
    }
    return false;
}

bool attachVirtualDisplay(const std::wstring& deviceName, int targetW, int targetH) {
    auto savedPhysical = snapshotPhysicalModes();
    bool hasAttached = false;
    LONG maxRight = 0;
    LONG rightmostY = 0;
    DISPLAY_DEVICEW dd{};
    dd.cb = sizeof(dd);
    for (DWORD i = 0; EnumDisplayDevicesW(nullptr, i, &dd, 0); ++i) {
        if (!(dd.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP)) continue;
        DEVMODEW cur{};
        cur.dmSize = sizeof(cur);
        if (EnumDisplaySettingsExW(dd.DeviceName, ENUM_CURRENT_SETTINGS, &cur, 0)) {
            const LONG right = cur.dmPosition.x + static_cast<LONG>(cur.dmPelsWidth);
            if (!hasAttached || right > maxRight) {
                hasAttached = true;
                maxRight = right;
                rightmostY = cur.dmPosition.y;
            }
        }
    }

    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    dm.dmFields = DM_POSITION | DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL;
    dm.dmPosition.x = maxRight;
    dm.dmPosition.y = rightmostY;
    dm.dmPelsWidth = static_cast<DWORD>(targetW);
    dm.dmPelsHeight = static_cast<DWORD>(targetH);
    dm.dmBitsPerPel = 32;

    LONG r1 = ChangeDisplaySettingsExW(deviceName.c_str(), &dm, nullptr, CDS_UPDATEREGISTRY | CDS_NORESET, nullptr);
    LONG r2 = ChangeDisplaySettingsExW(nullptr, nullptr, nullptr, 0, nullptr);
    if (r1 == DISP_CHANGE_SUCCESSFUL && r2 == DISP_CHANGE_SUCCESSFUL) {
        for (int i = 0; i < 15; ++i) {
            if (!findVirtualDisplayDeviceName(true).empty()) return true;
            Sleep(200);
        }
    }

    if (SetDisplayConfig(0, nullptr, 0, nullptr, SDC_TOPOLOGY_EXTEND | SDC_APPLY) == ERROR_SUCCESS) {
        for (int i = 0; i < 15; ++i) {
            if (!findVirtualDisplayDeviceName(true).empty()) {
                restorePhysicalModes(savedPhysical);
                return true;
            }
            Sleep(200);
        }
    }
    return !findVirtualDisplayDeviceName(true).empty();
}

bool waitAndApplyVirtualDisplayMode(int pxW, int pxH, DWORD maxWaitMs, bool afterReload, bool waitForTeardown, bool& sawDevice, DWORD preferredHz = 0) {
    sawDevice = false;
    if (afterReload && waitForTeardown) {
        const ULONGLONG tdStart = GetTickCount64();
        while (GetTickCount64() - tdStart < 2000ULL) {
            if (findVirtualDisplayDeviceName(true).empty()) break;
            Sleep(100);
        }
    } else if (afterReload) {
        Sleep(300);
    }
    const ULONGLONG start = GetTickCount64();
    ULONGLONG lastAttachAttempt = 0;
    ULONGLONG lastExtendAttempt = 0;

    while (true) {
        const ULONGLONG elapsed = GetTickCount64() - start;
        std::wstring devName = findVirtualDisplayDeviceName(true);
        if (!devName.empty()) {
            sawDevice = true;
            if (isVirtualDisplayCloned(devName)) {
                if (lastExtendAttempt == 0 || elapsed - lastExtendAttempt >= 1500) {
                    lastExtendAttempt = elapsed;
                    SetDisplayConfig(0, nullptr, 0, nullptr, SDC_TOPOLOGY_EXTEND | SDC_APPLY);
                }
            } else if (applyModeToDevice(devName, pxW, pxH, preferredHz)) {
                // Verify the output stays attached at the requested mode after a brief settle tick.
                Sleep(200);
                std::wstring verifyDev = findVirtualDisplayDeviceName(true);
                DEVMODEW cur{};
                cur.dmSize = sizeof(cur);
                if (!verifyDev.empty() &&
                    EnumDisplaySettingsExW(verifyDev.c_str(), ENUM_CURRENT_SETTINGS, &cur, 0) &&
                    int(cur.dmPelsWidth) == pxW && int(cur.dmPelsHeight) == pxH) {
                    return true;
                }
            }
        } else {
            std::wstring detached = findVirtualDisplayDeviceName(false);
            if (!detached.empty()) {
                sawDevice = true;
                const ULONGLONG attachDelay = afterReload ? 1500ULL : 0ULL;
                if (elapsed >= attachDelay && (lastAttachAttempt == 0 || elapsed - lastAttachAttempt >= 2000)) {
                    lastAttachAttempt = elapsed;
                    attachVirtualDisplay(detached, pxW, pxH);
                    devName = findVirtualDisplayDeviceName(true);
                    if (!devName.empty() && !isVirtualDisplayCloned(devName) && applyModeToDevice(devName, pxW, pxH, preferredHz)) {
                        return true;
                    }
                }
            }
        }
        if (elapsed >= maxWaitMs) break;
        Sleep(250);
    }
    return false;
}

bool applyModeToDevice(const std::wstring& deviceName, int targetW, int targetH, DWORD preferredHz) {
    DEVMODEW cur{};
    cur.dmSize = sizeof(cur);
    if (!EnumDisplaySettingsExW(deviceName.c_str(), ENUM_CURRENT_SETTINGS, &cur, 0))
        return false;
    if (policy::isCurrentModeSatisfactory(cur.dmPelsWidth, cur.dmPelsHeight, cur.dmDisplayFrequency,
                                          static_cast<uint32_t>(targetW), static_cast<uint32_t>(targetH),
                                          preferredHz)) {
        return true;
    }

    DEVMODEW best{};
    DEVMODEW m{};
    m.dmSize = sizeof(m);
    for (DWORD i = 0; EnumDisplaySettingsExW(deviceName.c_str(), i, &m, 0); ++i) {
        if (int(m.dmPelsWidth) == targetW && int(m.dmPelsHeight) == targetH && m.dmBitsPerPel == 32) {
            if (policy::isBetterRefreshRate(m.dmDisplayFrequency, best.dmDisplayFrequency,
                                            best.dmSize != 0, preferredHz)) {
                best = m;
            }
        }
    }
    if (!best.dmSize) return false;
    if (cur.dmPelsWidth == best.dmPelsWidth &&
        cur.dmPelsHeight == best.dmPelsHeight &&
        cur.dmDisplayFrequency == best.dmDisplayFrequency &&
        cur.dmBitsPerPel == best.dmBitsPerPel) {
        return true;
    }
    best.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY | DM_BITSPERPEL;
    return ChangeDisplaySettingsExW(deviceName.c_str(), &best, nullptr, CDS_TEST, nullptr) == DISP_CHANGE_SUCCESSFUL &&
           ChangeDisplaySettingsExW(deviceName.c_str(), &best, nullptr, 0, nullptr) == DISP_CHANGE_SUCCESSFUL;
}

bool installRootMttVddDevice(const std::wstring& infPath, policy::InstallStage* failStage, DWORD* failErr) {
    if (isDriverInstalled()) return true;
    auto recordFail = [&](policy::InstallStage stage, DWORD err) {
        if (failStage) *failStage = stage;
        if (failErr) *failErr = err;
        return false;
    };

    GUID classGuid = GUID_DEVCLASS_DISPLAY;
    HDEVINFO devInfo = SetupDiCreateDeviceInfoList(&classGuid, nullptr);
    if (devInfo == INVALID_HANDLE_VALUE) return recordFail(policy::InstallStage::DeviceCreate, GetLastError());

    SP_DEVINFO_DATA devData{};
    devData.cbSize = sizeof(devData);
    bool created = SetupDiCreateDeviceInfoW(devInfo, L"MttVDD", &classGuid, L"Virtual Display Driver",
                                            nullptr, DICD_GENERATE_ID, &devData) != FALSE;
    if (!created) {
        DWORD err = GetLastError();
        SetupDiDestroyDeviceInfoList(devInfo);
        return recordFail(policy::InstallStage::DeviceCreate, err);
    }

    const wchar_t hwId[] = L"Root\\MttVDD\0";
    if (SetupDiSetDeviceRegistryPropertyW(devInfo, &devData, SPDRP_HARDWAREID,
                                          reinterpret_cast<const BYTE*>(hwId), sizeof(hwId)) == FALSE ||
        SetupDiCallClassInstaller(DIF_REGISTERDEVICE, devInfo, &devData) == FALSE) {
        DWORD err = GetLastError();
        SetupDiDestroyDeviceInfoList(devInfo);
        return recordFail(policy::InstallStage::DeviceRegister, err);
    }

    BOOL rebootRequired = FALSE;
    if (!UpdateDriverForPlugAndPlayDevicesW(nullptr, L"Root\\MttVDD", infPath.c_str(),
                                            INSTALLFLAG_FORCE, &rebootRequired)) {
        DWORD err = GetLastError();
        SetupDiCallClassInstaller(DIF_REMOVE, devInfo, &devData);
        SetupDiDestroyDeviceInfoList(devInfo);
        return recordFail(policy::InstallStage::DeviceBind, err);
    }
    SetupDiDestroyDeviceInfoList(devInfo);
    if (!isDriverInstalled()) return recordFail(policy::InstallStage::DeviceNotDetected, 0);
    return true;
}

} // namespace

DriverState queryDriverState() {
    static_assert(policy::kDnHasProblem == DN_HAS_PROBLEM);
    static_assert(policy::kCmProbDisabled == CM_PROB_DISABLED);

    HDEVINFO devInfo = SetupDiGetClassDevsW(&GUID_DEVCLASS_DISPLAY, nullptr, nullptr, DIGCF_PRESENT);
    if (devInfo == INVALID_HANDLE_VALUE) return DriverState::NotInstalled;
    DriverState state = DriverState::NotInstalled;
    SP_DEVINFO_DATA data{};
    data.cbSize = sizeof(data);
    for (DWORD i = 0; SetupDiEnumDeviceInfo(devInfo, i, &data); ++i) {
        wchar_t buf[512]{};
        bool matched = false;
        if (SetupDiGetDeviceRegistryPropertyW(devInfo, &data, SPDRP_HARDWAREID, nullptr,
                                              reinterpret_cast<PBYTE>(buf), sizeof(buf), nullptr)) {
            for (const wchar_t* p = buf; *p; p += wcslen(p) + 1) {
                auto lower = toLowerWide(p);
                if (lower == L"root\\mttvdd" || lower == L"mttvdd" || lower.find(L"mttvdd") != std::wstring::npos) {
                    matched = true;
                    break;
                }
            }
        }
        if (!matched) continue;

        ULONG devStatus = 0;
        ULONG problemCode = 0;
        const CONFIGRET cr = CM_Get_DevNode_Status(&devStatus, &problemCode, data.DevInst, 0);
        if (cr == CR_NO_SUCH_DEVNODE) continue;
        const bool disabled = policy::isDevNodeDisabled(devStatus, problemCode, cr == CR_SUCCESS);
        state = policy::mergeDriverNodeState(state, disabled);
        if (state == DriverState::Installed) break;
    }
    SetupDiDestroyDeviceInfoList(devInfo);
    return state;
}

bool isDriverInstalled() {
    return queryDriverState() != DriverState::NotInstalled;
}

bool isVirtualOutput(const std::wstring& deviceName) {
    if (deviceName.empty()) return false;
    DISPLAY_DEVICEW dd{};
    dd.cb = sizeof(dd);
    for (DWORD i = 0; EnumDisplayDevicesW(nullptr, i, &dd, 0); ++i) {
        if (_wcsicmp(dd.DeviceName, deviceName.c_str()) == 0) {
            std::wstring str = toLowerWide(dd.DeviceString);
            std::wstring id = toLowerWide(dd.DeviceID);
            return str.find(L"virtual display driver") != std::wstring::npos ||
                   id.find(L"mttvdd") != std::wstring::npos;
        }
    }
    return false;
}

bool sendPipeCommand(const std::wstring& command, std::string* response) {
    for (int attempt = 0; attempt < 3; ++attempt) {
        if (!WaitNamedPipeW(kPipeName, 1500)) {
            Sleep(200);
            continue;
        }
        HANDLE pipe = CreateFileW(kPipeName, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                  SECURITY_SQOS_PRESENT | SECURITY_ANONYMOUS, nullptr);
        if (pipe == INVALID_HANDLE_VALUE) {
            Sleep(200);
            continue;
        }
        DWORD mode = PIPE_READMODE_MESSAGE;
        SetNamedPipeHandleState(pipe, &mode, nullptr, nullptr);

        // MttVDD pipe expects wide string (UTF-16LE) commands
        DWORD written = 0;
        const DWORD bytesToWrite = static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t));
        bool ok = WriteFile(pipe, command.c_str(), bytesToWrite, &written, nullptr) != FALSE;
        if (ok && response) {
            char buf[2048]{};
            DWORD read = 0;
            if (ReadFile(pipe, buf, sizeof(buf) - 1, &read, nullptr) && read > 0) {
                response->assign(buf, read);
            }
        }
        CloseHandle(pipe);
        if (ok) return true;
    }
    return false;
}

bool writeSettingsXml(int monitorCount, int customWidth, int customHeight, std::string& error, int preferredHz) {
    if (!fs::isDirectory(kConfigDir)) {
        const std::wstring sddl = fs::buildVddConfigDirSddl(fs::activeInteractiveUserSidString());
        if (!fs::ensureProtectedDirectory(kConfigDir, sddl.c_str())) {
            error = "Could not update the virtual display settings.";
            return false;
        }
    }

    std::string xml;
    xml.reserve(1536);
    xml += "<?xml version='1.0' encoding='utf-8'?>\n"
           "<vdd_settings>\n"
           "  <monitors>\n"
           "    <count>" + std::to_string(std::clamp(monitorCount, 0, 4)) + "</count>\n"
           "  </monitors>\n"
           "  <gpu>\n"
           "    <friendlyname>default</friendlyname>\n"
           "  </gpu>\n"
           "  <global>\n"
           "    <g_refresh_rate>60</g_refresh_rate>\n"
           "    <g_refresh_rate>90</g_refresh_rate>\n"
           "    <g_refresh_rate>120</g_refresh_rate>\n"
           "  </global>\n"
           "  <resolutions>\n";
    if (customWidth >= 640 && customHeight >= 480) {
        const uint32_t customHz = policy::sanitizeXmlRefreshRate(preferredHz > 0 ? static_cast<uint32_t>(preferredHz) : 0u);
        xml += "    <resolution><width>" + std::to_string(customWidth) + "</width><height>" +
               std::to_string(customHeight) + "</height><refresh_rate>" + std::to_string(customHz) +
               "</refresh_rate></resolution>\n";
    }
    xml += "    <resolution><width>1280</width><height>720</height><refresh_rate>60</refresh_rate></resolution>\n"
           "    <resolution><width>1600</width><height>900</height><refresh_rate>60</refresh_rate></resolution>\n"
           "    <resolution><width>1920</width><height>1080</height><refresh_rate>60</refresh_rate></resolution>\n"
           "    <resolution><width>1920</width><height>1200</height><refresh_rate>60</refresh_rate></resolution>\n"
           "    <resolution><width>2560</width><height>1440</height><refresh_rate>60</refresh_rate></resolution>\n"
           "    <resolution><width>2560</width><height>1600</height><refresh_rate>60</refresh_rate></resolution>\n"
           "    <resolution><width>3000</width><height>2000</height><refresh_rate>60</refresh_rate></resolution>\n"
           "    <resolution><width>3440</width><height>1440</height><refresh_rate>60</refresh_rate></resolution>\n"
           "    <resolution><width>3840</width><height>2160</height><refresh_rate>60</refresh_rate></resolution>\n"
           "  </resolutions>\n"
           "  <logging>\n"
           "    <SendLogsThroughPipe>true</SendLogsThroughPipe>\n"
           "    <logging>false</logging>\n"
           "    <debuglogging>false</debuglogging>\n"
           "  </logging>\n"
           "  <colour>\n"
           "    <SDR10bit>false</SDR10bit>\n"
           "    <HDRPlus>false</HDRPlus>\n"
           "    <ColourFormat>RGB</ColourFormat>\n"
           "  </colour>\n"
           "  <cursor>\n"
           "    <HardwareCursor>true</HardwareCursor>\n"
           "    <CursorMaxX>128</CursorMaxX>\n"
           "    <CursorMaxY>128</CursorMaxY>\n"
           "    <AlphaCursorSupport>true</AlphaCursorSupport>\n"
           "  </cursor>\n"
           "  <iddcx>\n"
           "    <D3D12SwapChain>true</D3D12SwapChain>\n"
           "    <VirtualI2c>false</VirtualI2c>\n"
           "    <StaticDesktopReencodeFrameCount>0</StaticDesktopReencodeFrameCount>\n"
           "  </iddcx>\n"
           "</vdd_settings>\n";

    if (!fs::writeFileAtomicExclusive(kConfigFile, L"vdd_settings", xml.data(), xml.size())) {
        error = "Could not update the virtual display settings.";
        return false;
    }
    return true;
}

bool setVirtualDisplay(int width, int height, bool hiDPI, std::string& error) {
    const DriverState driverState = queryDriverState();
    if (driverState == DriverState::NotInstalled) {
        error = "Virtual Display Driver is not installed.";
        return false;
    }
    if (driverState == DriverState::Disabled) {
        error = "Virtual display is disabled on this PC.";
        return false;
    }
    int pxW = std::clamp(width * (hiDPI ? 2 : 1), 640, 5120);
    int pxH = std::clamp(height * (hiDPI ? 2 : 1), 480, 2880);
    pxW &= ~1;
    pxH &= ~1;

    const auto savedPhysical = snapshotPhysicalModes();

    // 1) If already attached and supports the requested mode, switch directly.
    std::wstring devName = findVirtualDisplayDeviceName(true);
    const DWORD preferredHz = currentDisplayFrequency(devName);
    if (!devName.empty()) {
        if (isVirtualDisplayCloned(devName)) {
            SetDisplayConfig(0, nullptr, 0, nullptr, SDC_TOPOLOGY_EXTEND | SDC_APPLY);
            Sleep(250);
            devName = findVirtualDisplayDeviceName(true);
        }
        if (!devName.empty() && !isVirtualDisplayCloned(devName) && applyModeToDevice(devName, pxW, pxH, preferredHz)) {
            restorePhysicalModes(savedPhysical);
            return true;
        }
    }
    // 2) If detached (from a previous removeVirtualDisplay), re-attach via CCD Extend and switch mode.
    if (devName.empty()) {
        std::wstring detached = findVirtualDisplayDeviceName(false);
        if (!detached.empty() && attachVirtualDisplay(detached, pxW, pxH)) {
            devName = findVirtualDisplayDeviceName(true);
            if (!devName.empty() && !isVirtualDisplayCloned(devName) && applyModeToDevice(devName, pxW, pxH, preferredHz)) {
                restorePhysicalModes(savedPhysical);
                return true;
            }
        }
    }

    // Fallback: custom resolution not yet in driver mode list, or driver has no monitor yet -> update XML & reload.
    if (!writeSettingsXml(1, pxW, pxH, error, static_cast<int>(preferredHz)))
        return false;

    const bool hadAttachedBeforeReload = !findVirtualDisplayDeviceName(true).empty();
    const bool reloaded = sendPipeCommand(L"RELOAD_DRIVER");

    bool sawDevice = false;
    if (!waitAndApplyVirtualDisplayMode(pxW, pxH, 10000, reloaded, hadAttachedBeforeReload && reloaded, sawDevice, preferredHz)) {
        restorePhysicalModes(savedPhysical);
        error = "Could not update the virtual display.";
        return false;
    }
    restorePhysicalModes(savedPhysical);
    return true;
}

bool detachViaDisplayConfig(const std::vector<std::wstring>& virtualDevices) {
    UINT32 pathCount = 0, modeCount = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) != ERROR_SUCCESS || pathCount == 0)
        return false;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(), &modeCount, modes.data(), nullptr) != ERROR_SUCCESS)
        return false;
    paths.resize(pathCount);
    modes.resize(modeCount);

    bool modified = false;
    for (auto& path : paths) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME srcName{};
        srcName.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        srcName.header.size = sizeof(srcName);
        srcName.header.adapterId = path.sourceInfo.adapterId;
        srcName.header.id = path.sourceInfo.id;
        if (DisplayConfigGetDeviceInfo(&srcName.header) != ERROR_SUCCESS) continue;
        for (const auto& dev : virtualDevices) {
            if (_wcsicmp(srcName.viewGdiDeviceName, dev.c_str()) == 0) {
                path.flags &= ~DISPLAYCONFIG_PATH_ACTIVE;
                modified = true;
                break;
            }
        }
    }
    if (!modified) return false;
    return SetDisplayConfig(static_cast<UINT32>(paths.size()), paths.data(),
                            static_cast<UINT32>(modes.size()), modes.data(),
                            SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES | SDC_SAVE_TO_DATABASE) == ERROR_SUCCESS;
}

bool removeVirtualDisplay(std::string& error) {
    if (!isDriverInstalled()) return true;

    std::vector<std::wstring> virtualDevices;
    int totalAttached = 0;
    DISPLAY_DEVICEW dd{};
    dd.cb = sizeof(dd);
    for (DWORD i = 0; EnumDisplayDevicesW(nullptr, i, &dd, 0); ++i) {
        if (!(dd.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP)) continue;
        ++totalAttached;
        std::wstring str = toLowerWide(dd.DeviceString);
        std::wstring id = toLowerWide(dd.DeviceID);
        if (str.find(L"virtual display driver") != std::wstring::npos ||
            id.find(L"mttvdd") != std::wstring::npos) {
            virtualDevices.emplace_back(dd.DeviceName);
        }
    }

    if (virtualDevices.empty()) return true;
    if (totalAttached <= static_cast<int>(virtualDevices.size())) {
        error = "Cannot remove the only active display.";
        return false;
    }

    if (!detachViaDisplayConfig(virtualDevices)) {
        for (const auto& devName : virtualDevices) {
            DEVMODEW dm{};
            dm.dmSize = sizeof(dm);
            dm.dmFields = DM_POSITION | DM_PELSWIDTH | DM_PELSHEIGHT;
            dm.dmPosition.x = 0;
            dm.dmPosition.y = 0;
            dm.dmPelsWidth = 0;
            dm.dmPelsHeight = 0;
            ChangeDisplaySettingsExW(devName.c_str(), &dm, nullptr, CDS_UPDATEREGISTRY | CDS_NORESET, nullptr);
        }
        ChangeDisplaySettingsExW(nullptr, nullptr, nullptr, 0, nullptr);
    }

    for (int i = 0; i < 20; ++i) {
        if (findVirtualDisplayDeviceName(true).empty()) return true;
        Sleep(200);
    }
    error = "Virtual display could not be detached from desktop.";
    return false;
}

bool isProcessElevated() {
    return fs::isCurrentProcessElevated();
}

namespace detail {
int runInstallVddDetailed(const std::vector<std::wstring>& args, std::string* detailOut) {
    // args: ["--install-vdd", zipPath, initialCount, width, height]
    if (args.size() < 2 || !isProcessElevated()) return 2;
    const std::wstring inputZip = args[1];
    int initialCount = (args.size() >= 3 && args[2] == L"1") ? 1 : 0;
    int width = 1920, height = 1080;
    if (args.size() >= 5) {
        wchar_t* endW = nullptr;
        wchar_t* endH = nullptr;
        long w = std::wcstol(args[3].c_str(), &endW, 10);
        long h = std::wcstol(args[4].c_str(), &endH, 10);
        if (endW && endW != args[3].c_str() && endH && endH != args[4].c_str()) {
            width = std::clamp(static_cast<int>(w), 640, 5120);
            height = std::clamp(static_cast<int>(h), 480, 2880);
        }
    }

    const std::wstring elevStage = fs::createProtectedStagingDir(L"TailRemoteVDD-elev", true);
    if (elevStage.empty()) return 3;
    struct StageCleanup {
        std::wstring dir;
        ~StageCleanup() { if (!dir.empty()) fs::removeAll(dir); }
    } stageCleanup{elevStage};

    const std::wstring stagedZip = fs::join(elevStage, L"driver.zip");
    if (!fs::copyFileNoReparse(inputZip, stagedZip)) return 3;

    const std::wstring extractDir = fs::join(elevStage, L"extract");
    std::wstring driverDir;
    std::string verifyErr;
    std::string verifyDetail;
    if (!detail::extractAndVerifyDriverZip(stagedZip, extractDir, driverDir, verifyErr, verifyDetail)) {
        if (detailOut) *detailOut = !verifyDetail.empty() ? verifyDetail : verifyErr;
        return 3;
    }
    const auto infPath = fs::join(driverDir, L"MttVDD.inf");
    if (!fs::exists(infPath)) return 3;

    const std::wstring configSddl = fs::buildVddConfigDirSddl(fs::activeInteractiveUserSidString());
    if (!fs::ensureProtectedDirectory(kConfigDir, configSddl.c_str())) {
        return 4;
    }
    wchar_t sysDir[MAX_PATH]{};
    GetSystemDirectoryW(sysDir, ARRAYSIZE(sysDir));

    std::string xmlErr;
    if (!writeSettingsXml(initialCount, width, height, xmlErr)) {
        if (detailOut && !xmlErr.empty()) *detailOut = xmlErr;
        return 4;
    }

    // 3. Stage driver into Windows Driver Store via pnputil
    auto pnputil = fs::join(sysDir, L"pnputil.exe");
    DWORD pnpCode = 0;
    const bool pnpRan = runHiddenProcess(pnputil,
                                         L"\"" + pnputil + L"\" /add-driver \"" + infPath + L"\" /install",
                                         45000, &pnpCode);
    const bool pnpOk = policy::isBenignPnputilExit(pnpRan, pnpCode);
    if (!pnpOk) {
        std::string warn = policy::formatInstallFailureDetail(policy::InstallStage::Pnputil, pnpCode, pnpRan, pnpCode);
        OutputDebugStringA((warn + "\n").c_str());
    }

    // 4. Register and bind Root\MttVDD device node if not already present
    const auto savedPhysical = snapshotPhysicalModes();
    const bool wasInstalled = isDriverInstalled();
    policy::InstallStage bindStage = policy::InstallStage::None;
    DWORD bindErr = 0;
    if (!installRootMttVddDevice(infPath, &bindStage, &bindErr)) {
        const auto effectiveStage = bindErr != 0 ? bindStage
                                                 : (!pnpOk && pnpCode != 0 ? policy::InstallStage::Pnputil : bindStage);
        const uint32_t effectiveErr = bindErr != 0 ? static_cast<uint32_t>(bindErr)
                                                   : (!pnpOk ? static_cast<uint32_t>(pnpCode) : 0u);
        std::string detail = policy::formatInstallFailureDetail(bindStage, bindErr, pnpRan, pnpCode);
        OutputDebugStringA((detail + "\n").c_str());
        if (detailOut) *detailOut = std::move(detail);
        return static_cast<int>(policy::encodeVddInstallExit(effectiveStage, effectiveErr));
    }

    // 5. If initialCount > 0, wait for the virtual display to attach and apply the requested mode.
    if (initialCount > 0) {
        const bool hadAttached = !findVirtualDisplayDeviceName(true).empty();
        bool reloaded = wasInstalled && sendPipeCommand(L"RELOAD_DRIVER");
        bool sawDevice = false;
        bool ok = waitAndApplyVirtualDisplayMode(width, height, 10000, reloaded, hadAttached && reloaded, sawDevice);
        if (!ok && !wasInstalled) {
            const bool hadAttachedNow = !findVirtualDisplayDeviceName(true).empty();
            if (sendPipeCommand(L"RELOAD_DRIVER")) {
                ok = waitAndApplyVirtualDisplayMode(width, height, 8000, true, hadAttachedNow, sawDevice);
            }
        }
        restorePhysicalModes(savedPhysical);
        if (!ok) {
            if (detailOut) *detailOut = "VDD installed, but applying initial display mode failed";
            return 6;
        }
    }
    return 0;
}
} // namespace detail

int runInstallVdd(const std::vector<std::wstring>& args) {
    return detail::runInstallVddDetailed(args, nullptr);
}

} // namespace tv::vdd
