// Standalone unit tests for shared/TailOpus.{h,c}.
// Build & run:
//   clang -std=c11 -O2 -fsanitize=address,undefined -Wall -Wextra -Werror -c shared/TailOpus.c -o /tmp/tailopus.o
//   clang++ -std=c++20 -O2 -fsanitize=address,undefined -Wall -Wextra -Werror windows/tests/test_tailopus.cpp /tmp/tailopus.o -o /tmp/test_tailopus -lm
//   /tmp/test_tailopus

#include "../../shared/TailOpus.h"

#ifdef TAILOPUS_TEST_WITH_LIBOPUS
#include <opus/opus.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <vector>

static int g_checks = 0;

#define CHECK(cond)                                                                      \
    do {                                                                                 \
        ++g_checks;                                                                      \
        if (!(cond)) {                                                                   \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);         \
            std::exit(1);                                                                \
        }                                                                                \
    } while (0)

static constexpr int kSampleRate = 48000;
static constexpr int kChannels = 2;
static constexpr int kFrameSize = 960;
static constexpr int kFrameInts = kFrameSize * kChannels;
static constexpr uint8_t kExpectedToc = 0xFC;
static constexpr double kPi = 3.14159265358979323846;

#ifdef TAILOPUS_TEST_WITH_LIBOPUS
struct OpusOracle {
    OpusDecoder* dec = nullptr;
    OpusOracle() {
        int err = 0;
        dec = opus_decoder_create(kSampleRate, kChannels, &err);
        CHECK(err == OPUS_OK && dec != nullptr);
    }
    ~OpusOracle() {
        if (dec) opus_decoder_destroy(dec);
    }
    void verifyPacket(const uint8_t* pkt, int len, float* outPcm = nullptr) {
        float decoded[kFrameInts];
        int n = opus_decode_float(dec, pkt, len, decoded, kFrameSize, 0);
        CHECK(n == kFrameSize);
        for (int i = 0; i < kFrameInts; ++i) {
            CHECK(std::isfinite(decoded[i]));
            CHECK(std::fabs(decoded[i]) < 16.0f);
        }
        if (outPcm) {
            std::memcpy(outPcm, decoded, sizeof(decoded));
        }
    }
};

static double computeLag120SnrDb(const std::vector<float>& ref, const std::vector<float>& dec,
                                 int skipFrames) {
    constexpr int kLag = 120;
    const size_t start = static_cast<size_t>(skipFrames * kFrameSize);
    const size_t totalSamples = ref.size() / 2;
    double sigPow = 0.0, errPow = 0.0;
    for (size_t i = start; i + kLag < totalSamples; ++i) {
        for (int c = 0; c < 2; ++c) {
            double r = ref[i * 2 + c];
            double d = dec[(i + kLag) * 2 + c];
            sigPow += r * r;
            double e = r - d;
            errPow += e * e;
        }
    }
    return 10.0 * std::log10((sigPow + 1e-12) / (errPow + 1e-12));
}

