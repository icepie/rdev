#include "../host/media/CapturePolicy.h"
#include "../host/media/Encoder.h"

#include <objbase.h>
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

using namespace tv;

static std::atomic<int> g_checks{0};

#define CHECK(cond)                                                                      \
    do {                                                                                 \
        ++g_checks;                                                                      \
        if (!(cond)) {                                                                   \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);         \
            std::exit(1);                                                                \
        }                                                                                \
    } while (0)

struct NalSummary {
    bool hasVps = false;
    bool hasSps = false;
    bool hasPps = false;
    bool hasIdr = false;
    bool hasNonIdr = false;
    int count = 0;
};

static NalSummary parseAnnexBNals(const uint8_t* data, size_t size, VideoCodec codec = VideoCodec::H264) {
    NalSummary out{};
    if (!data || size < 4) return out;

    size_t i = 0;
    while (i + 3 < size) {
        size_t scLen = 0;
        if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1) {
            scLen = 3;
        } else if (i + 4 <= size && data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 0 && data[i + 3] == 1) {
            scLen = 4;
        }
        if (scLen == 0) {
            ++i;
            continue;
        }
        const size_t nalStart = i + scLen;
        if (nalStart >= size) break;
        ++out.count;
        if (codec == VideoCodec::H265) {
            const uint8_t nalType = (data[nalStart] >> 1) & 0x3Fu;
            if (nalType == 32) out.hasVps = true;
            else if (nalType == 33) out.hasSps = true;
            else if (nalType == 34) out.hasPps = true;
            else if (nalType >= 16 && nalType <= 21) out.hasIdr = true;
            else if (nalType <= 9) out.hasNonIdr = true;
        } else {
            const uint8_t nalType = data[nalStart] & 0x1Fu;
            if (nalType == 7) out.hasSps = true;
            else if (nalType == 8) out.hasPps = true;
            else if (nalType == 5) out.hasIdr = true;
            else if (nalType == 1) out.hasNonIdr = true;
        }
        i = nalStart + 1;
    }
    return out;
}

static void fillPatternBgra(uint8_t* bits, int stride, int width, int height, int frameIndex) {
    for (int y = 0; y < height; ++y) {
        uint8_t* row = bits + static_cast<size_t>(y) * static_cast<size_t>(stride);
        for (int x = 0; x < width; ++x) {
            const int band = ((x / 40) + frameIndex) & 3;
            uint8_t r = 32, g = 32, b = 32;
            if (band == 0) { r = 220; g = 40; b = 40; }
            else if (band == 1) { r = 40; g = 210; b = 60; }
            else if (band == 2) { r = 50; g = 80; b = 230; }
            else { r = static_cast<uint8_t>((x + frameIndex * 17) & 0xFF); g = static_cast<uint8_t>((y * 2) & 0xFF); b = 180; }
            row[x * 4 + 0] = b;
            row[x * 4 + 1] = g;
            row[x * 4 + 2] = r;
            row[x * 4 + 3] = 255;
        }
    }
}

struct CapturedPacket {
    bool key = false;
    int64_t pts = 0;
    size_t size = 0;
    NalSummary nals{};
};

struct PacketCollector {
    Encoder* enc = nullptr;
    VideoCodec codec = VideoCodec::H264;
    std::mutex mu;
    std::vector<CapturedPacket> packets;

    PacketCollector(Encoder& e, VideoCodec c = VideoCodec::H264) : enc(&e), codec(c) {
        enc->setPacketCallback([this](const EncodedPacket& p) {
            CHECK(p.data != nullptr && p.size > 0);
            std::lock_guard lk(mu);
            packets.push_back({p.key, p.pts, p.size, parseAnnexBNals(p.data, p.size, codec)});
        });
    }
    ~PacketCollector() { detach(); }
    void detach() {
        if (enc) {
            enc->setPacketCallback({});
            enc = nullptr;
        }
    }
};

