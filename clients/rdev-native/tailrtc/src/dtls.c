#define MBEDTLS_ALLOW_PRIVATE_ACCESS

#include "tailrtc_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <mbedtls/ecdsa.h>
#include <mbedtls/ecp.h>
#include <mbedtls/pk.h>
#include <mbedtls/platform_util.h>
#include <mbedtls/sha256.h>
#include <mbedtls/ssl.h>
#include <mbedtls/timing.h>
#include <mbedtls/x509_crt.h>

#define DTLS_RX_QUEUE_CAP 32u
#define DTLS_RX_PKT_MAX   2048u
#define DTLS_CH_REASM_MAX 8192u
#define DTLS_REC_HDR_LEN  13u
#define DTLS_HS_HDR_LEN   12u

typedef struct dtls_rx_pkt_s {
    uint8_t data[DTLS_RX_PKT_MAX];
    size_t len;
} dtls_rx_pkt_t;

/* Lazily allocated only while reassembling a fragmented DTLS ClientHello
 * (freed immediately once handed to Mbed TLS; 0 bytes steady-state overhead). */
typedef struct dtls_ch_reasm_s {
    int ready;
    uint16_t msg_seq;
    uint32_t total_len;
    uint32_t received;
    uint64_t min_rec_seq;
    size_t record_len;
    uint8_t bitmap[(DTLS_CH_REASM_MAX + 7u) / 8u];
    uint8_t record[DTLS_REC_HDR_LEN + DTLS_HS_HDR_LEN + DTLS_CH_REASM_MAX];
} dtls_ch_reasm_t;

struct tailrtc_dtls_s {
    mbedtls_pk_context key;
    mbedtls_x509_crt cert;
    mbedtls_ssl_config conf;
    mbedtls_ssl_context ssl;
    mbedtls_timing_delay_context timer;

    char local_fp[96];
    char expected_remote_fp[96];

    int started;
    int is_server;
    int connected;
    int failed;

    tailrtc_dtls_send_cb_t send_cb;
    void *send_ctx;

    dtls_rx_pkt_t rx_queue[DTLS_RX_QUEUE_CAP];
    uint32_t rx_head;
    uint32_t rx_tail;

    dtls_ch_reasm_t *ch;

    /* Single-datagram pending TX buffer for Mbed TLS WANT_WRITE retry contract */
    uint8_t pending_tx[1500];
    size_t pending_tx_len;

    int has_exported_keys;
    uint8_t master_secret[48];
    uint8_t randbytes[64];
    mbedtls_tls_prf_types tls_prf_type;
};

#if defined(_WIN32)
#define DTLS_RNG_FN     tailrtc_cng_random
#define DTLS_RNG_CTX(d) NULL
#elif defined(__APPLE__)
#define DTLS_RNG_FN     tailrtc_apple_random
#define DTLS_RNG_CTX(d) NULL
#else
#define DTLS_RNG_FN     tailrtc_linux_random
#define DTLS_RNG_CTX(d) NULL
#endif

static const mbedtls_ssl_srtp_profile k_srtp_profiles[] = {
    MBEDTLS_TLS_SRTP_AES128_CM_HMAC_SHA1_80,
    MBEDTLS_TLS_SRTP_UNSET
};

static int format_sha256_fp(const uint8_t *der, size_t der_len, char out[96])
{
    uint8_t digest[32] = {0};
    out[0] = '\0';
    if (!der || der_len == 0u || mbedtls_sha256(der, der_len, digest, 0) != 0) {
        return -1;
    }
    size_t pos = 0;
    for (int i = 0; i < 32; i++) {
        int n = snprintf(out + pos, 96u - pos, i == 0 ? "%02X" : ":%02X", digest[i]);
        if (n < 0 || (size_t)n >= 96u - pos) {
            out[0] = '\0';
            return -1;
        }
        pos += (size_t)n;
    }
    out[pos] = '\0';
    return 0;
}

static void dtls_export_keys_cb(void *p_expkey,
                                mbedtls_ssl_key_export_type type,
                                const unsigned char *secret,
                                size_t secret_len,
                                const unsigned char client_random[32],
                                const unsigned char server_random[32],
                                mbedtls_tls_prf_types tls_prf_type)
{
    tailrtc_dtls_t *dtls = (tailrtc_dtls_t *)p_expkey;
    if (!dtls || type != MBEDTLS_SSL_KEY_EXPORT_TLS12_MASTER_SECRET || secret_len != 48u) {
        return;
    }
    memcpy(dtls->master_secret, secret, 48u);
    memcpy(dtls->randbytes, client_random, 32u);
    memcpy(dtls->randbytes + 32u, server_random, 32u);
    dtls->tls_prf_type = tls_prf_type;
    dtls->has_exported_keys = 1;
}

