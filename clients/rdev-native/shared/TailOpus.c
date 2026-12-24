/*
 * TailOpus: Self-contained C11 RFC 6716 CELT-only Opus encoder.
 *
 * Incorporates RFC 6716 / Opus reference probability tables, range coder,
 * bit-allocation, and PVQ/CWRS algorithms derived from libopus:
 *
 * Copyright 2001-2011 Xiph.Org, Skype Limited, Octasic,
 *                     Jean-Marc Valin, Timothy B. Terriberry,
 *                     CSIRO, Gregory Maxwell, Mark Borgerding,
 *                     Erik de Castro Lopo
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 *
 * - Redistributions of source code must retain the above copyright
 * notice, this list of conditions and the following disclaimer.
 *
 * - Redistributions in binary form must reproduce the above copyright
 * notice, this list of conditions and the following disclaimer in the
 * documentation and/or other materials provided with the distribution.
 *
 * - Neither the name of Internet Society, IETF or IETF Trust, nor the
 * names of specific contributors, may be used to endorse or promote
 * products derived from this software without specific prior written
 * permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
 * ``AS IS'' AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 * LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
 * A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER
 * OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 * EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 * PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
 * PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF
 * LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
 * NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
 * SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "TailOpus.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#if defined(_MSC_VER)
#include <intrin.h>
#endif

#define MC_PI   3.14159265358979323846
#define MC_PI_F 3.14159265358979323846f

/* =========================================================================
 * Fixed 48 kHz / 20 ms / Stereo / Fullband (21 bands) RFC 6716 Constants
 * ========================================================================= */
#define MC_SR           48000
#define MC_CHANNELS     2
#define MC_FRAME_SIZE   960
#define MC_OVERLAP      120
#define MC_LM           3
#define MC_M            8       /* 1 << MC_LM */
#define MC_NB_BANDS     21
#define MC_BITRES       3
#define MC_MAX_FINE     8
#define MC_FINE_OFFSET  21
#define MC_QTHETA_OFF   4
#define MC_PREEMPH      0.8500061035f
#define MC_SIG_SCALE    32768.0f
#define MC_EPS          1e-27f

#define SPREAD_NONE       0
#define SPREAD_LIGHT      1
#define SPREAD_NORMAL     2
#define SPREAD_AGGRESSIVE 3

/* RFC 6716 Table 55: 2.5 ms base band boundaries (multiply by 8 for 20 ms) */
static const uint8_t kEBands[MC_NB_BANDS + 1] = {
    0, 1, 2, 3, 4, 5, 6, 7, 8, 10, 12, 14, 16, 20, 24, 28, 34, 40, 48, 60, 78, 100
};

/* log2(N0) in Q3 (RFC 6716 logN400) */
static const uint8_t kLogN[MC_NB_BANDS] = {
    0, 0, 0, 0, 0, 0, 0, 0, 8, 8, 8, 8, 16, 16, 16, 21, 21, 24, 29, 34, 36
};

/* Mean band energy in Q4 (divide by 16.0f for float) */
static const uint8_t kEMeansQ4[MC_NB_BANDS] = {
    103, 100, 92, 85, 81, 77, 72, 70, 78, 75, 73, 71, 78, 74, 69, 72, 70, 74, 76, 71, 60
};

/* RFC 6716 e_prob_model[LM=3][inter/intra][21*2] */
static const uint8_t kEProbModel[2][42] = {
    /* Inter (LM=3) */
    {
         42, 121,  96,  66, 108,  43, 111,  40, 117,  44, 123,  32, 120,  36,
        119,  33, 127,  33, 134,  34, 139,  21, 147,  23, 152,  20, 158,  25,
        154,  26, 166,  21, 173,  16, 184,  13, 184,  10, 150,  13, 139,  15
    },
    /* Intra (LM=3) */
    {
         22, 178,  63, 114,  74,  82,  84,  83,  92,  82, 103,  62,  96,  72,
         96,  67, 101,  73, 107,  72, 113,  55, 118,  52, 125,  52, 118,  52,
        117,  55, 135,  49, 137,  39, 157,  32, 145,  29,  97,  33,  77,  40
    }
};

/* RFC 6716 Table 57: Static bit allocation vectors (11 quality levels x 21 bands) */
static const uint8_t kAllocVectors[11][MC_NB_BANDS] = {
    {  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0 },
    { 90, 80, 75, 69, 63, 56, 49, 40, 34, 29, 20, 18, 10,  0,  0,  0,  0,  0,  0,  0,  0 },
    {110,100, 90, 84, 78, 71, 65, 58, 51, 45, 39, 32, 26, 20, 12,  0,  0,  0,  0,  0,  0 },
    {118,110,103, 93, 86, 80, 75, 70, 65, 59, 53, 47, 40, 31, 23, 15,  4,  0,  0,  0,  0 },
    {126,119,112,104, 95, 89, 83, 78, 72, 66, 60, 54, 47, 39, 32, 25, 17, 12,  1,  0,  0 },
    {134,127,120,114,103, 97, 91, 85, 78, 72, 66, 60, 54, 47, 41, 35, 29, 23, 16, 10,  1 },
    {144,137,130,124,113,107,101, 95, 88, 82, 76, 70, 64, 57, 51, 45, 39, 33, 26, 15,  1 },
    {152,145,138,132,123,117,111,105, 98, 92, 86, 80, 74, 67, 61, 55, 49, 43, 36, 20,  1 },
    {162,155,148,142,133,127,121,115,108,102, 96, 90, 84, 77, 71, 65, 59, 53, 46, 30,  1 },
    {172,165,158,152,143,137,131,125,118,112,106,100, 94, 87, 81, 75, 69, 63, 56, 45, 20 },
    {200,200,200,200,200,200,200,200,198,193,188,183,178,173,168,163,158,153,148,129,104 }
};

/* RFC 6716 cache_caps50 slice for LM=3, stereo=1 */
static const uint8_t kCacheCapsLM3Stereo[MC_NB_BANDS] = {
    204, 204, 204, 204, 204, 204, 204, 204, 201, 201, 201, 201,
    198, 198, 198, 187, 187, 175, 140,  66,  40
};

/* RFC 6716 pulse cache (48 kHz 21 bands, LM = -1..3) */
static const int16_t kCacheIndex[105] = {
     -1,  -1,  -1,  -1,  -1,  -1,  -1,  -1,   0,   0,   0,   0,  41,  41,  41,
     82,  82, 123, 164, 200, 222,   0,   0,   0,   0,   0,   0,   0,   0,  41,
     41,  41,  41, 123, 123, 123, 164, 164, 240, 266, 283, 295,  41,  41,  41,
     41,  41,  41,  41,  41, 123, 123, 123, 123, 240, 240, 240, 266, 266, 305,
    318, 328, 336, 123, 123, 123, 123, 123, 123, 123, 123, 240, 240, 240, 240,
    305, 305, 305, 318, 318, 343, 351, 358, 364, 240, 240, 240, 240, 240, 240,
    240, 240, 305, 305, 305, 305, 343, 343, 343, 351, 351, 370, 376, 382, 387
};

static const uint8_t kCacheBits[392] = {
     40,   7,   7,   7,   7,   7,   7,   7,   7,   7,   7,   7,   7,   7,   7,
      7,   7,   7,   7,   7,   7,   7,   7,   7,   7,   7,   7,   7,   7,   7,
      7,   7,   7,   7,   7,   7,   7,   7,   7,   7,   7,  40,  15,  23,  28,
     31,  34,  36,  38,  39,  41,  42,  43,  44,  45,  46,  47,  47,  49,  50,
     51,  52,  53,  54,  55,  55,  57,  58,  59,  60,  61,  62,  63,  63,  65,
     66,  67,  68,  69,  70,  71,  71,  40,  20,  33,  41,  48,  53,  57,  61,
     64,  66,  69,  71,  73,  75,  76,  78,  80,  82,  85,  87,  89,  91,  92,
     94,  96,  98, 101, 103, 105, 107, 108, 110, 112, 114, 117, 119, 121, 123,
    124, 126, 128,  40,  23,  39,  51,  60,  67,  73,  79,  83,  87,  91,  94,
     97, 100, 102, 105, 107, 111, 115, 118, 121, 124, 126, 129, 131, 135, 139,
    142, 145, 148, 150, 153, 155, 159, 163, 166, 169, 172, 174, 177, 179,  35,
     28,  49,  65,  78,  89,  99, 107, 114, 120, 126, 132, 136, 141, 145, 149,
    153, 159, 165, 171, 176, 180, 185, 189, 192, 199, 205, 211, 216, 220, 225,
    229, 232, 239, 245, 251,  21,  33,  58,  79,  97, 112, 125, 137, 148, 157,
    166, 174, 182, 189, 195, 201, 207, 217, 227, 235, 243, 251,  17,  35,  63,
     86, 106, 123, 139, 152, 165, 177, 187, 197, 206, 214, 222, 230, 237, 250,
     25,  31,  55,  75,  91, 105, 117, 128, 138, 146, 154, 161, 168, 174, 180,
    185, 190, 200, 208, 215, 222, 229, 235, 240, 245, 255,  16,  36,  65,  89,
    110, 128, 144, 159, 173, 185, 196, 207, 217, 226, 234, 242, 250,  11,  41,
     74, 103, 128, 151, 172, 191, 209, 225, 241, 255,   9,  43,  79, 110, 138,
    163, 186, 207, 227, 246,  12,  39,  71,  99, 123, 144, 164, 182, 198, 214,
    228, 241, 253,   9,  44,  81, 113, 142, 168, 192, 214, 235, 255,   7,  49,
     90, 127, 160, 191, 220, 247,   6,  51,  95, 134, 170, 203, 234,   7,  47,
     87, 123, 155, 184, 212, 237,   6,  52,  97, 137, 174, 208, 240,   5,  57,
    106, 151, 192, 231,   5,  59, 111, 158, 202, 243,   5,  55, 103, 147, 187,
    224,   5,  60, 113, 161, 206, 248,   4,  65, 122, 175, 224,   4,  67, 127,
    182, 234
};

static const uint8_t kLog2Frac[24] = {
     0,  8, 13, 16, 19, 21, 23, 24, 26, 27, 28, 29,
    30, 31, 32, 32, 33, 34, 34, 35, 36, 36, 37, 37
};

