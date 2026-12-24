// Standalone unit tests for shared/MiniQr.{h,c}.
// Build & run:
//   clang -std=c11 -O2 -fsanitize=address,undefined -Wall -Wextra -Werror -c shared/MiniQr.c -o /tmp/miniqr.o
//   clang++ -std=c++20 -O2 -fsanitize=address,undefined -Wall -Wextra -Werror windows/tests/test_miniqr.cpp /tmp/miniqr.o -o /tmp/test_miniqr
//   /tmp/test_miniqr

#include "../../shared/MiniQr.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>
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

static void verifyMatrixInvariants(const uint8_t qr[MINIQR_BUF_LEN], int expectedSize) {
    int sz = miniqr_getSize(qr);
    CHECK(sz == expectedSize);
    CHECK(sz >= 21 && sz <= MINIQR_MAX_SIZE && (sz - 17) % 4 == 0);

    // Three 7x7 finder patterns
    const int fx[3] = {0, sz - 7, 0};
    const int fy[3] = {0, 0, sz - 7};
    for (int f = 0; f < 3; ++f) {
        for (int dy = 0; dy < 7; ++dy) {
            for (int dx = 0; dx < 7; ++dx) {
                bool outer = (dx == 0 || dx == 6 || dy == 0 || dy == 6);
                bool inner = (dx >= 2 && dx <= 4 && dy >= 2 && dy <= 4);
                CHECK(miniqr_getModule(qr, fx[f] + dx, fy[f] + dy) == (outer || inner));
            }
        }
    }

    // Timing patterns (row 6 and col 6 between separators)
    for (int i = 8; i < sz - 8; ++i) {
        bool expected = (i & 1) == 0;
        CHECK(miniqr_getModule(qr, i, 6) == expected);
        CHECK(miniqr_getModule(qr, 6, i) == expected);
    }

    // Fixed dark module at (8, sz - 8)
    CHECK(miniqr_getModule(qr, 8, sz - 8));

    // Out-of-bounds queries must return false
    CHECK(!miniqr_getModule(qr, -1, 0));
    CHECK(!miniqr_getModule(qr, 0, -1));
    CHECK(!miniqr_getModule(qr, sz, 0));
    CHECK(!miniqr_getModule(qr, 0, sz));
    CHECK(!miniqr_getModule(qr, 1000, 1000));
}

static void verifyGoldenMatrix(const char *payload, int expectedSize, const char *const *rows) {
    uint8_t qr[MINIQR_BUF_LEN]{};
    CHECK(miniqr_encode(reinterpret_cast<const uint8_t *>(payload), std::strlen(payload), qr));
    verifyMatrixInvariants(qr, expectedSize);
    for (int y = 0; y < expectedSize; ++y) {
        for (int x = 0; x < expectedSize; ++x) {
            bool want = (rows[y][x] == '#');
            CHECK(miniqr_getModule(qr, x, y) == want);
        }
    }
}

