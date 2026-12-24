#include "MiniQr.h"

#include <stdlib.h>
#include <string.h>

#define NUM_ECL 4

static const uint8_t ECC_PER_BLOCK[NUM_ECL][MINIQR_VERSION_MAX] = {
    { 7, 10, 15, 20, 26, 18, 20, 24, 30, 18}, /* L */
    {10, 16, 26, 18, 24, 16, 18, 22, 22, 26}, /* M */
    {13, 22, 18, 26, 18, 24, 18, 22, 20, 24}, /* Q */
    {17, 28, 22, 16, 22, 28, 26, 26, 24, 28}, /* H */
};

static const uint8_t NUM_BLOCKS[NUM_ECL][MINIQR_VERSION_MAX] = {
    {1, 1, 1, 1, 1, 2, 2, 2, 2, 4}, /* L */
    {1, 1, 1, 2, 2, 4, 4, 4, 5, 5}, /* M */
    {1, 1, 2, 2, 4, 4, 6, 6, 8, 8}, /* Q */
    {1, 1, 2, 4, 4, 4, 5, 6, 8, 8}, /* H */
};

static const uint8_t ECL_FORMAT_BITS[NUM_ECL] = {1, 0, 3, 2};

static int rawCodewords(int ver) {
    int bits = (16 * ver + 128) * ver + 64;
    if (ver >= 2) {
        int na = ver / 7 + 2;
        bits -= (25 * na - 10) * na - 55;
        if (ver >= 7) bits -= 36;
    }
    return bits >> 3;
}

static uint8_t gfMul(uint8_t x, uint8_t y) {
    uint8_t z = 0;
    for (int i = 7; i >= 0; i--) {
        z = (uint8_t)((z << 1) ^ ((z >> 7) * 0x1D));
        z ^= (uint8_t)(((y >> i) & 1) * x);
    }
    return z;
}

static void rsDivisor(int deg, uint8_t *gen) {
    memset(gen, 0, (size_t)deg);
    gen[deg - 1] = 1;
    uint8_t root = 1;
    for (int i = 0; i < deg; i++) {
        for (int j = 0; j < deg; j++) {
            gen[j] = gfMul(gen[j], root);
            if (j + 1 < deg) gen[j] ^= gen[j + 1];
        }
        root = gfMul(root, 0x02);
    }
}

static void rsRemainder(const uint8_t *data, int dataLen, const uint8_t *gen, int deg, uint8_t *rem) {
    memset(rem, 0, (size_t)deg);
    for (int i = 0; i < dataLen; i++) {
        uint8_t factor = data[i] ^ rem[0];
        memmove(rem, rem + 1, (size_t)(deg - 1));
        rem[deg - 1] = 0;
        for (int j = 0; j < deg; j++)
            rem[j] ^= gfMul(gen[j], factor);
    }
}

static void setFunc(uint8_t *grid, uint8_t *isFunc, int size, int x, int y, bool dark) {
    int idx = y * size + x;
    grid[idx] = (uint8_t)dark;
    isFunc[idx] = 1;
}

static void drawFormat(uint8_t *grid, uint8_t *isFunc, int size, int eclFmt, int mask) {
    int data = (eclFmt << 3) | mask;
    int rem = data;
    for (int i = 0; i < 10; i++)
        rem = (rem << 1) ^ ((rem >> 9) * 0x537);
    int bits = ((data << 10) | rem) ^ 0x5412;

    for (int i = 0; i <= 5; i++) setFunc(grid, isFunc, size, 8, i, ((bits >> i) & 1) != 0);
    setFunc(grid, isFunc, size, 8, 7, ((bits >> 6) & 1) != 0);
    setFunc(grid, isFunc, size, 8, 8, ((bits >> 7) & 1) != 0);
    setFunc(grid, isFunc, size, 7, 8, ((bits >> 8) & 1) != 0);
    for (int i = 9; i < 15; i++) setFunc(grid, isFunc, size, 14 - i, 8, ((bits >> i) & 1) != 0);

    for (int i = 0; i < 8; i++) setFunc(grid, isFunc, size, size - 1 - i, 8, ((bits >> i) & 1) != 0);
    for (int i = 8; i < 15; i++) setFunc(grid, isFunc, size, 8, size - 15 + i, ((bits >> i) & 1) != 0);
    setFunc(grid, isFunc, size, 8, size - 8, true);
}

static bool maskBit(int mask, int x, int y) {
    switch (mask) {
        case 0: return ((x + y) & 1) == 0;
        case 1: return (y & 1) == 0;
        case 2: return (x % 3) == 0;
        case 3: return ((x + y) % 3) == 0;
        case 4: return (((x / 3) + (y / 2)) & 1) == 0;
        case 5: return ((x * y) % 2 + (x * y) % 3) == 0;
        case 6: return (((x * y) % 2 + (x * y) % 3) & 1) == 0;
        default: return (((x + y) % 2 + (x * y) % 3) & 1) == 0;
    }
}