static const uint8_t kSmallEnergyIcdf[3] = { 2, 1, 0 };
static const uint8_t kSpreadIcdf[4]      = { 25, 23, 2, 0 };
static const uint8_t kTrimIcdf[11]       = { 126, 124, 119, 109, 87, 41, 19, 9, 4, 2, 0 };

/* =========================================================================
 * Helper Utilities
 * ========================================================================= */
static inline int mc_imin(int a, int b) { return a < b ? a : b; }
static inline int mc_imax(int a, int b) { return a > b ? a : b; }
static inline int mc_iabs(int a)        { return a < 0 ? -a : a; }

static inline int mc_ilog(uint32_t v) {
#if defined(__GNUC__) || defined(__clang__)
    return v ? (32 - __builtin_clz(v)) : 0;
#elif defined(_MSC_VER)
    unsigned long idx;
    return _BitScanReverse(&idx, v) ? (int)(idx + 1) : 0;
#else
    int r = 0;
    while (v) { r++; v >>= 1; }
    return r;
#endif
}

/* =========================================================================
 * RFC 6716 Section 4.1 Range Encoder (ec_enc)
 * ========================================================================= */
#define EC_CODE_BITS 32
#define EC_SYM_BITS  8
#define EC_CODE_TOP  (1U << 31)
#define EC_CODE_BOT  (EC_CODE_TOP >> EC_SYM_BITS)
#define EC_SYM_MAX   255U

typedef struct {
    uint8_t* buf;
    uint32_t storage;
    uint32_t end_offs;
    uint32_t end_window;
    int      nend_bits;
    int      nbits_total;
    uint32_t offs;
    uint32_t rng;
    uint32_t val;
    uint32_t ext;
    int      rem;
    int      error;
} EcEnc;

static void ec_enc_init(EcEnc* enc, uint8_t* buf, uint32_t size) {
    enc->buf         = buf;
    enc->storage     = size;
    enc->end_offs    = 0;
    enc->end_window  = 0;
    enc->nend_bits   = 0;
    enc->nbits_total = EC_CODE_BITS + 1;
    enc->offs        = 0;
    enc->rng         = EC_CODE_TOP;
    enc->rem         = -1;
    enc->val         = 0;
    enc->ext         = 0;
    enc->error       = 0;
}

static int ec_write_byte(EcEnc* enc, uint32_t val) {
    if (enc->offs + enc->end_offs >= enc->storage) return -1;
    enc->buf[enc->offs++] = (uint8_t)val;
    return 0;
}

static int ec_write_byte_at_end(EcEnc* enc, uint32_t val) {
    if (enc->offs + enc->end_offs >= enc->storage) return -1;
    enc->buf[enc->storage - ++enc->end_offs] = (uint8_t)val;
    return 0;
}

static void ec_enc_carry_out(EcEnc* enc, int c) {
    if ((uint32_t)c != EC_SYM_MAX) {
        int carry = c >> EC_SYM_BITS;
        if (enc->rem >= 0) {
            enc->error |= ec_write_byte(enc, (uint32_t)(enc->rem + carry));
        }
        if (enc->ext > 0) {
            uint32_t sym = (EC_SYM_MAX + (uint32_t)carry) & EC_SYM_MAX;
            do {
                enc->error |= ec_write_byte(enc, sym);
            } while (--enc->ext > 0);
        }
        enc->rem = c & (int)EC_SYM_MAX;
    } else {
        enc->ext++;
    }
}

static void ec_enc_normalize(EcEnc* enc) {
    while (enc->rng <= EC_CODE_BOT) {
        ec_enc_carry_out(enc, (int)(enc->val >> (EC_CODE_BITS - EC_SYM_BITS - 1)));
        enc->val = (enc->val << EC_SYM_BITS) & (EC_CODE_TOP - 1);
        enc->rng <<= EC_SYM_BITS;
        enc->nbits_total += EC_SYM_BITS;
    }
}

static void ec_encode(EcEnc* enc, uint32_t fl, uint32_t fh, uint32_t ft) {
    uint32_t r = enc->rng / ft;
    if (fl > 0) {
        enc->val += enc->rng - r * (ft - fl);
        enc->rng = r * (fh - fl);
    } else {
        enc->rng -= r * (ft - fh);
    }
    ec_enc_normalize(enc);
}

static void ec_encode_bin(EcEnc* enc, uint32_t fl, uint32_t fh, unsigned bits) {
    uint32_t r = enc->rng >> bits;
    if (fl > 0) {
        enc->val += enc->rng - r * ((1U << bits) - fl);
        enc->rng = r * (fh - fl);
    } else {
        enc->rng -= r * ((1U << bits) - fh);
    }
    ec_enc_normalize(enc);
}

static void ec_enc_bit_logp(EcEnc* enc, int val, unsigned logp) {
    uint32_t r = enc->rng;
    uint32_t l = enc->val;
    uint32_t s = r >> logp;
    r -= s;
    if (val) l += r;
    enc->rng = val ? s : r;
    enc->val = l;
    ec_enc_normalize(enc);
}

static void ec_enc_icdf(EcEnc* enc, int s, const uint8_t* icdf, unsigned ftb) {
    uint32_t r = enc->rng >> ftb;
    if (s > 0) {
        enc->val += enc->rng - r * icdf[s - 1];
        enc->rng = r * (uint32_t)(icdf[s - 1] - icdf[s]);
    } else {
        enc->rng -= r * icdf[s];
    }
    ec_enc_normalize(enc);
}

static void ec_enc_bits(EcEnc* enc, uint32_t fl, unsigned bits) {
    if (bits == 0) return;
    uint32_t window = enc->end_window;
    int used = enc->nend_bits;
    if (used + (int)bits > 32) {
        do {
            enc->error |= ec_write_byte_at_end(enc, window & EC_SYM_MAX);
            window >>= EC_SYM_BITS;
            used -= EC_SYM_BITS;
        } while (used >= EC_SYM_BITS);
    }
    window |= fl << used;
    used += (int)bits;
    enc->end_window = window;
    enc->nend_bits = used;
    enc->nbits_total += (int)bits;
}

static void ec_enc_uint(EcEnc* enc, uint32_t fl, uint32_t ft) {
    if (ft <= 1) return;
    ft--;
    int ftb = mc_ilog(ft);
    if (ftb > 8) {
        ftb -= 8;
        uint32_t ft1 = (ft >> ftb) + 1;
        uint32_t fl1 = fl >> ftb;
        ec_encode(enc, fl1, fl1 + 1, ft1);
        ec_enc_bits(enc, fl & ((1U << ftb) - 1), (unsigned)ftb);
    } else {
        ec_encode(enc, fl, fl + 1, ft + 1);
    }
}

static int ec_tell(const EcEnc* enc) {
    return enc->nbits_total - mc_ilog(enc->rng);
}

static int32_t ec_tell_frac(const EcEnc* enc) {
    uint32_t nbits = (uint32_t)enc->nbits_total << 3;
    int l = mc_ilog(enc->rng);
    uint32_t r = enc->rng >> (l - 16);
    for (int i = 0; i < 3; i++) {
        r = (r * r) >> 15;
        int b = (int)(r >> 16);
        l = (l << 1) | b;
        r >>= b;
    }
    return (int32_t)(nbits - (uint32_t)l);
}

static void ec_enc_done(EcEnc* enc) {
    int l = EC_CODE_BITS - mc_ilog(enc->rng);
    uint32_t msk = (EC_CODE_TOP - 1) >> l;
    uint32_t end = (enc->val + msk) & ~msk;
    if ((end | msk) >= enc->val + enc->rng) {
        l++;
        msk >>= 1;
        end = (enc->val + msk) & ~msk;
    }
    while (l > 0) {
        ec_enc_carry_out(enc, (int)(end >> (EC_CODE_BITS - EC_SYM_BITS - 1)));
        end = (end << EC_SYM_BITS) & (EC_CODE_TOP - 1);
        l -= EC_SYM_BITS;
    }
    if (enc->rem >= 0 || enc->ext > 0) {
        ec_enc_carry_out(enc, 0);
    }
    while (enc->nend_bits >= EC_SYM_BITS) {
        enc->error |= ec_write_byte_at_end(enc, enc->end_window & EC_SYM_MAX);
        enc->end_window >>= EC_SYM_BITS;
        enc->nend_bits -= EC_SYM_BITS;
    }
    if (!enc->error) {
        if (enc->offs + enc->end_offs > enc->storage ||
            (enc->offs + enc->end_offs == enc->storage && enc->nend_bits > -l)) {
            enc->error = -1;
            return;
        }
        if (enc->offs + enc->end_offs < enc->storage) {
            memset(enc->buf + enc->offs, 0, enc->storage - enc->offs - enc->end_offs);
        }
        if (enc->nend_bits > 0) {
            if (enc->storage > enc->end_offs) {
                enc->buf[enc->storage - enc->end_offs - 1] |= (uint8_t)enc->end_window;
            } else {
                enc->error = -1;
            }
        }
    }
}

/* =========================================================================
 * Encoder State & Precomputed Tables (Window, MDCT Trig, FFT Twiddles)
 * ========================================================================= */
typedef struct { float r, i; } Cpx;

struct TailOpusEncoder {
    int   bitrate;
    int   target_bytes;
    int   last_coded_bands;
    int   spread_decision;
    int   tonal_avg;
    int   consec_transient;

    float preemph_mem[MC_CHANNELS];
    float overlap_mem[MC_CHANNELS][MC_OVERLAP];
    float old_band_e[MC_CHANNELS * MC_NB_BANDS];

    float window[MC_OVERLAP];
    float mdct_trig[481];
    Cpx   fft_tw[480];
};

/* =========================================================================
 * Mixed-Radix Stockham FFT (Radix 2, 3, 5) for N=480 and N=60
 * Scales output by 1/N to match RFC 6716 opus_fft normalization.
 * ========================================================================= */
