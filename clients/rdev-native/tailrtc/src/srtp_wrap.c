#include "tailrtc_internal.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#if defined(TAILRTC_CRYPTO_OPENSSL)
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/params.h>
#else
#include <mbedtls/aes.h>
#include <mbedtls/md.h>
#endif

/* Pure C11 RFC 3711 SRTP / SRTCP for AES_CM_128_HMAC_SHA1_80 */

#define SRTP_MASTER_KEY_LEN  16u
#define SRTP_MASTER_SALT_LEN 14u
#define SRTP_SESSION_KEY_LEN 16u
#define SRTP_AUTH_KEY_LEN    20u
#define SRTP_SALT_LEN        14u
#define SRTP_AUTH_TAG_LEN    10u
#define SRTCP_INDEX_LEN      4u
#define SRTCP_TRAILER_LEN    (SRTCP_INDEX_LEN + SRTP_AUTH_TAG_LEN)

#define SRTP_LABEL_RTP_ENC   0x00u
#define SRTP_LABEL_RTP_AUTH  0x01u
#define SRTP_LABEL_RTP_SALT  0x02u
#define SRTP_LABEL_RTCP_ENC  0x03u
#define SRTP_LABEL_RTCP_AUTH 0x04u
#define SRTP_LABEL_RTCP_SALT 0x05u

#define SRTP_MAX_SSRCS       16u
#define SRTP_REPLAY_WINDOW   64u

typedef struct srtp_rtp_ssrc_s {
    int used;
    uint32_t ssrc;
    int initialized;
    uint32_t roc;
    uint16_t s_l;
    uint64_t replay_mask; /* bit 0 = (roc, s_l); bit k = top - k */
} srtp_rtp_ssrc_t;

typedef struct srtp_rtcp_ssrc_s {
    int used;
    uint32_t ssrc;
    int initialized;
    uint32_t next_index;  /* TX: next 31-bit SRTCP index */
    uint32_t max_index;   /* RX: highest authenticated 31-bit SRTCP index */
    uint64_t replay_mask; /* RX: bit 0 = max_index; bit k = max_index - k */
} srtp_rtcp_ssrc_t;

#if defined(TAILRTC_CRYPTO_OPENSSL)
typedef EVP_CIPHER_CTX *srtp_aes_ctx_t;
typedef EVP_MAC_CTX *srtp_hmac_ctx_t;
#else
typedef mbedtls_aes_context srtp_aes_ctx_t;
typedef mbedtls_md_context_t srtp_hmac_ctx_t;
#endif

typedef struct srtp_dir_ctx_s {
    srtp_aes_ctx_t rtp_aes;
    srtp_aes_ctx_t rtcp_aes;
    srtp_hmac_ctx_t rtp_hmac;
    srtp_hmac_ctx_t rtcp_hmac;
#if defined(TAILRTC_CRYPTO_OPENSSL)
    EVP_MAC *hmac_alg;
#endif
    uint8_t rtp_salt[SRTP_SALT_LEN];
    uint8_t rtcp_salt[SRTP_SALT_LEN];
    srtp_rtp_ssrc_t rtp_ssrcs[SRTP_MAX_SSRCS];
    srtp_rtcp_ssrc_t rtcp_ssrcs[SRTP_MAX_SSRCS];
} srtp_dir_ctx_t;

struct tailrtc_srtp_s {
    srtp_dir_ctx_t tx;
    srtp_dir_ctx_t rx;
    tailrtc_mutex_t tx_lock;
    tailrtc_mutex_t rx_lock;
};

static inline uint16_t read_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static inline uint32_t read_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) |
           ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  |
           (uint32_t)p[3];
}

static inline void write_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)((v >> 24) & 0xFFu);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8)  & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

static int ct_memcmp(const uint8_t *a, const uint8_t *b, size_t n)
{
    uint8_t diff = 0u;
    for (size_t i = 0; i < n; i++) {
        diff |= (uint8_t)(a[i] ^ b[i]);
    }
    return diff != 0u;
}