static void testAcousticSnrAndStereoOracle() {
    // 1. 64 kbps 440/660 Hz stereo tone: lag-120 SNR >= 12 dB (typically ~24 dB)
    {
        TailOpusEncoder* enc = tailopus_create(kSampleRate, kChannels, 64000);
        CHECK(enc != nullptr);
        OpusOracle oracle;
        const int nFrames = 30;
        std::vector<float> ref(static_cast<size_t>(nFrames * kFrameInts));
        std::vector<float> dec(static_cast<size_t>(nFrames * kFrameInts));
        std::vector<int16_t> pcm16(kFrameInts);
        uint8_t out[480]{};
        for (int f = 0; f < nFrames; ++f) {
            for (int i = 0; i < kFrameSize; ++i) {
                double t = static_cast<double>(f * kFrameSize + i) / kSampleRate;
                int16_t l = static_cast<int16_t>(20000.0 * std::sin(2.0 * kPi * 440.0 * t));
                int16_t r = static_cast<int16_t>(20000.0 * std::sin(2.0 * kPi * 660.0 * t));
                pcm16[i * 2] = l;
                pcm16[i * 2 + 1] = r;
                ref[static_cast<size_t>(f * kFrameInts + i * 2)] = static_cast<float>(l) / 32768.0f;
                ref[static_cast<size_t>(f * kFrameInts + i * 2 + 1)] = static_cast<float>(r) / 32768.0f;
            }
            int n = tailopus_encode_i16(enc, pcm16.data(), kFrameSize, out, sizeof(out));
            CHECK(n == 161 && out[0] == kExpectedToc);
            oracle.verifyPacket(out, n, dec.data() + static_cast<size_t>(f * kFrameInts));
        }
        double snr = computeLag120SnrDb(ref, dec, 3);
        CHECK(snr >= 12.0);
        tailopus_destroy(enc);
    }

    // 2. 128 kbps sharp transient clicks: lag-120 SNR >= 18 dB
    {
        TailOpusEncoder* enc = tailopus_create(kSampleRate, kChannels, 128000);
        CHECK(enc != nullptr);
        OpusOracle oracle;
        const int nFrames = 30;
        std::vector<float> ref(static_cast<size_t>(nFrames * kFrameInts), 0.0f);
        std::vector<float> dec(static_cast<size_t>(nFrames * kFrameInts), 0.0f);
        std::vector<int16_t> pcm16(kFrameInts);
        uint8_t out[480]{};
        for (int f = 0; f < nFrames; ++f) {
            std::fill(pcm16.begin(), pcm16.end(), int16_t{0});
            if (f >= 3 && (f % 4) == 0) {
                for (int i = 400; i < 464; ++i) {
                    double env = std::exp(-0.08 * static_cast<double>(i - 400));
                    double s = 0.8 * env * std::sin(2.0 * kPi * 1500.0 * (i - 400) / kSampleRate);
                    int16_t v = static_cast<int16_t>(s * 32767.0);
                    pcm16[i * 2] = v;
                    pcm16[i * 2 + 1] = v;
                }
            }
            for (int i = 0; i < kFrameInts; ++i) {
                ref[static_cast<size_t>(f * kFrameInts + i)] = static_cast<float>(pcm16[i]) / 32768.0f;
            }
            int n = tailopus_encode_i16(enc, pcm16.data(), kFrameSize, out, sizeof(out));
            CHECK(n > 0 && n <= 321 && out[0] == kExpectedToc);
            oracle.verifyPacket(out, n, dec.data() + static_cast<size_t>(f * kFrameInts));
        }
        double snr = computeLag120SnrDb(ref, dec, 3);
        CHECK(snr >= 18.0);
        tailopus_destroy(enc);
    }

    // 3. 64 kbps stereo separation: L = 440 Hz tone, R = silence -> L/R separation >= 30 dB
    {
        TailOpusEncoder* enc = tailopus_create(kSampleRate, kChannels, 64000);
        CHECK(enc != nullptr);
        OpusOracle oracle;
        const int nFrames = 25;
        std::vector<int16_t> pcm16(kFrameInts, 0);
        uint8_t out[480]{};
        double powL = 0.0, powR = 0.0;
        for (int f = 0; f < nFrames; ++f) {
            for (int i = 0; i < kFrameSize; ++i) {
                double t = static_cast<double>(f * kFrameSize + i) / kSampleRate;
                pcm16[i * 2] = static_cast<int16_t>(20000.0 * std::sin(2.0 * kPi * 440.0 * t));
                pcm16[i * 2 + 1] = 0;
            }
            int n = tailopus_encode_i16(enc, pcm16.data(), kFrameSize, out, sizeof(out));
            CHECK(n == 161 && out[0] == kExpectedToc);
            float decFrame[kFrameInts];
            oracle.verifyPacket(out, n, decFrame);
            if (f >= 5) {
                for (int i = 0; i < kFrameSize; ++i) {
                    powL += static_cast<double>(decFrame[i * 2]) * decFrame[i * 2];
                    powR += static_cast<double>(decFrame[i * 2 + 1]) * decFrame[i * 2 + 1];
                }
            }
        }
        double sepDb = 10.0 * std::log10((powL + 1e-12) / (powR + 1e-12));
        CHECK(sepDb >= 30.0);
        tailopus_destroy(enc);
    }
}
#else
struct OpusOracle {
    void verifyPacket(const uint8_t*, int) {}
};
static void testAcousticSnrAndStereoOracle() {}
#endif