static int dtls_bio_send(void *ctx, const unsigned char *buf, size_t len)
{
    tailrtc_dtls_t *dtls = (tailrtc_dtls_t *)ctx;
    if (!dtls || !dtls->send_cb) {
        return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    }
    int n = dtls->send_cb(dtls->send_ctx, buf, len);
    if (n < 0) {
        return MBEDTLS_ERR_SSL_WANT_WRITE;
    }
    return n;
}

static int dtls_bio_recv(void *ctx, unsigned char *buf, size_t len)
{
    tailrtc_dtls_t *dtls = (tailrtc_dtls_t *)ctx;
    if (!dtls) {
        return MBEDTLS_ERR_SSL_WANT_READ;
    }
    if (dtls->ch && dtls->ch->ready) {
        size_t n = dtls->ch->record_len;
        if (n > len) {
            n = len;
        }
        memcpy(buf, dtls->ch->record, n);
        free(dtls->ch);
        dtls->ch = NULL;
        return (int)n;
    }
    if (dtls->rx_tail == dtls->rx_head) {
        return MBEDTLS_ERR_SSL_WANT_READ;
    }
    dtls_rx_pkt_t *pkt = &dtls->rx_queue[dtls->rx_tail % DTLS_RX_QUEUE_CAP];
    size_t copy_len = pkt->len < len ? pkt->len : len;
    memcpy(buf, pkt->data, copy_len);
    dtls->rx_tail++;
    return (int)copy_len;
}

typedef struct der_writer_s {
    uint8_t *buf;
    size_t pos;
    int err;
} der_writer_t;

static void der_put_bytes(der_writer_t *w, const uint8_t *src, size_t len)
{
    if (w->err || len > w->pos) {
        w->err = 1;
        return;
    }
    w->pos -= len;
    if (len > 0u) {
        memcpy(w->buf + w->pos, src, len);
    }
}

static void der_put_u8(der_writer_t *w, uint8_t v)
{
    der_put_bytes(w, &v, 1u);
}

static void der_put_len(der_writer_t *w, size_t len)
{
    if (len < 0x80u) {
        der_put_u8(w, (uint8_t)len);
    } else if (len <= 0xFFu) {
        der_put_u8(w, (uint8_t)len);
        der_put_u8(w, 0x81u);
    } else if (len <= 0xFFFFu) {
        der_put_u8(w, (uint8_t)(len & 0xFFu));
        der_put_u8(w, (uint8_t)(len >> 8));
        der_put_u8(w, 0x82u);
    } else {
        w->err = 1;
    }
}

static void der_put_tlv(der_writer_t *w, uint8_t tag, const uint8_t *val, size_t len)
{
    der_put_bytes(w, val, len);
    der_put_len(w, len);
    der_put_u8(w, tag);
}

static void der_wrap(der_writer_t *w, uint8_t tag, size_t end_pos)
{
    if (w->err || end_pos < w->pos) {
        w->err = 1;
        return;
    }
    der_put_len(w, end_pos - w->pos);
    der_put_u8(w, tag);
}

static void der_put_bit_string(der_writer_t *w, const uint8_t *bits, size_t len)
{
    size_t end = w->pos;
    der_put_bytes(w, bits, len);
    der_put_u8(w, 0x00u); /* 0 unused bits */
    der_wrap(w, 0x03u, end);
}