/* RFC 3711 §4.3.1 & §4.3.3 PRF_n(k_master, x) with key_derivation_rate = 0 (r = 0) */
static int srtp_kdf(srtp_aes_ctx_t *master_aes,
                    const uint8_t master_salt[SRTP_MASTER_SALT_LEN],
                    uint8_t label,
                    uint8_t *out,
                    size_t out_len)
{
    uint8_t iv[16];
    uint8_t zeros[32];
    if (out_len > sizeof(zeros)) {
        return -1;
    }

    memcpy(iv, master_salt, SRTP_MASTER_SALT_LEN);
    iv[7] ^= label; /* (label << 48) XOR master_salt in 14-byte big-endian salt */
    iv[14] = 0u;
    iv[15] = 0u;

    memset(zeros, 0, out_len);

#if defined(TAILRTC_CRYPTO_OPENSSL)
    int outl = 0;
    int ok = (*master_aes != NULL) &&
             EVP_EncryptInit_ex2(*master_aes, NULL, NULL, iv, NULL) == 1 &&
             EVP_EncryptUpdate(*master_aes, out, &outl, zeros, (int)out_len) == 1 &&
             outl == (int)out_len;
    tailrtc_zeroize(iv, sizeof(iv));
    return ok ? 0 : -1;
#else
    uint8_t stream_block[16];
    memset(stream_block, 0, sizeof(stream_block));
    size_t nc_off = 0u;
    int rc = mbedtls_aes_crypt_ctr(master_aes, out_len, &nc_off, iv, stream_block, zeros, out);
    tailrtc_zeroize(iv, sizeof(iv));
    tailrtc_zeroize(stream_block, sizeof(stream_block));
    return (rc == 0) ? 0 : -1;
#endif
}

/* Build RFC 3711 §4.1.1 16-byte AES-CM IV:
 * IV = (k_s << 16) XOR (ssrc << 64) XOR (index << 16) */
static void srtp_build_iv(const uint8_t salt[SRTP_SALT_LEN],
                          uint32_t ssrc,
                          uint64_t index,
                          uint8_t iv[16])
{
    memcpy(iv, salt, SRTP_SALT_LEN);
    iv[14] = 0u;
    iv[15] = 0u;

    iv[4]  ^= (uint8_t)((ssrc >> 24) & 0xFFu);
    iv[5]  ^= (uint8_t)((ssrc >> 16) & 0xFFu);
    iv[6]  ^= (uint8_t)((ssrc >> 8)  & 0xFFu);
    iv[7]  ^= (uint8_t)(ssrc & 0xFFu);

    iv[8]  ^= (uint8_t)((index >> 40) & 0xFFu);
    iv[9]  ^= (uint8_t)((index >> 32) & 0xFFu);
    iv[10] ^= (uint8_t)((index >> 24) & 0xFFu);
    iv[11] ^= (uint8_t)((index >> 16) & 0xFFu);
    iv[12] ^= (uint8_t)((index >> 8)  & 0xFFu);
    iv[13] ^= (uint8_t)(index & 0xFFu);
}

static int srtp_ctr_crypt_inplace(srtp_aes_ctx_t *aes,
                                  const uint8_t salt[SRTP_SALT_LEN],
                                  uint32_t ssrc,
                                  uint64_t index,
                                  uint8_t *data,
                                  size_t len)
{
    if (len == 0u) {
        return 0;
    }
    uint8_t iv[16];
    srtp_build_iv(salt, ssrc, index, iv);
#if defined(TAILRTC_CRYPTO_OPENSSL)
    if (len > (size_t)INT_MAX || !*aes) {
        tailrtc_zeroize(iv, sizeof(iv));
        return -1;
    }
    int outl = 0;
    int ok = EVP_EncryptInit_ex2(*aes, NULL, NULL, iv, NULL) == 1 &&
             EVP_EncryptUpdate(*aes, data, &outl, data, (int)len) == 1 &&
             outl == (int)len;
    tailrtc_zeroize(iv, sizeof(iv));
    return ok ? 0 : -1;
#else
    uint8_t stream_block[16];
    memset(stream_block, 0, sizeof(stream_block));
    size_t nc_off = 0u;
    int rc = mbedtls_aes_crypt_ctr(aes, len, &nc_off, iv, stream_block, data, data);
    tailrtc_zeroize(iv, sizeof(iv));
    tailrtc_zeroize(stream_block, sizeof(stream_block));
    return (rc == 0) ? 0 : -1;
#endif
}