static void testGdiSoftwarePipelineEncode() {
    constexpr int kWidth = 640;
    constexpr int kHeight = 360;
    constexpr int kFps = 30;
    constexpr int kBitrate = 2000000;

    HDC memDc = CreateCompatibleDC(nullptr);
    CHECK(memDc != nullptr);

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = kWidth;
    bmi.bmiHeader.biHeight = -kHeight;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* dibBits = nullptr;
    HBITMAP dib = CreateDIBSection(memDc, &bmi, DIB_RGB_COLORS, &dibBits, nullptr, 0);
    CHECK(dib != nullptr && dibBits != nullptr);
    HGDIOBJ oldBmp = SelectObject(memDc, dib);

    std::string impl;
    std::string err;
    auto enc = selectSoftwareEncoder(kWidth, kHeight, VideoCodec::H264, kFps, kBitrate, impl, {}, &err, H264Profile::Baseline);
    if (!enc) {
        std::fprintf(stderr, "selectSoftwareEncoder failed: %s\n", err.c_str());
    }
    CHECK(enc != nullptr);
    CHECK(impl == "h264_mf_software");

    std::string hevcErr;
    CHECK(selectSoftwareEncoder(kWidth, kHeight, VideoCodec::H265, kFps, kBitrate, impl, {}, &hevcErr) == nullptr);
    std::string failedErr;
    CHECK(selectSoftwareEncoder(kWidth, kHeight, VideoCodec::H264, kFps, kBitrate, impl, {"h264_mf_software"}, &failedErr) == nullptr);

    std::vector<uint8_t> nv12(static_cast<size_t>(kWidth * kHeight * 3 / 2), 0);
    PacketCollector collector(*enc, VideoCodec::H264);

    const int stride = kWidth * 4;
    for (int i = 0; i < 6; ++i) {
        fillPatternBgra(static_cast<uint8_t*>(dibBits), stride, kWidth, kHeight, i);
        bgraToNv12Bt709(static_cast<const uint8_t*>(dibBits), stride, kWidth, kHeight, nv12.data());
        std::string encErr;
        const bool ok = enc->encodeNv12(nv12.data(), static_cast<int64_t>(i) * 3000, i == 0, &encErr);
        if (!ok) {
            std::fprintf(stderr, "encodeNv12 frame %d failed: %s\n", i, encErr.c_str());
        }
        CHECK(ok);
    }
    CHECK(enc->waitPending(500));

    size_t beforeForceKey = 0;
    {
        std::lock_guard lk(collector.mu);
        const auto& packets = collector.packets;
        CHECK(packets.size() >= 2);
        CHECK(packets[0].key);
        CHECK(packets[0].nals.hasSps);
        CHECK(packets[0].nals.hasPps);
        CHECK(packets[0].nals.hasIdr);

        bool sawPFrame = false;
        for (size_t i = 1; i < packets.size(); ++i) {
            if (!packets[i].key && packets[i].nals.hasNonIdr) {
                sawPFrame = true;
                break;
            }
        }
        CHECK(sawPFrame);
        beforeForceKey = packets.size();
    }

    for (int i = 6; i < 10; ++i) {
        fillPatternBgra(static_cast<uint8_t*>(dibBits), stride, kWidth, kHeight, i);
        bgraToNv12Bt709(static_cast<const uint8_t*>(dibBits), stride, kWidth, kHeight, nv12.data());
        std::string encErr;
        CHECK(enc->encodeNv12(nv12.data(), static_cast<int64_t>(i) * 3000, i == 6, &encErr));
    }
    CHECK(enc->waitPending(500));
    collector.detach();

    bool sawForcedIdr = false;
    for (size_t i = beforeForceKey; i < collector.packets.size(); ++i) {
        if (collector.packets[i].key && collector.packets[i].nals.hasIdr) {
            sawForcedIdr = true;
            break;
        }
    }
    CHECK(sawForcedIdr);

    SelectObject(memDc, oldBmp);
    DeleteObject(dib);
    DeleteDC(memDc);
}