static void testCreateValidation() {
    // Invalid sample rates
    CHECK(tailopus_create(0, 2, 64000) == nullptr);
    CHECK(tailopus_create(-48000, 2, 64000) == nullptr);
    CHECK(tailopus_create(44100, 2, 64000) == nullptr);
    CHECK(tailopus_create(24000, 2, 64000) == nullptr);
    CHECK(tailopus_create(96000, 2, 64000) == nullptr);

    // Invalid channel counts
    CHECK(tailopus_create(48000, 0, 64000) == nullptr);
    CHECK(tailopus_create(48000, -1, 64000) == nullptr);
    CHECK(tailopus_create(48000, 1, 64000) == nullptr);
    CHECK(tailopus_create(48000, 3, 64000) == nullptr);
    CHECK(tailopus_create(48000, 6, 64000) == nullptr);

    // Valid creation + bitrate clamping
    const int bitrates[] = {-100, 0, 8000, 16000, 64000, 128000, 192000, 512000};
    for (int br : bitrates) {
        TailOpusEncoder* enc = tailopus_create(kSampleRate, kChannels, br);
        CHECK(enc != nullptr);
        tailopus_destroy(enc);
    }

    // Destroying nullptr must be safe
    tailopus_destroy(nullptr);
}

static void testNullAndInvalidArgs() {
    TailOpusEncoder* enc = tailopus_create(kSampleRate, kChannels, 64000);
    CHECK(enc != nullptr);

    std::vector<int16_t> pcm16(kFrameInts, 0);
    std::vector<float> pcmF(kFrameInts, 0.0f);
    uint8_t out[480]{};

    // Null pointers
    CHECK(tailopus_encode_i16(nullptr, pcm16.data(), kFrameSize, out, 480) < 0);
    CHECK(tailopus_encode_i16(enc, nullptr, kFrameSize, out, 480) < 0);
    CHECK(tailopus_encode_i16(enc, pcm16.data(), kFrameSize, nullptr, 480) < 0);

    CHECK(tailopus_encode_float(nullptr, pcmF.data(), kFrameSize, out, 480) < 0);
    CHECK(tailopus_encode_float(enc, nullptr, kFrameSize, out, 480) < 0);
    CHECK(tailopus_encode_float(enc, pcmF.data(), kFrameSize, nullptr, 480) < 0);

    // Invalid frame sizes
    const int badSizes[] = {-960, -1, 0, 1, 480, 959, 961, 1920};
    for (int fs : badSizes) {
        CHECK(tailopus_encode_i16(enc, pcm16.data(), fs, out, 480) < 0);
        CHECK(tailopus_encode_float(enc, pcmF.data(), fs, out, 480) < 0);
    }

    // Tiny output buffers (< 4 bytes must fail)
    for (int maxBytes = -1; maxBytes <= 3; ++maxBytes) {
        CHECK(tailopus_encode_i16(enc, pcm16.data(), kFrameSize, out, maxBytes) < 0);
        CHECK(tailopus_encode_float(enc, pcmF.data(), kFrameSize, out, maxBytes) < 0);
    }

    // Exact 4-byte output buffer with sentinel guard (silence -> 3 bytes, active -> 4 bytes)
    uint8_t tiny[8];
    std::memset(tiny, 0xA5, sizeof(tiny));
    int nSil = tailopus_encode_i16(enc, pcm16.data(), kFrameSize, tiny, 4);
    CHECK(nSil == 3);
    CHECK(tiny[0] == kExpectedToc);
    CHECK(tiny[4] == 0xA5 && tiny[5] == 0xA5 && tiny[6] == 0xA5 && tiny[7] == 0xA5);

    for (int i = 0; i < kFrameSize; ++i) {
        int16_t s = static_cast<int16_t>(16000.0 * std::sin(2.0 * kPi * 440.0 * i / kSampleRate));
        pcm16[i * 2] = s;
        pcm16[i * 2 + 1] = s;
    }
    std::memset(tiny, 0x5A, sizeof(tiny));
    int nAct = tailopus_encode_i16(enc, pcm16.data(), kFrameSize, tiny, 4);
    CHECK(nAct == 4);
    CHECK(tiny[0] == kExpectedToc);
    CHECK(tiny[4] == 0x5A && tiny[5] == 0x5A && tiny[6] == 0x5A && tiny[7] == 0x5A);

    tailopus_destroy(enc);
}