static int srtp_compute_rtp_tag(srtp_hmac_ctx_t *hmac,
                                const uint8_t *pkt,
                                size_t auth_len,
                                uint32_t roc,
                                uint8_t tag_out[SRTP_AUTH_TAG_LEN])
{
    uint8_t roc_be[4];
    uint8_t digest[20];
    write_be32(roc_be, roc);

#if defined(TAILRTC_CRYPTO_OPENSSL)
    size_t digest_len = 0u;
    int ok = (*hmac != NULL) &&
             EVP_MAC_init(*hmac, NULL, 0u, NULL) == 1 &&
             EVP_MAC_update(*hmac, pkt, auth_len) == 1 &&
             EVP_MAC_update(*hmac, roc_be, sizeof(roc_be)) == 1 &&
             EVP_MAC_final(*hmac, digest, &digest_len, sizeof(digest)) == 1 &&
             digest_len == sizeof(digest);
    if (ok) {
        memcpy(tag_out, digest, SRTP_AUTH_TAG_LEN);
    }
    tailrtc_zeroize(digest, sizeof(digest));
    return ok ? 0 : -1;
#else
    int rc = mbedtls_md_hmac_reset(hmac);
    if (rc == 0) {
        rc = mbedtls_md_hmac_update(hmac, pkt, auth_len);
    }
    if (rc == 0) {
        rc = mbedtls_md_hmac_update(hmac, roc_be, sizeof(roc_be));
    }
    if (rc == 0) {
        rc = mbedtls_md_hmac_finish(hmac, digest);
    }
    if (rc == 0) {
        memcpy(tag_out, digest, SRTP_AUTH_TAG_LEN);
    }
    tailrtc_zeroize(digest, sizeof(digest));
    return (rc == 0) ? 0 : -1;
#endif
}

static int srtp_compute_rtcp_tag(srtp_hmac_ctx_t *hmac,
                                 const uint8_t *pkt,
                                 size_t auth_len,
                                 uint8_t tag_out[SRTP_AUTH_TAG_LEN])
{
    uint8_t digest[20];
#if defined(TAILRTC_CRYPTO_OPENSSL)
    size_t digest_len = 0u;
    int ok = (*hmac != NULL) &&
             EVP_MAC_init(*hmac, NULL, 0u, NULL) == 1 &&
             EVP_MAC_update(*hmac, pkt, auth_len) == 1 &&
             EVP_MAC_final(*hmac, digest, &digest_len, sizeof(digest)) == 1 &&
             digest_len == sizeof(digest);
    if (ok) {
        memcpy(tag_out, digest, SRTP_AUTH_TAG_LEN);
    }
    tailrtc_zeroize(digest, sizeof(digest));
    return ok ? 0 : -1;
#else
    int rc = mbedtls_md_hmac_reset(hmac);
    if (rc == 0) {
        rc = mbedtls_md_hmac_update(hmac, pkt, auth_len);
    }
    if (rc == 0) {
        rc = mbedtls_md_hmac_finish(hmac, digest);
    }
    if (rc == 0) {
        memcpy(tag_out, digest, SRTP_AUTH_TAG_LEN);
    }
    tailrtc_zeroize(digest, sizeof(digest));
    return (rc == 0) ? 0 : -1;
#endif
}

/* Validate RTP header per RFC 3550 and compute total header length within limit. */
static int srtp_parse_rtp_header(const uint8_t *buf,
                                 size_t limit,
                                 size_t *out_hdr_len,
                                 uint16_t *out_seq,
                                 uint32_t *out_ssrc)
{
    if (limit < 12u) {
        return -1;
    }
    if ((buf[0] >> 6) != 2u) {
        return -1;
    }

    size_t cc = (size_t)(buf[0] & 0x0Fu);
    int has_ext = (buf[0] & 0x10u) != 0u;
    size_t hdr_len = 12u + cc * 4u;
    if (hdr_len > limit) {
        return -1;
    }
    if (has_ext) {
        if (hdr_len + 4u > limit) {
            return -1;
        }
        size_t ext_words = (size_t)read_be16(buf + hdr_len + 2u);
        size_t ext_bytes = ext_words * 4u;
        if (ext_bytes > limit - (hdr_len + 4u)) {
            return -1;
        }
        hdr_len += 4u + ext_bytes;
    }

    *out_hdr_len = hdr_len;
    *out_seq = read_be16(buf + 2u);
    *out_ssrc = read_be32(buf + 8u);
    return 0;
}

/* RFC 3711 Appendix A ROC estimation */
static int srtp_estimate_roc(uint32_t roc, uint16_t s_l, uint16_t seq, uint32_t *out_v)
{
    if (s_l < 32768u) {
        if ((int32_t)seq - (int32_t)s_l > 32768) {
            if (roc == 0u) {
                return -1;
            }
            *out_v = roc - 1u;
        } else {
            *out_v = roc;
        }
    } else {
        if ((int32_t)s_l - 32768 > (int32_t)seq) {
            if (roc == 0xFFFFFFFFu) {
                return -1;
            }
            *out_v = roc + 1u;
        } else {
            *out_v = roc;
        }
    }
    return 0;
}

static srtp_rtp_ssrc_t *find_rtp_ssrc(srtp_dir_ctx_t *dir, uint32_t ssrc, int create)
{
    srtp_rtp_ssrc_t *free_slot = NULL;
    for (size_t i = 0; i < SRTP_MAX_SSRCS; i++) {
        if (dir->rtp_ssrcs[i].used) {
            if (dir->rtp_ssrcs[i].ssrc == ssrc) {
                return &dir->rtp_ssrcs[i];
            }
        } else if (!free_slot) {
            free_slot = &dir->rtp_ssrcs[i];
        }
    }
    if (create && free_slot) {
        memset(free_slot, 0, sizeof(*free_slot));
        free_slot->used = 1;
        free_slot->ssrc = ssrc;
        return free_slot;
    }
    return NULL;
}