static int dtls_generate_self_signed_cert(tailrtc_dtls_t *dtls)
{
    /* RFC 5280 / 5758 fixed DER fragments for P-256 + ecdsa-with-SHA256 */
    static const uint8_t k_v3_version[] = { 0xA0, 0x03, 0x02, 0x01, 0x02 };
    static const uint8_t k_sig_alg_ecdsa_sha256[] = {
        /* SEQUENCE { OID 1.2.840.10045.4.3.2 (ecdsa-with-SHA256) } */
        0x30, 0x0A, 0x06, 0x08, 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x04, 0x03, 0x02
    };
    static const uint8_t k_name_cn_tailrtc[] = {
        /* SEQUENCE { SET { SEQUENCE { OID 2.5.4.3 (CN), UTF8String "TailRTC" } } } */
        0x30, 0x12, 0x31, 0x10, 0x30, 0x0E, 0x06, 0x03, 0x55, 0x04, 0x03,
        0x0C, 0x07, 'T',  'a',  'i',  'l',  'R',  'T',  'C'
    };
    static const uint8_t k_spki_alg_p256[] = {
        /* SEQUENCE { OID 1.2.840.10045.2.1 (ecPublicKey), OID 1.2.840.10045.3.1.7 (prime256v1) } */
        0x30, 0x13,
        0x06, 0x07, 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x02, 0x01,
        0x06, 0x08, 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x07
    };
    static const uint8_t k_not_before[] = "200101000000Z";
    static const uint8_t k_not_after[]  = "491231235959Z";

    int rc = mbedtls_pk_setup(&dtls->key, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY));
    if (rc != 0) {
        return -1;
    }
    mbedtls_ecp_keypair *ec = mbedtls_pk_ec(dtls->key);
    rc = mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1,
                             ec,
                             DTLS_RNG_FN,
                             DTLS_RNG_CTX(dtls));
    if (rc != 0) {
        return -1;
    }

    uint8_t pub[65];
    size_t pub_len = 0u;
    rc = mbedtls_ecp_point_write_binary(&ec->grp, &ec->Q,
                                        MBEDTLS_ECP_PF_UNCOMPRESSED,
                                        &pub_len, pub, sizeof(pub));
    if (rc != 0 || pub_len != sizeof(pub)) {
        return -1;
    }

    uint8_t serial[8];
    if (DTLS_RNG_FN(DTLS_RNG_CTX(dtls), serial, sizeof(serial)) != 0) {
        return -1;
    }
    /* Positive non-zero canonical DER INTEGER (MSB=0, first byte >= 0x01) */
    serial[0] = (uint8_t)((serial[0] & 0x7Fu) | 0x01u);

    /* Build TBSCertificate in reverse order */
    uint8_t tbs_buf[512];
    der_writer_t tbs = { tbs_buf, sizeof(tbs_buf), 0 };
    size_t tbs_end = tbs.pos;

    /* subjectPublicKeyInfo */
    size_t spki_end = tbs.pos;
    der_put_bit_string(&tbs, pub, pub_len);
    der_put_bytes(&tbs, k_spki_alg_p256, sizeof(k_spki_alg_p256));
    der_wrap(&tbs, 0x30u, spki_end);

    /* subject */
    der_put_bytes(&tbs, k_name_cn_tailrtc, sizeof(k_name_cn_tailrtc));

    /* validity */
    size_t val_end = tbs.pos;
    der_put_tlv(&tbs, 0x17u, k_not_after, sizeof(k_not_after) - 1u);
    der_put_tlv(&tbs, 0x17u, k_not_before, sizeof(k_not_before) - 1u);
    der_wrap(&tbs, 0x30u, val_end);

    /* issuer, signature, serialNumber, version */
    der_put_bytes(&tbs, k_name_cn_tailrtc, sizeof(k_name_cn_tailrtc));
    der_put_bytes(&tbs, k_sig_alg_ecdsa_sha256, sizeof(k_sig_alg_ecdsa_sha256));
    der_put_tlv(&tbs, 0x02u, serial, sizeof(serial));
    der_put_bytes(&tbs, k_v3_version, sizeof(k_v3_version));
    der_wrap(&tbs, 0x30u, tbs_end);

    if (tbs.err) {
        return -1;
    }

    const uint8_t *tbs_ptr = tbs_buf + tbs.pos;
    size_t tbs_len = sizeof(tbs_buf) - tbs.pos;

    uint8_t hash[32];
    if (mbedtls_sha256(tbs_ptr, tbs_len, hash, 0) != 0) {
        return -1;
    }

    uint8_t sig[MBEDTLS_ECDSA_MAX_LEN];
    size_t sig_len = 0u;
    rc = mbedtls_pk_sign(&dtls->key, MBEDTLS_MD_SHA256,
                         hash, sizeof(hash),
                         sig, sizeof(sig), &sig_len,
                         DTLS_RNG_FN, DTLS_RNG_CTX(dtls));
    if (rc != 0 || sig_len == 0u) {
        return -1;
    }

    /* Wrap Certificate ::= SEQUENCE { tbsCertificate, signatureAlgorithm, signatureValue } */
    uint8_t cert_buf[640];
    der_writer_t cert = { cert_buf, sizeof(cert_buf), 0 };
    size_t cert_end = cert.pos;
    der_put_bit_string(&cert, sig, sig_len);
    der_put_bytes(&cert, k_sig_alg_ecdsa_sha256, sizeof(k_sig_alg_ecdsa_sha256));
    der_put_bytes(&cert, tbs_ptr, tbs_len);
    der_wrap(&cert, 0x30u, cert_end);

    if (cert.err) {
        return -1;
    }

    const uint8_t *der_start = cert_buf + cert.pos;
    size_t der_len = sizeof(cert_buf) - cert.pos;
    rc = mbedtls_x509_crt_parse_der(&dtls->cert, der_start, der_len);
    if (rc != 0) {
        return -1;
    }

    if (format_sha256_fp(dtls->cert.raw.p, dtls->cert.raw.len, dtls->local_fp) != 0) {
        return -1;
    }
    return 0;
}

