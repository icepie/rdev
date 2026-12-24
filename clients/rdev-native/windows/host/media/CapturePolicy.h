#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace tv {

enum class DuplicationErrorKind {
    Transient,
    DeviceLost,
    Permanent,
};

inline constexpr uint64_t kSecureDesktopGraceMs = 2000;
inline constexpr uint64_t kDesktopFallbackGraceMs = 2000;
inline constexpr uint64_t kSoftwareBridgeProbeMs = 2000;
inline constexpr uint64_t kSoftwareBridgeSuppressCooldownMs = 60000;
inline constexpr uint64_t kActiveStreamLivenessTimeoutMs = 8000;

inline DuplicationErrorKind classifyDuplicationError(long hr) {
    const uint32_t code = static_cast<uint32_t>(hr);
    switch (code) {
        case 0x887A0005u: // DXGI_ERROR_DEVICE_REMOVED
        case 0x887A0007u: // DXGI_ERROR_DEVICE_RESET
            return DuplicationErrorKind::DeviceLost;
        case 0x80070005u: // E_ACCESSDENIED
        case 0x887A0022u: // DXGI_ERROR_NOT_CURRENTLY_AVAILABLE
        case 0x887A0028u: // DXGI_ERROR_SESSION_DISCONNECTED
        case 0x887A0026u: // DXGI_ERROR_ACCESS_LOST
            return DuplicationErrorKind::Transient;
        default:
            return DuplicationErrorKind::Permanent;
    }
}

inline bool shouldUseDuplicateOutput1(bool hdr) {
    return hdr;
}

inline bool shouldRetryDuplicateOutputRefresh(long hr) {
    const uint32_t code = static_cast<uint32_t>(hr);
    return code == 0x80070057u // E_INVALIDARG
        || code == 0x887A0002u; // DXGI_ERROR_NOT_FOUND
}

inline uint64_t startDeadlineOnce(uint64_t currentDeadline, uint64_t nowMs, uint64_t windowMs) {
    return currentDeadline != 0 ? currentDeadline : (nowMs + windowMs);
}

inline bool shouldActivateSecureGdiFallback(DuplicationErrorKind kind, bool graceExpired,
                                            bool threadVerifiedOnSecureDesktop) {
    if (!threadVerifiedOnSecureDesktop) return false;
    return kind == DuplicationErrorKind::Permanent
        || (kind == DuplicationErrorKind::Transient && graceExpired);
}

inline bool shouldFallbackFromSecureTimeout(bool receivedFirstFrame, bool graceExpired,
                                            bool threadVerifiedOnSecureDesktop) {
    return !receivedFirstFrame && graceExpired && threadVerifiedOnSecureDesktop;
}

inline bool shouldRecreateForFallbackAdapter(bool isSecure, bool hasOutputOnCurrentAdapter,
                                             bool hasOutputOnOtherAdapter,
                                             bool alreadyUsingFallbackAdapter) {
    return isSecure && !hasOutputOnCurrentAdapter && hasOutputOnOtherAdapter && !alreadyUsingFallbackAdapter;
}

inline bool shouldUseSoftwareGdiFallback(bool isWindowCapture, bool isSoftwareAdapter,
                                         bool d3dVideoInitFailed, bool captureInitFailed) {
    if (isWindowCapture) return false;
    return isSoftwareAdapter || d3dVideoInitFailed || captureInitFailed;
}

inline bool shouldFallbackToSoftwareGdiOnDupError(bool isMonitorCapture, bool isSecureDesktop,
                                                  DuplicationErrorKind kind, bool graceExpired) {
    if (!isMonitorCapture || isSecureDesktop) return false;
    if (kind == DuplicationErrorKind::DeviceLost) return false;
    return kind == DuplicationErrorKind::Permanent
        || (kind == DuplicationErrorKind::Transient && graceExpired);
}

inline bool shouldFallbackBeforeWgcRetry(bool isMonitorCapture, bool isSecureDesktop,
                                         DuplicationErrorKind kind, bool graceExpired) {
    return graceExpired && shouldFallbackToSoftwareGdiOnDupError(isMonitorCapture, isSecureDesktop, kind, true);
}

inline bool shouldFallbackToSoftwareGdiOnFirstFrameTimeout(bool isMonitorCapture, bool isSecureDesktop,
                                                           bool receivedFirstFrame, bool graceExpired) {
    return isMonitorCapture && !isSecureDesktop && !receivedFirstFrame && graceExpired;
}

