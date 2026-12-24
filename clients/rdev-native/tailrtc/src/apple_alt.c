#if defined(__APPLE__)

#define MBEDTLS_ALLOW_PRIVATE_ACCESS

#include <CommonCrypto/CommonCryptor.h>
#include <CommonCrypto/CommonDigest.h>
#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>
#include <stdlib.h>
#include <string.h>

#include <mbedtls/aes.h>
#include <mbedtls/asn1.h>
#include <mbedtls/ecdh.h>
#include <mbedtls/ecdsa.h>
#include <mbedtls/ecp.h>
#include <mbedtls/platform_util.h>
#include <mbedtls/sha1.h>
#include <mbedtls/sha256.h>

int tailrtc_apple_random(void *ctx, unsigned char *buf, size_t len)
{
    (void)ctx;
    if (len > 0u && buf) {
        arc4random_buf(buf, len);
    }
    return 0;
}

/* =========================================================================
 * AES (MBEDTLS_AES_ALT) backed by Apple CommonCrypto (libSystem)
 * ========================================================================= */
#if defined(MBEDTLS_AES_ALT)

void mbedtls_aes_init(mbedtls_aes_context *ctx)
{
    if (ctx) {
        ctx->enc = NULL;
    }
}

void mbedtls_aes_free(mbedtls_aes_context *ctx)
{
    if (ctx && ctx->enc) {
        CCCryptorRelease(ctx->enc);
        ctx->enc = NULL;
    }
}

int mbedtls_aes_setkey_enc(mbedtls_aes_context *ctx,
                           const unsigned char *key,
                           unsigned int keybits)
{
    if (!ctx || !key || (keybits != 128u && keybits != 192u && keybits != 256u)) {
        return MBEDTLS_ERR_AES_INVALID_KEY_LENGTH;
    }
    mbedtls_aes_free(ctx);

    CCCryptorRef c = NULL;
    CCCryptorStatus st = CCCryptorCreateWithMode(
        kCCEncrypt, kCCModeECB, kCCAlgorithmAES, ccNoPadding,
        NULL, key, keybits / 8u, NULL, 0, 0, 0, &c);
    if (st != kCCSuccess || !c) {
        return MBEDTLS_ERR_AES_INVALID_KEY_LENGTH;
    }
    ctx->enc = c;
    return 0;
}

int mbedtls_aes_crypt_ecb(mbedtls_aes_context *ctx,
                          int mode,
                          const unsigned char input[16],
                          unsigned char output[16])
{
    if (!ctx || !ctx->enc || !input || !output || mode != MBEDTLS_AES_ENCRYPT) {
        return MBEDTLS_ERR_AES_BAD_INPUT_DATA;
    }
    size_t moved = 0;
    CCCryptorStatus st = CCCryptorUpdate(ctx->enc, input, 16u, output, 16u, &moved);
    return (st == kCCSuccess && moved == 16u) ? 0 : MBEDTLS_ERR_AES_BAD_INPUT_DATA;
}

int mbedtls_internal_aes_encrypt(mbedtls_aes_context *ctx,
                                 const unsigned char input[16],
                                 unsigned char output[16])
{
    return mbedtls_aes_crypt_ecb(ctx, MBEDTLS_AES_ENCRYPT, input, output);
}

#if defined(MBEDTLS_CIPHER_MODE_CTR)
static void apple_ctr_inc(unsigned char nonce_counter[16])
{
    for (int i = 15; i >= 0; i--) {
        if (++nonce_counter[i] != 0u) {
            break;
        }
    }
}