static void testOddDimensionsSoftwarePipeline() {
    constexpr int kSrcW = 323;
    constexpr int kSrcH = 181;
    constexpr int kEncW = kSrcW & ~1;
    constexpr int kEncH = kSrcH & ~1;
    constexpr int kStride = kSrcW * 4;
    constexpr size_t kNv12Size = static_cast<size_t>(kEncW * kEncH * 3 / 2);

    std::vector<uint8_t> bgra(static_cast<size_t>(kStride) * static_cast<size_t>(kSrcH), 0);
    std::vector<uint8_t> nv12(kNv12Size + 32, 0xA5);

    std::string impl;
    std::string err;
    auto enc = selectSoftwareEncoder(kEncW, kEncH, VideoCodec::H264, 30, 1000000, impl, {}, &err, H264Profile::Baseline);
    CHECK(enc != nullptr);
    CHECK(impl == "h264_mf_software");

    PacketCollector collector(*enc, VideoCodec::H264);

    for (int i = 0; i < 4; ++i) {
        fillPatternBgra(bgra.data(), kStride, kSrcW, kSrcH, i + 10);
        bgraToNv12Bt709(bgra.data(), kStride, kSrcW, kSrcH, nv12.data());
        for (size_t g = kNv12Size; g < nv12.size(); ++g) {
            CHECK(nv12[g] == 0xA5);
        }
        std::string encErr;
        CHECK(enc->encodeNv12(nv12.data(), static_cast<int64_t>(i) * 3000, i == 0, &encErr));
    }
    CHECK(enc->waitPending(500));
    collector.detach();

    CHECK(!collector.packets.empty());
    CHECK(collector.packets[0].key);
    CHECK(collector.packets[0].nals.hasSps);
    CHECK(collector.packets[0].nals.hasPps);
    CHECK(collector.packets[0].nals.hasIdr);
}