static void testSilenceFastPath() {
    TailOpusEncoder* enc = tailopus_create(kSampleRate, kChannels, 64000);
    CHECK(enc != nullptr);

    std::vector<int16_t> zeros(kFrameInts, 0);
    uint8_t out[480]{};

    for (int f = 0; f < 5; ++f) {
        int n = tailopus_encode_i16(enc, zeros.data(), kFrameSize, out, sizeof(out));
        CHECK(n == 3);
        CHECK(out[0] == kExpectedToc);
    }

    // Active frame followed by silence should return to 3-byte silence fast-path
    std::vector<int16_t> tone(kFrameInts);
    for (int i = 0; i < kFrameSize; ++i) {
        int16_t s = static_cast<int16_t>(12000.0 * std::sin(2.0 * kPi * 440.0 * i / kSampleRate));
        tone[i * 2] = s;
        tone[i * 2 + 1] = s;
    }
    int nActive = tailopus_encode_i16(enc, tone.data(), kFrameSize, out, sizeof(out));
    CHECK(nActive == 161);
    CHECK(out[0] == kExpectedToc);

    int nSil = 0;
    for (int f = 0; f < 5; ++f) {
        nSil = tailopus_encode_i16(enc, zeros.data(), kFrameSize, out, sizeof(out));
        CHECK(nSil > 0);
        CHECK(out[0] == kExpectedToc);
    }
    CHECK(nSil == 3);

    tailopus_destroy(enc);
}

static void testInt16Boundaries() {
    TailOpusEncoder* enc = tailopus_create(kSampleRate, kChannels, 64000);
    CHECK(enc != nullptr);

    std::vector<int16_t> pcm(kFrameInts);
    uint8_t out[480]{};

    // All INT16_MIN (-32768)
    std::fill(pcm.begin(), pcm.end(), std::numeric_limits<int16_t>::min());
    int n = tailopus_encode_i16(enc, pcm.data(), kFrameSize, out, sizeof(out));
    CHECK(n == 161 && out[0] == kExpectedToc);

    // All INT16_MAX (32767)
    std::fill(pcm.begin(), pcm.end(), std::numeric_limits<int16_t>::max());
    n = tailopus_encode_i16(enc, pcm.data(), kFrameSize, out, sizeof(out));
    CHECK(n == 161 && out[0] == kExpectedToc);

    // Alternating -32768 / 32767 (Nyquist full-scale)
    for (int i = 0; i < kFrameSize; ++i) {
        int16_t v = (i & 1) ? std::numeric_limits<int16_t>::max()
                            : std::numeric_limits<int16_t>::min();
        pcm[i * 2] = v;
        pcm[i * 2 + 1] = static_cast<int16_t>((i & 1) ? -32768 : 32767);
    }
    n = tailopus_encode_i16(enc, pcm.data(), kFrameSize, out, sizeof(out));
    CHECK(n == 161 && out[0] == kExpectedToc);

    // Opposite rails L=-32768, R=32767
    for (int i = 0; i < kFrameSize; ++i) {
        pcm[i * 2] = -32768;
        pcm[i * 2 + 1] = 32767;
    }
    n = tailopus_encode_i16(enc, pcm.data(), kFrameSize, out, sizeof(out));
    CHECK(n == 161 && out[0] == kExpectedToc);

    // Zero frame after rails
    std::fill(pcm.begin(), pcm.end(), int16_t{0});
    n = tailopus_encode_i16(enc, pcm.data(), kFrameSize, out, sizeof(out));
    CHECK(n > 0 && out[0] == kExpectedToc);

    // Non-finite and out-of-range float inputs must be sanitized cleanly
    std::vector<float> badFloat(kFrameInts, 0.0f);
    badFloat[0] = std::numeric_limits<float>::quiet_NaN();
    badFloat[1] = std::numeric_limits<float>::infinity();
    badFloat[2] = -std::numeric_limits<float>::infinity();
    badFloat[3] = 1e6f;
    badFloat[4] = -1e6f;
    n = tailopus_encode_float(enc, badFloat.data(), kFrameSize, out, sizeof(out));
    CHECK(n > 0 && n <= 161 && out[0] == kExpectedToc);

    tailopus_destroy(enc);
}