static void testGoldenMatrices() {
    // Golden matrices verified bit-exact against nayuki/QR-Code-generator v1.8.0 (Byte mode, ECC-L + boostEcl).
    static const char *const kEmptyV1[21] = {
        "#######...##..#######",
        "#.....#..###..#.....#",
        "#.###.#.##..#.#.###.#",
        "#.###.#.###...#.###.#",
        "#.###.#..##...#.###.#",
        "#.....#...#.#.#.....#",
        "#######.#.#.#.#######",
        "..........#..........",
        "...##.##.#.##....##..",
        "##..#....##.###.#.#.#",
        "....#.#.#.##....#.##.",
        "###.......##.##..##.#",
        "#...#.##.#..#.#...#..",
        "........#.#..#.#.#.##",
        "#######.##.....##..#.",
        "#.....#.....#..###..#",
        "#.###.#.###.####.##.#",
        "#.###.#.#...###.###..",
        "#.###.#..#..#.....###",
        "#.....#......#..#.###",
        "#######....#.#...##..",
    };
    verifyGoldenMatrix("", 21, kEmptyV1);

    static const char *const kMagicDnsV3[29] = {
        "#######...##..#....#..#######",
        "#.....#...#...##.##.#.#.....#",
        "#.###.#.#..##..##.#...#.###.#",
        "#.###.#.#..###.###....#.###.#",
        "#.###.#.#.....#...###.#.###.#",
        "#.....#.#.####.####.#.#.....#",
        "#######.#.#.#.#.#.#.#.#######",
        "........#####.#.#.#..........",
        "#.#####...###..####.#.#####..",
        "..####.#.#...#.....#..###...#",
        "##..#.#..#.#.###.##....#.....",
        "..###.....#.##......##...#.#.",
        "#..#######.#..#.##.#.....##..",
        ".#.#.#.#.##.#.....#######...#",
        "#.#.#.#.#......#.##.#.##.##..",
        "###..#.#......###.....#.#..#.",
        "#...#.##.####..#####...#.##..",
        "#..#.#.#...#.##.#####.###.#.#",
        "#.#..##.#.#..#####..##.##.#..",
        "#.##...#.#####.##.#..#.##..#.",
        "#..####.#..#..##.#..#####.###",
        "........##......#...#...#####",
        "#######..#.##..#...##.#.###..",
        "#.....#.#..##.#.#.###...#..##",
        "#.###.#.#...#....#..#####.#..",
        "#.###.#.#.###.#.#....#...####",
        "#.###.#.#..##.##.###.#######.",
        "#.....#..##.#...#..##.#.##.#.",
        "#######.#.###....###.####.#..",
    };
    verifyGoldenMatrix("https://desktop.tail1a2b3c.ts.net:7443", 29, kMagicDnsV3);

    static const char *const kDirectIpv4V4[33] = {
        "#######..#......#.###..#..#######",
        "#.....#.##.###.####.#.#.#.#.....#",
        "#.###.#..###...#..#..##...#.###.#",
        "#.###.#.##.#.###.#....#...#.###.#",
        "#.###.#...#.#...#.###..#..#.###.#",
        "#.....#.#.#..#.####.#.....#.....#",
        "#######.#.#.#.#.#.#.#.#.#.#######",
        "............#.##.....###.........",
        "#####.#####.###.##.##.##.#.#.#.#.",
        "....##.#.#........##.#.#####...##",
        "###.#.####.##.##.....##....##....",
        "...#....####...#..#..###.#..#.#..",
        ".#.#..#..#.#.##.##.##.###..##....",
        "##.###..#.#.#.....##...##.##.#.##",
        "##.#.##.##....###...#.#.####.#.#.",
        "..#.##.##.#.#.#.#..###....###.#..",
        "..#..##...#.######..#.......#..#.",
        "####......#.......##..######.#.##",
        "..#.#####.######.#...##.##.###.#.",
        "#.#.#...#..#....#.#####.......#..",
        "..#..##.#.##...####.#.......##.#.",
        "#..###.#.#..##.....#.#######..###",
        "#.#...#.#.#..####.#.##..#....###.",
        "#......###..##.##.#.##....##..#..",
        "#.#..##.#...#.#####.#...######..#",
        "........##.........#.####...#...#",
        "#######.##.##..#..#..#.##.#.####.",
        "#.....#..#.#..###...###.#...#.#..",
        "#.###.#.#.##...####.#...######...",
        "#.###.#.###.###....#.###....#.#..",
        "#.###.#.###..######.#..#####...#.",
        "#.....#.###.##....##.#.#..###.#..",
        "#######.##..#.#####.#...#.#.#..#.",
    };
    verifyGoldenMatrix("http://192.168.1.42:7444/?token=0123456789abcdef0123456789abcdef", 33, kDirectIpv4V4);
}

static void testVersionCapacityBoundaries() {
    // Byte-mode ECC-L max capacities for QR Versions 1..10:
    // V1:17, V2:32, V3:53, V4:78, V5:106, V6:134, V7:154, V8:192, V9:230, V10:271
    struct Cap {
        int version;
        size_t maxBytes;
    };
    static const Cap kCaps[10] = {
        {1, 17},  {2, 32},  {3, 53},  {4, 78},  {5, 106},
        {6, 134}, {7, 154}, {8, 192}, {9, 230}, {10, 271},
    };

    uint8_t payload[MINIQR_MAX_DATA_LEN + 1];
    for (size_t i = 0; i < sizeof(payload); ++i) {
        payload[i] = static_cast<uint8_t>('a' + (i % 26));
    }

    uint8_t qr[MINIQR_BUF_LEN]{};
    for (int idx = 0; idx < 10; ++idx) {
        const int expectedSize = kCaps[idx].version * 4 + 17;
        CHECK(miniqr_encode(payload, kCaps[idx].maxBytes, qr));
        verifyMatrixInvariants(qr, expectedSize);

        if (idx + 1 < 10) {
            const int nextSize = kCaps[idx + 1].version * 4 + 17;
            CHECK(miniqr_encode(payload, kCaps[idx].maxBytes + 1, qr));
            verifyMatrixInvariants(qr, nextSize);
        }
    }
}

static void testTailRemoteUrlsAndUtf8() {
    const std::vector<std::string> urls = {
        "https://desktop.tail1a2b3c.ts.net:7443",
        "http://192.168.100.254:7444/?token=0123456789abcdef0123456789abcdef",
        "http://[fd7a:115c:a1e0:ab12:4843:cd96:6258:b249]:7444/?token=0123456789abcdef0123456789abcdef012",
        "https://t\xC3\xA4il-\xE4\xB8\xAD\xE6\x96\x87-\xF0\x9F\x9A\x80.ts.net:7443/?k=1",
    };
    for (const auto &u : urls) {
        uint8_t qr[MINIQR_BUF_LEN]{};
        CHECK(miniqr_encode(reinterpret_cast<const uint8_t *>(u.data()), u.size(), qr));
        int sz = miniqr_getSize(qr);
        CHECK(sz >= 21 && sz <= MINIQR_MAX_SIZE);
        verifyMatrixInvariants(qr, sz);
    }
}