static void toggleMask(uint8_t *grid, const uint8_t *isFunc, int size, int mask) {
    for (int y = 0; y < size; y++) {
        for (int x = 0; x < size; x++) {
            int idx = y * size + x;
            if (!isFunc[idx] && maskBit(mask, x, y))
                grid[idx] ^= 1;
        }
    }
}

static void addRunHistory(int len, int hist[7], int size) {
    if (hist[0] == 0) len += size;
    memmove(&hist[1], &hist[0], 6 * sizeof(int));
    hist[0] = len;
}

static int countFinderPattern(const int h[7]) {
    int n = h[1];
    if (n <= 0) return 0;
    bool core = (h[2] == n && h[3] == 3 * n && h[4] == n && h[5] == n);
    if (!core) return 0;
    return (h[0] >= 4 * n && h[6] >= n) + (h[6] >= 4 * n && h[0] >= n);
}

static int terminateRun(bool color, int runLen, int hist[7], int size) {
    if (color) {
        addRunHistory(runLen, hist, size);
        runLen = 0;
    }
    runLen += size;
    addRunHistory(runLen, hist, size);
    return countFinderPattern(hist);
}

static int penaltyScore(const uint8_t *grid, int size) {
    int score = 0;
    int dark = 0;

    /* N1 + N3 (rows and cols) */
    for (int pass = 0; pass < 2; pass++) {
        for (int a = 0; a < size; a++) {
            int hist[7] = {0};
            bool runColor = false;
            int runLen = 0;
            for (int b = 0; b < size; b++) {
                bool c = (pass == 0) ? (grid[a * size + b] != 0) : (grid[b * size + a] != 0);
                if (pass == 0 && c) dark++;
                if (c == runColor) {
                    runLen++;
                    if (runLen == 5) score += 3;
                    else if (runLen > 5) score += 1;
                } else {
                    addRunHistory(runLen, hist, size);
                    if (!runColor) score += countFinderPattern(hist) * 40;
                    runColor = c;
                    runLen = 1;
                }
            }
            score += terminateRun(runColor, runLen, hist, size) * 40;
        }
    }

    /* N2: 2x2 blocks */
    for (int y = 0; y < size - 1; y++) {
        for (int x = 0; x < size - 1; x++) {
            uint8_t c = grid[y * size + x];
            if (c == grid[y * size + x + 1] &&
                c == grid[(y + 1) * size + x] &&
                c == grid[(y + 1) * size + x + 1]) {
                score += 3;
            }
        }
    }

    /* N4: dark/light balance */
    int total = size * size;
    int diff = dark * 20 - total * 10;
    if (diff < 0) diff = -diff;
    int k = (diff + total - 1) / total - 1;
    score += k * 10;
    return score;
}

static int alnumVal(uint8_t c) {
    if (c >= '0' && c <= '9') return (int)(c - '0');
    if (c >= 'A' && c <= 'Z') return (int)(c - 'A' + 10);
    switch (c) {
        case ' ': return 36;
        case '$': return 37;
        case '%': return 38;
        case '*': return 39;
        case '+': return 40;
        case '-': return 41;
        case '.': return 42;
        case '/': return 43;
        case ':': return 44;
        default:  return -1;
    }
}

static size_t payloadBitCount(size_t len, int ver, bool useAlnum) {
    if (useAlnum) {
        size_t hdr = 4 + (ver <= 9 ? 9 : 11);
        return hdr + (len / 2) * 11 + (len & 1) * 6;
    }
    size_t hdr = 4 + (ver <= 9 ? 8 : 16);
    return hdr + len * 8;
}

