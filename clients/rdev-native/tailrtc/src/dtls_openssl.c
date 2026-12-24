#include "tailrtc_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

#include <openssl/asn1.h>
#include <openssl/bio.h>
#include <openssl/bn.h>
#include <openssl/evp.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>

#define DTLS_RX_QUEUE_CAP 32u
#define DTLS_RX_PKT_MAX   2048u

typedef struct dtls_rx_pkt_s {
    uint8_t data[DTLS_RX_PKT_MAX];
    size_t len;
} dtls_rx_pkt_t;

struct tailrtc_dtls_s {
    EVP_PKEY *pkey;
    X509 *cert;
    SSL_CTX *ctx;
    SSL *ssl;

    char local_fp[96];
    char expected_remote_fp[96];

    int started;
    int is_server;
    int client_initiated;
    int connected;
    int failed;

    tailrtc_dtls_send_cb_t send_cb;
    void *send_ctx;

    dtls_rx_pkt_t rx_queue[DTLS_RX_QUEUE_CAP];
    uint32_t rx_head;
    uint32_t rx_tail;

    uint8_t pending_tx[1500];
    size_t pending_tx_len;
};

static BIO_METHOD *g_dgram_bio_method = NULL;
static tailrtc_once_t g_dgram_bio_once = TAILRTC_ONCE_INIT;

static int format_x509_sha256_fp(const X509 *cert, char out[96])
{
    uint8_t digest[32];
    unsigned int dlen = 0u;
    if (!cert || X509_digest(cert, EVP_sha256(), digest, &dlen) != 1 || dlen != 32u) {
        out[0] = '\0';
        return -1;
    }
    size_t pos = 0u;
    for (int i = 0; i < 32; i++) {
        int n = snprintf(out + pos, 96u - pos, i == 0 ? "%02X" : ":%02X", digest[i]);
        if (n > 0) {
            pos += (size_t)n;
        }
    }
    out[pos] = '\0';
    return 0;
}

static int dtls_verify_cb(int preverify_ok, X509_STORE_CTX *store_ctx)
{
    (void)preverify_ok;
    (void)store_ctx;
    return 1;
}

static int dtls_bio_create(BIO *bio)
{
    BIO_set_init(bio, 1);
    return 1;
}

static int dtls_bio_destroy(BIO *bio)
{
    if (!bio) {
        return 0;
    }
    BIO_set_init(bio, 0);
    BIO_set_data(bio, NULL);
    return 1;
}

static int dtls_bio_write(BIO *bio, const char *buf, int len)
{
    tailrtc_dtls_t *dtls = (tailrtc_dtls_t *)BIO_get_data(bio);
    if (!dtls || !dtls->send_cb || !buf || len <= 0) {
        return -1;
    }
    BIO_clear_retry_flags(bio);
    int n = dtls->send_cb(dtls->send_ctx, (const uint8_t *)buf, (size_t)len);
    if (n < 0) {
        BIO_set_retry_write(bio);
        return -1;
    }
    return n;
}

static int dtls_bio_read(BIO *bio, char *buf, int len)
{
    tailrtc_dtls_t *dtls = (tailrtc_dtls_t *)BIO_get_data(bio);
    if (!dtls || !buf || len <= 0) {
        return -1;
    }
    BIO_clear_retry_flags(bio);
    if (dtls->rx_tail == dtls->rx_head) {
        BIO_set_retry_read(bio);
        return -1;
    }
    dtls_rx_pkt_t *pkt = &dtls->rx_queue[dtls->rx_tail % DTLS_RX_QUEUE_CAP];
    size_t copy_len = pkt->len < (size_t)len ? pkt->len : (size_t)len;
    memcpy(buf, pkt->data, copy_len);
    dtls->rx_tail++;
    return (int)copy_len;
}