tailrtc_dtls_t *tailrtc_dtls_create(void)
{
    tailrtc_dtls_t *dtls = (tailrtc_dtls_t *)calloc(1, sizeof(*dtls));
    if (!dtls) {
        return NULL;
    }

    mbedtls_pk_init(&dtls->key);
    mbedtls_x509_crt_init(&dtls->cert);
    mbedtls_ssl_config_init(&dtls->conf);
    mbedtls_ssl_init(&dtls->ssl);

    if (dtls_generate_self_signed_cert(dtls) != 0) {
        tailrtc_dtls_destroy(dtls);
        return NULL;
    }

    return dtls;
}

void tailrtc_dtls_destroy(tailrtc_dtls_t *dtls)
{
    if (!dtls) {
        return;
    }
    mbedtls_platform_zeroize(dtls->master_secret, sizeof(dtls->master_secret));
    mbedtls_platform_zeroize(dtls->randbytes, sizeof(dtls->randbytes));
    mbedtls_platform_zeroize(dtls->pending_tx, sizeof(dtls->pending_tx));
    dtls->pending_tx_len = 0u;
    free(dtls->ch);
    dtls->ch = NULL;
    mbedtls_ssl_free(&dtls->ssl);
    mbedtls_ssl_config_free(&dtls->conf);
    mbedtls_x509_crt_free(&dtls->cert);
    mbedtls_pk_free(&dtls->key);
    free(dtls);
}

const char *tailrtc_dtls_fingerprint(const tailrtc_dtls_t *dtls)
{
    return dtls ? dtls->local_fp : "";
}

int tailrtc_dtls_start(tailrtc_dtls_t *dtls,
                       int is_server,
                       const char *expected_remote_fp,
                       tailrtc_dtls_send_cb_t send_cb,
                       void *send_ctx)
{
    if (!dtls || !send_cb) {
        return -1;
    }

    dtls->is_server = is_server ? 1 : 0;
    dtls->send_cb = send_cb;
    dtls->send_ctx = send_ctx;
    dtls->connected = 0;
    dtls->failed = 0;
    dtls->has_exported_keys = 0;
    dtls->rx_head = 0;
    dtls->rx_tail = 0;
    free(dtls->ch);
    dtls->ch = NULL;
    dtls->pending_tx_len = 0u;

    dtls->expected_remote_fp[0] = '\0';
    if (expected_remote_fp) {
        size_t n = strlen(expected_remote_fp);
        if (n >= sizeof(dtls->expected_remote_fp)) {
            n = sizeof(dtls->expected_remote_fp) - 1u;
        }
        for (size_t i = 0; i < n; i++) {
            dtls->expected_remote_fp[i] = (char)toupper((unsigned char)expected_remote_fp[i]);
        }
        dtls->expected_remote_fp[n] = '\0';
    }

#if !defined(MBEDTLS_SSL_CLI_C)
    if (!dtls->is_server) {
        return -1;
    }
    int endpoint = MBEDTLS_SSL_IS_SERVER;
#else
    int endpoint = dtls->is_server ? MBEDTLS_SSL_IS_SERVER : MBEDTLS_SSL_IS_CLIENT;
#endif
    if (mbedtls_ssl_config_defaults(&dtls->conf,
                                    endpoint,
                                    MBEDTLS_SSL_TRANSPORT_DATAGRAM,
                                    MBEDTLS_SSL_PRESET_DEFAULT) != 0) {
        return -1;
    }

    mbedtls_ssl_conf_min_tls_version(&dtls->conf, MBEDTLS_SSL_VERSION_TLS1_2);
    mbedtls_ssl_conf_max_tls_version(&dtls->conf, MBEDTLS_SSL_VERSION_TLS1_2);
    mbedtls_ssl_conf_rng(&dtls->conf, DTLS_RNG_FN, DTLS_RNG_CTX(dtls));
    mbedtls_ssl_conf_authmode(&dtls->conf, MBEDTLS_SSL_VERIFY_OPTIONAL);
    mbedtls_ssl_conf_handshake_timeout(&dtls->conf, 250, 16000);

#ifdef MBEDTLS_SSL_DTLS_HELLO_VERIFY
    if (dtls->is_server) {
        /* WebRTC DTLS server does not require HelloVerifyRequest cookies (ICE validates peer). */
        mbedtls_ssl_conf_dtls_cookies(&dtls->conf, NULL, NULL, NULL);
    }
#endif

    if (mbedtls_ssl_conf_own_cert(&dtls->conf, &dtls->cert, &dtls->key) != 0) {
        return -1;
    }

    if (mbedtls_ssl_conf_dtls_srtp_protection_profiles(&dtls->conf, k_srtp_profiles) != 0) {
        return -1;
    }

    if (mbedtls_ssl_setup(&dtls->ssl, &dtls->conf) != 0) {
        return -1;
    }

    mbedtls_ssl_set_mtu(&dtls->ssl, 1200);
    mbedtls_ssl_set_bio(&dtls->ssl, dtls, dtls_bio_send, dtls_bio_recv, NULL);
    mbedtls_ssl_set_timer_cb(&dtls->ssl, &dtls->timer,
                             mbedtls_timing_set_delay, mbedtls_timing_get_delay);
    mbedtls_ssl_set_export_keys_cb(&dtls->ssl, dtls_export_keys_cb, dtls);

    dtls->started = 1;
    return 0;
}

