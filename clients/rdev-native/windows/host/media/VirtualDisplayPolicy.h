#pragma once

#include <cstdint>
#include <cstdio>
#include <string>

namespace tv::vdd::policy {

constexpr uint32_t kDnHasProblem = 0x00000400u; // DN_HAS_PROBLEM
constexpr uint32_t kCmProbDisabled = 22u;       // CM_PROB_DISABLED

constexpr uint32_t kCertEUntrustedRoot = 0x800B0109u;
constexpr uint32_t kCertEChaining = 0x800B010Au;
constexpr uint32_t kSetupApiTrustNotEstablished = 0xE0000242u;
constexpr uint32_t kSetupApiPublisherNotTrusted = 0xE0000243u;
constexpr uint32_t kErrNoMoreItems = 259u;
constexpr uint32_t kErrRebootRequired = 3010u;
constexpr uint32_t kVddExitMagicMask = 0xFF000000u;
constexpr uint32_t kVddExitMagic = 0x2D000000u;

enum class InstallStage : uint8_t {
    None = 0,
    Pnputil = 1,
    DeviceCreate = 2,
    DeviceRegister = 3,
    DeviceBind = 4,
    DeviceNotDetected = 5,
};

enum class DriverState {
    NotInstalled,
    Disabled,
    Installed,
};

constexpr bool isDevNodeDisabled(uint32_t devStatus, uint32_t problemCode, bool statusQueryOk) {
    return statusQueryOk && (devStatus & kDnHasProblem) != 0u && problemCode == kCmProbDisabled;
}

constexpr DriverState mergeDriverNodeState(DriverState current, bool nodeDisabled) {
    if (current == DriverState::Installed) return DriverState::Installed;
    return nodeDisabled ? DriverState::Disabled : DriverState::Installed;
}

constexpr const char* cliVddStatusLabel(bool installed, bool disabled) {
    if (disabled) return "disabled";
    return installed ? "installed" : "none";
}

constexpr bool isBenignPnputilExit(bool ran, uint32_t exitCode) {
    return ran && (exitCode == 0u || exitCode == kErrNoMoreItems || exitCode == kErrRebootRequired);
}

constexpr bool isTrustFailureCode(uint32_t code) {
    return code == kCertEUntrustedRoot || code == kCertEChaining ||
           code == kSetupApiTrustNotEstablished || code == kSetupApiPublisherNotTrusted;
}

constexpr const char* installStageName(InstallStage stage) {
    switch (stage) {
        case InstallStage::Pnputil: return "pnputil";
        case InstallStage::DeviceCreate: return "device-create";
        case InstallStage::DeviceRegister: return "device-register";
        case InstallStage::DeviceBind: return "device-bind";
        case InstallStage::DeviceNotDetected: return "device-detect";
        default: return "install";
    }
}

constexpr uint32_t encodeVddInstallExit(InstallStage stage, uint32_t winErr) {
    if (winErr >= 0x80000000u) return winErr;
    if (winErr > 0u && winErr <= 0x000FFFFFu) {
        return kVddExitMagic | (static_cast<uint32_t>(stage) << 20) | winErr;
    }
    return 5u;
}

constexpr bool isPackedVddExit(uint32_t exitCode) {
    return (exitCode & kVddExitMagicMask) == kVddExitMagic;
}

constexpr InstallStage unpackVddExitStage(uint32_t exitCode) {
    const uint32_t raw = (exitCode >> 20) & 0x0Fu;
    return raw <= static_cast<uint32_t>(InstallStage::DeviceNotDetected)
        ? static_cast<InstallStage>(raw)
        : InstallStage::None;
}

constexpr uint32_t unpackVddExitWinErr(uint32_t exitCode) {
    return exitCode & 0x000FFFFFu;
}

inline std::string formatHexCode(uint32_t code) {
    char buf[16]{};
    std::snprintf(buf, sizeof(buf), "0x%08X", code);
    return buf;
}

inline std::string formatAuthenticodeFailureError(uint32_t status) {
    if (isTrustFailureCode(status)) {
        return "Virtual Display Driver certificate is not trusted by Windows (" + formatHexCode(status) +
               "). Update Windows root certificates and try again.";
    }
    return "Virtual Display Driver Authenticode signature check failed (" + formatHexCode(status) + ").";
}

inline std::string formatAuthenticodeFailureDetail(const char* fileName, uint32_t status) {
    char buf[160]{};
    std::snprintf(buf, sizeof(buf), "VDD Authenticode verification failed for %s (0x%08X)",
                  fileName ? fileName : "driver", status);
    return buf;
}

inline std::string formatInstallExitError(uint32_t exitCode) {
    if (exitCode == 6u) {
        return "Virtual Display Driver installed, but failed to apply the requested display mode.";
    }
    if (isTrustFailureCode(exitCode)) {
        return "Virtual Display Driver certificate is not trusted by Windows (" + formatHexCode(exitCode) +
               "). Update Windows root certificates and try again.";
    }
    if (exitCode >= 0x80000000u) {
        return "Virtual Display Driver installation failed (" + formatHexCode(exitCode) + ").";
    }
    if (isPackedVddExit(exitCode)) {
        char buf[128]{};
        std::snprintf(buf, sizeof(buf), "Virtual Display Driver installation failed during %s (error %u).",
                      installStageName(unpackVddExitStage(exitCode)), unpackVddExitWinErr(exitCode));
        return buf;
    }
    char buf[96]{};
    std::snprintf(buf, sizeof(buf), "Virtual Display Driver installation failed (code %u).", exitCode);
    return buf;
}

inline std::string formatInstallFailureDetail(InstallStage stage, uint32_t winErr, bool pnpRan, uint32_t pnpCode) {
    char buf[224]{};
    if (winErr >= 0x80000000u) {
        std::snprintf(buf, sizeof(buf), "VDD %s failed (0x%08X); pnputil ran=%d exit=0x%08X",
                      installStageName(stage), winErr, pnpRan ? 1 : 0, pnpCode);
    } else {
        std::snprintf(buf, sizeof(buf), "VDD %s failed (win32=%u); pnputil ran=%d exit=0x%08X",
                      installStageName(stage), winErr, pnpRan ? 1 : 0, pnpCode);
    }
    return buf;
}

inline std::string formatInstallExitDetail(uint32_t exitCode) {
    char buf[160]{};
    if (exitCode >= 0x80000000u) {
        std::snprintf(buf, sizeof(buf), "VDD elevated install failed (0x%08X)", exitCode);
    } else if (isPackedVddExit(exitCode)) {
        std::snprintf(buf, sizeof(buf), "VDD elevated install failed at %s (win32=%u)",
                      installStageName(unpackVddExitStage(exitCode)), unpackVddExitWinErr(exitCode));
    } else {
        std::snprintf(buf, sizeof(buf), "VDD elevated install failed (code=%u)", exitCode);
    }
    return buf;
}

constexpr uint32_t sanitizeXmlRefreshRate(uint32_t preferredHz) {
    return (preferredHz >= 24u && preferredHz <= 480u) ? preferredHz : 60u;
}

constexpr bool isBetterRefreshRate(uint32_t candidateHz, uint32_t bestHz, bool hasBest, uint32_t preferredHz) {
    if (!hasBest) return true;
    if (candidateHz <= 1u) return false;
    if (bestHz <= 1u) return true;
    if (preferredHz > 1u) {
        const uint32_t candDist = candidateHz > preferredHz ? (candidateHz - preferredHz) : (preferredHz - candidateHz);
        const uint32_t bestDist = bestHz > preferredHz ? (bestHz - preferredHz) : (preferredHz - bestHz);
        if (candDist != bestDist) return candDist < bestDist;
        return candidateHz > bestHz;
    }
    if (candidateHz == 60u && bestHz != 60u) return true;
    if (bestHz == 60u) return false;
    return candidateHz > bestHz;
}

constexpr bool isCurrentModeSatisfactory(uint32_t curW, uint32_t curH, uint32_t curHz,
                                         uint32_t targetW, uint32_t targetH, uint32_t preferredHz) {
    return curW == targetW && curH == targetH && (preferredHz <= 1u || curHz == preferredHz);
}

} // namespace tv::vdd::policy