static long dtls_bio_ctrl(BIO *bio, int cmd, long num, void *ptr)
{
    (void)bio;
    (void)ptr;
    switch (cmd) {
    case BIO_CTRL_FLUSH:
        return 1;
    case BIO_CTRL_DGRAM_QUERY_MTU:
    case BIO_CTRL_DGRAM_GET_FALLBACK_MTU:
        return 1200;
    case BIO_CTRL_DGRAM_SET_MTU:
        return num;
    case BIO_CTRL_DGRAM_MTU_EXCEEDED:
        return 0;
    case BIO_CTRL_DGRAM_GET_MTU_OVERHEAD:
        return 28;
    case BIO_CTRL_WPENDING:
    case BIO_CTRL_PENDING:
    case BIO_CTRL_EOF:
    case BIO_CTRL_PUSH:
    case BIO_CTRL_POP:
        return 0;
    default:
        return 0;
    }
}

static void init_dgram_bio_method(void)
{
    BIO_METHOD *m = BIO_meth_new(BIO_TYPE_DGRAM, "tailrtc_dgram");
    if (!m) {
        return;
    }
    BIO_meth_set_create(m, dtls_bio_create);
    BIO_meth_set_destroy(m, dtls_bio_destroy);
    BIO_meth_set_write(m, dtls_bio_write);
    BIO_meth_set_read(m, dtls_bio_read);
    BIO_meth_set_ctrl(m, dtls_bio_ctrl);
    g_dgram_bio_method = m;
}

static BIO_METHOD *get_dgram_bio_method(void)
{
    tailrtc_once(&g_dgram_bio_once, init_dgram_bio_method);
    return g_dgram_bio_method;
}

static unsigned int dtls_timer_cb(SSL *ssl, unsigned int timer_us)
{
    (void)ssl;
    if (timer_us == 0u) {
        return 250000u;
    }
    unsigned int next = timer_us * 2u;
    return next > 16000000u ? 16000000u : next;
}

static int dtls_generate_self_signed_cert(tailrtc_dtls_t *dtls)
{
    EVP_PKEY *pkey = EVP_EC_gen("P-256");
    if (!pkey) {
        return -1;
    }

    X509 *cert = X509_new();
    BIGNUM *bn = NULL;
    ASN1_INTEGER *serial_asn1 = NULL;
    X509_NAME *name = NULL;
    int ok = 0;

    do {
        if (!cert) {
            break;
        }
        if (X509_set_version(cert, 2) != 1) {
            break;
        }

        uint8_t serial[8];
        if (tailrtc_random_bytes(serial, sizeof(serial)) != 0) {
            break;
        }
        serial[0] = (uint8_t)((serial[0] & 0x7Fu) | 0x01u);
        bn = BN_bin2bn(serial, (int)sizeof(serial), NULL);
        if (!bn) {
            break;
        }
        serial_asn1 = BN_to_ASN1_INTEGER(bn, NULL);
        if (!serial_asn1 || X509_set_serialNumber(cert, serial_asn1) != 1) {
            break;
        }

        if (ASN1_TIME_set_string(X509_getm_notBefore(cert), "200101000000Z") != 1 ||
            ASN1_TIME_set_string(X509_getm_notAfter(cert), "491231235959Z") != 1) {
            break;
        }

        name = X509_NAME_new();
        if (!name ||
            X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_UTF8,
                                       (const unsigned char *)"TailRTC", -1, -1, 0) != 1 ||
            X509_set_subject_name(cert, name) != 1 ||
            X509_set_issuer_name(cert, name) != 1) {
            break;
        }

        if (X509_set_pubkey(cert, pkey) != 1) {
            break;
        }
        if (X509_sign(cert, pkey, EVP_sha256()) <= 0) {
            break;
        }
        if (format_x509_sha256_fp(cert, dtls->local_fp) != 0) {
            break;
        }

        ok = 1;
    } while (0);

    X509_NAME_free(name);
    ASN1_INTEGER_free(serial_asn1);
    BN_free(bn);

    if (!ok) {
        X509_free(cert);
        EVP_PKEY_free(pkey);
        return -1;
    }

    dtls->pkey = pkey;
    dtls->cert = cert;
    return 0;
}