int mbedtls_aes_crypt_ctr(mbedtls_aes_context *ctx,
                          size_t length,
                          size_t *nc_off,
                          unsigned char nonce_counter[16],
                          unsigned char stream_block[16],
                          const unsigned char *input,
                          unsigned char *output)
{
    if (!ctx || !nc_off || !nonce_counter || !stream_block ||
        (length > 0u && (!input || !output))) {
        return MBEDTLS_ERR_AES_BAD_INPUT_DATA;
    }
    size_t n = *nc_off;
    if (n > 15u) {
        return MBEDTLS_ERR_AES_BAD_INPUT_DATA;
    }
    while (length > 0u && n > 0u) {
        *output++ = (unsigned char)(*input++ ^ stream_block[n]);
        n = (n + 1u) & 0x0Fu;
        length--;
    }
    if (length > 0u) {
        if (!ctx->enc) {
            return MBEDTLS_ERR_AES_BAD_INPUT_DATA;
        }
        enum { k_batch_blocks = 96u, k_batch_bytes = k_batch_blocks * 16u };
        unsigned char ctr_blocks[k_batch_bytes];
        unsigned char keystream[k_batch_bytes];

        while (length > 0u) {
            size_t chunk_len = length < k_batch_bytes ? length : k_batch_bytes;
            size_t num_blocks = (chunk_len + 15u) >> 4;
            size_t ks_bytes = num_blocks << 4;

            for (size_t b = 0; b < num_blocks; b++) {
                memcpy(ctr_blocks + (b << 4), nonce_counter, 16u);
                apple_ctr_inc(nonce_counter);
            }

            size_t moved = 0;
            CCCryptorStatus st = CCCryptorUpdate(ctx->enc, ctr_blocks, ks_bytes,
                                                 keystream, ks_bytes, &moved);
            if (st != kCCSuccess || moved != ks_bytes) {
                return MBEDTLS_ERR_AES_BAD_INPUT_DATA;
            }

            for (size_t i = 0; i < chunk_len; i++) {
                output[i] = (unsigned char)(input[i] ^ keystream[i]);
            }

            if (chunk_len < ks_bytes) {
                memcpy(stream_block, keystream + ks_bytes - 16u, 16u);
                n = chunk_len & 0x0Fu;
            }
            input += chunk_len;
            output += chunk_len;
            length -= chunk_len;
        }
    }
    *nc_off = n;
    return 0;
}
#endif /* MBEDTLS_CIPHER_MODE_CTR */

#endif /* MBEDTLS_AES_ALT */

/* =========================================================================
 * SHA-1 (MBEDTLS_SHA1_ALT) backed by Apple CommonCrypto (RFC 3711 / 5389)
 * ========================================================================= */
#if defined(MBEDTLS_SHA1_ALT)

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"

void mbedtls_sha1_init(mbedtls_sha1_context *ctx)
{
    if (ctx) {
        memset(ctx, 0, sizeof(*ctx));
    }
}

void mbedtls_sha1_free(mbedtls_sha1_context *ctx)
{
    if (ctx) {
        mbedtls_platform_zeroize(ctx, sizeof(*ctx));
    }
}

void mbedtls_sha1_clone(mbedtls_sha1_context *dst, const mbedtls_sha1_context *src)
{
    if (dst && src && dst != src) {
        *dst = *src;
    }
}

int mbedtls_sha1_starts(mbedtls_sha1_context *ctx)
{
    if (!ctx) {
        return MBEDTLS_ERR_SHA1_BAD_INPUT_DATA;
    }
    return CC_SHA1_Init(&ctx->cc) == 1 ? 0 : MBEDTLS_ERR_SHA1_BAD_INPUT_DATA;
}

int mbedtls_sha1_update(mbedtls_sha1_context *ctx, const unsigned char *input, size_t ilen)
{
    if (!ctx || (ilen > 0u && !input)) {
        return MBEDTLS_ERR_SHA1_BAD_INPUT_DATA;
    }
    while (ilen > 0u) {
        CC_LONG chunk = ilen > 0x7FFFFFFFu ? 0x7FFFFFFFu : (CC_LONG)ilen;
        if (CC_SHA1_Update(&ctx->cc, input, chunk) != 1) {
            return MBEDTLS_ERR_SHA1_BAD_INPUT_DATA;
        }
        input += chunk;
        ilen -= chunk;
    }
    return 0;
}

int mbedtls_sha1_finish(mbedtls_sha1_context *ctx, unsigned char output[20])
{
    if (!ctx || !output) {
        return MBEDTLS_ERR_SHA1_BAD_INPUT_DATA;
    }
    return CC_SHA1_Final(output, &ctx->cc) == 1 ? 0 : MBEDTLS_ERR_SHA1_BAD_INPUT_DATA;
}

int mbedtls_internal_sha1_process(mbedtls_sha1_context *ctx, const unsigned char data[64])
{
    (void)ctx; (void)data;
    return MBEDTLS_ERR_SHA1_BAD_INPUT_DATA;
}

#pragma clang diagnostic pop