static int dtls_step_handshake(tailrtc_dtls_t *dtls, tailrtc_srtp_keys_t *out_keys)
{
    if (!dtls || !dtls->started || dtls->failed) {
        return -1;
    }
    if (dtls->connected) {
        return 0;
    }

    int rc = mbedtls_ssl_handshake(&dtls->ssl);
    if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) {
        return 0;
    }
    if (rc != 0) {
        dtls->failed = 1;
        mbedtls_platform_zeroize(dtls->master_secret, sizeof(dtls->master_secret));
        return -2;
    }

    /* Verify peer certificate SHA-256 fingerprint against SDP a=fingerprint (fail closed) */
    const mbedtls_x509_crt *peer_cert = mbedtls_ssl_get_peer_cert(&dtls->ssl);
    if (!peer_cert) {
        dtls->failed = 1;
        mbedtls_platform_zeroize(dtls->master_secret, sizeof(dtls->master_secret));
        return -3;
    }
    char actual_fp[96];
    if (format_sha256_fp(peer_cert->raw.p, peer_cert->raw.len, actual_fp) != 0 ||
        dtls->expected_remote_fp[0] == '\0' ||
        strcmp(actual_fp, dtls->expected_remote_fp) != 0) {
        dtls->failed = 1;
        mbedtls_platform_zeroize(dtls->master_secret, sizeof(dtls->master_secret));
        return -4;
    }

    /* Extract negotiated DTLS-SRTP profile & derive master key + salt */
    mbedtls_dtls_srtp_info srtp_info;
    mbedtls_ssl_get_dtls_srtp_negotiation_result(&dtls->ssl, &srtp_info);
    if (srtp_info.chosen_dtls_srtp_profile != MBEDTLS_TLS_SRTP_AES128_CM_HMAC_SHA1_80) {
        dtls->failed = 1;
        mbedtls_platform_zeroize(dtls->master_secret, sizeof(dtls->master_secret));
        return -5;
    }
    if (!dtls->has_exported_keys) {
        dtls->failed = 1;
        return -6;
    }

    /* RFC 5764 §4.2: AES128_CM_HMAC_SHA1_80 -> 16B key + 14B salt per direction (60B total) */
    uint8_t key_mat[60];
    int prf_rc = mbedtls_ssl_tls_prf(dtls->tls_prf_type,
                                     dtls->master_secret, sizeof(dtls->master_secret),
                                     "EXTRACTOR-dtls_srtp",
                                     dtls->randbytes, sizeof(dtls->randbytes),
                                     key_mat, sizeof(key_mat));
    mbedtls_platform_zeroize(dtls->master_secret, sizeof(dtls->master_secret));
    mbedtls_platform_zeroize(dtls->randbytes, sizeof(dtls->randbytes));
    dtls->has_exported_keys = 0;

    if (prf_rc != 0) {
        mbedtls_platform_zeroize(key_mat, sizeof(key_mat));
        dtls->failed = 1;
        return -7;
    }

    if (out_keys) {
        memset(out_keys, 0, sizeof(*out_keys));
        out_keys->profile = srtp_info.chosen_dtls_srtp_profile;
        out_keys->local_key_len = 30u;
        out_keys->remote_key_len = 30u;
        if (dtls->is_server) {
            /* local = server_write_key(16) || server_write_salt(14) */
            memcpy(out_keys->local_key, key_mat + 16, 16);
            memcpy(out_keys->local_key + 16, key_mat + 46, 14);
            /* remote = client_write_key(16) || client_write_salt(14) */
            memcpy(out_keys->remote_key, key_mat + 0, 16);
            memcpy(out_keys->remote_key + 16, key_mat + 32, 14);
        } else {
            memcpy(out_keys->local_key, key_mat + 0, 16);
            memcpy(out_keys->local_key + 16, key_mat + 32, 14);
            memcpy(out_keys->remote_key, key_mat + 16, 16);
            memcpy(out_keys->remote_key + 16, key_mat + 46, 14);
        }
    }
    mbedtls_platform_zeroize(key_mat, sizeof(key_mat));

    dtls->connected = 1;
    return 1;
}