static void testStereoSine440Hz() {
    TailOpusEncoder* encI16 = tailopus_create(kSampleRate, kChannels, 64000);
    TailOpusEncoder* encFlt = tailopus_create(kSampleRate, kChannels, 64000);
    CHECK(encI16 != nullptr && encFlt != nullptr);

    std::vector<int16_t> pcm16(kFrameInts);
    std::vector<float> pcmF(kFrameInts);
    uint8_t outI16[480]{};
    uint8_t outFlt[480]{};

    for (int frame = 0; frame < 25; ++frame) {
        for (int i = 0; i < kFrameSize; ++i) {
            double t = static_cast<double>(frame * kFrameSize + i) / kSampleRate;
            int16_t l = static_cast<int16_t>(20000.0 * std::sin(2.0 * kPi * 440.0 * t));
            int16_t r = static_cast<int16_t>(20000.0 * std::sin(2.0 * kPi * 660.0 * t));
            pcm16[i * 2] = l;
            pcm16[i * 2 + 1] = r;
            pcmF[i * 2] = static_cast<float>(l) * (1.0f / 32768.0f);
            pcmF[i * 2 + 1] = static_cast<float>(r) * (1.0f / 32768.0f);
        }
        int n1 = tailopus_encode_i16(encI16, pcm16.data(), kFrameSize, outI16, sizeof(outI16));
        int n2 = tailopus_encode_float(encFlt, pcmF.data(), kFrameSize, outFlt, sizeof(outFlt));
        CHECK(n1 == 161);
        CHECK(n2 == 161);
        CHECK(outI16[0] == kExpectedToc);
        CHECK(std::memcmp(outI16, outFlt, static_cast<size_t>(n1)) == 0);
    }

    tailopus_destroy(encI16);
    tailopus_destroy(encFlt);
}

static void testSharpTransients() {
    TailOpusEncoder* enc = tailopus_create(kSampleRate, kChannels, 64000);
    CHECK(enc != nullptr);

    std::vector<int16_t> pcm(kFrameInts, 0);
    uint8_t out[480]{};

    // Lead-in silence
    CHECK(tailopus_encode_i16(enc, pcm.data(), kFrameSize, out, sizeof(out)) == 3);

    // 4 consecutive frames with sharp mid-frame attacks (triggers transient + consec_transient)
    for (int f = 0; f < 4; ++f) {
        std::fill(pcm.begin(), pcm.end(), int16_t{0});
        int attack = 400 + f * 40;
        for (int i = attack; i < attack + 32 && i < kFrameSize; ++i) {
            double env = std::exp(-0.15 * static_cast<double>(i - attack));
            int16_t v = static_cast<int16_t>(30000.0 * env * ((i & 1) ? 1.0 : -1.0));
            pcm[i * 2] = v;
            pcm[i * 2 + 1] = static_cast<int16_t>(v / 2);
        }
        int n = tailopus_encode_i16(enc, pcm.data(), kFrameSize, out, sizeof(out));
        CHECK(n == 161);
        CHECK(out[0] == kExpectedToc);
    }

    tailopus_destroy(enc);
}

static void testBitrateRange() {
    const int bitrates[] = {16000, 32000, 64000, 96000, 128000, 192000};
    std::vector<int16_t> pcm(kFrameInts);
    for (int i = 0; i < kFrameSize; ++i) {
        double t = static_cast<double>(i) / kSampleRate;
        pcm[i * 2] = static_cast<int16_t>(18000.0 * std::sin(2.0 * kPi * 440.0 * t));
        pcm[i * 2 + 1] = static_cast<int16_t>(18000.0 * std::cos(2.0 * kPi * 880.0 * t));
    }
    uint8_t out[600]{};
    for (int br : bitrates) {
        TailOpusEncoder* enc = tailopus_create(kSampleRate, kChannels, br);
        CHECK(enc != nullptr);
        int n = tailopus_encode_i16(enc, pcm.data(), kFrameSize, out, sizeof(out));
        CHECK(n == br / 400 + 1);
        CHECK(out[0] == kExpectedToc);
        tailopus_destroy(enc);
    }
}