#endif /* MBEDTLS_SHA1_ALT */

/* =========================================================================
 * SHA-256 (MBEDTLS_SHA256_ALT) backed by Apple CommonCrypto
 * ========================================================================= */
#if defined(MBEDTLS_SHA256_ALT)

void mbedtls_sha256_init(mbedtls_sha256_context *ctx)
{
    if (ctx) {
        memset(ctx, 0, sizeof(*ctx));
    }
}

void mbedtls_sha256_free(mbedtls_sha256_context *ctx)
{
    if (ctx) {
        mbedtls_platform_zeroize(ctx, sizeof(*ctx));
    }
}

void mbedtls_sha256_clone(mbedtls_sha256_context *dst, const mbedtls_sha256_context *src)
{
    if (dst && src && dst != src) {
        *dst = *src;
    }
}

int mbedtls_sha256_starts(mbedtls_sha256_context *ctx, int is224)
{
    if (!ctx || is224 != 0) {
        return MBEDTLS_ERR_SHA256_BAD_INPUT_DATA;
    }
    return CC_SHA256_Init(&ctx->cc) == 1 ? 0 : MBEDTLS_ERR_SHA256_BAD_INPUT_DATA;
}

int mbedtls_sha256_update(mbedtls_sha256_context *ctx, const unsigned char *input, size_t ilen)
{
    if (!ctx || (ilen > 0u && !input)) {
        return MBEDTLS_ERR_SHA256_BAD_INPUT_DATA;
    }
    while (ilen > 0u) {
        CC_LONG chunk = ilen > 0x7FFFFFFFu ? 0x7FFFFFFFu : (CC_LONG)ilen;
        if (CC_SHA256_Update(&ctx->cc, input, chunk) != 1) {
            return MBEDTLS_ERR_SHA256_BAD_INPUT_DATA;
        }
        input += chunk;
        ilen -= chunk;
    }
    return 0;
}

int mbedtls_sha256_finish(mbedtls_sha256_context *ctx, unsigned char *output)
{
    if (!ctx || !output) {
        return MBEDTLS_ERR_SHA256_BAD_INPUT_DATA;
    }
    return CC_SHA256_Final(output, &ctx->cc) == 1 ? 0 : MBEDTLS_ERR_SHA256_BAD_INPUT_DATA;
}

int mbedtls_internal_sha256_process(mbedtls_sha256_context *ctx, const unsigned char data[64])
{
    (void)ctx; (void)data;
    return MBEDTLS_ERR_SHA256_BAD_INPUT_DATA;
}

#endif /* MBEDTLS_SHA256_ALT */

/* =========================================================================
 * P-256 ECP / ECDH / ECDSA backed by Apple Security.framework
 * ========================================================================= */
#if defined(MBEDTLS_ECP_ALT)

static const unsigned char k_p256_order[32] = {
    0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xBC, 0xE6, 0xFA, 0xAD, 0xA7, 0x17, 0x9E, 0x84,
    0xF3, 0xB9, 0xCA, 0xC2, 0xFC, 0x63, 0x25, 0x51
};

/* Security.framework requires ANSI X9.63 (0x04 || X || Y || d) to import a P-256
 * private key, whereas Mbed TLS ECDH/ECDSA callbacks pass only (grp, d).
 * Store the generated (d, pub) pair directly on mbedtls_ecp_group so each
 * keypair owns its cached public point for its entire lifetime. */
static int apple_p256_lookup_cached_pub(const mbedtls_ecp_group *grp,
                                        const unsigned char d[32],
                                        unsigned char out_pub[65])
{
    if (!grp || !grp->has_cached_key) {
        return 0;
    }
    unsigned char diff = 0u;
    for (size_t i = 0; i < 32u; i++) {
        diff |= (unsigned char)(grp->cached_d[i] ^ d[i]);
    }
    if (diff != 0u) {
        return 0;
    }
    memcpy(out_pub, grp->cached_pub, 65u);
    return 1;
}