static void fft_radix_pass(const Cpx* in, Cpx* out, const Cpx* tw480,
                           int N, int s, int p) {
    const int m = N / (p * s);
    const int tw_step = 480 / (p * s);

    if (p == 2) {
        for (int j = 0; j < s; j++) {
            const Cpx w1 = tw480[(j * tw_step) % 480];
            for (int k = 0; k < m; k++) {
                Cpx a0 = in[k * s + j];
                Cpx t1 = in[(k + m) * s + j];
                Cpx a1 = { t1.r * w1.r - t1.i * w1.i, t1.r * w1.i + t1.i * w1.r };
                out[(k * 2 + 0) * s + j] = (Cpx){ a0.r + a1.r, a0.i + a1.i };
                out[(k * 2 + 1) * s + j] = (Cpx){ a0.r - a1.r, a0.i - a1.i };
            }
        }
    } else if (p == 3) {
        const float c3 = -0.5f;
        const float s3 = -0.8660254037844386f; /* -sqrt(3)/2 */
        for (int j = 0; j < s; j++) {
            const Cpx w1 = tw480[(j * tw_step) % 480];
            const Cpx w2 = tw480[(2 * j * tw_step) % 480];
            for (int k = 0; k < m; k++) {
                Cpx a0 = in[k * s + j];
                Cpx t1 = in[(k + m) * s + j];
                Cpx t2 = in[(k + 2 * m) * s + j];
                Cpx a1 = { t1.r * w1.r - t1.i * w1.i, t1.r * w1.i + t1.i * w1.r };
                Cpx a2 = { t2.r * w2.r - t2.i * w2.i, t2.r * w2.i + t2.i * w2.r };
                float sr = a1.r + a2.r, si = a1.i + a2.i;
                float dr = a1.r - a2.r, di = a1.i - a2.i;
                float mr = a0.r + c3 * sr, mi = a0.i + c3 * si;
                float ir = -s3 * di, ii = s3 * dr;
                out[(k * 3 + 0) * s + j] = (Cpx){ a0.r + sr, a0.i + si };
                out[(k * 3 + 1) * s + j] = (Cpx){ mr + ir,   mi + ii };
                out[(k * 3 + 2) * s + j] = (Cpx){ mr - ir,   mi - ii };
            }
        }
    } else { /* p == 5 */
        const float c51 =  0.3090169943749474f; /* cos(2*pi/5) */
        const float s51 = -0.9510565162951536f; /* -sin(2*pi/5) */
        const float c52 = -0.8090169943749474f; /* cos(4*pi/5) */
        const float s52 = -0.5877852522924731f; /* -sin(4*pi/5) */
        for (int j = 0; j < s; j++) {
            const Cpx w1 = tw480[(1 * j * tw_step) % 480];
            const Cpx w2 = tw480[(2 * j * tw_step) % 480];
            const Cpx w3 = tw480[(3 * j * tw_step) % 480];
            const Cpx w4 = tw480[(4 * j * tw_step) % 480];
            for (int k = 0; k < m; k++) {
                Cpx a0 = in[k * s + j];
                Cpx t1 = in[(k + m) * s + j];
                Cpx t2 = in[(k + 2 * m) * s + j];
                Cpx t3 = in[(k + 3 * m) * s + j];
                Cpx t4 = in[(k + 4 * m) * s + j];
                Cpx a1 = { t1.r * w1.r - t1.i * w1.i, t1.r * w1.i + t1.i * w1.r };
                Cpx a2 = { t2.r * w2.r - t2.i * w2.i, t2.r * w2.i + t2.i * w2.r };
                Cpx a3 = { t3.r * w3.r - t3.i * w3.i, t3.r * w3.i + t3.i * w3.r };
                Cpx a4 = { t4.r * w4.r - t4.i * w4.i, t4.r * w4.i + t4.i * w4.r };

                float s14r = a1.r + a4.r, s14i = a1.i + a4.i;
                float d14r = a1.r - a4.r, d14i = a1.i - a4.i;
                float s23r = a2.r + a3.r, s23i = a2.i + a3.i;
                float d23r = a2.r - a3.r, d23i = a2.i - a3.i;

                out[(k * 5 + 0) * s + j] = (Cpx){ a0.r + s14r + s23r, a0.i + s14i + s23i };

                float r1 = a0.r + c51 * s14r + c52 * s23r;
                float i1 = a0.i + c51 * s14i + c52 * s23i;
                float q1r = -(s51 * d14i + s52 * d23i);
                float q1i =  (s51 * d14r + s52 * d23r);
                out[(k * 5 + 1) * s + j] = (Cpx){ r1 + q1r, i1 + q1i };
                out[(k * 5 + 4) * s + j] = (Cpx){ r1 - q1r, i1 - q1i };

                float r2 = a0.r + c52 * s14r + c51 * s23r;
                float i2 = a0.i + c52 * s14i + c51 * s23i;
                float q2r = -(s52 * d14i - s51 * d23i);
                float q2i =  (s52 * d14r - s51 * d23r);
                out[(k * 5 + 2) * s + j] = (Cpx){ r2 + q2r, i2 + q2i };
                out[(k * 5 + 3) * s + j] = (Cpx){ r2 - q2r, i2 - q2i };
            }
        }
    }
}

static void fft_forward(const TailOpusEncoder* st, const Cpx* in, Cpx* out, int N) {
    Cpx tmp[480];
    const float invN = 1.0f / (float)N;
    for (int i = 0; i < N; i++) {
        out[i].r = in[i].r * invN;
        out[i].i = in[i].i * invN;
    }
    /* Factorizations: 480 = 5*3*2*2*2*2*2 (7 passes -> odd, start in tmp),
       60 = 5*3*2*2 (4 passes -> even, start in out). */
    const int rad480[7] = { 5, 3, 2, 2, 2, 2, 2 };
    const int rad60[4]  = { 5, 3, 2, 2 };
    const int* rad = (N == 480) ? rad480 : rad60;
    int npass = (N == 480) ? 7 : 4;

    Cpx* src = out;
    Cpx* dst = tmp;
    if (npass & 1) {
        memcpy(tmp, out, (size_t)N * sizeof(Cpx));
        src = tmp;
        dst = out;
    }
    int s = 1;
    for (int i = 0; i < npass; i++) {
        fft_radix_pass(src, dst, st->fft_tw, N, s, rad[i]);
        s *= rad[i];
        Cpx* sw = src; src = dst; dst = sw;
    }
}

/* Exact RFC 6716 Forward MDCT (shift=0 -> N=1920 long; shift=3 -> N=240 short) */
static void mdct_forward(const TailOpusEncoder* st, const float* in, float* out,
                         int shift, int stride) {
    const int N  = 1920 >> shift;
    const int N2 = N >> 1;
    const int N4 = N >> 2;
    const int overlap = MC_OVERLAP;
    const float sine = (float)(2.0 * MC_PI * 0.125 / (double)N);
    const float* window = st->window;
    const float* t = st->mdct_trig;

    Cpx f[480], fout[480];

    /* Window, shuffle, fold */
    {
        const float* xp1 = in + (overlap >> 1);
        const float* xp2 = in + N2 - 1 + (overlap >> 1);
        const float* wp1 = window + (overlap >> 1);
        const float* wp2 = window + (overlap >> 1) - 1;
        int i = 0;
        for (; i < (overlap >> 2); i++) {
            f[i].r = (*wp2) * xp1[N2] + (*wp1) * (*xp2);
            f[i].i = (*wp1) * (*xp1)  - (*wp2) * xp2[-N2];
            xp1 += 2; xp2 -= 2; wp1 += 2; wp2 -= 2;
        }
        wp1 = window;
        wp2 = window + overlap - 1;
        for (; i < N4 - (overlap >> 2); i++) {
            f[i].r = *xp2;
            f[i].i = *xp1;
            xp1 += 2; xp2 -= 2;
        }
        for (; i < N4; i++) {
            f[i].r = -(*wp1) * xp1[-N2] + (*wp2) * (*xp2);
            f[i].i =  (*wp2) * (*xp1)   + (*wp1) * xp2[N2];
            xp1 += 2; xp2 -= 2; wp1 += 2; wp2 -= 2;
        }
    }

    /* Pre-rotation */
    for (int i = 0; i < N4; i++) {
        float re = f[i].r, im = f[i].i;
        float t0 = t[i << shift], t1 = t[(N4 - i) << shift];
        float yr = -re * t0 - im * t1;
        float yi = -im * t0 + re * t1;
        f[i].r = yr + yi * sine;
        f[i].i = yi - yr * sine;
    }

    fft_forward(st, f, fout, N4);

    /* Post-rotation */
    {
        float* yp1 = out;
        float* yp2 = out + stride * (N2 - 1);
        for (int i = 0; i < N4; i++) {
            float t0 = t[i << shift], t1 = t[(N4 - i) << shift];
            float yr = fout[i].i * t1 + fout[i].r * t0;
            float yi = fout[i].r * t1 - fout[i].i * t0;
            *yp1 = yr - yi * sine;
            *yp2 = yi + yr * sine;
            yp1 += 2 * stride;
            yp2 -= 2 * stride;
        }
    }
}

/* =========================================================================
 * Transient Analysis (HPF + Sub-block Peak Ratio)
 * ========================================================================= */
static int detect_transient(const float* in_ch0, const float* in_ch1) {
    const int len = MC_FRAME_SIZE + MC_OVERLAP;
    const int nbins = 16;
    const int bsize = len / nbins; /* 67 samples */
    float bins[16];
    for (int i = 0; i < nbins; i++) bins[i] = 0.0f;

    const float* chs[2] = { in_ch0, in_ch1 };
    for (int c = 0; c < 2; c++) {
        const float* x = chs[c];
        float m0 = x[0], m1 = x[0];
        for (int i = 0; i < nbins * bsize; i++) {
            /* 2nd-order HPF to isolate sharp attacks */
            float hp = x[i] - 2.0f * m0 + m1;
            m1 = m0;
            m0 = x[i];
            float a = fabsf(hp);
            int bi = i / bsize;
            if (a > bins[bi]) bins[bi] = a;
        }
    }

    for (int i = 0; i < nbins; i++) {
        if (bins[i] < 64.0f) continue; /* ignore near-silence */
        float t1 = 0.15f * bins[i];
        float t2 = 0.40f * bins[i];
        int conseq = 0;
        for (int j = 0; j < i; j++) {
            if (bins[j] < t1) conseq++;
            if (bins[j] < t2) conseq++;
            else conseq = 0;
        }
        if (conseq >= 3) return 1;
        conseq = 0;
        for (int j = i + 1; j < nbins; j++) {
            if (bins[j] < t1) conseq++;
            else conseq = 0;
        }
        if (conseq >= 7) return 1;
    }
    return 0;
}

/* =========================================================================
 * RFC 6716 Section 4.3.2 Coarse & Fine Energy Quantization
 * ========================================================================= */
#define LAPLACE_MINP 1U
#define LAPLACE_NMIN 16U

