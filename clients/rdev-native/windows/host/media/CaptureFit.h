#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <limits>
#include <numeric>
#include <string_view>

namespace tv {

struct CaptureLimits {
    int blockSize = 16;
    int64_t maxBlocksPerFrame = 22080;
    int64_t maxBlocksPerSecond = 589824;
    int maxDimension = 4096;
};

struct PixelSize {
    int width = 2;
    int height = 2;
    bool operator==(const PixelSize&) const = default;
};

struct CaptureFitPolicy {
    CaptureLimits limits{};
    int maxWidth = 0;
    int maxHeight = 0;
};

inline bool isValidHevcLevel(int level) {
    switch (level) {
        case 90:
        case 93:
        case 120:
        case 123:
        case 150:
        case 153:
        case 156:
        case 180:
        case 183:
        case 186:
            return true;
        default:
            return false;
    }
}

inline CaptureLimits resolveH264Limits(std::string_view profileLevelId) {
    struct Entry {
        int levelIdc;
        CaptureLimits limits;
    };
    static constexpr Entry kH264Levels[] = {
        {0x1e, {16, 1620, 40500, 1808}},
        {0x1f, {16, 3600, 108000, 2704}},
        {0x20, {16, 5120, 216000, 3232}},
        {0x28, {16, 8192, 245760, 4096}},
        {0x29, {16, 8192, 245760, 4096}},
        {0x2a, {16, 8704, 522240, 4096}},
        {0x32, {16, 22080, 589824, 4096}},
        {0x33, {16, 36864, 983040, 4096}},
        {0x34, {16, 36864, 2073600, 4096}},
    };
    constexpr CaptureLimits kDefaultLevel50{16, 22080, 589824, 4096};

    auto hexNibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
        if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
        return -1;
    };

    if (profileLevelId.size() != 6) {
        return kDefaultLevel50;
    }
    const int hi = hexNibble(profileLevelId[4]);
    const int lo = hexNibble(profileLevelId[5]);
    if (hi < 0 || lo < 0) {
        return kDefaultLevel50;
    }
    const int levelIdc = (hi << 4) | lo;
    const CaptureLimits* matched = nullptr;
    for (const auto& entry : kH264Levels) {
        if (entry.levelIdc == levelIdc) {
            return entry.limits;
        }
        if (entry.levelIdc <= levelIdc) {
            matched = &entry.limits;
        }
    }
    return matched ? *matched : kH264Levels[0].limits;
}

inline CaptureLimits resolveHevcLimits(std::string_view fmtp, int verifiedClientLevel = 0) {
    struct Entry {
        int levelId;
        CaptureLimits limits;
    };
    static constexpr Entry kHevcLevels[] = {
        {90,  {1, 552960,   16588800,   2102}},
        {93,  {1, 983040,   33177600,   2804}},
        {120, {1, 2228224,  66846720,   4222}},
        {123, {1, 2228224,  133693440,  4222}},
        {150, {1, 8912896,  267386880,  8192}},
        {153, {1, 8912896,  534773760,  8192}},
        {156, {1, 8912896,  1069547520, 8192}},
        {180, {1, 35651584, 1069547520, 8192}},
        {183, {1, 35651584, 2139095040, 8192}},
        {186, {1, 35651584, 4278190080LL, 8192}},
    };
    constexpr CaptureLimits kDefaultLevel51{1, 8912896, 534773760, 8192};

    auto trim = [](std::string_view sv) -> std::string_view {
        while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) sv.remove_prefix(1);
        while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) sv.remove_suffix(1);
        return sv;
    };
    auto eqIgnoreCase = [](std::string_view a, std::string_view b) -> bool {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i) {
            if (std::tolower(static_cast<unsigned char>(a[i])) !=
                std::tolower(static_cast<unsigned char>(b[i]))) {
                return false;
            }
        }
        return true;
    };
    auto parsePositiveInt = [](std::string_view sv) -> int {
        if (sv.empty()) return 0;
        int val = 0;
        for (char c : sv) {
            if (c < '0' || c > '9') return 0;
            if (val > 100000) return 0;
            val = val * 10 + (c - '0');
        }
        return val;
    };

    int levelId = 0;
    int maxRecvLevelId = 0;
    size_t pos = 0;
    while (pos < fmtp.size()) {
        size_t semi = fmtp.find(';', pos);
        if (semi == std::string_view::npos) semi = fmtp.size();
        std::string_view part = trim(fmtp.substr(pos, semi - pos));
        pos = semi + 1;
        size_t eq = part.find('=');
        if (eq == std::string_view::npos) continue;
        std::string_view key = trim(part.substr(0, eq));
        std::string_view valStr = trim(part.substr(eq + 1));
        const int val = parsePositiveInt(valStr);
        if (val <= 0) continue;
        if (eqIgnoreCase(key, "max-recv-level-id")) {
            maxRecvLevelId = val;
        } else if (eqIgnoreCase(key, "level-id")) {
            levelId = val;
        }
    }

    const int sdpLevel = maxRecvLevelId > 0 ? maxRecvLevelId : levelId;
    const int verified = isValidHevcLevel(verifiedClientLevel) ? verifiedClientLevel : 0;
    const int effective = (std::max)(sdpLevel, verified);
    if (effective <= 0) {
        return kDefaultLevel51;
    }

    const CaptureLimits* matched = nullptr;
    for (const auto& entry : kHevcLevels) {
        if (entry.levelId <= effective) {
            matched = &entry.limits;
        }
    }
    return matched ? *matched : kHevcLevels[0].limits;
}