/* Returns: 0 = not a fragmented ClientHello (process normally),
 *          1 = fragment(s) buffered (need more fragments),
 *          2 = full ClientHello reassembled into dtls->ch->record (ready to step). */
static int dtls_try_reassemble_client_hello(tailrtc_dtls_t *dtls,
                                            const uint8_t *buf,
                                            size_t len)
{
    if (!dtls->is_server || dtls->connected || len < DTLS_REC_HDR_LEN + DTLS_HS_HDR_LEN) {
        return 0;
    }

    int handled_any = 0;
    size_t off = 0;
    while (off + DTLS_REC_HDR_LEN <= len) {
        const uint8_t *rec = buf + off;
        uint16_t rec_len = (uint16_t)(((uint16_t)rec[11] << 8) | rec[12]);
        if ((size_t)DTLS_REC_HDR_LEN + rec_len > len - off) {
            return handled_any ? 1 : 0;
        }
        uint16_t epoch = (uint16_t)(((uint16_t)rec[3] << 8) | rec[4]);
        if (rec[0] != 0x16u || epoch != 0u || rec_len < DTLS_HS_HDR_LEN) {
            return handled_any ? 1 : 0;
        }

        /* Walk handshake messages/fragments inside this DTLS record */
        size_t hs_off = DTLS_REC_HDR_LEN;
        size_t rec_end = (size_t)DTLS_REC_HDR_LEN + rec_len;
        while (hs_off + DTLS_HS_HDR_LEN <= rec_end) {
            const uint8_t *hs = rec + hs_off;
            if (hs[0] != 0x01u) {
                return handled_any ? 1 : 0;
            }
            uint32_t total_len = ((uint32_t)hs[1] << 16) | ((uint32_t)hs[2] << 8) | hs[3];
            uint16_t msg_seq   = (uint16_t)(((uint16_t)hs[4] << 8) | hs[5]);
            uint32_t frag_off  = ((uint32_t)hs[6] << 16) | ((uint32_t)hs[7] << 8) | hs[8];
            uint32_t frag_len  = ((uint32_t)hs[9] << 16) | ((uint32_t)hs[10] << 8) | hs[11];

            if (frag_off == 0u && frag_len == total_len) {
                return handled_any ? 1 : 0;
            }
            handled_any = 1;
            if (total_len == 0u || total_len > DTLS_CH_REASM_MAX ||
                DTLS_HS_HDR_LEN + frag_len > rec_end - hs_off ||
                frag_off > total_len || frag_len > total_len - frag_off) {
                return 1; /* Malformed fragment: ignore without poisoning Mbed TLS */
            }

            uint64_t rec_seq = ((uint64_t)rec[5] << 40) | ((uint64_t)rec[6] << 32) |
                               ((uint64_t)rec[7] << 24) | ((uint64_t)rec[8] << 16) |
                               ((uint64_t)rec[9] << 8)  | (uint64_t)rec[10];

            if (!dtls->ch) {
                dtls->ch = (dtls_ch_reasm_t *)calloc(1, sizeof(dtls_ch_reasm_t));
                if (!dtls->ch) {
                    return 1;
                }
                dtls->ch->msg_seq = msg_seq;
                dtls->ch->total_len = total_len;
                dtls->ch->min_rec_seq = rec_seq;
            } else if (dtls->ch->ready || dtls->ch->msg_seq != msg_seq || dtls->ch->total_len != total_len) {
                memset(dtls->ch, 0, sizeof(*dtls->ch));
                dtls->ch->msg_seq = msg_seq;
                dtls->ch->total_len = total_len;
                dtls->ch->min_rec_seq = rec_seq;
            } else if (rec_seq < dtls->ch->min_rec_seq) {
                dtls->ch->min_rec_seq = rec_seq;
            }

            dtls_ch_reasm_t *ch = dtls->ch;
            memcpy(ch->record + DTLS_REC_HDR_LEN + DTLS_HS_HDR_LEN + frag_off,
                   hs + DTLS_HS_HDR_LEN, frag_len);
            for (uint32_t i = frag_off; i < frag_off + frag_len; i++) {
                uint8_t mask = (uint8_t)(1u << (i & 7u));
                if ((ch->bitmap[i >> 3] & mask) == 0u) {
                    ch->bitmap[i >> 3] |= mask;
                    ch->received++;
                }
            }

            if (ch->received == ch->total_len) {
                uint16_t full_rec_len = (uint16_t)(DTLS_HS_HDR_LEN + total_len);
                memcpy(ch->record, rec, DTLS_REC_HDR_LEN);
                ch->record[5]  = (uint8_t)((ch->min_rec_seq >> 40) & 0xFFu);
                ch->record[6]  = (uint8_t)((ch->min_rec_seq >> 32) & 0xFFu);
                ch->record[7]  = (uint8_t)((ch->min_rec_seq >> 24) & 0xFFu);
                ch->record[8]  = (uint8_t)((ch->min_rec_seq >> 16) & 0xFFu);
                ch->record[9]  = (uint8_t)((ch->min_rec_seq >> 8)  & 0xFFu);
                ch->record[10] = (uint8_t)(ch->min_rec_seq & 0xFFu);
                ch->record[11] = (uint8_t)((full_rec_len >> 8) & 0xFFu);
                ch->record[12] = (uint8_t)(full_rec_len & 0xFFu);

                uint8_t *out_hs = ch->record + DTLS_REC_HDR_LEN;
                out_hs[0]  = 0x01u;
                out_hs[1]  = (uint8_t)((total_len >> 16) & 0xFFu);
                out_hs[2]  = (uint8_t)((total_len >> 8) & 0xFFu);
                out_hs[3]  = (uint8_t)(total_len & 0xFFu);
                out_hs[4]  = (uint8_t)((msg_seq >> 8) & 0xFFu);
                out_hs[5]  = (uint8_t)(msg_seq & 0xFFu);
                out_hs[6]  = 0u;
                out_hs[7]  = 0u;
                out_hs[8]  = 0u;
                out_hs[9]  = out_hs[1];
                out_hs[10] = out_hs[2];
                out_hs[11] = out_hs[3];

                ch->record_len = DTLS_REC_HDR_LEN + DTLS_HS_HDR_LEN + total_len;
                ch->ready = 1;
                return 2;
            }
            hs_off += DTLS_HS_HDR_LEN + frag_len;
        }
        off += (size_t)DTLS_REC_HDR_LEN + rec_len;
    }

    return handled_any ? 1 : 0;
}