static void testNyquistSquareWave() {
    TailOpusEncoder* enc = tailopus_create(kSampleRate, kChannels, 64000);
    CHECK(enc != nullptr);
    OpusOracle oracle;

    std::vector<int16_t> pcm(kFrameInts);
    for (int i = 0; i < kFrameSize; ++i) {
        int16_t v = (i & 1) ? -32768 : 32767;
        pcm[i * 2] = v;
        pcm[i * 2 + 1] = v;
    }

    uint8_t out[480]{};
    // Run 50 frames of continuous 24 kHz Nyquist full-scale square wave (pre-emphasis ~1.85x)
    for (int f = 0; f < 50; ++f) {
        int n = tailopus_encode_i16(enc, pcm.data(), kFrameSize, out, sizeof(out));
        CHECK(n == 161 && out[0] == kExpectedToc);
        oracle.verifyPacket(out, n);
    }
    tailopus_destroy(enc);
}

static void testBlockOscillation500() {
    TailOpusEncoder* enc = tailopus_create(kSampleRate, kChannels, 64000);
    CHECK(enc != nullptr);
    OpusOracle oracle;

    std::vector<int16_t> quietTone(kFrameInts);
    std::vector<int16_t> transient(kFrameInts, 0);
    for (int i = 0; i < kFrameSize; ++i) {
        int16_t s = static_cast<int16_t>(2000.0 * std::sin(2.0 * kPi * 440.0 * i / kSampleRate));
        quietTone[i * 2] = s;
        quietTone[i * 2 + 1] = s;
    }
    for (int i = 480; i < 512; ++i) {
        double env = std::exp(-0.2 * static_cast<double>(i - 480));
        int16_t v = static_cast<int16_t>(31000.0 * env * ((i & 1) ? 1.0 : -1.0));
        transient[i * 2] = v;
        transient[i * 2 + 1] = static_cast<int16_t>(-v);
    }

    uint8_t out[480]{};
    for (int f = 0; f < 500; ++f) {
        const auto& frame = (f & 1) ? transient : quietTone;
        int n = tailopus_encode_i16(enc, frame.data(), kFrameSize, out, sizeof(out));
        CHECK(n == 161 && out[0] == kExpectedToc);
        oracle.verifyPacket(out, n);
    }
    tailopus_destroy(enc);
}

static void testLongDurationStream30k() {
    TailOpusEncoder* enc = tailopus_create(kSampleRate, kChannels, 64000);
    CHECK(enc != nullptr);
    OpusOracle oracle;

    // Pre-build 4 distinct frame types (tone, stereo chord, sharp transient, silence)
    // and cycle through 30,000 frames (10 minutes at 20 ms/frame).
    std::vector<int16_t> fTone(kFrameInts);
    std::vector<int16_t> fChord(kFrameInts);
    std::vector<int16_t> fTrans(kFrameInts, 0);
    std::vector<int16_t> fSil(kFrameInts, 0);
    for (int i = 0; i < kFrameSize; ++i) {
        double t = static_cast<double>(i) / kSampleRate;
        fTone[i * 2] = static_cast<int16_t>(18000.0 * std::sin(2.0 * kPi * 440.0 * t));
        fTone[i * 2 + 1] = static_cast<int16_t>(18000.0 * std::sin(2.0 * kPi * 880.0 * t));
        fChord[i * 2] = static_cast<int16_t>(10000.0 * (std::sin(2.0 * kPi * 261.63 * t) +
                                                        std::sin(2.0 * kPi * 329.63 * t)));
        fChord[i * 2 + 1] = static_cast<int16_t>(10000.0 * (std::sin(2.0 * kPi * 392.00 * t) +
                                                            std::sin(2.0 * kPi * 523.25 * t)));
    }
    for (int i = 300; i < 332; ++i) {
        int16_t v = static_cast<int16_t>(30000.0 * std::exp(-0.18 * (i - 300)) * ((i & 1) ? 1.0 : -1.0));
        fTrans[i * 2] = v;
        fTrans[i * 2 + 1] = v;
    }

    uint8_t out[480]{};
    int silenceCount = 0;
    for (int f = 0; f < 30000; ++f) {
        int phase = (f / 25) % 4;
        const std::vector<int16_t>* src = &fTone;
        if (phase == 1) src = &fChord;
        else if (phase == 2) src = (f % 5 == 0) ? &fTrans : &fTone;
        else if (phase == 3) src = &fSil;

        int n = tailopus_encode_i16(enc, src->data(), kFrameSize, out, sizeof(out));
        CHECK(n > 0 && n <= 161 && out[0] == kExpectedToc);
        if (n == 3) ++silenceCount;
        // Verify every frame in oracle mode, and confirm final silence & active frames stay healthy
        oracle.verifyPacket(out, n);
    }
    // Confirm encoder still cleanly enters silence fast-path after 10 minutes
    CHECK(silenceCount > 5000);
    int tailTone = tailopus_encode_i16(enc, fTone.data(), kFrameSize, out, sizeof(out));
    CHECK(tailTone == 161 && out[0] == kExpectedToc);
    oracle.verifyPacket(out, tailTone);

    tailopus_destroy(enc);
}