tailrtc_dtls_t *tailrtc_dtls_create(void)
{
    tailrtc_dtls_t *dtls = (tailrtc_dtls_t *)calloc(1, sizeof(*dtls));
    if (!dtls) {
        return NULL;
    }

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
    tailrtc_zeroize(dtls->pending_tx, sizeof(dtls->pending_tx));
    dtls->pending_tx_len = 0u;
    SSL_free(dtls->ssl);
    SSL_CTX_free(dtls->ctx);
    X509_free(dtls->cert);
    EVP_PKEY_free(dtls->pkey);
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
#if defined(TAILRTC_DTLS_SERVER_ONLY)
    if (!is_server) {
        return -1;
    }
#endif

    SSL_free(dtls->ssl);
    dtls->ssl = NULL;
    SSL_CTX_free(dtls->ctx);
    dtls->ctx = NULL;

    dtls->is_server = is_server ? 1 : 0;
    dtls->client_initiated = 0;
    dtls->send_cb = send_cb;
    dtls->send_ctx = send_ctx;
    dtls->started = 0;
    dtls->connected = 0;
    dtls->failed = 0;
    dtls->rx_head = 0u;
    dtls->rx_tail = 0u;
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

    SSL_CTX *ctx = SSL_CTX_new(DTLS_method());
    if (!ctx) {
        return -1;
    }

    if (SSL_CTX_set_min_proto_version(ctx, DTLS1_2_VERSION) != 1 ||
        SSL_CTX_set_max_proto_version(ctx, DTLS1_2_VERSION) != 1 ||
        SSL_CTX_set_cipher_list(ctx, "ECDHE-ECDSA-AES128-GCM-SHA256") != 1 ||
        SSL_CTX_use_certificate(ctx, dtls->cert) != 1 ||
        SSL_CTX_use_PrivateKey(ctx, dtls->pkey) != 1 ||
        SSL_CTX_set_tlsext_use_srtp(ctx, "SRTP_AES128_CM_SHA1_80") != 0) {
        SSL_CTX_free(ctx);
        return -1;
    }

    SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT, dtls_verify_cb);
    SSL_CTX_set_options(ctx, SSL_OP_NO_QUERY_MTU);

    SSL *ssl = SSL_new(ctx);
    if (!ssl) {
        SSL_CTX_free(ctx);
        return -1;
    }

    BIO_METHOD *bio_m = get_dgram_bio_method();
    BIO *bio = bio_m ? BIO_new(bio_m) : NULL;
    if (!bio) {
        SSL_free(ssl);
        SSL_CTX_free(ctx);
        return -1;
    }
    BIO_set_data(bio, dtls);
    SSL_set_bio(ssl, bio, bio);

    SSL_set_options(ssl, SSL_OP_NO_QUERY_MTU);
    DTLS_set_link_mtu(ssl, 1200);
    DTLS_set_timer_cb(ssl, dtls_timer_cb);

    if (dtls->is_server) {
        SSL_set_accept_state(ssl);
    } else {
        SSL_set_connect_state(ssl);
    }

    dtls->ctx = ctx;
    dtls->ssl = ssl;
    dtls->started = 1;
    return 0;
}

static int hex_nibble(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    return -1;
}