bool miniqr_encode(const uint8_t *data, size_t len, uint8_t outBuf[MINIQR_BUF_LEN]) {
    if (!outBuf || (!data && len > 0)) return false;
    outBuf[0] = 0;
    if (len > MINIQR_MAX_ALNUM_LEN) return false;

    bool useAlnum = (len > 0);
    for (size_t i = 0; i < len; i++) {
        if (alnumVal(data[i]) < 0) {
            useAlnum = false;
            break;
        }
    }
    if (!useAlnum && len > MINIQR_MAX_DATA_LEN) return false;

    /* Find smallest version 1..10 at ECC-L */
    int ver = 0;
    for (int v = 1; v <= MINIQR_VERSION_MAX; v++) {
        int raw = rawCodewords(v);
        int dataCap = raw - ECC_PER_BLOCK[0][v - 1] * NUM_BLOCKS[0][v - 1];
        size_t neededBytes = (payloadBitCount(len, v, useAlnum) + 7) / 8;
        if (neededBytes <= (size_t)dataCap) {
            ver = v;
            break;
        }
    }
    if (ver == 0) return false;

    /* Boost ECC level within the same version if payload still fits */
    int rawCw = rawCodewords(ver);
    size_t needBytes = (payloadBitCount(len, ver, useAlnum) + 7) / 8;
    int ecl = 0;
    for (int e = 1; e < NUM_ECL; e++) {
        int cap = rawCw - ECC_PER_BLOCK[e][ver - 1] * NUM_BLOCKS[e][ver - 1];
        if (needBytes <= (size_t)cap) ecl = e;
    }

    int eccLen = ECC_PER_BLOCK[ecl][ver - 1];
    int nBlocks = NUM_BLOCKS[ecl][ver - 1];
    int eclFmt = ECL_FORMAT_BITS[ecl];
    int dataCap = rawCw - eccLen * nBlocks;

    /* Build data bit stream into bb[] */
    uint8_t bb[346]; /* V10 rawCw max = 346 */
    memset(bb, 0, (size_t)dataCap);
    int bitPos = 0;

#define APPEND_BITS(val, nbits) do { \
    for (int _b = (nbits) - 1; _b >= 0; _b--) { \
        if (((val) >> _b) & 1) bb[bitPos >> 3] |= (uint8_t)(1u << (7 - (bitPos & 7))); \
        bitPos++; \
    } \
} while (0)

    if (useAlnum) {
        APPEND_BITS(0x2, 4); /* Alphanumeric mode */
        APPEND_BITS((int)len, ver <= 9 ? 9 : 11);
        size_t i = 0;
        for (; i + 1 < len; i += 2) {
            int pair = alnumVal(data[i]) * 45 + alnumVal(data[i + 1]);
            APPEND_BITS(pair, 11);
        }
        if (i < len) {
            APPEND_BITS(alnumVal(data[i]), 6);
        }
    } else {
        APPEND_BITS(0x4, 4); /* Byte mode */
        APPEND_BITS((int)len, ver <= 9 ? 8 : 16);
        for (size_t i = 0; i < len; i++) APPEND_BITS(data[i], 8);
    }