static int has_free_rtp_ssrc(const srtp_dir_ctx_t *dir)
{
    for (size_t i = 0; i < SRTP_MAX_SSRCS; i++) {
        if (!dir->rtp_ssrcs[i].used) {
            return 1;
        }
    }
    return 0;
}

static srtp_rtcp_ssrc_t *find_rtcp_ssrc(srtp_dir_ctx_t *dir, uint32_t ssrc, int create)
{
    srtp_rtcp_ssrc_t *free_slot = NULL;
    for (size_t i = 0; i < SRTP_MAX_SSRCS; i++) {
        if (dir->rtcp_ssrcs[i].used) {
            if (dir->rtcp_ssrcs[i].ssrc == ssrc) {
                return &dir->rtcp_ssrcs[i];
            }
        } else if (!free_slot) {
            free_slot = &dir->rtcp_ssrcs[i];
        }
    }
    if (create && free_slot) {
        memset(free_slot, 0, sizeof(*free_slot));
        free_slot->used = 1;
        free_slot->ssrc = ssrc;
        return free_slot;
    }
    return NULL;
}

static int has_free_rtcp_ssrc(const srtp_dir_ctx_t *dir)
{
    for (size_t i = 0; i < SRTP_MAX_SSRCS; i++) {
        if (!dir->rtcp_ssrcs[i].used) {
            return 1;
        }
    }
    return 0;
}

static void srtp_dir_init_empty(srtp_dir_ctx_t *dir)
{
#if defined(TAILRTC_CRYPTO_OPENSSL)
    dir->rtp_aes = NULL;
    dir->rtcp_aes = NULL;
    dir->rtp_hmac = NULL;
    dir->rtcp_hmac = NULL;
    dir->hmac_alg = NULL;
#else
    mbedtls_aes_init(&dir->rtp_aes);
    mbedtls_aes_init(&dir->rtcp_aes);
    mbedtls_md_init(&dir->rtp_hmac);
    mbedtls_md_init(&dir->rtcp_hmac);
#endif
}

static void srtp_dir_free(srtp_dir_ctx_t *dir)
{
#if defined(TAILRTC_CRYPTO_OPENSSL)
    EVP_CIPHER_CTX_free(dir->rtp_aes);
    EVP_CIPHER_CTX_free(dir->rtcp_aes);
    EVP_MAC_CTX_free(dir->rtp_hmac);
    EVP_MAC_CTX_free(dir->rtcp_hmac);
    EVP_MAC_free(dir->hmac_alg);
#else
    mbedtls_aes_free(&dir->rtp_aes);
    mbedtls_aes_free(&dir->rtcp_aes);
    mbedtls_md_free(&dir->rtp_hmac);
    mbedtls_md_free(&dir->rtcp_hmac);
#endif
    tailrtc_zeroize(dir, sizeof(*dir));
}