static int parse_sha256_fp(const char *fp, uint8_t out[32])
{
    if (!fp || strlen(fp) != 95u) {
        return -1;
    }
    for (int i = 0; i < 32; ++i) {
        int hi = hex_nibble(fp[i * 3]);
        int lo = hex_nibble(fp[i * 3 + 1]);
        if (hi < 0 || lo < 0) return -1;
        if (i < 31 && fp[i * 3 + 2] != ':') return -1;
        out[i] = (uint8_t)((hi << 4) | lo);
    }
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

    int rc = SSL_do_handshake(dtls->ssl);
    if (rc <= 0) {
        int err = SSL_get_error(dtls->ssl, rc);
        if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) {
            return 0;
        }
        dtls->failed = 1;
        return -2;
    }

    X509 *peer_cert = SSL_get1_peer_certificate(dtls->ssl);
    if (!peer_cert) {
        dtls->failed = 1;
        return -3;
    }
    uint8_t actual_digest[32];
    uint8_t expected_digest[32];
    unsigned int digest_len = 0;
    int digest_ok = X509_digest(peer_cert, EVP_sha256(), actual_digest, &digest_len);
    X509_free(peer_cert);
    if (digest_ok != 1 || digest_len != 32u ||
        parse_sha256_fp(dtls->expected_remote_fp, expected_digest) != 0 ||
        CRYPTO_memcmp(actual_digest, expected_digest, 32u) != 0) {
        tailrtc_zeroize(actual_digest, sizeof(actual_digest));
        tailrtc_zeroize(expected_digest, sizeof(expected_digest));
        dtls->failed = 1;
        return -4;
    }
    tailrtc_zeroize(actual_digest, sizeof(actual_digest));
    tailrtc_zeroize(expected_digest, sizeof(expected_digest));

    SRTP_PROTECTION_PROFILE *srtp_prof = SSL_get_selected_srtp_profile(dtls->ssl);
    if (!srtp_prof || srtp_prof->id != SRTP_AES128_CM_SHA1_80) {
        dtls->failed = 1;
        return -5;
    }

    uint8_t key_mat[60];
    if (SSL_export_keying_material(dtls->ssl, key_mat, sizeof(key_mat),
                                   "EXTRACTOR-dtls_srtp", 19u,
                                   NULL, 0u, 0) != 1) {
        tailrtc_zeroize(key_mat, sizeof(key_mat));
        dtls->failed = 1;
        return -7;
    }

    if (out_keys) {
        memset(out_keys, 0, sizeof(*out_keys));
        out_keys->profile = TAILRTC_SRTP_AES128_CM_HMAC_SHA1_80;
        out_keys->local_key_len = 30u;
        out_keys->remote_key_len = 30u;
        if (dtls->is_server) {
            memcpy(out_keys->local_key, key_mat + 16, 16);
            memcpy(out_keys->local_key + 16, key_mat + 46, 14);
            memcpy(out_keys->remote_key, key_mat + 0, 16);
            memcpy(out_keys->remote_key + 16, key_mat + 32, 14);
        } else {
            memcpy(out_keys->local_key, key_mat + 0, 16);
            memcpy(out_keys->local_key + 16, key_mat + 32, 14);
            memcpy(out_keys->remote_key, key_mat + 16, 16);
            memcpy(out_keys->remote_key + 16, key_mat + 46, 14);
        }
    }
    tailrtc_zeroize(key_mat, sizeof(key_mat));

    dtls->connected = 1;
    return 1;
}

int tailrtc_dtls_feed_packet(tailrtc_dtls_t *dtls,
                             const uint8_t *buf,
                             size_t len,
                             tailrtc_srtp_keys_t *out_keys)
{
    if (!dtls || !dtls->started || dtls->failed || !buf) {
        return -1;
    }
    if (len == 0u || len > DTLS_RX_PKT_MAX) {
        return 0;
    }

    if ((dtls->rx_head - dtls->rx_tail) >= DTLS_RX_QUEUE_CAP) {
        dtls->rx_tail++;
    }
    dtls_rx_pkt_t *slot = &dtls->rx_queue[dtls->rx_head % DTLS_RX_QUEUE_CAP];
    memcpy(slot->data, buf, len);
    slot->len = len;
    dtls->rx_head++;

    if (!dtls->connected) {
        return dtls_step_handshake(dtls, out_keys);
    }

    return 2;
}

