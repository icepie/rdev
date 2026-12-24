// Standalone unit tests for windows/installer/LzmaBcj.{h,c}.
// Build & run:
//   clang -std=c11 -O2 -fsanitize=address,undefined -Wall -Wextra -Werror -c windows/installer/LzmaBcj.c -o /tmp/lzmabcj.o
//   clang++ -std=c++20 -O2 -fsanitize=address,undefined -Wall -Wextra -Werror windows/tests/test_lzma_bcj.cpp /tmp/lzmabcj.o -o /tmp/test_lzma_bcj
//   /tmp/test_lzma_bcj

#include "../installer/LzmaBcj.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

static int g_checks = 0;

#define CHECK(cond)                                                              \
    do {                                                                         \
        ++g_checks;                                                              \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::exit(1);                                                        \
        }                                                                        \
    } while (0)

static inline bool testMsByte(uint8_t b) {
    return (((uint32_t)b + 1u) & 0xFEu) == 0u;
}

static uint32_t readU32LE(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void writeU32LE(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

// Reference LZMA x86/x64 BCJ forward transform (matches lzma.FILTER_X86).
static void bcjX86Encode(std::vector<uint8_t> &data) {
    static const uint8_t kMaskToAllowedStatus[8] = {1, 1, 1, 0, 1, 0, 0, 0};
    static const uint8_t kMaskToBitNumber[8] = {0, 1, 2, 2, 3, 3, 3, 3};
    const size_t size = data.size();
    if (size < 5u) return;

    uint32_t mask = 0u;
    size_t pos = 0u;
    size_t prevPos = static_cast<size_t>(-5);
    const size_t limit = size - 4u;

    while (pos < limit) {
        if ((data[pos] & 0xFEu) != 0xE8u) {
            pos++;
            continue;
        }
        const size_t prevDelta = pos - prevPos;
        if (prevDelta > 3u) {
            mask = 0u;
        } else {
            mask = (mask << (prevDelta - 1u)) & 7u;
            if (mask != 0u) {
                if (!kMaskToAllowedStatus[mask] ||
                    testMsByte(data[pos + 4u - kMaskToBitNumber[mask]])) {
                    prevPos = pos;
                    mask = ((mask << 1) | 1u) & 7u;
                    pos++;
                    continue;
                }
            }
        }
        prevPos = pos;
        if (testMsByte(data[pos + 4u])) {
            uint32_t src = readU32LE(&data[pos + 1u]);
            uint32_t dest = 0u;
            for (;;) {
                dest = src + static_cast<uint32_t>(pos + 5u);
                if (mask == 0u) break;
                const uint32_t idx = kMaskToBitNumber[mask];
                const uint8_t b = static_cast<uint8_t>(dest >> (24u - idx * 8u));
                if (!testMsByte(b)) break;
                src = dest ^ ((1u << (32u - idx * 8u)) - 1u);
            }
            data[pos + 1u] = static_cast<uint8_t>(dest);
            data[pos + 2u] = static_cast<uint8_t>(dest >> 8);
            data[pos + 3u] = static_cast<uint8_t>(dest >> 16);
            data[pos + 4u] = static_cast<uint8_t>(~(((dest >> 24) & 1u) - 1u));
            pos += 5u;
        } else {
            mask = ((mask << 1) | 1u) & 7u;
            pos++;
        }
    }
}

static void assertRoundTrip(const std::vector<uint8_t> &orig, bool expectModified = false) {
    std::vector<uint8_t> buf = orig;
    bcjX86Encode(buf);
    if (expectModified) {
        CHECK(buf != orig);
    }
    TrBcjX86Decode(buf.empty() ? nullptr : buf.data(), buf.size());
    CHECK(buf == orig);
}

static void testBoundaryOffsets() {
    for (size_t sz : {size_t(0), size_t(1), size_t(4), size_t(5), size_t(6), size_t(7), size_t(8), size_t(9), size_t(10), size_t(16)}) {
        std::vector<uint8_t> buf(sz, 0x90);
        assertRoundTrip(buf);
    }

    // E8/E9 at exact last convertible offset (size - 5) and non-convertible tail offsets (size - 4..size - 1).
    for (uint8_t op : {uint8_t(0xE8), uint8_t(0xE9)}) {
        for (size_t tail = 1; tail <= 5; ++tail) {
            std::vector<uint8_t> buf(32, 0x90);
            const size_t pos = buf.size() - tail;
            buf[pos] = op;
            if (pos + 4 < buf.size()) {
                writeU32LE(&buf[pos + 1], 0x00001234u);
            }
            assertRoundTrip(buf, tail == 5);
        }
    }
}

static void testHighByteAndMaskRules() {
    // High byte 0x00 and 0xFF convert; 0x01 and 0xFE do not convert.
    for (uint8_t msb : {uint8_t(0x00), uint8_t(0xFF), uint8_t(0x01), uint8_t(0xFE), uint8_t(0x7F), uint8_t(0x80)}) {
        std::vector<uint8_t> buf(16, 0xCC);
        buf[2] = 0xE8;
        buf[3] = 0x10;
        buf[4] = 0x20;
        buf[5] = 0x30;
        buf[6] = msb;
        const bool shouldConvert = (msb == 0x00 || msb == 0xFF);
        assertRoundTrip(buf, shouldConvert);
    }

    // Consecutive E8/E9 patterns within 1..4 bytes exercising prevMask states.
    const std::vector<std::vector<uint8_t>> tricky = {
        {0xE8, 0xE8, 0x00, 0x00, 0x00, 0x00, 0xE9, 0xFF, 0xFF, 0xFF, 0xFF, 0x90},
        {0xE8, 0x01, 0xE8, 0x02, 0xE9, 0x00, 0x00, 0x00, 0x00, 0xE8, 0xFE, 0xFF, 0xFF, 0xFF},
        {0xE9, 0x00, 0xE8, 0xFF, 0x00, 0x00, 0x00, 0x00, 0xE8, 0x00, 0x00, 0x00, 0xFF},
        {0xE8, 0xE9, 0xE8, 0xE9, 0x00, 0xFF, 0x00, 0xFF, 0x00, 0xFF, 0xE8, 0x00, 0x00, 0x00, 0x00},
        {0xE8, 0x12, 0x34, 0x56, 0x78, 0xE8, 0x00, 0x00, 0x00, 0x00, 0xE9, 0xFB, 0xFF, 0xFF, 0xFF},
    };
    for (const auto &pat : tricky) {
        assertRoundTrip(pat);
    }
}

static std::vector<uint8_t> buildSyntheticX64Pe(size_t totalSize) {
    std::vector<uint8_t> pe(totalSize, 0x00);
    // Minimal DOS + PE32+ header
    pe[0] = 'M';
    pe[1] = 'Z';
    writeU32LE(&pe[0x3C], 0x80u);
    pe[0x80] = 'P';
    pe[0x81] = 'E';
    pe[0x84] = 0x64; // IMAGE_FILE_MACHINE_AMD64
    pe[0x85] = 0x86;
    pe[0x98] = 0x0B; // PE32+ magic 0x20B
    pe[0x99] = 0x02;

    // Populate .text with realistic x64 prologues + repeated CALL/JMP to common helper targets.
    const uint32_t targets[] = {0x1000u, 0x1400u, 0x1A80u, 0x2200u, 0x3800u, 0x5000u, 0x8400u, 0xC000u};
    uint32_t rng = 0x13579BDFu;
    size_t pos = 0x400u;
    while (pos + 24u < totalSize) {
        rng = rng * 1664525u + 1013904223u;
        pe[pos + 0] = 0x48;
        pe[pos + 1] = 0x83;
        pe[pos + 2] = 0xEC;
        pe[pos + 3] = 0x28;
        const uint8_t op = (rng & 3u) == 0u ? 0xE9u : 0xE8u;
        const uint32_t target = targets[(rng >> 8) & 7u];
        const uint32_t rel = target - static_cast<uint32_t>(pos + 9u);
        pe[pos + 4] = op;
        writeU32LE(&pe[pos + 5], rel);
        pe[pos + 9] = 0x48;
        pe[pos + 10] = 0x83;
        pe[pos + 11] = 0xC4;
        pe[pos + 12] = 0x28;
        pe[pos + 13] = 0xC3;
        pos += 14u + ((rng >> 16) & 7u);
    }
    return pe;
}

static void testSyntheticPeAndFuzz() {
    auto pe = buildSyntheticX64Pe(256u * 1024u);
    assertRoundTrip(pe, true);

    // High-density E8/E9/00/FF fuzz buffer
    uint32_t rng = 0xDEADBEEFu;
    std::vector<uint8_t> fuzz(65536u);
    for (size_t i = 0; i < fuzz.size(); ++i) {
        rng = rng * 1664525u + 1013904223u;
        const uint32_t sel = (rng >> 24) & 7u;
        if (sel == 0u) fuzz[i] = 0xE8u;
        else if (sel == 1u) fuzz[i] = 0xE9u;
        else if (sel == 2u) fuzz[i] = 0x00u;
        else if (sel == 3u) fuzz[i] = 0xFFu;
        else fuzz[i] = static_cast<uint8_t>(rng >> 16);
    }
    assertRoundTrip(fuzz, true);
}

static void testHeaderValidation() {
    TrLzmaHeader hdr{};
    std::vector<uint8_t> bad(TR_LZMA_HEADER_SIZE + 5u, 0u);
    CHECK(!TrLzmaParseHeader(bad.data(), bad.size(), &hdr)); // bad magic

    bad[0] = 'T'; bad[1] = 'R'; bad[2] = 'L'; bad[3] = '1';
    bad[4] = 225u; // invalid prop (>= 225)
    CHECK(!TrLzmaParseHeader(bad.data(), bad.size(), &hdr));

    bad[4] = 93u; // lc=3, lp=0, pb=2
    writeU32LE(&bad[5], 1024u); // dictSize < 4096
    writeU32LE(&bad[9], 16u);
    CHECK(!TrLzmaParseHeader(bad.data(), bad.size(), &hdr));

    writeU32LE(&bad[5], 65536u);
    writeU32LE(&bad[9], 0u); // uncompressedSize == 0
    CHECK(!TrLzmaParseHeader(bad.data(), bad.size(), &hdr));

    writeU32LE(&bad[9], 64u);
    CHECK(TrLzmaParseHeader(bad.data(), bad.size(), &hdr));
    CHECK(hdr.lc == 3u && hdr.lp == 0u && hdr.pb == 2u);
    CHECK(hdr.dictSize == 65536u && hdr.uncompressedSize == 64u);
}

static std::vector<uint8_t> readFile(const char *path) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    CHECK(in.good());
    const std::streamsize sz = in.tellg();
    CHECK(sz >= 0);
    std::vector<uint8_t> out(static_cast<size_t>(sz));
    in.seekg(0, std::ios::beg);
    if (sz > 0) CHECK(static_cast<bool>(in.read(reinterpret_cast<char *>(out.data()), sz)));
    return out;
}

static void verifyTrl1File(const char *trl1Path, const char *rawPath) {
    const auto trl1 = readFile(trl1Path);
    const auto raw = readFile(rawPath);

    TrLzmaHeader hdr{};
    CHECK(TrLzmaParseHeader(trl1.data(), trl1.size(), &hdr) == 1);
    CHECK(hdr.uncompressedSize == raw.size());

    std::vector<uint8_t> out(static_cast<size_t>(hdr.uncompressedSize));
    std::vector<uint16_t> probs((hdr.probsBytes + 1u) / sizeof(uint16_t));
    CHECK(TrLzmaBcjDecode(trl1.data(), trl1.size(), out.data(), out.size(),
                          probs.data(), probs.size() * sizeof(uint16_t)) == 1);
    CHECK(out == raw);
}

int main(int argc, char **argv) {
    testBoundaryOffsets();
    testHighByteAndMaskRules();
    testSyntheticPeAndFuzz();
    testHeaderValidation();

    if (argc == 4 && std::strcmp(argv[1], "--verify-trl1") == 0) {
        verifyTrl1File(argv[2], argv[3]);
    }

    std::printf("PASS: test_lzma_bcj (%d checks)\n", g_checks);
    return 0;
}