static void testTightBitBudgetSweep() {
    std::vector<int16_t> pcm(kFrameInts);
    for (int i = 0; i < kFrameSize; ++i) {
        double t = static_cast<double>(i) / kSampleRate;
        // Rich broadband + transient content to stress range coder at tight budgets
        double s = 0.5 * std::sin(2.0 * kPi * 440.0 * t) +
                   0.3 * std::sin(2.0 * kPi * 2700.0 * t) +
                   0.2 * std::sin(2.0 * kPi * 9100.0 * t);
        if (i >= 400 && i < 424) s = (i & 1) ? 0.95 : -0.95;
        pcm[i * 2] = static_cast<int16_t>(s * 30000.0);
        pcm[i * 2 + 1] = static_cast<int16_t>(-s * 28000.0);
    }

    // 1. Bitrates 24000..32000 bps (step 2000)
    for (int br = 24000; br <= 32000; br += 2000) {
        TailOpusEncoder* enc = tailopus_create(kSampleRate, kChannels, br);
        CHECK(enc != nullptr);
        OpusOracle oracle;
        uint8_t out[480]{};
        for (int f = 0; f < 20; ++f) {
            int n = tailopus_encode_i16(enc, pcm.data(), kFrameSize, out, sizeof(out));
            CHECK(n == br / 400 + 1 && out[0] == kExpectedToc);
            oracle.verifyPacket(out, n);
        }
        tailopus_destroy(enc);
    }

    // 2. max_bytes sweep across 4..64 bytes with sentinel guard
    TailOpusEncoder* enc = tailopus_create(kSampleRate, kChannels, 64000);
    CHECK(enc != nullptr);
    OpusOracle oracle;
    uint8_t buf[80];
    for (int maxBytes = 4; maxBytes <= 64; ++maxBytes) {
        std::memset(buf, 0xCC, sizeof(buf));
        int n = tailopus_encode_i16(enc, pcm.data(), kFrameSize, buf, maxBytes);
        CHECK(n == maxBytes);
        CHECK(buf[0] == kExpectedToc);
        for (int g = maxBytes; g < static_cast<int>(sizeof(buf)); ++g) {
            CHECK(buf[g] == 0xCC);
        }
        oracle.verifyPacket(buf, n);
    }
    tailopus_destroy(enc);
}

int main() {
    testCreateValidation();
    testNullAndInvalidArgs();
    testSilenceFastPath();
    testInt16Boundaries();
    testStereoSine440Hz();
    testSharpTransients();
    testBitrateRange();
    testNyquistSquareWave();
    testBlockOscillation500();
    testLongDurationStream30k();
    testTightBitBudgetSweep();
    testAcousticSnrAndStereoOracle();
    std::printf("test_tailopus: all %d checks passed.\n", g_checks);
    return 0;
}