static int srtp_dir_setup(srtp_dir_ctx_t *dir, const uint8_t master_key_salt[30])
{
    const uint8_t *master_key = master_key_salt;
    const uint8_t *master_salt = master_key_salt + SRTP_MASTER_KEY_LEN;

#if defined(TAILRTC_CRYPTO_OPENSSL)
    srtp_aes_ctx_t master_aes = EVP_CIPHER_CTX_new();
#else
    srtp_aes_ctx_t master_aes;
    mbedtls_aes_init(&master_aes);
#endif

    uint8_t rtp_enc_key[SRTP_SESSION_KEY_LEN];
    uint8_t rtp_auth_key[SRTP_AUTH_KEY_LEN];
    uint8_t rtcp_enc_key[SRTP_SESSION_KEY_LEN];
    uint8_t rtcp_auth_key[SRTP_AUTH_KEY_LEN];
    int ok = 0;

    do {
#if defined(TAILRTC_CRYPTO_OPENSSL)
        if (!master_aes ||
            EVP_EncryptInit_ex2(master_aes, EVP_aes_128_ctr(), master_key, NULL, NULL) != 1) {
            break;
        }
#else
        if (mbedtls_aes_setkey_enc(&master_aes, master_key, SRTP_MASTER_KEY_LEN * 8u) != 0) {
            break;
        }
#endif
        if (srtp_kdf(&master_aes, master_salt, SRTP_LABEL_RTP_ENC, rtp_enc_key, sizeof(rtp_enc_key)) != 0 ||
            srtp_kdf(&master_aes, master_salt, SRTP_LABEL_RTP_AUTH, rtp_auth_key, sizeof(rtp_auth_key)) != 0 ||
            srtp_kdf(&master_aes, master_salt, SRTP_LABEL_RTP_SALT, dir->rtp_salt, sizeof(dir->rtp_salt)) != 0 ||
            srtp_kdf(&master_aes, master_salt, SRTP_LABEL_RTCP_ENC, rtcp_enc_key, sizeof(rtcp_enc_key)) != 0 ||
            srtp_kdf(&master_aes, master_salt, SRTP_LABEL_RTCP_AUTH, rtcp_auth_key, sizeof(rtcp_auth_key)) != 0 ||
            srtp_kdf(&master_aes, master_salt, SRTP_LABEL_RTCP_SALT, dir->rtcp_salt, sizeof(dir->rtcp_salt)) != 0) {
            break;
        }

#if defined(TAILRTC_CRYPTO_OPENSSL)
        dir->rtp_aes = EVP_CIPHER_CTX_new();
        dir->rtcp_aes = EVP_CIPHER_CTX_new();
        if (!dir->rtp_aes || !dir->rtcp_aes ||
            EVP_EncryptInit_ex2(dir->rtp_aes, EVP_aes_128_ctr(), rtp_enc_key, NULL, NULL) != 1 ||
            EVP_EncryptInit_ex2(dir->rtcp_aes, EVP_aes_128_ctr(), rtcp_enc_key, NULL, NULL) != 1) {
            break;
        }
        dir->hmac_alg = EVP_MAC_fetch(NULL, "HMAC", NULL);
        if (!dir->hmac_alg) {
            break;
        }
        dir->rtp_hmac = EVP_MAC_CTX_new(dir->hmac_alg);
        dir->rtcp_hmac = EVP_MAC_CTX_new(dir->hmac_alg);
        if (!dir->rtp_hmac || !dir->rtcp_hmac) {
            break;
        }
        OSSL_PARAM params[2];
        params[0] = OSSL_PARAM_construct_utf8_string(OSSL_MAC_PARAM_DIGEST, (char *)"SHA1", 0u);
        params[1] = OSSL_PARAM_construct_end();
        if (EVP_MAC_init(dir->rtp_hmac, rtp_auth_key, sizeof(rtp_auth_key), params) != 1 ||
            EVP_MAC_init(dir->rtcp_hmac, rtcp_auth_key, sizeof(rtcp_auth_key), params) != 1) {
            break;
        }
#else
        if (mbedtls_aes_setkey_enc(&dir->rtp_aes, rtp_enc_key, SRTP_SESSION_KEY_LEN * 8u) != 0 ||
            mbedtls_aes_setkey_enc(&dir->rtcp_aes, rtcp_enc_key, SRTP_SESSION_KEY_LEN * 8u) != 0) {
            break;
        }

        const mbedtls_md_info_t *sha1_info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA1);
        if (!sha1_info) {
            break;
        }
        if (mbedtls_md_setup(&dir->rtp_hmac, sha1_info, 1) != 0 ||
            mbedtls_md_setup(&dir->rtcp_hmac, sha1_info, 1) != 0) {
            break;
        }
        if (mbedtls_md_hmac_starts(&dir->rtp_hmac, rtp_auth_key, sizeof(rtp_auth_key)) != 0 ||
            mbedtls_md_hmac_starts(&dir->rtcp_hmac, rtcp_auth_key, sizeof(rtcp_auth_key)) != 0) {
            break;
        }
#endif

        ok = 1;
    } while (0);

#if defined(TAILRTC_CRYPTO_OPENSSL)
    EVP_CIPHER_CTX_free(master_aes);
#else
    mbedtls_aes_free(&master_aes);
#endif
    tailrtc_zeroize(rtp_enc_key, sizeof(rtp_enc_key));
    tailrtc_zeroize(rtp_auth_key, sizeof(rtp_auth_key));
    tailrtc_zeroize(rtcp_enc_key, sizeof(rtcp_enc_key));
    tailrtc_zeroize(rtcp_auth_key, sizeof(rtcp_auth_key));
    return ok ? 0 : -1;
}

int tailrtc_srtp_global_init(void)
{
    return 0;
}