static unsigned ec_laplace_get_freq1(unsigned fs0, int decay) {
    unsigned ft = 32768U - LAPLACE_MINP * (2U * LAPLACE_NMIN) - fs0;
    return (ft * (unsigned)(16384 - decay)) >> 15;
}

static void ec_laplace_encode(EcEnc* enc, int* value, unsigned fs, int decay) {
    unsigned fl = 0;
    int val = *value;
    if (val) {
        int s = -(val < 0);
        val = (val + s) ^ s;
        fl = fs;
        fs = ec_laplace_get_freq1(fs, decay);
        int i;
        for (i = 1; fs > 0 && i < val; i++) {
            fs *= 2;
            fl += fs + 2 * LAPLACE_MINP;
            fs = (unsigned)(((int32_t)fs * (int32_t)decay) >> 15);
        }
        if (!fs) {
            int ndi_max = (int)(32768U - fl + LAPLACE_MINP - 1U);
            ndi_max = (ndi_max - s) >> 1;
            int di = mc_imin(val - i, ndi_max - 1);
            fl += (unsigned)(2 * di + 1 + s) * LAPLACE_MINP;
            fs = (unsigned)mc_imin((int)LAPLACE_MINP, (int)(32768U - fl));
            *value = (i + di + s) ^ s;
        } else {
            fs += LAPLACE_MINP;
            fl += fs & (unsigned)(~s);
        }
    }
    ec_encode_bin(enc, fl, fl + fs, 15);
}

static int quant_coarse_energy_impl(const float* bandLogE, float* oldEBands,
                                    int budget, int tell, float* error,
                                    EcEnc* enc, int intra, float max_decay) {
    const uint8_t* prob_model = kEProbModel[intra];
    const float coef = intra ? 0.0f : (16384.0f / 32768.0f);
    const float beta = intra ? (4915.0f / 32768.0f) : (6554.0f / 32768.0f);
    float prev[2] = { 0.0f, 0.0f };
    int badness = 0;

    if (tell + 3 <= budget) {
        ec_enc_bit_logp(enc, intra, 3);
    }

    for (int i = 0; i < MC_NB_BANDS; i++) {
        for (int c = 0; c < MC_CHANNELS; c++) {
            int idx = c * MC_NB_BANDS + i;
            float x = bandLogE[idx];
            float oldE = oldEBands[idx] > -9.0f ? oldEBands[idx] : -9.0f;
            float f = x - coef * oldE - prev[c];
            int qi = (int)floorf(0.5f + f);
            float decay_bound = (oldEBands[idx] > -28.0f ? oldEBands[idx] : -28.0f) - max_decay;
            if (qi < 0 && x < decay_bound) {
                qi += (int)(decay_bound - x);
                if (qi > 0) qi = 0;
            }
            int qi0 = qi;
            tell = ec_tell(enc);
            int bits_left = budget - tell - 3 * MC_CHANNELS * (MC_NB_BANDS - i);
            if (i != 0 && bits_left < 30) {
                if (bits_left < 24) qi = mc_imin(1, qi);
                if (bits_left < 16) qi = mc_imax(-1, qi);
            }
            if (budget - tell >= 15) {
                int pi = 2 * i;
                ec_laplace_encode(enc, &qi, (unsigned)prob_model[pi] << 7,
                                  (int)prob_model[pi + 1] << 6);
            } else if (budget - tell >= 2) {
                qi = mc_imax(-1, mc_imin(qi, 1));
                ec_enc_icdf(enc, (2 * qi) ^ -(qi < 0), kSmallEnergyIcdf, 2);
            } else if (budget - tell >= 1) {
                qi = mc_imax(-1, mc_imin(0, qi));
                ec_enc_bit_logp(enc, -qi, 1);
            } else {
                qi = -1;
            }
            error[idx] = f - (float)qi;
            badness += mc_iabs(qi0 - qi);
            float q = (float)qi;
            oldEBands[idx] = coef * oldE + prev[c] + q;
            prev[c] = prev[c] + q - beta * q;
        }
    }
    return badness;
}

static void quant_coarse_energy(const float* bandLogE, float* oldEBands,
                                int budget, float* error, EcEnc* enc,
                                int nb_avail_bytes) {
    int tell = ec_tell(enc);
    float max_decay = 0.125f * (float)nb_avail_bytes;
    if (max_decay > 16.0f) max_decay = 16.0f;

    if (tell + 3 > budget) {
        quant_coarse_energy_impl(bandLogE, oldEBands, budget, tell, error, enc, 0, max_decay);
        return;
    }

    EcEnc enc_start = *enc;
    uint8_t intra_buf[512];
    if (enc_start.offs > sizeof(intra_buf)) {
        quant_coarse_energy_impl(bandLogE, oldEBands, budget, tell, error, enc, 0, max_decay);
        return;
    }
    if (enc_start.offs > 0) {
        memcpy(intra_buf, enc_start.buf, enc_start.offs);
    }

    EcEnc enc_intra = enc_start;
    enc_intra.buf = intra_buf;
    enc_intra.storage = enc_start.storage < (uint32_t)sizeof(intra_buf)
                      ? enc_start.storage : (uint32_t)sizeof(intra_buf);
    float old_intra[MC_CHANNELS * MC_NB_BANDS];
    float err_intra[MC_CHANNELS * MC_NB_BANDS];
    memcpy(old_intra, oldEBands, sizeof(old_intra));

    int bad_intra = quant_coarse_energy_impl(bandLogE, old_intra, budget, tell,
                                             err_intra, &enc_intra, 1, max_decay);
    int tell_intra = ec_tell(&enc_intra);

    int bad_inter = quant_coarse_energy_impl(bandLogE, oldEBands, budget, tell,
                                             error, enc, 0, max_decay);
    int tell_inter = ec_tell(enc);

    /* Choose intra if inter had worse clipping or used more bits */
    if (!enc_intra.error &&
        (bad_intra < bad_inter || (bad_intra == bad_inter && tell_intra < tell_inter))) {
        if (enc_intra.offs > 0) {
            memcpy(enc_start.buf, intra_buf, enc_intra.offs);
        }
        *enc = enc_intra;
        enc->buf = enc_start.buf;
        enc->storage = enc_start.storage;
        memcpy(oldEBands, old_intra, sizeof(old_intra));
        memcpy(error, err_intra, sizeof(err_intra));
    }
}

static void quant_fine_energy(float* oldEBands, float* error,
                              const int* fine_quant, EcEnc* enc) {
    for (int i = 0; i < MC_NB_BANDS; i++) {
        if (fine_quant[i] <= 0) continue;
        int frac = 1 << fine_quant[i];
        for (int c = 0; c < MC_CHANNELS; c++) {
            int idx = c * MC_NB_BANDS + i;
            int q2 = (int)floorf((error[idx] + 0.5f) * (float)frac);
            if (q2 > frac - 1) q2 = frac - 1;
            if (q2 < 0) q2 = 0;
            ec_enc_bits(enc, (uint32_t)q2, (unsigned)fine_quant[i]);
            float offset = ((float)q2 + 0.5f) / (float)frac - 0.5f;
            oldEBands[idx] += offset;
            error[idx] -= offset;
        }
    }
}

static void quant_energy_finalise(float* oldEBands, const float* error,
                                  const int* fine_quant, const int* fine_priority,
                                  int bits_left, EcEnc* enc) {
    for (int prio = 0; prio < 2; prio++) {
        for (int i = 0; i < MC_NB_BANDS && bits_left >= MC_CHANNELS; i++) {
            if (fine_quant[i] >= MC_MAX_FINE || fine_priority[i] != prio) continue;
            for (int c = 0; c < MC_CHANNELS; c++) {
                int idx = c * MC_NB_BANDS + i;
                int q2 = error[idx] < 0.0f ? 0 : 1;
                ec_enc_bits(enc, (uint32_t)q2, 1);
                float offset = ((float)q2 - 0.5f) / (float)(1 << (fine_quant[i] + 1));
                oldEBands[idx] += offset;
                bits_left--;
            }
        }
    }
}

/* =========================================================================
 * RFC 6716 Section 4.3.3 Exact Bit Allocation (LM=3, C=2, 21 bands)
 * ========================================================================= */
#define ALLOC_STEPS 6