int tailrtc_dtls_feed_packet(tailrtc_dtls_t *dtls,
                             const uint8_t *buf,
                             size_t len,
                             tailrtc_srtp_keys_t *out_keys)
{
    if (!dtls || !dtls->started || dtls->failed || !buf) {
        return -1;
    }
    if (len == 0 || len > DTLS_RX_PKT_MAX) {
        /* Locally discard empty or oversized datagrams without failing the DTLS session */
        return 0;
    }

    int ch_rc = dtls_try_reassemble_client_hello(dtls, buf, len);
    if (ch_rc == 1) {
        return 0;
    }
    if (ch_rc == 2) {
        return dtls_step_handshake(dtls, out_keys);
    }

    if ((dtls->rx_head - dtls->rx_tail) >= DTLS_RX_QUEUE_CAP) {
        /* Drop oldest queued DTLS packet if full */
        dtls->rx_tail++;
    }
    dtls_rx_pkt_t *slot = &dtls->rx_queue[dtls->rx_head % DTLS_RX_QUEUE_CAP];
    memcpy(slot->data, buf, len);
    slot->len = len;
    dtls->rx_head++;

    if (!dtls->connected) {
        return dtls_step_handshake(dtls, out_keys);
    }

    /* Post-handshake: packet is queued; caller drains via tailrtc_dtls_read_app_data() */
    return 2;
}