tailrtc_srtp_t *tailrtc_srtp_create(const tailrtc_srtp_keys_t *keys)
{
    if (!keys || keys->local_key_len < 30u || keys->remote_key_len < 30u) {
        return NULL;
    }

    tailrtc_srtp_t *s = (tailrtc_srtp_t *)calloc(1, sizeof(*s));
    if (!s) {
        return NULL;
    }

    srtp_dir_init_empty(&s->tx);
    srtp_dir_init_empty(&s->rx);
    tailrtc_mutex_init(&s->tx_lock);
    tailrtc_mutex_init(&s->rx_lock);

    if (srtp_dir_setup(&s->tx, keys->local_key) != 0 ||
        srtp_dir_setup(&s->rx, keys->remote_key) != 0) {
        tailrtc_srtp_destroy(s);
        return NULL;
    }

    return s;
}

void tailrtc_srtp_destroy(tailrtc_srtp_t *srtp)
{
    if (!srtp) {
        return;
    }
    srtp_dir_free(&srtp->tx);
    srtp_dir_free(&srtp->rx);
    tailrtc_mutex_destroy(&srtp->tx_lock);
    tailrtc_mutex_destroy(&srtp->rx_lock);
    tailrtc_zeroize(srtp, sizeof(*srtp));
    free(srtp);
}

int tailrtc_srtp_protect_rtp(tailrtc_srtp_t *srtp, uint8_t *buf, int *len_io, int max_cap)
{
    if (!srtp || !buf || !len_io || *len_io < 12 ||
        max_cap < (int)SRTP_AUTH_TAG_LEN || *len_io > max_cap - (int)SRTP_AUTH_TAG_LEN) {
        return -1;
    }

    size_t pkt_len = (size_t)*len_io;
    size_t hdr_len = 0u;
    uint16_t seq = 0u;
    uint32_t ssrc = 0u;
    if (srtp_parse_rtp_header(buf, pkt_len, &hdr_len, &seq, &ssrc) != 0) {
        return -1;
    }

    tailrtc_mutex_lock(&srtp->tx_lock);

    srtp_rtp_ssrc_t *slot = find_rtp_ssrc(&srtp->tx, ssrc, 1);
    if (!slot) {
        tailrtc_mutex_unlock(&srtp->tx_lock);
        return -1;
    }

    uint32_t v = 0u;
    int64_t delta = 0;
    if (slot->initialized) {
        if (srtp_estimate_roc(slot->roc, slot->s_l, seq, &v) != 0) {
            tailrtc_mutex_unlock(&srtp->tx_lock);
            return -1;
        }
        uint64_t pkt_idx_chk = ((uint64_t)v << 16) | (uint64_t)seq;
        uint64_t top_idx = ((uint64_t)slot->roc << 16) | (uint64_t)slot->s_l;
        delta = (int64_t)pkt_idx_chk - (int64_t)top_idx;
        if (delta <= -(int64_t)SRTP_REPLAY_WINDOW) {
            tailrtc_mutex_unlock(&srtp->tx_lock);
            return -1;
        }
        if (delta <= 0) {
            unsigned shift = (unsigned)(-delta);
            if (((slot->replay_mask >> shift) & 1ULL) != 0ULL) {
                tailrtc_mutex_unlock(&srtp->tx_lock);
                return -1;
            }
        }
    }

    uint64_t pkt_idx = ((uint64_t)v << 16) | (uint64_t)seq;

    int rc = srtp_ctr_crypt_inplace(&srtp->tx.rtp_aes, srtp->tx.rtp_salt,
                                    ssrc, pkt_idx,
                                    buf + hdr_len, pkt_len - hdr_len);
    if (rc == 0) {
        rc = srtp_compute_rtp_tag(&srtp->tx.rtp_hmac, buf, pkt_len, v, buf + pkt_len);
    }

    if (rc == 0) {
        if (!slot->initialized) {
            slot->initialized = 1;
            slot->roc = v;
            slot->s_l = seq;
            slot->replay_mask = 1ULL;
        } else if (delta > 0) {
            slot->roc = v;
            slot->s_l = seq;
            if ((uint64_t)delta >= SRTP_REPLAY_WINDOW) {
                slot->replay_mask = 1ULL;
            } else {
                slot->replay_mask = (slot->replay_mask << (unsigned)delta) | 1ULL;
            }
        } else {
            unsigned shift = (unsigned)(-delta);
            slot->replay_mask |= (1ULL << shift);
        }
        *len_io = (int)(pkt_len + SRTP_AUTH_TAG_LEN);
    }

    tailrtc_mutex_unlock(&srtp->tx_lock);
    return rc;
}