static int compute_allocation(const int* offsets, const int* cap, int alloc_trim,
                              int* intensity, int* dual_stereo, int32_t total,
                              int32_t* balance_out, int* bits, int* ebits,
                              int* fine_priority, EcEnc* ec, int prev) {
    const int C = MC_CHANNELS;
    const int LM = MC_LM;
    const int alloc_floor = C << MC_BITRES;
    int bits1[MC_NB_BANDS], bits2[MC_NB_BANDS];
    int thresh[MC_NB_BANDS], trim_offset[MC_NB_BANDS];

    total = mc_imax(total, 0);
    int skip_start = 0;
    int skip_rsv = (total >= (1 << MC_BITRES)) ? (1 << MC_BITRES) : 0;
    total -= skip_rsv;

    int intensity_rsv = kLog2Frac[MC_NB_BANDS];
    int dual_stereo_rsv = 0;
    if (intensity_rsv > total) {
        intensity_rsv = 0;
    } else {
        total -= intensity_rsv;
        dual_stereo_rsv = (total >= (1 << MC_BITRES)) ? (1 << MC_BITRES) : 0;
        total -= dual_stereo_rsv;
    }

    for (int j = 0; j < MC_NB_BANDS; j++) {
        int N0 = kEBands[j + 1] - kEBands[j];
        thresh[j] = mc_imax(alloc_floor, (3 * N0 << (LM + MC_BITRES)) >> 4);
        trim_offset[j] = (C * N0 * (alloc_trim - 5 - LM) * (MC_NB_BANDS - j - 1)
                          * (1 << (LM + MC_BITRES))) >> 6;
    }

    int lo = 1, hi = 10;
    do {
        int done = 0, psum = 0;
        int mid = (lo + hi) >> 1;
        for (int j = MC_NB_BANDS - 1; j >= 0; j--) {
            int N0 = kEBands[j + 1] - kEBands[j];
            int bj = (C * N0 * (int)kAllocVectors[mid][j] << LM) >> 2;
            if (bj > 0) bj = mc_imax(0, bj + trim_offset[j]);
            bj += offsets[j];
            if (bj >= thresh[j] || done) {
                done = 1;
                psum += mc_imin(bj, cap[j]);
            } else if (bj >= alloc_floor) {
                psum += alloc_floor;
            }
        }
        if (psum > total) hi = mid - 1;
        else lo = mid + 1;
    } while (lo <= hi);
    hi = lo--;

    for (int j = 0; j < MC_NB_BANDS; j++) {
        int N0 = kEBands[j + 1] - kEBands[j];
        int b1 = (C * N0 * (int)kAllocVectors[lo][j] << LM) >> 2;
        int b2 = (hi >= 11) ? cap[j] : ((C * N0 * (int)kAllocVectors[hi][j] << LM) >> 2);
        if (b1 > 0) b1 = mc_imax(0, b1 + trim_offset[j]);
        if (b2 > 0) b2 = mc_imax(0, b2 + trim_offset[j]);
        if (lo > 0) b1 += offsets[j];
        b2 += offsets[j];
        if (offsets[j] > 0) skip_start = j;
        bits1[j] = b1;
        bits2[j] = mc_imax(0, b2 - b1);
    }

    /* Fine interpolation (6 bisection steps) */
    int ilo = 0, ihi = 1 << ALLOC_STEPS;
    for (int i = 0; i < ALLOC_STEPS; i++) {
        int mid = (ilo + ihi) >> 1;
        int32_t psum = 0;
        int done = 0;
        for (int j = MC_NB_BANDS - 1; j >= 0; j--) {
            int tmp = bits1[j] + ((mid * bits2[j]) >> ALLOC_STEPS);
            if (tmp >= thresh[j] || done) {
                done = 1;
                psum += mc_imin(tmp, cap[j]);
            } else if (tmp >= alloc_floor) {
                psum += alloc_floor;
            }
        }
        if (psum > total) ihi = mid;
        else ilo = mid;
    }

    int32_t psum = 0;
    int done = 0;
    for (int j = MC_NB_BANDS - 1; j >= 0; j--) {
        int tmp = bits1[j] + ((ilo * bits2[j]) >> ALLOC_STEPS);
        if (tmp < thresh[j] && !done) {
            tmp = (tmp >= alloc_floor) ? alloc_floor : 0;
        } else {
            done = 1;
        }
        tmp = mc_imin(tmp, cap[j]);
        bits[j] = tmp;
        psum += tmp;
    }

    /* Band skipping */
    int codedBands;
    for (codedBands = MC_NB_BANDS; ; codedBands--) {
        int j = codedBands - 1;
        if (j <= skip_start) {
            total += skip_rsv;
            break;
        }
        int32_t left = total - psum;
        int32_t percoeff = left / kEBands[codedBands];
        left -= kEBands[codedBands] * percoeff;
        int rem = mc_imax((int)(left - kEBands[j]), 0);
        int bw = kEBands[codedBands] - kEBands[j];
        int band_bits = (int)(bits[j] + percoeff * bw + rem);
        if (band_bits >= mc_imax(thresh[j], alloc_floor + (1 << MC_BITRES))) {
            if (codedBands <= 2 || band_bits > (((j < prev ? 7 : 9) * bw) << (LM + MC_BITRES) >> 4)) {
                ec_enc_bit_logp(ec, 1, 1);
                break;
            }
            ec_enc_bit_logp(ec, 0, 1);
            psum += 1 << MC_BITRES;
            band_bits -= 1 << MC_BITRES;
        }
        psum -= bits[j] + intensity_rsv;
        if (intensity_rsv > 0) intensity_rsv = kLog2Frac[j];
        psum += intensity_rsv;
        if (band_bits >= alloc_floor) {
            psum += alloc_floor;
            bits[j] = alloc_floor;
        } else {
            bits[j] = 0;
        }
    }

    if (intensity_rsv > 0) {
        *intensity = mc_imin(*intensity, codedBands);
        ec_enc_uint(ec, (uint32_t)(*intensity), (uint32_t)(codedBands + 1));
    } else {
        *intensity = 0;
    }
    if (*intensity <= 0) {
        total += dual_stereo_rsv;
        dual_stereo_rsv = 0;
    }
    if (dual_stereo_rsv > 0) {
        ec_enc_bit_logp(ec, *dual_stereo, 1);
    } else {
        *dual_stereo = 0;
    }

    int32_t left = total - psum;
    int32_t percoeff = left / kEBands[codedBands];
    left -= kEBands[codedBands] * percoeff;
    for (int j = 0; j < codedBands; j++) {
        bits[j] += (int)percoeff * (kEBands[j + 1] - kEBands[j]);
    }
    for (int j = 0; j < codedBands; j++) {
        int tmp = mc_imin((int)left, kEBands[j + 1] - kEBands[j]);
        bits[j] += tmp;
        left -= tmp;
    }

    int balance = 0;
    const int logM = LM << MC_BITRES;
    for (int j = 0; j < codedBands; j++) {
        int N0 = kEBands[j + 1] - kEBands[j];
        int N = N0 << LM;
        bits[j] += balance;
        int excess = mc_imax(bits[j] - cap[j], 0);
        bits[j] -= excess;

        int den = C * N + ((!*dual_stereo && j < *intensity) ? 1 : 0);
        int NClogN = den * ((int)kLogN[j] + logM);
        int offset = (NClogN >> 1) - den * MC_FINE_OFFSET;
        if (bits[j] + offset < (den * 2 << MC_BITRES)) {
            offset += NClogN >> 2;
        } else if (bits[j] + offset < (den * 3 << MC_BITRES)) {
            offset += NClogN >> 3;
        }
        ebits[j] = mc_imax(0, (bits[j] + offset + (den << (MC_BITRES - 1))) / (den << MC_BITRES));
        if (C * ebits[j] > (bits[j] >> MC_BITRES)) {
            ebits[j] = bits[j] >> (1 + MC_BITRES);
        }
        ebits[j] = mc_imin(ebits[j], MC_MAX_FINE);
        fine_priority[j] = (ebits[j] * (den << MC_BITRES)) >= (bits[j] + offset);
        bits[j] -= (C * ebits[j]) << MC_BITRES;

        if (excess > 0) {
            int extra_fine = mc_imin(excess >> (1 + MC_BITRES), MC_MAX_FINE - ebits[j]);
            ebits[j] += extra_fine;
            int extra_bits = (extra_fine * C) << MC_BITRES;
            fine_priority[j] = extra_bits >= (excess - balance);
            excess -= extra_bits;
        }
        balance = excess;
    }
    *balance_out = balance;

    for (int j = codedBands; j < MC_NB_BANDS; j++) {
        ebits[j] = bits[j] >> (1 + MC_BITRES);
        bits[j] = 0;
        fine_priority[j] = ebits[j] < 1;
    }
    return codedBands;
}

/* =========================================================================
 * RFC 6716 Section 4.3.4 PVQ, CWRS, Spreading & Recursive Stereo/Split Coding
 * ========================================================================= */
#define FRAC_MUL16(a, b) ((16384 + ((int32_t)(int16_t)(a) * (int16_t)(b))) >> 15)

static int16_t bitexact_cos(int16_t x) {
    int32_t tmp = (4096 + ((int32_t)x * (int32_t)x)) >> 13;
    int16_t x2 = (int16_t)tmp;
    x2 = (int16_t)((32767 - x2) + FRAC_MUL16(x2, (-7651 + FRAC_MUL16(x2, (8277 + FRAC_MUL16(-626, x2))))));
    return (int16_t)(1 + x2);
}

static int bitexact_log2tan(int isin, int icos) {
    int lc = mc_ilog((uint32_t)icos);
    int ls = mc_ilog((uint32_t)isin);
    icos <<= 15 - lc;
    isin <<= 15 - ls;
    return (ls - lc) * (1 << 11)
         + FRAC_MUL16(isin, FRAC_MUL16(isin, -2597) + 7932)
         - FRAC_MUL16(icos, FRAC_MUL16(icos, -2597) + 7932);
}

static int get_pulses(int i) {
    return i < 8 ? i : (8 + (i & 7)) << ((i >> 3) - 1);
}

static int bits2pulses(int band, int LM, int bits) {
    const uint8_t* cache = kCacheBits + kCacheIndex[(LM + 1) * MC_NB_BANDS + band];
    int lo = 0, hi = cache[0];
    bits--;
    for (int i = 0; i < 6; i++) {
        int mid = (lo + hi + 1) >> 1;
        if (cache[mid] >= bits) hi = mid;
        else lo = mid;
    }
    return (bits - (lo == 0 ? -1 : (int)cache[lo]) <= (int)cache[hi] - bits) ? lo : hi;
}

static int pulses2bits(int band, int LM, int pulses) {
    const uint8_t* cache = kCacheBits + kCacheIndex[(LM + 1) * MC_NB_BANDS + band];
    return pulses == 0 ? 0 : (int)cache[pulses] + 1;
}

/* Exact RFC 6716 CWRS encoding (general O(NK), compact, max K = 128) */
static void cwrs_encode(const int* y, int N, int K, EcEnc* enc) {
    uint32_t u[130];
    u[0] = 0;
    for (int k = 1; k <= K + 1; k++) u[k] = (uint32_t)((k << 1) - 1);

    int k = mc_iabs(y[N - 1]);
    uint32_t idx = (uint32_t)(y[N - 1] < 0);
    int j = N - 2;
    idx += u[k];
    k += mc_iabs(y[j]);
    if (y[j] < 0) idx += u[k + 1];

    while (j-- > 0) {
        uint32_t ui0 = 0;
        for (int t = 1; t < K + 2; t++) {
            uint32_t ui1 = u[t] + u[t - 1] + ui0;
            u[t - 1] = ui0;
            ui0 = ui1;
        }
        u[K + 1] = ui0;
        idx += u[k];
        k += mc_iabs(y[j]);
        if (y[j] < 0) idx += u[k + 1];
    }
    uint32_t nc = u[k] + u[k + 1];
    ec_enc_uint(enc, idx, nc);
}

static void exp_rotation1(float* X, int len, int stride, float c, float s) {
    for (int i = 0; i < len - stride; i++) {
        float x1 = X[i], x2 = X[i + stride];
        X[i + stride] = c * x2 + s * x1;
        X[i]          = c * x1 - s * x2;
    }
    for (int i = len - 2 * stride - 1; i >= 0; i--) {
        float x1 = X[i], x2 = X[i + stride];
        X[i + stride] = c * x2 + s * x1;
        X[i]          = c * x1 - s * x2;
    }
}