inline PixelSize fittedPixelSize(int width, int height, int fps, const CaptureLimits& limits,
                                 int maxCaptureWidth = 0, int maxCaptureHeight = 0) {
    const int srcW = (std::max)(2, (width / 2) * 2);
    const int srcH = (std::max)(2, (height / 2) * 2);
    const int safeFps = (std::max)(1, fps);
    const int blockSize = (std::max)(1, limits.blockSize);

    int maxW = limits.maxDimension > 0 ? limits.maxDimension : (std::numeric_limits<int>::max)();
    int maxH = limits.maxDimension > 0 ? limits.maxDimension : (std::numeric_limits<int>::max)();
    if (maxCaptureWidth > 0) maxW = (std::min)(maxW, (std::max)(2, (maxCaptureWidth / 2) * 2));
    if (maxCaptureHeight > 0) maxH = (std::min)(maxH, (std::max)(2, (maxCaptureHeight / 2) * 2));

    const int64_t budget = (std::max)(
        int64_t{1}, (std::min)(limits.maxBlocksPerFrame, limits.maxBlocksPerSecond / safeFps));

    auto fits = [&](int w, int h) -> bool {
        if (w > maxW || h > maxH) return false;
        const int64_t bw = (static_cast<int64_t>(w) + blockSize - 1) / blockSize;
        const int64_t bh = (static_cast<int64_t>(h) + blockSize - 1) / blockSize;
        return bw * bh <= budget;
    };

    if (fits(srcW, srcH)) {
        return {srcW, srcH};
    }

    double low = 0.0;
    double high = 1.0;
    for (int i = 0; i < 50; ++i) {
        const double scale = (low + high) * 0.5;
        const int w = (std::max)(2, (static_cast<int>(static_cast<double>(srcW) * scale) / 2) * 2);
        const int h = (std::max)(2, (static_cast<int>(static_cast<double>(srcH) * scale) / 2) * 2);
        if (fits(w, h)) {
            low = scale;
        } else {
            high = scale;
        }
    }

    const int w = (std::max)(2, (static_cast<int>(static_cast<double>(srcW) * low) / 2) * 2);
    const int h = (std::max)(2, (static_cast<int>(static_cast<double>(srcH) * low) / 2) * 2);

    const int g = std::gcd(srcW, srcH);
    const int unitW = (srcW / g) * 2;
    const int unitH = (srcH / g) * 2;
    const int units = (std::min)(w / unitW, h / unitH);
    if (units > 0 && static_cast<int64_t>(unitW) * units * 20 >= static_cast<int64_t>(w) * 19 &&
        fits(unitW * units, unitH * units)) {
        return {unitW * units, unitH * units};
    }
    return {w, h};
}

} // namespace tv