static CFDictionaryRef apple_p256_attrs(CFTypeRef key_class)
{
    int bits = 256;
    CFNumberRef bits_num = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &bits);
    if (!bits_num) {
        return NULL;
    }
    CFDictionaryRef dict;
    if (key_class) {
        const void *keys[3] = { kSecAttrKeyType, kSecAttrKeyClass, kSecAttrKeySizeInBits };
        const void *vals[3] = { kSecAttrKeyTypeECSECPrimeRandom, key_class, bits_num };
        dict = CFDictionaryCreate(kCFAllocatorDefault, keys, vals, 3,
                                  &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    } else {
        const void *keys[2] = { kSecAttrKeyType, kSecAttrKeySizeInBits };
        const void *vals[2] = { kSecAttrKeyTypeECSECPrimeRandom, bits_num };
        dict = CFDictionaryCreate(kCFAllocatorDefault, keys, vals, 2,
                                  &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    }
    CFRelease(bits_num);
    return dict;
}

static int apple_p256_check_scalar(const mbedtls_mpi *d, unsigned char out_d[32])
{
    if (!d || mbedtls_mpi_cmp_int(d, 1) < 0 || mbedtls_mpi_size(d) > 32u) {
        return MBEDTLS_ERR_ECP_INVALID_KEY;
    }
    if (mbedtls_mpi_write_binary(d, out_d, 32u) != 0) {
        return MBEDTLS_ERR_ECP_INVALID_KEY;
    }
    if (memcmp(out_d, k_p256_order, 32u) >= 0) {
        mbedtls_platform_zeroize(out_d, 32u);
        return MBEDTLS_ERR_ECP_INVALID_KEY;
    }
    return 0;
}

static int apple_p256_import_pub(const mbedtls_ecp_point *Q, SecKeyRef *out_key)
{
    if (!Q || !out_key || mbedtls_mpi_cmp_int(&Q->Z, 1) != 0 ||
        mbedtls_mpi_cmp_int(&Q->X, 0) < 0 || mbedtls_mpi_cmp_int(&Q->Y, 0) < 0 ||
        mbedtls_mpi_size(&Q->X) > 32u || mbedtls_mpi_size(&Q->Y) > 32u) {
        return MBEDTLS_ERR_ECP_INVALID_KEY;
    }
    unsigned char pub[65];
    pub[0] = 0x04u;
    if (mbedtls_mpi_write_binary(&Q->X, pub + 1u, 32u) != 0 ||
        mbedtls_mpi_write_binary(&Q->Y, pub + 33u, 32u) != 0) {
        return MBEDTLS_ERR_ECP_INVALID_KEY;
    }
    CFDataRef data = CFDataCreate(kCFAllocatorDefault, pub, (CFIndex)sizeof(pub));
    CFDictionaryRef attrs = apple_p256_attrs(kSecAttrKeyClassPublic);
    if (!data || !attrs) {
        if (data) CFRelease(data);
        if (attrs) CFRelease(attrs);
        return MBEDTLS_ERR_ECP_ALLOC_FAILED;
    }
    SecKeyRef k = SecKeyCreateWithData(data, attrs, NULL);
    CFRelease(data);
    CFRelease(attrs);
    if (!k) {
        return MBEDTLS_ERR_ECP_INVALID_KEY;
    }
    *out_key = k;
    return 0;
}

static int apple_p256_import_priv(const mbedtls_ecp_group *grp,
                                  const mbedtls_mpi *d,
                                  SecKeyRef *out_key)
{
    if (!grp || !d || !out_key) {
        return MBEDTLS_ERR_ECP_BAD_INPUT_DATA;
    }
    unsigned char x963[97];
    int ret = apple_p256_check_scalar(d, x963 + 65u);
    if (ret != 0) {
        return ret;
    }
    if (!apple_p256_lookup_cached_pub(grp, x963 + 65u, x963)) {
        mbedtls_platform_zeroize(x963, sizeof(x963));
        return MBEDTLS_ERR_ECP_INVALID_KEY;
    }
    CFDataRef data = CFDataCreate(kCFAllocatorDefault, x963, (CFIndex)sizeof(x963));
    mbedtls_platform_zeroize(x963, sizeof(x963));
    CFDictionaryRef attrs = apple_p256_attrs(kSecAttrKeyClassPrivate);
    if (!data || !attrs) {
        if (data) CFRelease(data);
        if (attrs) CFRelease(attrs);
        return MBEDTLS_ERR_ECP_ALLOC_FAILED;
    }
    SecKeyRef k = SecKeyCreateWithData(data, attrs, NULL);
    CFRelease(data);
    CFRelease(attrs);
    if (!k) {
        return MBEDTLS_ERR_ECP_INVALID_KEY;
    }
    *out_key = k;
    return 0;
}

static int apple_p256_gen_keypair(mbedtls_ecp_group *grp,
                                  mbedtls_mpi *d,
                                  mbedtls_ecp_point *Q)
{
    if (!grp || !d || !Q) {
        return MBEDTLS_ERR_ECP_BAD_INPUT_DATA;
    }
    CFDictionaryRef attrs = apple_p256_attrs(NULL);
    if (!attrs) {
        return MBEDTLS_ERR_ECP_ALLOC_FAILED;
    }
    SecKeyRef priv = SecKeyCreateRandomKey(attrs, NULL);
    CFRelease(attrs);
    if (!priv) {
        return MBEDTLS_ERR_ECP_RANDOM_FAILED;
    }
    CFDataRef raw = SecKeyCopyExternalRepresentation(priv, NULL);
    CFRelease(priv);
    if (!raw || CFDataGetLength(raw) != 97) {
        if (raw) CFRelease(raw);
        return MBEDTLS_ERR_ECP_RANDOM_FAILED;
    }
    const unsigned char *p = (const unsigned char *)CFDataGetBytePtr(raw);
    if (p[0] != 0x04u) {
        CFRelease(raw);
        return MBEDTLS_ERR_ECP_RANDOM_FAILED;
    }
    int ret = mbedtls_mpi_read_binary(&Q->X, p + 1u, 32u);
    if (ret == 0) ret = mbedtls_mpi_read_binary(&Q->Y, p + 33u, 32u);
    if (ret == 0) ret = mbedtls_mpi_lset(&Q->Z, 1);
    if (ret == 0) ret = mbedtls_mpi_read_binary(d, p + 65u, 32u);
    if (ret == 0) {
        memcpy(grp->cached_d, p + 65u, 32u);
        memcpy(grp->cached_pub, p, 65u);
        grp->has_cached_key = 1u;
    } else {
        mbedtls_platform_zeroize(grp->cached_d, sizeof(grp->cached_d));
        mbedtls_platform_zeroize(grp->cached_pub, sizeof(grp->cached_pub));
        grp->has_cached_key = 0u;
    }
    CFRelease(raw);
    return ret;
}

int mbedtls_ecp_check_pubkey(const mbedtls_ecp_group *grp, const mbedtls_ecp_point *pt)
{
    if (!grp || grp->id != MBEDTLS_ECP_DP_SECP256R1) {
        return MBEDTLS_ERR_ECP_BAD_INPUT_DATA;
    }
    SecKeyRef k = NULL;
    int ret = apple_p256_import_pub(pt, &k);
    if (k) CFRelease(k);
    return ret;
}

int mbedtls_ecp_check_privkey(const mbedtls_ecp_group *grp, const mbedtls_mpi *d)
{
    if (!grp || grp->id != MBEDTLS_ECP_DP_SECP256R1) {
        return MBEDTLS_ERR_ECP_BAD_INPUT_DATA;
    }
    unsigned char d_bytes[32];
    int ret = apple_p256_check_scalar(d, d_bytes);
    mbedtls_platform_zeroize(d_bytes, sizeof(d_bytes));
    return ret;
}

int mbedtls_ecp_gen_keypair(mbedtls_ecp_group *grp,
                            mbedtls_mpi *d,
                            mbedtls_ecp_point *Q,
                            int (*f_rng)(void *, unsigned char *, size_t),
                            void *p_rng)
{
    (void)f_rng; (void)p_rng;
    if (!grp || grp->id != MBEDTLS_ECP_DP_SECP256R1) {
        return MBEDTLS_ERR_ECP_BAD_INPUT_DATA;
    }
    return apple_p256_gen_keypair(grp, d, Q);
}

int mbedtls_ecp_check_pub_priv(const mbedtls_ecp_keypair *pub,
                               const mbedtls_ecp_keypair *prv,
                               int (*f_rng)(void *, unsigned char *, size_t),
                               void *p_rng)
{
    (void)f_rng; (void)p_rng;
    if (!pub || !prv || pub->grp.id != MBEDTLS_ECP_DP_SECP256R1 ||
        prv->grp.id != MBEDTLS_ECP_DP_SECP256R1 ||
        mbedtls_mpi_cmp_int(&pub->Q.Z, 1) != 0) {
        return MBEDTLS_ERR_ECP_BAD_INPUT_DATA;
    }
    unsigned char d_bytes[32];
    unsigned char cached_pub[65];
    int ret = apple_p256_check_scalar(&prv->d, d_bytes);
    if (ret != 0) return ret;
    int found = apple_p256_lookup_cached_pub(&prv->grp, d_bytes, cached_pub);
    mbedtls_platform_zeroize(d_bytes, sizeof(d_bytes));
    if (!found) {
        return MBEDTLS_ERR_ECP_INVALID_KEY;
    }
    unsigned char pub_xy[64];
    if (mbedtls_mpi_write_binary(&pub->Q.X, pub_xy, 32u) != 0 ||
        mbedtls_mpi_write_binary(&pub->Q.Y, pub_xy + 32u, 32u) != 0) {
        return MBEDTLS_ERR_ECP_INVALID_KEY;
    }
    unsigned char diff = 0;
    for (size_t i = 0; i < 64u; i++) {
        diff |= (unsigned char)(pub_xy[i] ^ cached_pub[1u + i]);
    }
    return (diff == 0u) ? 0 : MBEDTLS_ERR_ECP_INVALID_KEY;
}

#endif /* MBEDTLS_ECP_ALT */

#if defined(MBEDTLS_ECDH_COMPUTE_SHARED_ALT)
int mbedtls_ecdh_compute_shared(mbedtls_ecp_group *grp,
                                mbedtls_mpi *z,
                                const mbedtls_ecp_point *Q,
                                const mbedtls_mpi *d,
                                int (*f_rng)(void *, unsigned char *, size_t),
                                void *p_rng)
{
    (void)f_rng; (void)p_rng;
    if (!grp || !z || !Q || !d || grp->id != MBEDTLS_ECP_DP_SECP256R1) {
        return MBEDTLS_ERR_ECP_BAD_INPUT_DATA;
    }
    SecKeyRef priv = NULL;
    SecKeyRef pub = NULL;
    int ret = apple_p256_import_priv(grp, d, &priv);
    if (ret == 0) {
        ret = apple_p256_import_pub(Q, &pub);
    }
    if (ret == 0) {
        CFDictionaryRef params = CFDictionaryCreate(
            kCFAllocatorDefault, NULL, NULL, 0,
            &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        CFDataRef secret = params
            ? SecKeyCopyKeyExchangeResult(priv, kSecKeyAlgorithmECDHKeyExchangeStandard, pub, params, NULL)
            : NULL;
        if (params) CFRelease(params);
        if (!secret || CFDataGetLength(secret) != 32) {
            ret = MBEDTLS_ERR_ECP_INVALID_KEY;
        } else {
            ret = mbedtls_mpi_read_binary(z, (const unsigned char *)CFDataGetBytePtr(secret), 32u);
        }
        if (secret) CFRelease(secret);
    }
    if (pub) CFRelease(pub);
    if (priv) CFRelease(priv);
    return ret;
}
#endif

#if defined(MBEDTLS_ECDSA_SIGN_ALT)
int mbedtls_ecdsa_sign(mbedtls_ecp_group *grp,
                       mbedtls_mpi *r,
                       mbedtls_mpi *s,
                       const mbedtls_mpi *d,
                       const unsigned char *buf,
                       size_t blen,
                       int (*f_rng)(void *, unsigned char *, size_t),
                       void *p_rng)
{
    (void)f_rng; (void)p_rng;
    if (!grp || !r || !s || !d || !buf || grp->id != MBEDTLS_ECP_DP_SECP256R1) {
        return MBEDTLS_ERR_ECP_BAD_INPUT_DATA;
    }
    SecKeyRef priv = NULL;
    int ret = apple_p256_import_priv(grp, d, &priv);
    if (ret != 0) return ret;

    size_t use_len = blen > 32u ? 32u : blen;
    CFDataRef digest = CFDataCreate(kCFAllocatorDefault, buf, (CFIndex)use_len);
    if (!digest) {
        CFRelease(priv);
        return MBEDTLS_ERR_ECP_ALLOC_FAILED;
    }
    SecKeyAlgorithm alg = (use_len == 32u)
        ? kSecKeyAlgorithmECDSASignatureDigestX962SHA256
        : kSecKeyAlgorithmECDSASignatureDigestX962;
    CFDataRef sig = SecKeyCreateSignature(priv, alg, digest, NULL);
    CFRelease(digest);
    CFRelease(priv);
    if (!sig) {
        return MBEDTLS_ERR_ECP_RANDOM_FAILED;
    }

    const unsigned char *p = (const unsigned char *)CFDataGetBytePtr(sig);
    const unsigned char *end = p + (size_t)CFDataGetLength(sig);
    size_t seq_len = 0u;
    ret = mbedtls_asn1_get_tag((unsigned char **)&p, end, &seq_len,
                               MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE);
    if (ret == 0 && p + seq_len == end) {
        ret = mbedtls_asn1_get_mpi((unsigned char **)&p, end, r);
    } else if (ret == 0) {
        ret = MBEDTLS_ERR_ECP_BAD_INPUT_DATA;
    }
    if (ret == 0) {
        ret = mbedtls_asn1_get_mpi((unsigned char **)&p, end, s);
    }
    CFRelease(sig);
    return ret;
}
#endif

#if defined(MBEDTLS_ECDSA_VERIFY_ALT)
static size_t apple_der_encode_uint(const unsigned char raw[32], unsigned char *out)
{
    size_t off = 0u;
    while (off < 31u && raw[off] == 0u) {
        off++;
    }
    size_t len = 32u - off;
    size_t pad = (raw[off] & 0x80u) ? 1u : 0u;
    out[0] = 0x02u;
    out[1] = (unsigned char)(len + pad);
    if (pad) {
        out[2] = 0x00u;
        memcpy(out + 3u, raw + off, len);
        return 3u + len;
    }
    memcpy(out + 2u, raw + off, len);
    return 2u + len;
}

int mbedtls_ecdsa_verify(mbedtls_ecp_group *grp,
                         const unsigned char *buf,
                         size_t blen,
                         const mbedtls_ecp_point *Q,
                         const mbedtls_mpi *r,
                         const mbedtls_mpi *s)
{
    if (!grp || !buf || !Q || !r || !s || grp->id != MBEDTLS_ECP_DP_SECP256R1) {
        return MBEDTLS_ERR_ECP_BAD_INPUT_DATA;
    }
    if (mbedtls_mpi_cmp_int(r, 1) < 0 || mbedtls_mpi_cmp_int(s, 1) < 0 ||
        mbedtls_mpi_size(r) > 32u || mbedtls_mpi_size(s) > 32u) {
        return MBEDTLS_ERR_ECP_VERIFY_FAILED;
    }
    SecKeyRef pub = NULL;
    if (apple_p256_import_pub(Q, &pub) != 0) {
        return MBEDTLS_ERR_ECP_VERIFY_FAILED;
    }
    unsigned char rb[32], sb[32];
    if (mbedtls_mpi_write_binary(r, rb, 32u) != 0 ||
        mbedtls_mpi_write_binary(s, sb, 32u) != 0) {
        CFRelease(pub);
        return MBEDTLS_ERR_ECP_VERIFY_FAILED;
    }
    unsigned char der[80];
    size_t rlen = apple_der_encode_uint(rb, der + 2u);
    size_t slen = apple_der_encode_uint(sb, der + 2u + rlen);
    der[0] = 0x30u;
    der[1] = (unsigned char)(rlen + slen);

    size_t use_len = blen > 32u ? 32u : blen;
    CFDataRef digest = CFDataCreate(kCFAllocatorDefault, buf, (CFIndex)use_len);
    CFDataRef sig = CFDataCreate(kCFAllocatorDefault, der, (CFIndex)(2u + rlen + slen));
    Boolean ok = false;
    if (digest && sig) {
        SecKeyAlgorithm alg = (use_len == 32u)
            ? kSecKeyAlgorithmECDSASignatureDigestX962SHA256
            : kSecKeyAlgorithmECDSASignatureDigestX962;
        ok = SecKeyVerifySignature(pub, alg, digest, sig, NULL);
    }
    if (sig) CFRelease(sig);
    if (digest) CFRelease(digest);
    CFRelease(pub);
    return ok ? 0 : MBEDTLS_ERR_ECP_VERIFY_FAILED;
}
#endif

#else
typedef int tailrtc_apple_alt_unused_t;
#endif /* __APPLE__ */