static void testNv12EncoderSelectionAndEncode() {
    constexpr int kWidth = 640;
    constexpr int kHeight = 360;
    constexpr int kFps = 30;
    constexpr int kBitrate = 2000000;
    constexpr int kStride = kWidth * 4;

    std::string dimErr;
    std::string impl;
    CHECK(selectNv12Encoder(0, kHeight, VideoCodec::H264, kFps, kBitrate, impl, {}, &dimErr) == nullptr);
    CHECK(selectNv12Encoder(323, 181, VideoCodec::H264, kFps, kBitrate, impl, {}, &dimErr) == nullptr);

    std::vector<uint8_t> bgra(static_cast<size_t>(kStride) * static_cast<size_t>(kHeight), 0);
    std::vector<uint8_t> nv12(static_cast<size_t>(kWidth * kHeight * 3 / 2), 0);

    std::string h264Err;
    auto h264Enc = selectNv12Encoder(kWidth, kHeight, VideoCodec::H264, kFps, kBitrate, impl, {}, &h264Err, H264Profile::Baseline);
    if (!h264Enc) {
        std::fprintf(stderr, "selectNv12Encoder(H264) failed: %s\n", h264Err.c_str());
    }
    CHECK(h264Enc != nullptr);

    {
        PacketCollector h264Collector(*h264Enc, VideoCodec::H264);
        for (int i = 0; i < 6; ++i) {
            fillPatternBgra(bgra.data(), kStride, kWidth, kHeight, i + 20);
            bgraToNv12Bt709(bgra.data(), kStride, kWidth, kHeight, nv12.data());
            std::string encErr;
            CHECK(h264Enc->encodeNv12(nv12.data(), static_cast<int64_t>(i) * 3000, i == 0, &encErr));
        }
        CHECK(h264Enc->waitPending(500));

        // Isolated single-frame delivery during idle (no subsequent encode call).
        size_t beforeIsolated = 0;
        {
            std::lock_guard lk(h264Collector.mu);
            beforeIsolated = h264Collector.packets.size();
        }
        fillPatternBgra(bgra.data(), kStride, kWidth, kHeight, 99);
        bgraToNv12Bt709(bgra.data(), kStride, kWidth, kHeight, nv12.data());
        std::string isoErr;
        CHECK(h264Enc->encodeNv12(nv12.data(), 7 * 3000, false, &isoErr));
        CHECK(h264Enc->waitPending(500));
        h264Collector.detach();

        CHECK(h264Collector.packets.size() > beforeIsolated);
        CHECK(h264Collector.packets.size() >= 2);
        CHECK(h264Collector.packets[0].key && h264Collector.packets[0].nals.hasSps &&
              h264Collector.packets[0].nals.hasPps && h264Collector.packets[0].nals.hasIdr);
    }

    // Safe teardown with pending output (no crash/hang on immediate destroy).
    {
        std::string tdImpl, tdErr;
        auto tdEnc = selectNv12Encoder(kWidth, kHeight, VideoCodec::H264, kFps, kBitrate, tdImpl, {}, &tdErr, H264Profile::Baseline);
        CHECK(tdEnc != nullptr);
        PacketCollector tdCollector(*tdEnc, VideoCodec::H264);
        fillPatternBgra(bgra.data(), kStride, kWidth, kHeight, 123);
        bgraToNv12Bt709(bgra.data(), kStride, kWidth, kHeight, nv12.data());
        CHECK(tdEnc->encodeNv12(nv12.data(), 0, true, &tdErr));
        tdCollector.detach();
    }

    // Excluding the chosen hardware H.264 backend should still fall back cleanly (eventually to h264_mf_software).
    if (impl != "h264_mf_software") {
        std::vector<std::string> failed{impl};
        std::string fallbackImpl;
        std::string fallbackErr;
        for (int attempt = 0; attempt < 8; ++attempt) {
            auto fb = selectNv12Encoder(kWidth, kHeight, VideoCodec::H264, kFps, kBitrate, fallbackImpl, failed, &fallbackErr, H264Profile::Baseline);
            CHECK(fb != nullptr);
            if (fallbackImpl == "h264_mf_software") break;
            failed.push_back(fallbackImpl);
        }
        CHECK(fallbackImpl == "h264_mf_software");
    }

    std::string hevcImpl;
    std::string hevcErr;
    auto hevcEnc = selectNv12Encoder(kWidth, kHeight, VideoCodec::H265, kFps, kBitrate, hevcImpl, {}, &hevcErr);
    if (supportsHardwareHEVC()) {
        if (!hevcEnc) {
            std::fprintf(stderr, "selectNv12Encoder(H265) failed on HW-HEVC host: %s\n", hevcErr.c_str());
        }
        CHECK(hevcEnc != nullptr);
        CHECK(hevcImpl.rfind("hevc_mf", 0) == 0);

        PacketCollector hevcCollector(*hevcEnc, VideoCodec::H265);
        for (int i = 0; i < 6; ++i) {
            fillPatternBgra(bgra.data(), kStride, kWidth, kHeight, i + 40);
            bgraToNv12Bt709(bgra.data(), kStride, kWidth, kHeight, nv12.data());
            std::string encErr;
            CHECK(hevcEnc->encodeNv12(nv12.data(), static_cast<int64_t>(i) * 3000, i == 0, &encErr));
        }
        CHECK(hevcEnc->waitPending(500));

        size_t beforeKey = 0;
        {
            std::lock_guard lk(hevcCollector.mu);
            const auto& hevcPackets = hevcCollector.packets;
            CHECK(hevcPackets.size() >= 2);
            CHECK(hevcPackets[0].key);
            CHECK(hevcPackets[0].nals.hasVps && hevcPackets[0].nals.hasSps && hevcPackets[0].nals.hasPps && hevcPackets[0].nals.hasIdr);
            bool sawNonKey = false;
            for (size_t i = 1; i < hevcPackets.size(); ++i) {
                if (!hevcPackets[i].key && hevcPackets[i].nals.hasNonIdr) {
                    sawNonKey = true;
                    break;
                }
            }
            CHECK(sawNonKey);
            beforeKey = hevcPackets.size();
        }
        for (int i = 6; i < 10; ++i) {
            fillPatternBgra(bgra.data(), kStride, kWidth, kHeight, i + 40);
            bgraToNv12Bt709(bgra.data(), kStride, kWidth, kHeight, nv12.data());
            std::string encErr;
            CHECK(hevcEnc->encodeNv12(nv12.data(), static_cast<int64_t>(i) * 3000, i == 6, &encErr));
        }
        CHECK(hevcEnc->waitPending(500));
        hevcCollector.detach();

        bool sawForcedKey = false;
        for (size_t i = beforeKey; i < hevcCollector.packets.size(); ++i) {
            if (hevcCollector.packets[i].key && hevcCollector.packets[i].nals.hasIdr) {
                sawForcedKey = true;
                break;
            }
        }
        CHECK(sawForcedKey);
    } else {
        CHECK(hevcEnc == nullptr);
        CHECK(hevcErr == "No hardware HEVC encoder available");
    }
}

int main() {
    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    CHECK(SUCCEEDED(comHr) || comHr == RPC_E_CHANGED_MODE);

    testGdiSoftwarePipelineEncode();
    testOddDimensionsSoftwarePipeline();
    testNv12EncoderSelectionAndEncode();

    if (SUCCEEDED(comHr)) CoUninitialize();
    std::printf("PASS test_software_pipeline (%d checks)\n", g_checks.load());
    return 0;
}