int tailrtc_srtp_unprotect_rtp(tailrtc_srtp_t *srtp, uint8_t *buf, int *len_io)
{
    if (!srtp || !buf || !len_io || *len_io < (int)(12u + SRTP_AUTH_TAG_LEN)) {
        return -1;
    }

    size_t total_len = (size_t)*len_io;
    size_t auth_len = total_len - SRTP_AUTH_TAG_LEN;
    size_t hdr_len = 0u;
    uint16_t seq = 0u;
    uint32_t ssrc = 0u;
    if (srtp_parse_rtp_header(buf, auth_len, &hdr_len, &seq, &ssrc) != 0) {
        return -1;
    }

    tailrtc_mutex_lock(&srtp->rx_lock);

    srtp_rtp_ssrc_t *slot = find_rtp_ssrc(&srtp->rx, ssrc, 0);
    if (!slot && !has_free_rtp_ssrc(&srtp->rx)) {
        tailrtc_mutex_unlock(&srtp->rx_lock);
        return -1;
    }

    uint32_t v = 0u;
    int64_t delta = 0;
    if (slot && slot->initialized) {
        if (srtp_estimate_roc(slot->roc, slot->s_l, seq, &v) != 0) {
            tailrtc_mutex_unlock(&srtp->rx_lock);
            return -1;
        }
        uint64_t pkt_idx = ((uint64_t)v << 16) | (uint64_t)seq;
        uint64_t top_idx = ((uint64_t)slot->roc << 16) | (uint64_t)slot->s_l;
        delta = (int64_t)pkt_idx - (int64_t)top_idx;
        if (delta <= -(int64_t)SRTP_REPLAY_WINDOW) {
            tailrtc_mutex_unlock(&srtp->rx_lock);
            return -1;
        }
        if (delta <= 0) {
            unsigned shift = (unsigned)(-delta);
            if (((slot->replay_mask >> shift) & 1ULL) != 0ULL) {
                tailrtc_mutex_unlock(&srtp->rx_lock);
                return -1;
            }
        }
    }

    /* Verify HMAC-SHA1-80 tag in constant time BEFORE decrypting or updating state */
    uint8_t expected_tag[SRTP_AUTH_TAG_LEN];
    if (srtp_compute_rtp_tag(&srtp->rx.rtp_hmac, buf, auth_len, v, expected_tag) != 0 ||
        ct_memcmp(expected_tag, buf + auth_len, SRTP_AUTH_TAG_LEN) != 0) {
        tailrtc_zeroize(expected_tag, sizeof(expected_tag));
        tailrtc_mutex_unlock(&srtp->rx_lock);
        return -1;
    }
    tailrtc_zeroize(expected_tag, sizeof(expected_tag));

    uint64_t pkt_idx = ((uint64_t)v << 16) | (uint64_t)seq;
    if (srtp_ctr_crypt_inplace(&srtp->rx.rtp_aes, srtp->rx.rtp_salt,
                               ssrc, pkt_idx,
                               buf + hdr_len, auth_len - hdr_len) != 0) {
        tailrtc_mutex_unlock(&srtp->rx_lock);
        return -1;
    }

    /* Commit SSRC state and replay window only after authentication & decryption succeed */
    if (!slot) {
        slot = find_rtp_ssrc(&srtp->rx, ssrc, 1);
    }
    if (slot) {
        if (!slot->initialized) {
            slot->initialized = 1;
            slot->roc = v;
            slot->s_l = seq;
            slot->replay_mask = 1ULL;
        } else if (delta > 0) {
            slot->roc = v;
            slot->s_l = seq;
            if ((uint64_t)delta >= SRTP_REPLAY_WINDOW) {
                slot->replay_mask = 1ULL;
            } else {
                slot->replay_mask = (slot->replay_mask << (unsigned)delta) | 1ULL;
            }
        } else {
            unsigned shift = (unsigned)(-delta);
            slot->replay_mask |= (1ULL << shift);
        }
    }

    *len_io = (int)auth_len;
    tailrtc_mutex_unlock(&srtp->rx_lock);
    return 0;
}

int tailrtc_srtp_protect_rtcp(tailrtc_srtp_t *srtp, uint8_t *buf, int *len_io, int max_cap)
{
    if (!srtp || !buf || !len_io || *len_io < 8 ||
        max_cap < (int)SRTCP_TRAILER_LEN || *len_io > max_cap - (int)SRTCP_TRAILER_LEN) {
        return -1;
    }
    if ((buf[0] >> 6) != 2u) {
        return -1;
    }

    size_t rtcp_len = (size_t)*len_io;
    uint32_t ssrc = read_be32(buf + 4u);

    tailrtc_mutex_lock(&srtp->tx_lock);

    srtp_rtcp_ssrc_t *slot = find_rtcp_ssrc(&srtp->tx, ssrc, 1);
    if (!slot || slot->next_index >= 0x80000000u) {
        tailrtc_mutex_unlock(&srtp->tx_lock);
        return -1;
    }

    uint32_t srtcp_index = slot->next_index;
    int rc = srtp_ctr_crypt_inplace(&srtp->tx.rtcp_aes, srtp->tx.rtcp_salt,
                                    ssrc, (uint64_t)srtcp_index,
                                    buf + 8u, rtcp_len - 8u);
    if (rc == 0) {
        write_be32(buf + rtcp_len, 0x80000000u | srtcp_index);
        rc = srtp_compute_rtcp_tag(&srtp->tx.rtcp_hmac, buf, rtcp_len + SRTCP_INDEX_LEN,
                                   buf + rtcp_len + SRTCP_INDEX_LEN);
    }

    if (rc == 0) {
        slot->initialized = 1;
        slot->next_index = srtcp_index + 1u;
        *len_io = (int)(rtcp_len + SRTCP_TRAILER_LEN);
    }

    tailrtc_mutex_unlock(&srtp->tx_lock);
    return rc;
}