static void exp_rotation(float* X, int len, int stride, int K, int spread) {
    static const int kSpreadFactor[3] = { 15, 10, 5 };
    if (2 * K >= len || spread == SPREAD_NONE) return;
    int factor = kSpreadFactor[spread - 1];
    float gain = (float)len / (float)(len + factor * K);
    float theta = 0.5f * gain * gain;
    float c = cosf(0.5f * MC_PI_F * theta);
    float s = sinf(0.5f * MC_PI_F * theta);

    int stride2 = 0;
    if (len >= 8 * stride) {
        stride2 = 1;
        while ((stride2 * stride2 + stride2) * stride + (stride >> 2) < len) {
            stride2++;
        }
    }
    len /= stride;
    for (int i = 0; i < stride; i++) {
        exp_rotation1(X + i * len, len, 1, c, -s);
        if (stride2) exp_rotation1(X + i * len, len, stride2, s, -c);
    }
}

static void alg_quant(float* X, int N, int K, int spread, int B, EcEnc* enc) {
    float y[176];
    int iy[176];
    int signx[176];

    exp_rotation(X, N, B, K, spread);

    float sum = 0.0f;
    for (int j = 0; j < N; j++) {
        if (X[j] > 0.0f) {
            signx[j] = 1;
        } else {
            signx[j] = -1;
            X[j] = -X[j];
        }
        iy[j] = 0;
        y[j] = 0.0f;
    }

    float xy = 0.0f, yy = 0.0f;
    int pulses_left = K;

    if (K > (N >> 1)) {
        for (int j = 0; j < N; j++) sum += X[j];
        if (!(sum > MC_EPS && sum < 64.0f)) {
            X[0] = 1.0f;
            for (int j = 1; j < N; j++) X[j] = 0.0f;
            sum = 1.0f;
        }
        float rcp = (float)(K - 1) / sum;
        for (int j = 0; j < N; j++) {
            iy[j] = (int)floorf(rcp * X[j]);
            y[j] = (float)iy[j];
            yy += y[j] * y[j];
            xy += X[j] * y[j];
            y[j] *= 2.0f;
            pulses_left -= iy[j];
        }
    }

    if (pulses_left > N + 3) {
        iy[0] += pulses_left;
        pulses_left = 0;
    }

    for (int i = 0; i < pulses_left; i++) {
        int best_id = 0;
        float best_num = -1e15f;
        float best_den = 0.0f;
        yy += 1.0f;
        for (int j = 0; j < N; j++) {
            float Rxy = xy + X[j];
            float Ryy = yy + y[j];
            Rxy = Rxy * Rxy;
            if (best_den * Rxy > Ryy * best_num) {
                best_den = Ryy;
                best_num = Rxy;
                best_id = j;
            }
        }
        xy += X[best_id];
        yy += y[best_id];
        y[best_id] += 2.0f;
        iy[best_id]++;
    }

    for (int j = 0; j < N; j++) {
        if (signx[j] < 0) iy[j] = -iy[j];
    }
    cwrs_encode(iy, N, K, enc);
}

static int compute_qn(int N, int b, int offset, int pulse_cap, int stereo) {
    static const int16_t kExp2Table8[8] = {
        16384, 17866, 19483, 21247, 23170, 25267, 27554, 30048
    };
    int N2 = 2 * N - 1;
    if (stereo && N == 2) N2--;
    int qb = mc_imin(b - pulse_cap - (4 << MC_BITRES), (b + N2 * offset) / N2);
    qb = mc_imin(8 << MC_BITRES, qb);
    if (qb < (1 << (MC_BITRES - 1))) return 1;
    int qn = kExp2Table8[qb & 7] >> (14 - (qb >> MC_BITRES));
    return ((qn + 1) >> 1) << 1;
}

static int stereo_itheta(const float* X, const float* Y, int stereo, int N) {
    float Emid = MC_EPS, Eside = MC_EPS;
    if (stereo) {
        for (int i = 0; i < N; i++) {
            float m = 0.5f * (X[i] + Y[i]);
            float s = 0.5f * (X[i] - Y[i]);
            Emid += m * m;
            Eside += s * s;
        }
    } else {
        for (int i = 0; i < N; i++) {
            Emid += X[i] * X[i];
            Eside += Y[i] * Y[i];
        }
    }
    float it = floorf(0.5f + 16384.0f * 0.63661977f * atan2f(sqrtf(Eside), sqrtf(Emid)));
    int v = (int)it;
    if (v < 0) v = 0;
    if (v > 16384) v = 16384;
    return v;
}

static void intensity_stereo(float* X, const float* Y, const float* bandE, int band, int N) {
    float left = bandE[band];
    float right = bandE[band + MC_NB_BANDS];
    float norm = MC_EPS + sqrtf(MC_EPS + left * left + right * right);
    float a1 = left / norm;
    float a2 = right / norm;
    for (int j = 0; j < N; j++) {
        X[j] = a1 * X[j] + a2 * Y[j];
    }
}

static void stereo_split(float* X, float* Y, int N) {
    const float kInvSqrt2 = 0.7071067811865475f;
    for (int j = 0; j < N; j++) {
        float l = kInvSqrt2 * X[j];
        float r = kInvSqrt2 * Y[j];
        X[j] = l + r;
        Y[j] = r - l;
    }
}

static void deinterleave_time(float* X, int N0, int stride) {
    float tmp[176];
    for (int i = 0; i < stride; i++) {
        for (int j = 0; j < N0; j++) {
            tmp[i * N0 + j] = X[j * stride + i];
        }
    }
    memcpy(X, tmp, (size_t)(N0 * stride) * sizeof(float));
}

static void quant_band(int band, float* X, float* Y, int N, int b, int spread,
                       int B, int intensity, EcEnc* ec, int32_t* remaining_bits,
                       int LM, const float* bandE, int level) {
    int B0 = B;
    int stereo = (Y != NULL);
    int split = stereo;

    /* For short blocks (B0 > 1), deinterleave sub-frames from freq to time order */
    if (!stereo && level == 0 && B0 > 1) {
        deinterleave_time(X, N / B0, B0);
    }

    const uint8_t* cache = kCacheBits + kCacheIndex[(LM + 1) * MC_NB_BANDS + band];
    if (!stereo && LM != -1 && b > (int)cache[cache[0]] + 12 && N > 2) {
        N >>= 1;
        Y = X + N;
        split = 1;
        LM -= 1;
        B = (B + 1) >> 1;
    }

    if (split) {
        int pulse_cap = (int)kLogN[band] + LM * (1 << MC_BITRES);
        int offset = (pulse_cap >> 1) - MC_QTHETA_OFF;
        int qn = compute_qn(N, b, offset, pulse_cap, stereo);
        if (stereo && band >= intensity) qn = 1;

        int itheta = stereo_itheta(X, Y, stereo, N);
        int32_t tell = ec_tell_frac(ec);
        if (qn != 1) {
            itheta = (itheta * qn + 8192) >> 14;
            if (stereo && N > 2) {
                int p0 = 3;
                int x = itheta;
                int x0 = qn / 2;
                int ft = p0 * (x0 + 1) + x0;
                uint32_t fl = (uint32_t)(x <= x0 ? p0 * x : (x - 1 - x0) + (x0 + 1) * p0);
                uint32_t fh = (uint32_t)(x <= x0 ? p0 * (x + 1) : (x - x0) + (x0 + 1) * p0);
                ec_encode(ec, fl, fh, (uint32_t)ft);
            } else if (B0 > 1 || stereo) {
                ec_enc_uint(ec, (uint32_t)itheta, (uint32_t)(qn + 1));
            } else {
                int ft = ((qn >> 1) + 1) * ((qn >> 1) + 1);
                int fs = itheta <= (qn >> 1) ? itheta + 1 : qn + 1 - itheta;
                int fl = itheta <= (qn >> 1)
                       ? (itheta * (itheta + 1) >> 1)
                       : (ft - ((qn + 1 - itheta) * (qn + 2 - itheta) >> 1));
                ec_encode(ec, (uint32_t)fl, (uint32_t)(fl + fs), (uint32_t)ft);
            }
            itheta = (int32_t)itheta * 16384 / qn;
            if (stereo) {
                if (itheta == 0) intensity_stereo(X, Y, bandE, band, N);
                else stereo_split(X, Y, N);
            }
        } else if (stereo) {
            int inv = 0;
            if (b > (2 << MC_BITRES) && *remaining_bits > (2 << MC_BITRES)) {
                inv = itheta > 8192;
                ec_enc_bit_logp(ec, inv, 2);
            }
            if (inv) {
                for (int j = 0; j < N; j++) Y[j] = -Y[j];
            }
            intensity_stereo(X, Y, bandE, band, N);
            itheta = 0;
        }

        int qalloc = (int)(ec_tell_frac(ec) - tell);
        b -= qalloc;

        int delta;
        if (itheta == 0) {
            delta = -16384;
        } else if (itheta == 16384) {
            delta = 16384;
        } else {
            int16_t imid = bitexact_cos((int16_t)itheta);
            int16_t iside = bitexact_cos((int16_t)(16384 - itheta));
            delta = FRAC_MUL16((N - 1) << 7, bitexact_log2tan(iside, imid));
        }

        if (B0 > 1 && !stereo && (itheta & 0x3fff)) {
            if (itheta > 8192) {
                delta -= delta >> (4 - LM);
            } else {
                delta = mc_imin(0, delta + ((N << MC_BITRES) >> (5 - LM)));
            }
        }
        int mbits = mc_imax(0, mc_imin(b, (b - delta) / 2));
        int sbits = b - mbits;
        *remaining_bits -= qalloc;

        int next_level = stereo ? 0 : (level + 1);
        int32_t rebalance = *remaining_bits;
        if (mbits >= sbits) {
            quant_band(band, X, NULL, N, mbits, spread, B, intensity, ec,
                       remaining_bits, LM, NULL, next_level);
            rebalance = mbits - (rebalance - *remaining_bits);
            if (rebalance > (3 << MC_BITRES) && itheta != 0) {
                sbits += (int)(rebalance - (3 << MC_BITRES));
            }
            quant_band(band, Y, NULL, N, sbits, spread, B, intensity, ec,
                       remaining_bits, LM, NULL, next_level);
        } else {
            quant_band(band, Y, NULL, N, sbits, spread, B, intensity, ec,
                       remaining_bits, LM, NULL, next_level);
            rebalance = sbits - (rebalance - *remaining_bits);
            if (rebalance > (3 << MC_BITRES) && itheta != 16384) {
                mbits += (int)(rebalance - (3 << MC_BITRES));
            }
            quant_band(band, X, NULL, N, mbits, spread, B, intensity, ec,
                       remaining_bits, LM, NULL, next_level);
        }
    } else {
        int q = bits2pulses(band, LM, b);
        int curr_bits = pulses2bits(band, LM, q);
        *remaining_bits -= curr_bits;
        while (*remaining_bits < 0 && q > 0) {
            *remaining_bits += curr_bits;
            q--;
            curr_bits = pulses2bits(band, LM, q);
            *remaining_bits -= curr_bits;
        }
        if (q != 0) {
            alg_quant(X, N, get_pulses(q), spread, B, ec);
        }
    }
}