struct SoftwareBridgeRecoveryState {
    int consecutiveFailures = 0;
    uint32_t probedPid = 0;
    uint32_t lastFailedPid = 0;
    uint64_t suppressedUntilMs = 0;
};

inline bool shouldProbeSoftwareBridgeRecovery(bool isMonitorCapture, bool softwareRecoverable,
                                              bool bridgeUnsupported, bool attachedToNormalDesktop,
                                              uint64_t nowMs, uint64_t nextProbeAtMs) {
    return isMonitorCapture && softwareRecoverable && !bridgeUnsupported &&
           attachedToNormalDesktop && nextProbeAtMs != 0 && nowMs >= nextProbeAtMs;
}

inline uint64_t softwareBridgeProbeIntervalMs(const SoftwareBridgeRecoveryState& state) {
    if (state.consecutiveFailures <= 0) return kSoftwareBridgeProbeMs;
    if (state.consecutiveFailures == 1) return 5000;
    return 15000;
}

inline bool isSoftwareBridgePidSuppressed(uint32_t pid, uint32_t suppressedPid,
                                          uint64_t nowMs, uint64_t suppressedUntilMs) {
    return pid != 0u && suppressedPid != 0u && pid == suppressedPid && nowMs < suppressedUntilMs;
}

inline uint32_t softwareBridgeSuppressedPid(const SoftwareBridgeRecoveryState& state, uint64_t nowMs) {
    if (state.consecutiveFailures < 2 || state.lastFailedPid == 0u) return 0u;
    return nowMs < state.suppressedUntilMs ? state.lastFailedPid : 0u;
}

inline void beginSoftwareBridgeRecovery(SoftwareBridgeRecoveryState& state, uint32_t pid) {
    state.probedPid = pid;
}

inline void recordSoftwareBridgeRecoveryFailure(SoftwareBridgeRecoveryState& state, uint64_t nowMs) {
    if (state.probedPid == 0) return;
    if (state.probedPid == state.lastFailedPid) {
        ++state.consecutiveFailures;
    } else {
        state.consecutiveFailures = 1;
        state.lastFailedPid = state.probedPid;
    }
    state.suppressedUntilMs = state.consecutiveFailures >= 2
        ? (nowMs + kSoftwareBridgeSuppressCooldownMs)
        : 0u;
    state.probedPid = 0;
}

inline void resetSoftwareBridgeRecovery(SoftwareBridgeRecoveryState& state) {
    state = {};
}

inline int desktopRespawnBackoffMs(int consecutiveSwitches) {
    if (consecutiveSwitches <= 2) return 0;
    if (consecutiveSwitches <= 5) return 50;
    return 150;
}

inline bool shouldRetryFreshThreadDesktopAttach(uint32_t win32Error) {
    return win32Error != 0u && win32Error != 5u && win32Error != 170u;
}

struct ActiveStreamLivenessState {
    uint64_t lastActivityMs = 0;
    uint64_t lastPeerSignalCount = 0;
    uint64_t lastObservedFramesSent = 0;
    bool sawRtcpRr = false;
};

inline bool isActiveStreamPeerTimedOut(ActiveStreamLivenessState& state, uint64_t nowMs,
                                       bool connected, uint64_t rtcpRrReceived,
                                       uint64_t peerSignalCount, uint64_t framesSent,
                                       uint64_t timeoutMs = kActiveStreamLivenessTimeoutMs) {
    if (!connected) return false;
    if (rtcpRrReceived > 0) state.sawRtcpRr = true;
    if (state.lastActivityMs == 0 || peerSignalCount != state.lastPeerSignalCount) {
        state.lastActivityMs = nowMs;
        state.lastPeerSignalCount = peerSignalCount;
        state.lastObservedFramesSent = framesSent;
        return false;
    }
    if (!state.sawRtcpRr || framesSent <= state.lastObservedFramesSent) {
        state.lastActivityMs = nowMs;
        state.lastObservedFramesSent = framesSent;
        return false;
    }
    state.lastObservedFramesSent = framesSent;
    return nowMs >= state.lastActivityMs && (nowMs - state.lastActivityMs) >= timeoutMs;
}