static void testOverflowAndErrorHandling() {
    uint8_t payload[512];
    std::memset(payload, 'x', sizeof(payload));
    uint8_t qr[MINIQR_BUF_LEN];

    // Lengths > 271 must fail cleanly and zero qr[0]
    for (size_t len : {size_t{272}, size_t{273}, size_t{300}, size_t{512}}) {
        std::memset(qr, 0xAA, sizeof(qr));
        CHECK(!miniqr_encode(payload, len, qr));
        CHECK(miniqr_getSize(qr) == 0);
        CHECK(!miniqr_getModule(qr, 0, 0));
    }

    // size_t wraparound edge cases
    CHECK(!miniqr_encode(payload, std::numeric_limits<size_t>::max(), qr));
    CHECK(!miniqr_encode(payload, std::numeric_limits<size_t>::max() / 8 + 1, qr));
    CHECK(miniqr_getSize(qr) == 0);

    // Null pointer handling
    CHECK(!miniqr_encode(nullptr, 1, qr));
    CHECK(!miniqr_encode(payload, 10, nullptr));
    CHECK(!miniqr_encode(nullptr, 0, nullptr));
    CHECK(miniqr_encode(nullptr, 0, qr));
    CHECK(miniqr_getSize(qr) == 21);

    CHECK(miniqr_getSize(nullptr) == 0);
    CHECK(!miniqr_getModule(nullptr, 0, 0));

    // Corrupted buffer size header must be rejected safely
    std::memset(qr, 0, sizeof(qr));
    qr[0] = 20;
    CHECK(miniqr_getSize(qr) == 0);
    CHECK(!miniqr_getModule(qr, 0, 0));
    qr[0] = 255;
    CHECK(miniqr_getSize(qr) == 0);
    CHECK(!miniqr_getModule(qr, 0, 0));
}

static void testAlphanumericMode() {
    uint8_t qr[MINIQR_BUF_LEN]{};

    // Short LAN QR URLs must fit in Version 2 (25x25).
    const char *lanUrl = "HTTP://192.168.100.100:7444/T/A3K9M7";
    CHECK(miniqr_encode(reinterpret_cast<const uint8_t *>(lanUrl), std::strlen(lanUrl), qr));
    verifyMatrixInvariants(qr, 25);

    const char *lanMaxPort = "HTTP://192.168.100.100:65535/T/0Z9A8B";
    CHECK(miniqr_encode(reinterpret_cast<const uint8_t *>(lanMaxPort), std::strlen(lanMaxPort), qr));
    verifyMatrixInvariants(qr, 25);

    // Full 45-char ISO/IEC 18004 Alphanumeric table fits in Version 2 (cap 47).
    const char *allAlnum = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ $%*+-./:";
    CHECK(std::strlen(allAlnum) == 45);
    CHECK(miniqr_encode(reinterpret_cast<const uint8_t *>(allAlnum), 45, qr));
    verifyMatrixInvariants(qr, 25);

    // Alphanumeric ECC-L max capacities for Versions 1..10:
    // V1:25, V2:47, V3:77, V4:114, V5:154, V6:195, V7:224, V8:279, V9:335, V10:395
    static const struct { int version; size_t maxChars; } kAlnumCaps[10] = {
        {1, 25},  {2, 47},  {3, 77},  {4, 114}, {5, 154},
        {6, 195}, {7, 224}, {8, 279}, {9, 335}, {10, 395},
    };
    uint8_t alnumBuf[MINIQR_MAX_ALNUM_LEN + 2];
    for (size_t i = 0; i < sizeof(alnumBuf); ++i) {
        alnumBuf[i] = static_cast<uint8_t>(allAlnum[i % 45]);
    }
    for (int idx = 0; idx < 10; ++idx) {
        const int expectedSize = kAlnumCaps[idx].version * 4 + 17;
        CHECK(miniqr_encode(alnumBuf, kAlnumCaps[idx].maxChars, qr));
        verifyMatrixInvariants(qr, expectedSize);
        if (idx + 1 < 10) {
            const int nextSize = kAlnumCaps[idx + 1].version * 4 + 17;
            CHECK(miniqr_encode(alnumBuf, kAlnumCaps[idx].maxChars + 1, qr));
            verifyMatrixInvariants(qr, nextSize);
        }
    }

    // Exceeding V10 Alphanumeric capacity (395) must fail cleanly.
    std::memset(qr, 0xAA, sizeof(qr));
    CHECK(!miniqr_encode(alnumBuf, MINIQR_MAX_ALNUM_LEN + 1, qr));
    CHECK(miniqr_getSize(qr) == 0);
}

int main() {
    static_assert(MINIQR_BUF_LEN == 408, "V10 packed QR buffer must be 408 bytes");
    testGoldenMatrices();
    testVersionCapacityBoundaries();
    testAlphanumericMode();
    testTailRemoteUrlsAndUtf8();
    testOverflowAndErrorHandling();
    std::printf("PASS test_miniqr (%d checks)\n", g_checks);
    return 0;
}