/* =========================================================================
 * Spreading & Stereo Mode Analysis
 * ========================================================================= */
static int analyze_spread(const float* X, int* tonal_avg, int last_dec) {
    int sum = 0, nb = 0;
    for (int c = 0; c < MC_CHANNELS; c++) {
        for (int i = 0; i < MC_NB_BANDS; i++) {
            int N = (kEBands[i + 1] - kEBands[i]) * MC_M;
            if (N <= 8) continue;
            const float* x = X + c * MC_FRAME_SIZE + kEBands[i] * MC_M;
            int tc0 = 0, tc1 = 0, tc2 = 0;
            for (int j = 0; j < N; j++) {
                float x2N = x[j] * x[j] * (float)N;
                if (x2N < 0.25f)     tc0++;
                if (x2N < 0.0625f)   tc1++;
                if (x2N < 0.015625f) tc2++;
            }
            int tmp = (2 * tc2 >= N) + (2 * tc1 >= N) + (2 * tc0 >= N);
            sum += tmp * 256;
            nb++;
        }
    }
    sum /= nb;
    sum = (sum + *tonal_avg) >> 1;
    *tonal_avg = sum;
    sum = (3 * sum + (((3 - last_dec) << 7) + 64) + 2) >> 2;
    if (sum < 80)  return SPREAD_AGGRESSIVE;
    if (sum < 256) return SPREAD_NORMAL;
    if (sum < 384) return SPREAD_LIGHT;
    return SPREAD_NONE;
}

static int analyze_alloc_trim(const float* X, const float* bandLogE) {
    int trim_index = 5;
    float sum = 0.0f;
    for (int i = 0; i < 8; i++) {
        float partial = 0.0f;
        for (int j = kEBands[i] * MC_M; j < kEBands[i + 1] * MC_M; j++) {
            partial += X[j] * X[MC_FRAME_SIZE + j];
        }
        partial = fabsf(partial);
        if (partial > 1.0f) partial = 1.0f;
        sum += partial;
    }
    sum *= (1.0f / 8.0f);
    if (sum > 0.995f)     trim_index -= 4;
    else if (sum > 0.92f) trim_index -= 3;
    else if (sum > 0.85f) trim_index -= 2;
    else if (sum > 0.80f) trim_index -= 1;

    float diff = 0.0f;
    for (int c = 0; c < MC_CHANNELS; c++) {
        for (int i = 0; i < MC_NB_BANDS; i++) {
            diff += bandLogE[c * MC_NB_BANDS + i] * (float)(2 * i - (MC_NB_BANDS - 1));
        }
    }
    diff /= (float)(2 * MC_CHANNELS * MC_NB_BANDS);
    if (diff > 2.0f)   trim_index--;
    if (diff > 8.0f)   trim_index--;
    if (diff < -4.0f)  trim_index++;
    if (diff < -10.0f) trim_index++;
    if (trim_index < 0) trim_index = 0;
    if (trim_index > 10) trim_index = 10;
    return trim_index;
}

static int analyze_dual_stereo(const float* X) {
    float sum_lr = 0.0f, sum_ms = 0.0f;
    for (int i = 0; i < 13; i++) {
        int s = kEBands[i] * MC_M;
        int e = kEBands[i + 1] * MC_M;
        for (int j = s; j < e; j++) {
            float l = X[j], r = X[MC_FRAME_SIZE + j];
            float m = l + r, d = l - r;
            sum_lr += fabsf(l) + fabsf(r);
            sum_ms += fabsf(m) + fabsf(d);
        }
    }
    return sum_ms > 1.35f * sum_lr;
}

/* =========================================================================
 * Public API
 * ========================================================================= */
TailOpusEncoder* tailopus_create(int sample_rate, int channels, int bitrate_bps) {
    if (sample_rate != MC_SR || channels != MC_CHANNELS) return NULL;
    TailOpusEncoder* st = (TailOpusEncoder*)calloc(1, sizeof(TailOpusEncoder));
    if (!st) return NULL;

    if (bitrate_bps < 16000) bitrate_bps = 16000;
    if (bitrate_bps > 192000) bitrate_bps = 192000;
    st->bitrate = bitrate_bps;
    st->target_bytes = bitrate_bps / 400; /* bytes per 20 ms frame (payload) */
    if (st->target_bytes < 16) st->target_bytes = 16;

    st->last_coded_bands = MC_NB_BANDS;
    st->spread_decision = SPREAD_NORMAL;
    st->tonal_avg = 256;

    for (int i = 0; i < MC_OVERLAP; i++) {
        double s = sin(0.5 * MC_PI * ((double)i + 0.5) / (double)MC_OVERLAP);
        st->window[i] = (float)sin(0.5 * MC_PI * s * s);
    }
    for (int i = 0; i <= 480; i++) {
        st->mdct_trig[i] = (float)cos(2.0 * MC_PI * (double)i / 1920.0);
    }
    for (int i = 0; i < 480; i++) {
        double ang = -2.0 * MC_PI * (double)i / 480.0;
        st->fft_tw[i].r = (float)cos(ang);
        st->fft_tw[i].i = (float)sin(ang);
    }
    return st;
}

void tailopus_destroy(TailOpusEncoder* st) {
    free(st);
}

