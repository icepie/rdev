#pragma once

#include <algorithm>
#include <cstdint>
#include <string_view>
#include <tuple>
#include <vector>

namespace tv {

enum class H264Profile { Baseline, Main, High };

// Maps a negotiated SDP H.264 profile-level-id (e.g. "640034", "4d0032", "42e01f")
// to the highest H.264 profile the remote decoder agreed to accept (RFC 6184 Table 5).
inline H264Profile h264ProfileFromLevelId(std::string_view profileLevelId) {
    if (profileLevelId.size() < 4) return H264Profile::Baseline;
    auto hexVal = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    const int pHi = hexVal(profileLevelId[0]), pLo = hexVal(profileLevelId[1]);
    const int iHi = hexVal(profileLevelId[2]), iLo = hexVal(profileLevelId[3]);
    if (pHi < 0 || pLo < 0 || iHi < 0 || iLo < 0) return H264Profile::Baseline;
    const int profileIdc = (pHi << 4) | pLo;
    const int profileIop = (iHi << 4) | iLo;
    if (profileIdc == 0x64) return H264Profile::High;
    if (profileIdc == 0x4D && (profileIop & 0x80) == 0) return H264Profile::Main;
    return H264Profile::Baseline;
}

struct EncoderMetrics {
    double latencyP95Ms = 0.0;
    double avgFrameMs = 0.0;
    double bufferedFramesP95 = 0.0;
    bool onCaptureGpu = true;
};

// Returns true when an encoder sustains real-time throughput at `fps` with at most
// 1 frame of MFT pipeline buffering (normal for async hardware MFTs).
inline bool isEncoderHealthy(const EncoderMetrics& m, int fps) {
    const double framePeriodMs = 1000.0 / std::max(1, fps);
    return m.avgFrameMs < framePeriodMs && m.bufferedFramesP95 <= 1.05;
}

// Probe fallback GPUs only when no capture-GPU hardware encoder is healthy.
inline bool shouldProbeFallbackGpus(const std::vector<EncoderMetrics>& captureCandidates, int fps) {
    return std::none_of(captureCandidates.begin(), captureCandidates.end(),
                        [fps](const EncoderMetrics& m) { return m.onCaptureGpu && isEncoderHealthy(m, fps); });
}

// Strict weak ordering key (lower is better):
//   Tier 0: healthy capture-GPU encoder (zero-copy GPU-to-GPU)
//   Tier 1: healthy cross-GPU encoder (only chosen if capture GPU has no healthy encoder)
//   Tier 2: degraded capture-GPU encoder
//   Tier 3: degraded cross-GPU encoder
inline std::tuple<int, double, double> encoderRankKey(const EncoderMetrics& m, int fps) {
    const bool healthy = isEncoderHealthy(m, fps);
    int tier = 3;
    if (m.onCaptureGpu && healthy) tier = 0;
    else if (!m.onCaptureGpu && healthy) tier = 1;
    else if (m.onCaptureGpu) tier = 2;
    return {tier, m.latencyP95Ms, m.avgFrameMs};
}

inline bool encoderCandidateBetter(const EncoderMetrics& a, const EncoderMetrics& b, int fps) {
    return encoderRankKey(a, fps) < encoderRankKey(b, fps);
}

inline bool isHardwareEncoderImplementation(std::string_view implementation) {
    return !implementation.empty() && implementation != "h264_mf_software";
}

inline bool useBt709SdrTransfer(uint32_t vendorId, std::string_view friendlyName) {
    return vendorId == 0x1002u ||
           friendlyName.find("AMD") != std::string_view::npos ||
           friendlyName.find("AMF") != std::string_view::npos;
}

struct HardwareEncoderWatchdog {
    static constexpr uint32_t kMinSubmittedFrames = 20;
    static constexpr int64_t kMinElapsedMs = 2500;

    bool armed = false;
    bool hasFirstSubmit = false;
    uint32_t submittedFrames = 0;
    int64_t firstSubmitMs = 0;

    void reset(bool isHardware) {
        armed = isHardware;
        hasFirstSubmit = false;
        submittedFrames = 0;
        firstSubmitMs = 0;
    }

    bool recordSubmitAndCheckStalled(int64_t nowMs, uint64_t producedPackets) {
        if (!armed) return false;
        if (producedPackets > 0) {
            armed = false;
            return false;
        }
        if (!hasFirstSubmit) {
            hasFirstSubmit = true;
            firstSubmitMs = nowMs;
        }
        ++submittedFrames;
        return submittedFrames >= kMinSubmittedFrames && (nowMs - firstSubmitMs) >= kMinElapsedMs;
    }
};

} // namespace tv