inline void bgraToNv12Bt709(const uint8_t* bgra, int srcStride, int width, int height, uint8_t* nv12) {
    const int dstW = width & ~1;
    const int dstH = height & ~1;
    if (!bgra || !nv12 || dstW < 2 || dstH < 2 || srcStride < dstW * 4) return;
    auto clampU8 = [](int v, int lo, int hi) -> uint8_t {
        return static_cast<uint8_t>(v < lo ? lo : (v > hi ? hi : v));
    };
    auto luma = [&](int r, int g, int b) -> uint8_t {
        return clampU8(((47 * r + 157 * g + 16 * b + 128) >> 8) + 16, 16, 235);
    };
    uint8_t* yPlane = nv12;
    uint8_t* uvPlane = nv12 + static_cast<size_t>(dstW) * static_cast<size_t>(dstH);
    for (int y = 0; y < dstH; y += 2) {
        const uint8_t* s0 = bgra + static_cast<size_t>(y) * static_cast<size_t>(srcStride);
        const uint8_t* s1 = s0 + srcStride;
        uint8_t* y0 = yPlane + static_cast<size_t>(y) * static_cast<size_t>(dstW);
        uint8_t* y1 = y0 + dstW;
        uint8_t* uv = uvPlane + static_cast<size_t>(y / 2) * static_cast<size_t>(dstW);
        for (int x = 0; x < dstW; x += 2) {
            const uint8_t* p00 = s0 + x * 4;
            const uint8_t* p01 = p00 + 4;
            const uint8_t* p10 = s1 + x * 4;
            const uint8_t* p11 = p10 + 4;
            y0[x]     = luma(p00[2], p00[1], p00[0]);
            y0[x + 1] = luma(p01[2], p01[1], p01[0]);
            y1[x]     = luma(p10[2], p10[1], p10[0]);
            y1[x + 1] = luma(p11[2], p11[1], p11[0]);
            const int b = (p00[0] + p01[0] + p10[0] + p11[0] + 2) >> 2;
            const int g = (p00[1] + p01[1] + p10[1] + p11[1] + 2) >> 2;
            const int r = (p00[2] + p01[2] + p10[2] + p11[2] + 2) >> 2;
            uv[x]     = clampU8(((-26 * r - 86 * g + 112 * b + 128) >> 8) + 128, 16, 240);
            uv[x + 1] = clampU8(((112 * r - 102 * g - 10 * b + 128) >> 8) + 128, 16, 240);
        }
    }
}