int tailrtc_dtls_read_app_data(tailrtc_dtls_t *dtls, uint8_t *out_buf, size_t out_cap)
{
    if (!dtls || !dtls->started || !dtls->connected || dtls->failed || !out_buf || out_cap == 0u) {
        return -1;
    }
    int rrc = SSL_read(dtls->ssl, out_buf, (int)out_cap);
    if (rrc > 0) {
        return rrc;
    }
    int err = SSL_get_error(dtls->ssl, rrc);
    if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) {
        return 0;
    }
    if (err == SSL_ERROR_ZERO_RETURN) {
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
    if (!dtls) {
        return 0;
    }
    if (dtls->rx_tail != dtls->rx_head) {
        return 1;
    }
    return (dtls->ssl && SSL_pending(dtls->ssl) > 0) ? 1 : 0;
}

int tailrtc_dtls_flush_tx(tailrtc_dtls_t *dtls)
{
    if (!dtls || !dtls->started || !dtls->connected || dtls->failed) {
        return -1;
    }
    if (dtls->pending_tx_len == 0u) {
        return 1;
    }
    int wrc = SSL_write(dtls->ssl, dtls->pending_tx, (int)dtls->pending_tx_len);
    if (wrc > 0) {
        dtls->pending_tx_len = 0u;
        return 1;
    }
    int err = SSL_get_error(dtls->ssl, wrc);
    if (err == SSL_ERROR_WANT_WRITE || err == SSL_ERROR_WANT_READ) {
        return 0;
    }
    dtls->pending_tx_len = 0u;
    dtls->failed = 1;
    dtls->connected = 0;
    return -1;
}

int tailrtc_dtls_write_app_data(tailrtc_dtls_t *dtls, const uint8_t *buf, size_t len)
{
    if (!dtls || !dtls->started || !dtls->connected || dtls->failed || !buf || len == 0u) {
        return -1;
    }
    if (dtls->pending_tx_len > 0u) {
        int frc = tailrtc_dtls_flush_tx(dtls);
        if (frc <= 0) {
            return frc;
        }
    }
    if (len > sizeof(dtls->pending_tx)) {
        return -1;
    }
    size_t max_pay = DTLS_get_data_mtu(dtls->ssl);
    if (max_pay > 0u && len > max_pay) {
        return -1;
    }
    memcpy(dtls->pending_tx, buf, len);
    dtls->pending_tx_len = len;
    int wrc = SSL_write(dtls->ssl, dtls->pending_tx, (int)dtls->pending_tx_len);
    if (wrc > 0) {
        dtls->pending_tx_len = 0u;
        return wrc;
    }
    int err = SSL_get_error(dtls->ssl, wrc);
    if (err == SSL_ERROR_WANT_WRITE || err == SSL_ERROR_WANT_READ) {
        return (int)len;
    }
    dtls->pending_tx_len = 0u;
    dtls->failed = 1;
    dtls->connected = 0;
    return -1;
}

int tailrtc_dtls_tick(tailrtc_dtls_t *dtls, tailrtc_srtp_keys_t *out_keys)
{
    if (!dtls || !dtls->started || dtls->connected || dtls->failed) {
        return 0;
    }
    if (!dtls->is_server && !dtls->client_initiated) {
        dtls->client_initiated = 1;
        return dtls_step_handshake(dtls, out_keys);
    }
    struct timeval tv;
    if (DTLSv1_get_timeout(dtls->ssl, &tv) == 1 && tv.tv_sec == 0 && tv.tv_usec == 0) {
        int hrc = DTLSv1_handle_timeout(dtls->ssl);
        if (hrc < 0) {
            int err = SSL_get_error(dtls->ssl, hrc);
            if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) {
                return 0;
            }
            dtls->failed = 1;
            return -2;
        }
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
    int rc = SSL_shutdown(dtls->ssl);
    if (rc >= 0) {
        return 0;
    }
    int err = SSL_get_error(dtls->ssl, rc);
    return (err == SSL_ERROR_WANT_WRITE || err == SSL_ERROR_WANT_READ) ? 0 : -1;
}