int tailrtc_dtls_read_app_data(tailrtc_dtls_t *dtls, uint8_t *out_buf, size_t out_cap)
{
    if (!dtls || !dtls->started || !dtls->connected || dtls->failed || !out_buf || out_cap == 0) {
        return -1;
    }
    int rrc = mbedtls_ssl_read(&dtls->ssl, out_buf, out_cap);
    if (rrc > 0) {
        return rrc;
    }
    if (rrc == MBEDTLS_ERR_SSL_WANT_READ || rrc == MBEDTLS_ERR_SSL_WANT_WRITE) {
        return 0;
    }
    if (rrc == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) {
        dtls->failed = 1;
        dtls->connected = 0;
        return -10;
    }
    dtls->failed = 1;
    dtls->connected = 0;
    return -11;
}

int tailrtc_dtls_has_pending_rx(const tailrtc_dtls_t *dtls)
{
    return (dtls && dtls->rx_tail != dtls->rx_head) ? 1 : 0;
}

int tailrtc_dtls_flush_tx(tailrtc_dtls_t *dtls)
{
    if (!dtls || !dtls->started || !dtls->connected || dtls->failed) {
        return -1;
    }
    if (dtls->pending_tx_len == 0u) {
        return 1;
    }
    if (dtls->ssl.out_left == 0u) {
        /* mbedtls_ssl_read()'s internal mbedtls_ssl_flush_output() already transmitted
         * the buffered DTLS record; clear pending_tx without encrypting a duplicate. */
        dtls->pending_tx_len = 0u;
        return 1;
    }
    int wrc = mbedtls_ssl_write(&dtls->ssl, dtls->pending_tx, dtls->pending_tx_len);
    if (wrc > 0) {
        dtls->pending_tx_len = 0u;
        return 1;
    }
    if (wrc == MBEDTLS_ERR_SSL_WANT_WRITE || wrc == MBEDTLS_ERR_SSL_WANT_READ) {
        return 0;
    }
    dtls->pending_tx_len = 0u;
    dtls->failed = 1;
    dtls->connected = 0;
    return -1;
}

int tailrtc_dtls_write_app_data(tailrtc_dtls_t *dtls, const uint8_t *buf, size_t len)
{
    if (!dtls || !dtls->started || !dtls->connected || dtls->failed || !buf || len == 0) {
        return -1;
    }
    /* First drain any previously blocked datagram with the exact same buffer/length */
    if (dtls->pending_tx_len > 0u) {
        int frc = tailrtc_dtls_flush_tx(dtls);
        if (frc <= 0) {
            return frc;
        }
    }
    if (len > sizeof(dtls->pending_tx)) {
        return -1;
    }
    int max_pay = mbedtls_ssl_get_max_out_record_payload(&dtls->ssl);
    if (max_pay > 0 && len > (size_t)max_pay) {
        return -1;
    }
    memcpy(dtls->pending_tx, buf, len);
    dtls->pending_tx_len = len;
    int wrc = mbedtls_ssl_write(&dtls->ssl, dtls->pending_tx, dtls->pending_tx_len);
    if (wrc > 0) {
        dtls->pending_tx_len = 0u;
        return wrc;
    }
    if (wrc == MBEDTLS_ERR_SSL_WANT_WRITE || wrc == MBEDTLS_ERR_SSL_WANT_READ) {
        return (int)len;
    }
    dtls->pending_tx_len = 0u;
    if (wrc != MBEDTLS_ERR_SSL_BAD_INPUT_DATA) {
        dtls->failed = 1;
        dtls->connected = 0;
    }
    return -1;
}

int tailrtc_dtls_tick(tailrtc_dtls_t *dtls, tailrtc_srtp_keys_t *out_keys)
{
    if (!dtls || !dtls->started || dtls->connected || dtls->failed) {
        return 0;
    }
    /* Advance handshake when DTLS client initiates or retransmit timer expires */
    int delay_state = mbedtls_timing_get_delay(&dtls->timer);
    if (!dtls->is_server || delay_state == 2) {
        return dtls_step_handshake(dtls, out_keys);
    }
    return 0;
}

int tailrtc_dtls_is_connected(const tailrtc_dtls_t *dtls)
{
    return dtls ? dtls->connected : 0;
}

int tailrtc_dtls_send_close_notify(tailrtc_dtls_t *dtls)
{
    if (!dtls || !dtls->started || !dtls->connected) {
        return -1;
    }
    int rc = mbedtls_ssl_close_notify(&dtls->ssl);
    return (rc == 0 || rc == MBEDTLS_ERR_SSL_WANT_WRITE) ? 0 : -1;
}