inline void bgraToNv12Bt709Scaled(const uint8_t* bgra, int srcStride,
                                  int srcWidth, int srcHeight,
                                  int dstWidth, int dstHeight,
                                  uint8_t* nv12) {
    const int dstW = dstWidth & ~1;
    const int dstH = dstHeight & ~1;
    if (!bgra || !nv12 || srcWidth < 2 || srcHeight < 2 || dstW < 2 || dstH < 2 || srcStride < srcWidth * 4) {
        return;
    }
    if (srcWidth == dstW && srcHeight == dstH) {
        bgraToNv12Bt709(bgra, srcStride, dstW, dstH, nv12);
        return;
    }

    struct BilinearTap {
        int i0;
        int i1;
        int weight;
    };
    auto makeTap = [](int dstIdx, int srcLen, int dstLen) -> BilinearTap {
        int64_t num = (2LL * dstIdx + 1) * srcLen - dstLen;
        if (num < 0) num = 0;
        const int64_t maxNum = 2LL * (srcLen - 1) * dstLen;
        if (num > maxNum) num = maxNum;
        const int64_t pos = (num << 8) / (2LL * dstLen);
        const int i0 = static_cast<int>(pos >> 8);
        const int i1 = (std::min)(i0 + 1, srcLen - 1);
        const int weight = static_cast<int>(pos & 0xFF);
        return {i0, i1, weight};
    };

    std::vector<BilinearTap> xTaps(static_cast<size_t>(dstW));
    for (int x = 0; x < dstW; ++x) {
        xTaps[static_cast<size_t>(x)] = makeTap(x, srcWidth, dstW);
    }

    auto clampU8 = [](int v, int lo, int hi) -> uint8_t {
        return static_cast<uint8_t>(v < lo ? lo : (v > hi ? hi : v));
    };
    auto luma = [&](int r, int g, int b) -> uint8_t {
        return clampU8(((47 * r + 157 * g + 16 * b + 128) >> 8) + 16, 16, 235);
    };
    auto samplePixel = [&](const uint8_t* row0, const uint8_t* row1,
                           const BilinearTap& xt, int wy, int invWy,
                           int& outR, int& outG, int& outB) {
        const uint8_t* p00 = row0 + static_cast<size_t>(xt.i0) * 4;
        const uint8_t* p01 = row0 + static_cast<size_t>(xt.i1) * 4;
        const uint8_t* p10 = row1 + static_cast<size_t>(xt.i0) * 4;
        const uint8_t* p11 = row1 + static_cast<size_t>(xt.i1) * 4;
        const int wx = xt.weight;
        const int invWx = 256 - wx;
        const int topB = p00[0] * invWx + p01[0] * wx;
        const int botB = p10[0] * invWx + p11[0] * wx;
        const int topG = p00[1] * invWx + p01[1] * wx;
        const int botG = p10[1] * invWx + p11[1] * wx;
        const int topR = p00[2] * invWx + p01[2] * wx;
        const int botR = p10[2] * invWx + p11[2] * wx;
        outB = (topB * invWy + botB * wy + 32768) >> 16;
        outG = (topG * invWy + botG * wy + 32768) >> 16;
        outR = (topR * invWy + botR * wy + 32768) >> 16;
    };

    uint8_t* yPlane = nv12;
    uint8_t* uvPlane = nv12 + static_cast<size_t>(dstW) * static_cast<size_t>(dstH);
    for (int y = 0; y < dstH; y += 2) {
        const BilinearTap yt0 = makeTap(y, srcHeight, dstH);
        const BilinearTap yt1 = makeTap(y + 1, srcHeight, dstH);
        const uint8_t* r0a = bgra + static_cast<size_t>(yt0.i0) * static_cast<size_t>(srcStride);
        const uint8_t* r0b = bgra + static_cast<size_t>(yt0.i1) * static_cast<size_t>(srcStride);
        const uint8_t* r1a = bgra + static_cast<size_t>(yt1.i0) * static_cast<size_t>(srcStride);
        const uint8_t* r1b = bgra + static_cast<size_t>(yt1.i1) * static_cast<size_t>(srcStride);
        const int wy0 = yt0.weight, invWy0 = 256 - wy0;
        const int wy1 = yt1.weight, invWy1 = 256 - wy1;

        uint8_t* y0 = yPlane + static_cast<size_t>(y) * static_cast<size_t>(dstW);
        uint8_t* y1 = y0 + dstW;
        uint8_t* uv = uvPlane + static_cast<size_t>(y / 2) * static_cast<size_t>(dstW);

        for (int x = 0; x < dstW; x += 2) {
            const BilinearTap& xt0 = xTaps[static_cast<size_t>(x)];
            const BilinearTap& xt1 = xTaps[static_cast<size_t>(x + 1)];
            int r00, g00, b00;
            int r01, g01, b01;
            int r10, g10, b10;
            int r11, g11, b11;
            samplePixel(r0a, r0b, xt0, wy0, invWy0, r00, g00, b00);
            samplePixel(r0a, r0b, xt1, wy0, invWy0, r01, g01, b01);
            samplePixel(r1a, r1b, xt0, wy1, invWy1, r10, g10, b10);
            samplePixel(r1a, r1b, xt1, wy1, invWy1, r11, g11, b11);

            y0[x]     = luma(r00, g00, b00);
            y0[x + 1] = luma(r01, g01, b01);
            y1[x]     = luma(r10, g10, b10);
            y1[x + 1] = luma(r11, g11, b11);

            const int r = (r00 + r01 + r10 + r11 + 2) >> 2;
            const int g = (g00 + g01 + g10 + g11 + 2) >> 2;
            const int b = (b00 + b01 + b10 + b11 + 2) >> 2;
            uv[x]     = clampU8(((-26 * r - 86 * g + 112 * b + 128) >> 8) + 128, 16, 240);
            uv[x + 1] = clampU8(((112 * r - 102 * g - 10 * b + 128) >> 8) + 128, 16, 240);
        }
    }
}

inline bool isSystemCursorHidden(bool queryOk, uint32_t flags,
                                 bool interactiveSession, bool mousePresent) {
    constexpr uint32_t kCursorShowing = 0x00000001u;
    constexpr uint32_t kCursorSuppressed = 0x00000002u;
    return queryOk && interactiveSession && mousePresent &&
           (flags & (kCursorShowing | kCursorSuppressed)) == 0u;
}

inline const char* resolveCaptureErrorCode(bool sessionLocked) {
    return sessionLocked ? "session-locked" : "";
}

} // namespace tv