static int tailopus_encode_prepared(TailOpusEncoder* st,
                                    float in_buf[MC_CHANNELS][MC_FRAME_SIZE + MC_OVERLAP],
                                    float max_abs, uint8_t* out, int max_bytes) {
    /* TOC byte: config=31 (CELT FB 20ms), stereo=1, code=0 -> 0xFC */
    out[0] = 0xFC;

    /* 2. Silence fast-path */
    int silence = (max_abs < 0.35f); /* ~ -99 dBFS */
    if (silence) {
        EcEnc enc;
        ec_enc_init(&enc, out + 1, 2);
        ec_enc_bit_logp(&enc, 1, 15);
        ec_enc_done(&enc);
        for (int i = 0; i < MC_CHANNELS * MC_NB_BANDS; i++) {
            st->old_band_e[i] = -28.0f;
        }
        st->consec_transient = 0;
        return enc.error ? -1 : 3;
    }

    int payload_bytes = mc_imin(st->target_bytes, max_bytes - 1);
    if (payload_bytes < 3) return -1;

    /* 3. Range encoder header flags & transient decision (RFC 6716 Table 56). */
    EcEnc enc;
    ec_enc_init(&enc, out + 1, (uint32_t)payload_bytes);
    int total_bits = payload_bytes * 8;

    if (ec_tell(&enc) + 16 <= total_bits) ec_enc_bit_logp(&enc, 0, 15); /* silence = 0 */
    if (ec_tell(&enc) + 16 <= total_bits) ec_enc_bit_logp(&enc, 0, 1);  /* postfilter = 0 */
    int is_transient = 0;
    if (ec_tell(&enc) + 3 <= total_bits) {
        is_transient = detect_transient(in_buf[0], in_buf[1]);
        ec_enc_bit_logp(&enc, is_transient, 3);
    }
    int short_blocks = is_transient ? MC_M : 0;

    /* 4. MDCT + in-place band energy normalization */
    float X[MC_CHANNELS * MC_FRAME_SIZE];
    for (int c = 0; c < MC_CHANNELS; c++) {
        if (!short_blocks) {
            mdct_forward(st, in_buf[c], X + c * MC_FRAME_SIZE, 0, 1);
        } else {
            for (int b = 0; b < MC_M; b++) {
                mdct_forward(st, in_buf[c] + b * MC_OVERLAP,
                             X + c * MC_FRAME_SIZE + b, MC_LM, MC_M);
            }
        }
    }

    float bandE[MC_CHANNELS * MC_NB_BANDS];
    float bandLogE[MC_CHANNELS * MC_NB_BANDS];

    for (int c = 0; c < MC_CHANNELS; c++) {
        float* xc = X + c * MC_FRAME_SIZE;
        for (int i = 0; i < MC_NB_BANDS; i++) {
            int s = kEBands[i] * MC_M;
            int e = kEBands[i + 1] * MC_M;
            float sum = MC_EPS;
            for (int j = s; j < e; j++) sum += xc[j] * xc[j];
            float amp = sqrtf(sum);
            bandE[c * MC_NB_BANDS + i] = amp;
            bandLogE[c * MC_NB_BANDS + i] = log2f(amp) - (float)kEMeansQ4[i] * (1.0f / 16.0f);
            float g = 1.0f / (MC_EPS + amp);
            for (int j = s; j < e; j++) xc[j] *= g;
        }
    }

    /* 5. Coarse energy */
    float error[MC_CHANNELS * MC_NB_BANDS];
    quant_coarse_energy(bandLogE, st->old_band_e, total_bits, error, &enc, payload_bytes);

    /* 7. TF encoding: keep tf_res = 0 for all bands (for transient, code tf_change=1, tf_select=0) */
    {
        int tell = ec_tell(&enc);
        int logp = is_transient ? 2 : 4;
        int tf_select_rsv = (tell + logp + 1 <= total_bits);
        int budget = total_bits - tf_select_rsv;
        int curr = 0, tf_changed = 0;
        int target_tf = is_transient ? 1 : 0;
        for (int i = 0; i < MC_NB_BANDS; i++) {
            if (tell + logp <= budget) {
                ec_enc_bit_logp(&enc, target_tf ^ curr, (unsigned)logp);
                tell = ec_tell(&enc);
                curr = target_tf;
                tf_changed |= curr;
            }
            logp = is_transient ? 4 : 5;
        }
        /* For LM=3: non-transient tf_changed=0 -> table[0]==table[2] (no tf_select).
           Transient tf_changed=1 -> table[5]=0 != table[7]=-1 (code tf_select=0). */
        if (tf_select_rsv && (is_transient || tf_changed)) {
            ec_enc_bit_logp(&enc, 0, 1);
        }
    }

    /* 8. Spreading decision */
    if (ec_tell(&enc) + 4 <= total_bits) {
        if (short_blocks || payload_bytes < 20) {
            st->spread_decision = SPREAD_NORMAL;
        } else {
            st->spread_decision = analyze_spread(X, &st->tonal_avg, st->spread_decision);
        }
        ec_enc_icdf(&enc, st->spread_decision, kSpreadIcdf, 5);
    } else {
        st->spread_decision = SPREAD_NORMAL;
    }

    /* 9. Caps & Dynamic allocation (band boosts) */
    int cap[MC_NB_BANDS];
    int offsets[MC_NB_BANDS];
    for (int i = 0; i < MC_NB_BANDS; i++) {
        int N0 = kEBands[i + 1] - kEBands[i];
        cap[i] = ((int)kCacheCapsLM3Stereo[i] + 64) * MC_CHANNELS * (N0 << MC_LM) >> 2;
        offsets[i] = 0;
    }
    if (payload_bytes >= 32) {
        float follower[MC_NB_BANDS];
        for (int c = 0; c < MC_CHANNELS; c++) {
            const float* e = bandLogE + c * MC_NB_BANDS;
            float max_e = e[0];
            for (int i = 1; i < MC_NB_BANDS; i++) {
                if (e[i] > max_e) max_e = e[i];
            }
            float floor_e = max_e - 8.0f;
            for (int i = 0; i < MC_NB_BANDS; i++) {
                follower[i] = e[i] > floor_e ? e[i] : floor_e;
            }
            for (int i = 1; i < MC_NB_BANDS; i++) {
                float up = follower[i - 1] + 1.5f;
                if (up < follower[i]) follower[i] = up;
            }
            for (int i = MC_NB_BANDS - 2; i >= 0; i--) {
                float dn = follower[i + 1] + 2.0f;
                if (dn < follower[i]) follower[i] = dn;
            }
            for (int i = 0; i < MC_NB_BANDS; i++) {
                float excess = e[i] - follower[i];
                int boost = 0;
                if (excess > 1.0f) boost++;
                if (excess > 2.0f) boost++;
                if (excess > 4.0f) boost++;
                if (excess > 8.0f) boost++;
                if (boost > offsets[i]) offsets[i] = boost;
            }
        }
    }

    int dynalloc_logp = 6;
    int32_t total_bits_q3 = (int32_t)total_bits << MC_BITRES;
    int32_t total_boost = 0;
    int32_t tell_q3 = ec_tell_frac(&enc);
    int32_t max_boost = (total_bits_q3 - tell_q3) >> 1;
    if (max_boost < 0) max_boost = 0;
    for (int i = 0; i < MC_NB_BANDS; i++) {
        int width = MC_CHANNELS * ((kEBands[i + 1] - kEBands[i]) << MC_LM);
        int quanta = mc_imin(width << MC_BITRES, mc_imax(6 << MC_BITRES, width));
        int loop_logp = dynalloc_logp;
        int boost = 0;
        int j;
        for (j = 0; tell_q3 + (loop_logp << MC_BITRES) < total_bits_q3 - total_boost
                    && boost < cap[i]; j++) {
            int flag = (j < offsets[i]) && (total_boost + quanta <= max_boost);
            ec_enc_bit_logp(&enc, flag, (unsigned)loop_logp);
            tell_q3 = ec_tell_frac(&enc);
            if (!flag) break;
            boost += quanta;
            total_boost += quanta;
            loop_logp = 1;
        }
        if (j) dynalloc_logp = mc_imax(2, dynalloc_logp - 1);
        offsets[i] = boost;
    }

    /* 10. Allocation trim */
    int alloc_trim = 5;
    if (tell_q3 + (6 << MC_BITRES) <= total_bits_q3 - total_boost) {
        alloc_trim = analyze_alloc_trim(X, bandLogE);
        ec_enc_icdf(&enc, alloc_trim, kTrimIcdf, 7);
    }

    /* 11. Stereo mode & Bit allocation */
    int dual_stereo = analyze_dual_stereo(X);
    int eff_rate = ((8 * payload_bytes - 80) >> MC_LM) * 2 / 5;
    int intensity = MC_NB_BANDS;
    if (eff_rate < 35)       intensity = 8;
    else if (eff_rate < 50)  intensity = 12;
    else if (eff_rate < 68)  intensity = 16;
    else if (eff_rate < 84)  intensity = 18;
    else if (eff_rate < 102) intensity = 19;
    else if (eff_rate < 130) intensity = 20;

    int32_t bits_rem = total_bits_q3 - ec_tell_frac(&enc) - 1;
    int anti_collapse_rsv = (is_transient && bits_rem >= ((MC_LM + 2) << MC_BITRES))
                          ? (1 << MC_BITRES) : 0;
    bits_rem -= anti_collapse_rsv;

    int pulses[MC_NB_BANDS], fine_quant[MC_NB_BANDS], fine_priority[MC_NB_BANDS];
    int32_t balance = 0;
    int coded_bands = compute_allocation(offsets, cap, alloc_trim, &intensity, &dual_stereo,
                                         bits_rem, &balance, pulses, fine_quant,
                                         fine_priority, &enc, st->last_coded_bands);
    st->last_coded_bands = coded_bands;

    /* 12. Fine energy */
    quant_fine_energy(st->old_band_e, error, fine_quant, &enc);

    /* 13. Band shape (PVQ + CWRS) */
    int B = short_blocks ? MC_M : 1;
    int32_t pvq_total_bits = total_bits_q3 - anti_collapse_rsv;
    for (int i = 0; i < MC_NB_BANDS; i++) {
        int s = kEBands[i] * MC_M;
        int N = (kEBands[i + 1] - kEBands[i]) * MC_M;
        int32_t tell = ec_tell_frac(&enc);
        if (i != 0) balance -= tell;
        int32_t remaining = pvq_total_bits - tell - 1;
        int b = 0;
        if (i < coded_bands) {
            int32_t curr_bal = balance / mc_imin(3, coded_bands - i);
            b = mc_imax(0, mc_imin(16383, mc_imin(remaining + 1, pulses[i] + curr_bal)));
        }
        if (dual_stereo && i == intensity) dual_stereo = 0;

        float* Xi = X + s;
        float* Yi = X + MC_FRAME_SIZE + s;
        if (dual_stereo) {
            quant_band(i, Xi, NULL, N, b / 2, st->spread_decision, B, intensity,
                       &enc, &remaining, MC_LM, bandE, 0);
            quant_band(i, Yi, NULL, N, b / 2, st->spread_decision, B, intensity,
                       &enc, &remaining, MC_LM, bandE, 0);
        } else {
            quant_band(i, Xi, Yi, N, b, st->spread_decision, B, intensity,
                       &enc, &remaining, MC_LM, bandE, 0);
        }
        balance += pulses[i] + tell;
    }

    /* 14. Anti-collapse bit & Final fine energy */
    if (anti_collapse_rsv > 0) {
        int ac_on = st->consec_transient < 2;
        ec_enc_bits(&enc, (uint32_t)ac_on, 1);
    }
    quant_energy_finalise(st->old_band_e, error, fine_quant, fine_priority,
                          total_bits - ec_tell(&enc), &enc);

    st->consec_transient = is_transient ? (st->consec_transient + 1) : 0;

    ec_enc_done(&enc);
    if (enc.error) return -1;
    return payload_bytes + 1;
}

int tailopus_encode_float(TailOpusEncoder* st, const float* pcm, int frame_size,
                          uint8_t* out, int max_bytes) {
    if (!st || !pcm || !out || frame_size != MC_FRAME_SIZE || max_bytes < 4) return -1;

    float in_buf[MC_CHANNELS][MC_FRAME_SIZE + MC_OVERLAP];
    float max_abs = 0.0f;

    for (int c = 0; c < MC_CHANNELS; c++) {
        memcpy(in_buf[c], st->overlap_mem[c], MC_OVERLAP * sizeof(float));
        for (int i = 0; i < MC_OVERLAP; i++) {
            float a = fabsf(in_buf[c][i]);
            if (a > max_abs) max_abs = a;
        }
        float mem = st->preemph_mem[c];
        for (int i = 0; i < MC_FRAME_SIZE; i++) {
            float s = pcm[i * MC_CHANNELS + c];
            if (!isfinite(s)) s = 0.0f;
            if (s > 4.0f) s = 4.0f;
            else if (s < -4.0f) s = -4.0f;
            float scaled = s * MC_SIG_SCALE;
            float pe = scaled - MC_PREEMPH * mem;
            mem = scaled;
            in_buf[c][MC_OVERLAP + i] = pe;
            float a = fabsf(pe);
            if (a > max_abs) max_abs = a;
        }
        st->preemph_mem[c] = mem;
        memcpy(st->overlap_mem[c], in_buf[c] + MC_FRAME_SIZE, MC_OVERLAP * sizeof(float));
    }

    return tailopus_encode_prepared(st, in_buf, max_abs, out, max_bytes);
}

int tailopus_encode_i16(TailOpusEncoder* st, const int16_t* pcm, int frame_size,
                        uint8_t* out, int max_bytes) {
    if (!st || !pcm || !out || frame_size != MC_FRAME_SIZE || max_bytes < 4) return -1;

    float in_buf[MC_CHANNELS][MC_FRAME_SIZE + MC_OVERLAP];
    float max_abs = 0.0f;

    for (int c = 0; c < MC_CHANNELS; c++) {
        memcpy(in_buf[c], st->overlap_mem[c], MC_OVERLAP * sizeof(float));
        for (int i = 0; i < MC_OVERLAP; i++) {
            float a = fabsf(in_buf[c][i]);
            if (a > max_abs) max_abs = a;
        }
        float mem = st->preemph_mem[c];
        for (int i = 0; i < MC_FRAME_SIZE; i++) {
            float scaled = (float)pcm[i * MC_CHANNELS + c];
            float pe = scaled - MC_PREEMPH * mem;
            mem = scaled;
            in_buf[c][MC_OVERLAP + i] = pe;
            float a = fabsf(pe);
            if (a > max_abs) max_abs = a;
        }
        st->preemph_mem[c] = mem;
        memcpy(st->overlap_mem[c], in_buf[c] + MC_FRAME_SIZE, MC_OVERLAP * sizeof(float));
    }

    return tailopus_encode_prepared(st, in_buf, max_abs, out, max_bytes);
}