#undef APPEND_BITS

    /* Terminator (up to 4 zero bits) + pad to byte boundary */
    int capBits = dataCap * 8;
    int term = capBits - bitPos;
    if (term > 4) term = 4;
    bitPos += term;
    bitPos = (bitPos + 7) & ~7;

    /* Pad bytes 0xEC, 0x11 */
    uint8_t pad = 0xEC;
    for (int idx = bitPos >> 3; idx < dataCap; idx++) {
        bb[idx] = pad;
        pad ^= (0xEC ^ 0x11);
    }

    /* Reed-Solomon ECC & block interleaving */
    uint8_t gen[30], ecc[30];
    uint8_t allCw[346];
    rsDivisor(eccLen, gen);

    int numShort = nBlocks - (rawCw % nBlocks);
    int shortBlockLen = rawCw / nBlocks;
    int shortDataLen = shortBlockLen - eccLen;
    int dataOff = 0;

    for (int b = 0; b < nBlocks; b++) {
        int bDataLen = shortDataLen + (b >= numShort ? 1 : 0);
        rsRemainder(bb + dataOff, bDataLen, gen, eccLen, ecc);
        for (int i = 0; i < bDataLen; i++) {
            int dst = (i < shortDataLen) ? (i * nBlocks + b) : (shortDataLen * nBlocks + (b - numShort));
            allCw[dst] = bb[dataOff + i];
        }
        for (int i = 0; i < eccLen; i++) {
            allCw[dataCap + i * nBlocks + b] = ecc[i];
        }
        dataOff += bDataLen;
    }

    /* Draw function patterns */
    int size = ver * 4 + 17;
    uint8_t grid[MINIQR_MAX_SIZE * MINIQR_MAX_SIZE];
    uint8_t isFunc[MINIQR_MAX_SIZE * MINIQR_MAX_SIZE];
    memset(grid, 0, (size_t)(size * size));
    memset(isFunc, 0, (size_t)(size * size));

    /* Timing patterns */
    for (int i = 0; i < size; i++) {
        setFunc(grid, isFunc, size, 6, i, (i & 1) == 0);
        setFunc(grid, isFunc, size, i, 6, (i & 1) == 0);
    }

    /* 3 Finder patterns + separators */
    const int fx[3] = {3, size - 4, 3};
    const int fy[3] = {3, 3, size - 4};
    for (int f = 0; f < 3; f++) {
        for (int dy = -4; dy <= 4; dy++) {
            for (int dx = -4; dx <= 4; dx++) {
                int x = fx[f] + dx, y = fy[f] + dy;
                if (x >= 0 && x < size && y >= 0 && y < size) {
                    int d = (abs(dx) > abs(dy)) ? abs(dx) : abs(dy);
                    setFunc(grid, isFunc, size, x, y, d != 2 && d != 4);
                }
            }
        }
    }

    /* Alignment patterns (V2..10) */
    if (ver >= 2) {
        int pos[3], nPos;
        if (ver < 7) {
            pos[0] = 6; pos[1] = size - 7; nPos = 2;
        } else {
            pos[0] = 6; pos[1] = (size - 13) / 2 + 6; pos[2] = size - 7; nPos = 3;
        }
        for (int i = 0; i < nPos; i++) {
            for (int j = 0; j < nPos; j++) {
                if ((i == 0 && j == 0) || (i == 0 && j == nPos - 1) || (i == nPos - 1 && j == 0))
                    continue;
                for (int dy = -2; dy <= 2; dy++) {
                    for (int dx = -2; dx <= 2; dx++) {
                        int d = (abs(dx) > abs(dy)) ? abs(dx) : abs(dy);
                        setFunc(grid, isFunc, size, pos[i] + dx, pos[j] + dy, d != 1);
                    }
                }
            }
        }
    }

    /* Reserve format bits (dummy mask 0) */
    drawFormat(grid, isFunc, size, eclFmt, 0);

    /* Version info (V7..10) */
    if (ver >= 7) {
        int rem = ver;
        for (int i = 0; i < 12; i++)
            rem = (rem << 1) ^ ((rem >> 11) * 0x1F25);
        int bits = (ver << 12) | rem;
        for (int i = 0; i < 18; i++) {
            bool bit = ((bits >> i) & 1) != 0;
            int a = size - 11 + (i % 3);
            int b = i / 3;
            setFunc(grid, isFunc, size, a, b, bit);
            setFunc(grid, isFunc, size, b, a, bit);
        }
    }

    /* Place codewords in zigzag order */
    int cwBit = 0;
    int totalBits = rawCw * 8;
    for (int right = size - 1; right >= 1; right -= 2) {
        if (right == 6) right = 5;
        for (int vert = 0; vert < size; vert++) {
            int y = (((right + 1) & 2) == 0) ? (size - 1 - vert) : vert;
            for (int j = 0; j < 2; j++) {
                int x = right - j;
                int idx = y * size + x;
                if (!isFunc[idx]) {
                    bool bit = false;
                    if (cwBit < totalBits)
                        bit = ((allCw[cwBit >> 3] >> (7 - (cwBit & 7))) & 1) != 0;
                    grid[idx] = (uint8_t)bit;
                    cwBit++;
                }
            }
        }
    }

    /* Evaluate all 8 masks and pick minimum ISO/IEC 18004 penalty */
    int bestMask = 0;
    int bestPenalty = 0x7FFFFFFF;
    for (int m = 0; m < 8; m++) {
        toggleMask(grid, isFunc, size, m);
        drawFormat(grid, isFunc, size, eclFmt, m);
        int pen = penaltyScore(grid, size);
        if (pen < bestPenalty) {
            bestPenalty = pen;
            bestMask = m;
        }
        toggleMask(grid, isFunc, size, m);
    }

    /* Apply best mask */
    toggleMask(grid, isFunc, size, bestMask);
    drawFormat(grid, isFunc, size, eclFmt, bestMask);

    /* Pack into outBuf: outBuf[0] = size, followed by packed bits */
    memset(outBuf, 0, MINIQR_BUF_LEN);
    outBuf[0] = (uint8_t)size;
    for (int y = 0; y < size; y++) {
        for (int x = 0; x < size; x++) {
            if (grid[y * size + x]) {
                int k = y * size + x;
                outBuf[1 + (k >> 3)] |= (uint8_t)(1u << (k & 7));
            }
        }
    }
    return true;
}

int miniqr_getSize(const uint8_t buf[MINIQR_BUF_LEN]) {
    if (!buf) return 0;
    int size = (int)buf[0];
    return (size >= 21 && size <= MINIQR_MAX_SIZE) ? size : 0;
}

bool miniqr_getModule(const uint8_t buf[MINIQR_BUF_LEN], int x, int y) {
    int size = miniqr_getSize(buf);
    if (size == 0 || x < 0 || y < 0 || x >= size || y >= size) return false;
    int k = y * size + x;
    return ((buf[1 + (k >> 3)] >> (k & 7)) & 1) != 0;
}