int tailrtc_srtp_unprotect_rtcp(tailrtc_srtp_t *srtp, uint8_t *buf, int *len_io)
{
    if (!srtp || !buf || !len_io || *len_io < (int)(8u + SRTCP_TRAILER_LEN)) {
        return -1;
    }
    if ((buf[0] >> 6) != 2u) {
        return -1;
    }

    size_t total_len = (size_t)*len_io;
    size_t auth_len = total_len - SRTP_AUTH_TAG_LEN;
    size_t rtcp_len = auth_len - SRTCP_INDEX_LEN;
    uint32_t ssrc = read_be32(buf + 4u);
    uint32_t e_and_index = read_be32(buf + rtcp_len);
    int encrypted = (e_and_index & 0x80000000u) != 0u;
    if (!encrypted) {
        return -1;
    }
    uint32_t srtcp_index = e_and_index & 0x7FFFFFFFu;

    tailrtc_mutex_lock(&srtp->rx_lock);

    srtp_rtcp_ssrc_t *slot = find_rtcp_ssrc(&srtp->rx, ssrc, 0);
    if (!slot && !has_free_rtcp_ssrc(&srtp->rx)) {
        tailrtc_mutex_unlock(&srtp->rx_lock);
        return -1;
    }

    int64_t delta = 0;
    if (slot && slot->initialized) {
        delta = (int64_t)srtcp_index - (int64_t)slot->max_index;
        if (delta <= -(int64_t)SRTP_REPLAY_WINDOW) {
            tailrtc_mutex_unlock(&srtp->rx_lock);
            return -1;
        }
        if (delta <= 0) {
            unsigned shift = (unsigned)(-delta);
            if (((slot->replay_mask >> shift) & 1ULL) != 0ULL) {
                tailrtc_mutex_unlock(&srtp->rx_lock);
                return -1;
            }
        }
    }

    /* Verify HMAC-SHA1-80 tag in constant time BEFORE decrypting or updating state */
    uint8_t expected_tag[SRTP_AUTH_TAG_LEN];
    if (srtp_compute_rtcp_tag(&srtp->rx.rtcp_hmac, buf, auth_len, expected_tag) != 0 ||
        ct_memcmp(expected_tag, buf + auth_len, SRTP_AUTH_TAG_LEN) != 0) {
        tailrtc_zeroize(expected_tag, sizeof(expected_tag));
        tailrtc_mutex_unlock(&srtp->rx_lock);
        return -1;
    }
    tailrtc_zeroize(expected_tag, sizeof(expected_tag));

    if (rtcp_len > 8u) {
        if (srtp_ctr_crypt_inplace(&srtp->rx.rtcp_aes, srtp->rx.rtcp_salt,
                                   ssrc, (uint64_t)srtcp_index,
                                   buf + 8u, rtcp_len - 8u) != 0) {
            tailrtc_mutex_unlock(&srtp->rx_lock);
            return -1;
        }
    }

    /* Commit SSRC state and replay window only after authentication & decryption succeed */
    if (!slot) {
        slot = find_rtcp_ssrc(&srtp->rx, ssrc, 1);
    }
    if (slot) {
        if (!slot->initialized) {
            slot->initialized = 1;
            slot->max_index = srtcp_index;
            slot->replay_mask = 1ULL;
        } else if (delta > 0) {
            slot->max_index = srtcp_index;
            if ((uint64_t)delta >= SRTP_REPLAY_WINDOW) {
                slot->replay_mask = 1ULL;
            } else {
                slot->replay_mask = (slot->replay_mask << (unsigned)delta) | 1ULL;
            }
        } else {
            unsigned shift = (unsigned)(-delta);
            slot->replay_mask |= (1ULL << shift);
        }
    }

    *len_io = (int)rtcp_len;
    tailrtc_mutex_unlock(&srtp->rx_lock);
    return 0;
}
