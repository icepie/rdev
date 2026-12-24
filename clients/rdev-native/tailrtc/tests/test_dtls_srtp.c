#if !defined(TAILRTC_CRYPTO_OPENSSL)
#define MBEDTLS_ALLOW_PRIVATE_ACCESS
#endif

#include "tailrtc_internal.h"
#include "test_common.h"

#if defined(TAILRTC_CRYPTO_OPENSSL)
#include <openssl/evp.h>
#else
#include <mbedtls/aes.h>
#include <mbedtls/ecdh.h>
#include <mbedtls/ecdsa.h>
#include <mbedtls/ecp.h>
#include <mbedtls/md.h>
#endif
#include <string.h>
#if !defined(_WIN32)
#include <unistd.h>
#endif

static void test_sleep_ms(unsigned ms)
{
#if defined(_WIN32)
    Sleep(ms);
#else
    usleep(ms * 1000u);
#endif
}

static void test_aes128_ctr(const uint8_t key[16],
                            const uint8_t iv_in[16],
                            const uint8_t *in,
                            uint8_t *out,
                            size_t len)
{
    uint8_t iv[16];
    memcpy(iv, iv_in, sizeof(iv));
#if defined(TAILRTC_CRYPTO_OPENSSL)
    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    CHECK(ctx != NULL);
    int outl = 0;
    CHECK(EVP_EncryptInit_ex2(ctx, EVP_aes_128_ctr(), key, iv, NULL) == 1);
    CHECK(EVP_EncryptUpdate(ctx, out, &outl, in, (int)len) == 1);
    CHECK(outl == (int)len);
    EVP_CIPHER_CTX_free(ctx);
#else
    mbedtls_aes_context aes;
    mbedtls_aes_init(&aes);
    CHECK(mbedtls_aes_setkey_enc(&aes, key, 128) == 0);
    uint8_t sb[16] = {0};
    size_t nc = 0;
    CHECK(mbedtls_aes_crypt_ctr(&aes, len, &nc, iv, sb, in, out) == 0);
    mbedtls_aes_free(&aes);
#endif
}

typedef struct pipe_q_s {
    uint8_t pkts[32][1600];
    size_t lens[32];
    int head;
    int tail;
} pipe_q_t;

static int q_push(void *ctx, const uint8_t *buf, size_t len)
{
    pipe_q_t *q = (pipe_q_t *)ctx;
    CHECK(len <= 1600);
    int idx = q->head % 32;
    memcpy(q->pkts[idx], buf, len);
    q->lens[idx] = len;
    q->head++;
    return (int)len;
}

static int run_dtls_handshake(const char *server_expected_fp,
                              const char *client_expected_fp,
                              tailrtc_srtp_keys_t *out_client_keys,
                              tailrtc_srtp_keys_t *out_server_keys)
{
    tailrtc_dtls_t *client = tailrtc_dtls_create();
    tailrtc_dtls_t *server = tailrtc_dtls_create();
    CHECK(client != NULL && server != NULL);
    CHECK(strlen(tailrtc_dtls_fingerprint(client)) == 95);
    CHECK(strlen(tailrtc_dtls_fingerprint(server)) == 95);

    const char *exp_s = server_expected_fp ? server_expected_fp : tailrtc_dtls_fingerprint(client);
    const char *exp_c = client_expected_fp ? client_expected_fp : tailrtc_dtls_fingerprint(server);

    pipe_q_t c_to_s, s_to_c;
    memset(&c_to_s, 0, sizeof(c_to_s));
    memset(&s_to_c, 0, sizeof(s_to_c));

    CHECK(tailrtc_dtls_start(client, 0, exp_c, q_push, &c_to_s) == 0);
    CHECK(tailrtc_dtls_start(server, 1, exp_s, q_push, &s_to_c) == 0);

    int client_done = 0, server_done = 0;
    int err = 0;

    int rc = tailrtc_dtls_tick(client, out_client_keys);
    CHECK(rc >= 0);

    for (int iter = 0; iter < 64 && !(client_done && server_done) && err == 0; iter++) {
        while (c_to_s.tail < c_to_s.head && err == 0) {
            int idx = c_to_s.tail % 32;
            c_to_s.tail++;
            int r = tailrtc_dtls_feed_packet(server, c_to_s.pkts[idx], c_to_s.lens[idx], out_server_keys);
            if (r < 0) {
                err = r;
                break;
            }
            if (r == 1) server_done = 1;
        }
        while (s_to_c.tail < s_to_c.head && err == 0) {
            int idx = s_to_c.tail % 32;
            s_to_c.tail++;
            int r = tailrtc_dtls_feed_packet(client, s_to_c.pkts[idx], s_to_c.lens[idx], out_client_keys);
            if (r < 0) {
                err = r;
                break;
            }
            if (r == 1) client_done = 1;
        }
    }

    int both_ok = (err == 0 && client_done == 1 && server_done == 1 &&
                   tailrtc_dtls_is_connected(client) == 1 &&
                   tailrtc_dtls_is_connected(server) == 1);

    /* Oversized (>2048 B) DTLS datagram must be locally discarded (return 0) without failing session */
    if (both_ok) {
        uint8_t oversized[2100];
        memset(oversized, 0x16, sizeof(oversized));
        CHECK(tailrtc_dtls_feed_packet(server, oversized, sizeof(oversized), NULL) == 0);
        CHECK(tailrtc_dtls_is_connected(server) == 1);

        /* Oversized outbound app data (e.g. 1200-byte PMTU probe > DTLS 1200-byte MTU payload)
         * must return -1 WITHOUT failing the DTLS session, and subsequent writes must succeed. */
        uint8_t pmtu_probe[1200];
        memset(pmtu_probe, 0x5A, sizeof(pmtu_probe));
        CHECK(tailrtc_dtls_write_app_data(server, pmtu_probe, sizeof(pmtu_probe)) == -1);
        CHECK(tailrtc_dtls_is_connected(server) == 1);

        const uint8_t ok_msg[] = "dtls-after-oversized-write";
        CHECK(tailrtc_dtls_write_app_data(server, ok_msg, sizeof(ok_msg)) == (int)sizeof(ok_msg));
        CHECK(s_to_c.tail < s_to_c.head);
        int idx = s_to_c.tail % 32;
        s_to_c.tail++;
        CHECK(tailrtc_dtls_feed_packet(client, s_to_c.pkts[idx], s_to_c.lens[idx], NULL) == 2);
        CHECK(tailrtc_dtls_has_pending_rx(client) == 1);
        uint8_t rx_plain[128];
        int rlen = tailrtc_dtls_read_app_data(client, rx_plain, sizeof(rx_plain));
        CHECK(rlen == (int)sizeof(ok_msg));
        CHECK(memcmp(rx_plain, ok_msg, sizeof(ok_msg)) == 0);
        CHECK(tailrtc_dtls_has_pending_rx(client) == 0);
    }

    tailrtc_dtls_destroy(client);
    tailrtc_dtls_destroy(server);
    return both_ok ? 0 : (err != 0 ? err : -1);
}

static void test_fragmented_client_hello(int coalesced)
{
    tailrtc_dtls_t *client = tailrtc_dtls_create();
    tailrtc_dtls_t *server = tailrtc_dtls_create();
    CHECK(client != NULL && server != NULL);

    pipe_q_t c_to_s, s_to_c;
    memset(&c_to_s, 0, sizeof(c_to_s));
    memset(&s_to_c, 0, sizeof(s_to_c));

    CHECK(tailrtc_dtls_start(client, 0, tailrtc_dtls_fingerprint(server), q_push, &c_to_s) == 0);
    CHECK(tailrtc_dtls_start(server, 1, tailrtc_dtls_fingerprint(client), q_push, &s_to_c) == 0);

    tailrtc_srtp_keys_t client_keys, server_keys;
    memset(&client_keys, 0, sizeof(client_keys));
    memset(&server_keys, 0, sizeof(server_keys));

    CHECK(tailrtc_dtls_tick(client, &client_keys) >= 0);
    CHECK(c_to_s.head == 1);

    /* Split the ClientHello into two DTLS handshake fragments and deliver out of order + duplicate */
    const uint8_t *orig = c_to_s.pkts[0];
    size_t orig_len = c_to_s.lens[0];
    CHECK(orig_len > 25u && orig[0] == 0x16u && orig[13] == 0x01u);
    uint32_t body_len = ((uint32_t)orig[14] << 16) | ((uint32_t)orig[15] << 8) | orig[16];
    CHECK(25u + body_len == orig_len && body_len > 40u);
    uint32_t split = body_len / 2u;
    uint32_t len1 = split;
    uint32_t len2 = body_len - split;

    uint8_t frag1[1600], frag2[1600];
    memcpy(frag1, orig, 25u);
    uint16_t rec1 = (uint16_t)(12u + len1);
    frag1[11] = (uint8_t)(rec1 >> 8); frag1[12] = (uint8_t)(rec1 & 0xFFu);
    frag1[19] = 0; frag1[20] = 0; frag1[21] = 0;
    frag1[22] = (uint8_t)(len1 >> 16); frag1[23] = (uint8_t)(len1 >> 8); frag1[24] = (uint8_t)(len1 & 0xFFu);
    memcpy(frag1 + 25u, orig + 25u, len1);

    memcpy(frag2, orig, 25u);
    uint16_t rec2 = (uint16_t)(12u + len2);
    frag2[10] = (uint8_t)(frag2[10] + 1u);
    frag2[11] = (uint8_t)(rec2 >> 8); frag2[12] = (uint8_t)(rec2 & 0xFFu);
    frag2[19] = (uint8_t)(split >> 16); frag2[20] = (uint8_t)(split >> 8); frag2[21] = (uint8_t)(split & 0xFFu);
    frag2[22] = (uint8_t)(len2 >> 16); frag2[23] = (uint8_t)(len2 >> 8); frag2[24] = (uint8_t)(len2 & 0xFFu);
    memcpy(frag2 + 25u, orig + 25u + split, len2);

    c_to_s.tail = 1; /* consume unfragmented original */
    if (coalesced) {
        uint8_t combined[2048];
        size_t l1 = 25u + len1, l2 = 25u + len2;
        CHECK(l1 + l2 <= sizeof(combined));
        memcpy(combined, frag1, l1);
        memcpy(combined + l1, frag2, l2);
        CHECK(tailrtc_dtls_feed_packet(server, combined, l1 + l2, &server_keys) == 0);
    } else {
        CHECK(tailrtc_dtls_feed_packet(server, frag2, 25u + len2, &server_keys) == 0);
        CHECK(tailrtc_dtls_feed_packet(server, frag2, 25u + len2, &server_keys) == 0); /* duplicate */
        CHECK(tailrtc_dtls_feed_packet(server, frag1, 25u + len1, &server_keys) == 0);
    }
    CHECK(s_to_c.head > 0); /* server responded with ServerHello flight */

    int client_done = 0, server_done = 0;
    for (int iter = 0; iter < 64 && !(client_done && server_done); iter++) {
        while (s_to_c.tail < s_to_c.head) {
            int idx = s_to_c.tail++ % 32;
            int r = tailrtc_dtls_feed_packet(client, s_to_c.pkts[idx], s_to_c.lens[idx], &client_keys);
            CHECK(r >= 0);
            if (r == 1) client_done = 1;
        }
        while (c_to_s.tail < c_to_s.head) {
            int idx = c_to_s.tail++ % 32;
            uint8_t *pkt = c_to_s.pkts[idx];
            size_t plen = c_to_s.lens[idx];
            size_t off = 0;
            while (off + 13u <= plen) {
                uint16_t epoch = (uint16_t)(((uint16_t)pkt[off + 3u] << 8) | pkt[off + 4u]);
                uint16_t rlen = (uint16_t)(((uint16_t)pkt[off + 11u] << 8) | pkt[off + 12u]);
                if (13u + rlen > plen - off) break;
                if (epoch == 0u) {
                    uint64_t rseq = ((uint64_t)pkt[off + 5u] << 40) | ((uint64_t)pkt[off + 6u] << 32) |
                                    ((uint64_t)pkt[off + 7u] << 24) | ((uint64_t)pkt[off + 8u] << 16) |
                                    ((uint64_t)pkt[off + 9u] << 8)  | (uint64_t)pkt[off + 10u];
                    rseq++;
                    pkt[off + 5u]  = (uint8_t)((rseq >> 40) & 0xFFu);
                    pkt[off + 6u]  = (uint8_t)((rseq >> 32) & 0xFFu);
                    pkt[off + 7u]  = (uint8_t)((rseq >> 24) & 0xFFu);
                    pkt[off + 8u]  = (uint8_t)((rseq >> 16) & 0xFFu);
                    pkt[off + 9u]  = (uint8_t)((rseq >> 8)  & 0xFFu);
                    pkt[off + 10u] = (uint8_t)(rseq & 0xFFu);
                }
                off += 13u + rlen;
            }
            int r = tailrtc_dtls_feed_packet(server, pkt, plen, &server_keys);
            CHECK(r >= 0);
            if (r == 1) server_done = 1;
        }
    }
    CHECK(client_done == 1 && server_done == 1);
    CHECK(memcmp(client_keys.local_key, server_keys.remote_key, 30) == 0);
    CHECK(memcmp(client_keys.remote_key, server_keys.local_key, 30) == 0);

    tailrtc_dtls_destroy(client);
    tailrtc_dtls_destroy(server);
}

static int build_rtp_packet(uint8_t *buf, uint32_t ssrc, uint16_t seq, uint32_t ts,
                            uint8_t csrc_count, int with_ext, const uint8_t *payload, size_t payload_len);

static void test_dtls_dropped_flight_retransmit(void)
{
    tailrtc_dtls_t *client = tailrtc_dtls_create();
    tailrtc_dtls_t *server = tailrtc_dtls_create();
    CHECK(client != NULL && server != NULL);

    pipe_q_t c_to_s, s_to_c;
    memset(&c_to_s, 0, sizeof(c_to_s));
    memset(&s_to_c, 0, sizeof(s_to_c));

    CHECK(tailrtc_dtls_start(client, 0, tailrtc_dtls_fingerprint(server), q_push, &c_to_s) == 0);
    CHECK(tailrtc_dtls_start(server, 1, tailrtc_dtls_fingerprint(client), q_push, &s_to_c) == 0);

    tailrtc_srtp_keys_t client_keys, server_keys;
    memset(&client_keys, 0, sizeof(client_keys));
    memset(&server_keys, 0, sizeof(server_keys));

    /* Emit and drop the first client flight */
    CHECK(tailrtc_dtls_tick(client, &client_keys) >= 0);
    CHECK(c_to_s.head > 0);
    c_to_s.tail = c_to_s.head;

    /* Pump tailrtc_dtls_tick() past the retransmit timer until client retransmits */
    uint64_t deadline = tailrtc_now_ms() + 4000ULL;
    while (tailrtc_now_ms() < deadline && c_to_s.tail == c_to_s.head) {
        test_sleep_ms(20u);
        int trc = tailrtc_dtls_tick(client, &client_keys);
        CHECK(trc >= 0);
    }
    CHECK(c_to_s.tail < c_to_s.head);

    int client_done = 0, server_done = 0;
    deadline = tailrtc_now_ms() + 4000ULL;
    while (tailrtc_now_ms() < deadline && !(client_done && server_done)) {
        int progressed = 0;
        while (c_to_s.tail < c_to_s.head) {
            int idx = c_to_s.tail++ % 32;
            int r = tailrtc_dtls_feed_packet(server, c_to_s.pkts[idx], c_to_s.lens[idx], &server_keys);
            CHECK(r >= 0);
            if (r == 1) server_done = 1;
            progressed = 1;
        }
        while (s_to_c.tail < s_to_c.head) {
            int idx = s_to_c.tail++ % 32;
            int r = tailrtc_dtls_feed_packet(client, s_to_c.pkts[idx], s_to_c.lens[idx], &client_keys);
            CHECK(r >= 0);
            if (r == 1) client_done = 1;
            progressed = 1;
        }
        if (!client_done) {
            int r = tailrtc_dtls_tick(client, &client_keys);
            CHECK(r >= 0);
            if (r == 1) client_done = 1;
        }
        if (!server_done) {
            int r = tailrtc_dtls_tick(server, &server_keys);
            CHECK(r >= 0);
            if (r == 1) server_done = 1;
        }
        if (!progressed && !(client_done && server_done)) {
            test_sleep_ms(10u);
        }
    }

    CHECK(client_done == 1 && server_done == 1);
    CHECK(tailrtc_dtls_is_connected(client) == 1 && tailrtc_dtls_is_connected(server) == 1);
    CHECK(client_keys.local_key_len == 30 && server_keys.remote_key_len == 30);
    CHECK(memcmp(client_keys.local_key, server_keys.remote_key, 30) == 0);
    CHECK(memcmp(server_keys.local_key, client_keys.remote_key, 30) == 0);

    tailrtc_srtp_t *s_tx = tailrtc_srtp_create(&server_keys);
    tailrtc_srtp_t *c_rx = tailrtc_srtp_create(&client_keys);
    CHECK(s_tx != NULL && c_rx != NULL);

    uint8_t rtp[128];
    const uint8_t pay[] = "dtls-retransmit-srtp";
    int rtp_len = build_rtp_packet(rtp, 0x55667788u, 7u, 90000u, 0, 0, pay, sizeof(pay));
    CHECK(tailrtc_srtp_protect_rtp(s_tx, rtp, &rtp_len, (int)sizeof(rtp)) == 0);
    CHECK(tailrtc_srtp_unprotect_rtp(c_rx, rtp, &rtp_len) == 0);
    CHECK(rtp_len == 12 + (int)sizeof(pay) && memcmp(rtp + 12, pay, sizeof(pay)) == 0);

    uint8_t rtcp[64];
    memset(rtcp, 0, sizeof(rtcp));
    rtcp[0] = 0x80u; rtcp[1] = 200u; rtcp[3] = 6u;
    rtcp[4] = 0x55u; rtcp[5] = 0x66u; rtcp[6] = 0x77u; rtcp[7] = 0x88u;
    int rtcp_len = 28;
    CHECK(tailrtc_srtp_protect_rtcp(s_tx, rtcp, &rtcp_len, (int)sizeof(rtcp)) == 0);
    CHECK(tailrtc_srtp_unprotect_rtcp(c_rx, rtcp, &rtcp_len) == 0);
    CHECK(rtcp_len == 28 && rtcp[1] == 200u);

    tailrtc_srtp_destroy(s_tx);
    tailrtc_srtp_destroy(c_rx);
    tailrtc_dtls_destroy(client);
    tailrtc_dtls_destroy(server);
}

static void test_aes128_ctr_chunked_unaligned_4096(void)
{
    uint8_t key[16], iv[16], plain[4096], out_single[4096], out_chunked[4096], out_dec[4096];
    for (size_t i = 0; i < 16u; i++) {
        key[i] = (uint8_t)(0x11u * (i + 1u));
        iv[i] = (uint8_t)(0xA0u + i);
    }
    for (size_t i = 0; i < sizeof(plain); i++) {
        plain[i] = (uint8_t)((i * 73u + 19u) & 0xFFu);
    }
    const size_t chunks[3] = {7u, 1600u, 2489u};
    CHECK(chunks[0] + chunks[1] + chunks[2] == sizeof(plain));

    test_aes128_ctr(key, iv, plain, out_single, sizeof(plain));

#if defined(TAILRTC_CRYPTO_OPENSSL)
    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    CHECK(ctx != NULL);
    CHECK(EVP_EncryptInit_ex2(ctx, EVP_aes_128_ctr(), key, iv, NULL) == 1);
    size_t off = 0;
    for (int i = 0; i < 3; i++) {
        int outl = 0;
        CHECK(EVP_EncryptUpdate(ctx, out_chunked + off, &outl, plain + off, (int)chunks[i]) == 1);
        CHECK(outl == (int)chunks[i]);
        off += chunks[i];
    }
    EVP_CIPHER_CTX_free(ctx);
#else
    mbedtls_aes_context aes;
    mbedtls_aes_init(&aes);
    CHECK(mbedtls_aes_setkey_enc(&aes, key, 128) == 0);
    uint8_t iv_s[16], iv_c[16], sb_s[16] = {0}, sb_c[16] = {0};
    memcpy(iv_s, iv, sizeof(iv_s));
    memcpy(iv_c, iv, sizeof(iv_c));
    size_t nc_s = 0, nc_c = 0;
    CHECK(mbedtls_aes_crypt_ctr(&aes, sizeof(plain), &nc_s, iv_s, sb_s, plain, out_single) == 0);
    size_t off = 0;
    for (int i = 0; i < 3; i++) {
        CHECK(mbedtls_aes_crypt_ctr(&aes, chunks[i], &nc_c, iv_c, sb_c,
                                    plain + off, out_chunked + off) == 0);
        off += chunks[i];
    }
    CHECK(nc_c == nc_s && nc_c == 0u);
    CHECK(memcmp(iv_c, iv_s, sizeof(iv_s)) == 0);
    mbedtls_aes_free(&aes);
#endif

    CHECK(memcmp(out_single, out_chunked, sizeof(plain)) == 0);
    test_aes128_ctr(key, iv, out_chunked, out_dec, sizeof(plain));
    CHECK(memcmp(out_dec, plain, sizeof(plain)) == 0);
}

static int build_rtp_packet(uint8_t *buf,
                            uint32_t ssrc,
                            uint16_t seq,
                            uint32_t ts,
                            uint8_t csrc_count,
                            int with_ext,
                            const uint8_t *payload,
                            size_t payload_len)
{
    uint8_t vpxcc = (uint8_t)(0x80u | (with_ext ? 0x10u : 0x00u) | (csrc_count & 0x0Fu));
    buf[0] = vpxcc;
    buf[1] = 0xE8u; /* M=1, PT=104 */
    buf[2] = (uint8_t)(seq >> 8);
    buf[3] = (uint8_t)(seq & 0xFFu);
    buf[4] = (uint8_t)(ts >> 24);
    buf[5] = (uint8_t)(ts >> 16);
    buf[6] = (uint8_t)(ts >> 8);
    buf[7] = (uint8_t)(ts & 0xFFu);
    buf[8] = (uint8_t)(ssrc >> 24);
    buf[9] = (uint8_t)(ssrc >> 16);
    buf[10] = (uint8_t)(ssrc >> 8);
    buf[11] = (uint8_t)(ssrc & 0xFFu);

    size_t pos = 12u;
    for (uint8_t i = 0; i < csrc_count; i++) {
        buf[pos++] = 0xAAu;
        buf[pos++] = 0xBBu;
        buf[pos++] = 0xCCu;
        buf[pos++] = i;
    }
    if (with_ext) {
        /* RFC 8285 1-byte header extension: profile 0xBEDE, length = 2 words (8 bytes) */
        buf[pos++] = 0xBEu; buf[pos++] = 0xDEu;
        buf[pos++] = 0x00u; buf[pos++] = 0x02u;
        buf[pos++] = 0x12u; buf[pos++] = 0x00u; buf[pos++] = 0x05u; buf[pos++] = 0x21u;
        buf[pos++] = 0x00u; buf[pos++] = 0x01u; buf[pos++] = 0x00u; buf[pos++] = 0x00u;
    }
    if (payload_len > 0u) {
        memcpy(buf + pos, payload, payload_len);
    }
    return (int)(pos + payload_len);
}

/* Verify RFC 3711 Appendix B.3 key derivation & exact ciphertext/auth tag output */
static void test_rfc3711_known_answer_vector(void)
{
    /* RFC 3711 Appendix B.3 test vector master key (16B) + master salt (14B) */
    static const uint8_t master_key_salt[30] = {
        0xE1, 0xF9, 0x7A, 0x0D, 0x3E, 0x01, 0x8B, 0xE0,
        0xD6, 0x4F, 0xA3, 0x2C, 0x06, 0xDE, 0x41, 0x39,
        0x0E, 0xC6, 0x75, 0xAD, 0x49, 0x8A, 0xFE, 0xEB,
        0xB6, 0x96, 0x0B, 0x3A, 0xAB, 0xE6
    };
    /* Expected RFC 3711 Appendix B.3 derived SRTP session keys */
    static const uint8_t exp_k_e[16] = {
        0xC6, 0x1E, 0x7A, 0x93, 0x74, 0x4F, 0x39, 0xEE,
        0x10, 0x73, 0x4A, 0xFE, 0x3F, 0xF7, 0xA0, 0x87
    };
    static const uint8_t exp_k_a[20] = {
        0xCE, 0xBE, 0x32, 0x1F, 0x6F, 0xF7, 0x71, 0x6B,
        0x6F, 0xD4, 0xAB, 0x49, 0xAF, 0x25, 0x6A, 0x15,
        0x6D, 0x38, 0xBA, 0xA4
    };
    static const uint8_t exp_k_s[14] = {
        0x30, 0xCB, 0xBC, 0x08, 0x86, 0x3D, 0x8C, 0x85,
        0xD4, 0x9D, 0xB3, 0x4A, 0x9A, 0xE1
    };

    tailrtc_srtp_keys_t keys;
    memset(&keys, 0, sizeof(keys));
    memcpy(keys.local_key, master_key_salt, 30);
    keys.local_key_len = 30;
    memcpy(keys.remote_key, master_key_salt, 30);
    keys.remote_key_len = 30;

    tailrtc_srtp_t *tx = tailrtc_srtp_create(&keys);
    tailrtc_srtp_t *rx = tailrtc_srtp_create(&keys);
    CHECK(tx != NULL && rx != NULL);

    /* Build a deterministic RTP packet and compute expected ciphertext + HMAC-SHA1-80
     * directly from the RFC 3711 Appendix B.3 derived keys exp_k_e / exp_k_a / exp_k_s. */
    const uint8_t plain_payload[16] = {
        0xAB, 0xAB, 0xAB, 0xAB, 0xAB, 0xAB, 0xAB, 0xAB,
        0xAB, 0xAB, 0xAB, 0xAB, 0xAB, 0xAB, 0xAB, 0xAB
    };
    uint8_t pkt[128];
    int pkt_len = build_rtp_packet(pkt, 0xCAFEBABEu, 0x1234u, 0xDECADE00u, 0, 0,
                                   plain_payload, sizeof(plain_payload));
    CHECK(pkt_len == 28);

    uint8_t expected[128];
    memcpy(expected, pkt, (size_t)pkt_len);

    /* Independent RFC 3711 §4.1.1 encryption using Appendix B.3 expected k_e and k_s */
    uint8_t iv[16];
    memcpy(iv, exp_k_s, 14);
    iv[14] = 0; iv[15] = 0;
    iv[4] ^= 0xCAu; iv[5] ^= 0xFEu; iv[6] ^= 0xBAu; iv[7] ^= 0xBEu; /* SSRC */
    iv[12] ^= 0x12u; iv[13] ^= 0x34u;                                /* seq (ROC=0) */
    test_aes128_ctr(exp_k_e, iv, expected + 12, expected + 12, sizeof(plain_payload));

    /* Independent RFC 3711 §4.2.1 HMAC-SHA1-80 using Appendix B.3 expected k_a */
    uint8_t auth_in[132];
    memcpy(auth_in, expected, (size_t)pkt_len);
    memset(auth_in + pkt_len, 0, 4);
    uint8_t digest[20];
    CHECK(tailrtc_hmac_sha1(exp_k_a, sizeof(exp_k_a), auth_in, (size_t)pkt_len + 4u, digest) == 0);
    memcpy(expected + pkt_len, digest, 10);

    /* Compare our tailrtc_srtp_protect_rtp output byte-for-byte with Appendix B.3 reference */
    CHECK(tailrtc_srtp_protect_rtp(tx, pkt, &pkt_len, (int)sizeof(pkt)) == 0);
    CHECK(pkt_len == 38);
    CHECK(memcmp(pkt, expected, 38) == 0);

    CHECK(tailrtc_srtp_unprotect_rtp(rx, pkt, &pkt_len) == 0);
    CHECK(pkt_len == 28);
    CHECK(memcmp(pkt + 12, plain_payload, sizeof(plain_payload)) == 0);

    tailrtc_srtp_destroy(tx);
    tailrtc_srtp_destroy(rx);
}

static void test_srtp_rfc3711_edge_cases(const tailrtc_srtp_keys_t *tx_keys,
                                         const tailrtc_srtp_keys_t *rx_keys)
{
    tailrtc_srtp_t *tx = tailrtc_srtp_create(tx_keys);
    tailrtc_srtp_t *rx = tailrtc_srtp_create(rx_keys);
    CHECK(tx != NULL && rx != NULL);

    /* 1. RTP with CSRC (2 entries = 8B) + header extension (12B) -> 32B header */
    {
        const uint8_t payload[] = "CSRC + RFC 8285 extension payload!";
        uint8_t pkt[256], orig[256];
        int len = build_rtp_packet(pkt, 0x11223344u, 42u, 90000u, 2, 1, payload, sizeof(payload));
        CHECK(len == 32 + (int)sizeof(payload));
        memcpy(orig, pkt, (size_t)len);

        CHECK(tailrtc_srtp_protect_rtp(tx, pkt, &len, (int)sizeof(pkt)) == 0);
        CHECK(len == 32 + (int)sizeof(payload) + 10);
        /* Full 32-byte header (base + CSRC + extension) must remain plaintext */
        CHECK(memcmp(pkt, orig, 32) == 0);
        /* Payload must be encrypted */
        CHECK(memcmp(pkt + 32, payload, sizeof(payload)) != 0);

        CHECK(tailrtc_srtp_unprotect_rtp(rx, pkt, &len) == 0);
        CHECK(len == 32 + (int)sizeof(payload));
        CHECK(memcmp(pkt, orig, (size_t)len) == 0);
    }

    /* 2. Header-only RTP packet (0-byte payload) */
    {
        uint8_t pkt[64], orig[64];
        int len = build_rtp_packet(pkt, 0x11223344u, 43u, 93000u, 0, 0, NULL, 0);
        CHECK(len == 12);
        memcpy(orig, pkt, 12);
        CHECK(tailrtc_srtp_protect_rtp(tx, pkt, &len, (int)sizeof(pkt)) == 0);
        CHECK(len == 22);
        CHECK(tailrtc_srtp_unprotect_rtp(rx, pkt, &len) == 0);
        CHECK(len == 12 && memcmp(pkt, orig, 12) == 0);
    }

    /* 3. Malformed RTP headers must be rejected */
    {
        uint8_t bad[64];
        memset(bad, 0, sizeof(bad));
        int len = 24;
        /* Version != 2 */
        bad[0] = 0x40u;
        CHECK(tailrtc_srtp_protect_rtp(tx, bad, &len, (int)sizeof(bad)) < 0);
        /* CSRC overflows packet length */
        bad[0] = 0x8Fu; /* V=2, CC=15 -> 72B header > 24B */
        CHECK(tailrtc_srtp_protect_rtp(tx, bad, &len, (int)sizeof(bad)) < 0);
        /* Extension length overflows packet length */
        bad[0] = 0x90u; /* V=2, X=1 */
        bad[14] = 0x00u; bad[15] = 0x20u; /* 32 words = 128B > 24B */
        CHECK(tailrtc_srtp_protect_rtp(tx, bad, &len, (int)sizeof(bad)) < 0);
    }

    /* 4. 16-bit sequence number wraparound (65533, 65534, 65535, 0, 1) + ROC increment */
    {
        const uint32_t ssrc = 0x22334455u;
        uint8_t late_pkt[128], late_orig[128];
        int late_len = 0, late_orig_len = 0;

        /* Protect seq 65533, save for delayed delivery after wraparound */
        const uint8_t p_late[] = "delayed-pre-wrap";
        late_orig_len = build_rtp_packet(late_orig, ssrc, 65533u, 1000u, 0, 0, p_late, sizeof(p_late));
        memcpy(late_pkt, late_orig, (size_t)late_orig_len);
        late_len = late_orig_len;
        CHECK(tailrtc_srtp_protect_rtp(tx, late_pkt, &late_len, (int)sizeof(late_pkt)) == 0);

        /* Protect & unprotect 65534, 65535, 0 (ROC->1), 1 (ROC=1) */
        const uint16_t seqs[4] = { 65534u, 65535u, 0u, 1u };
        uint8_t seq0_protected[128];
        int seq0_protected_len = 0;
        for (int i = 0; i < 4; i++) {
            uint8_t pkt[128], orig[128];
            uint8_t pl[16];
            memset(pl, (uint8_t)(0x30 + i), sizeof(pl));
            int len = build_rtp_packet(pkt, ssrc, seqs[i], 2000u + (uint32_t)i * 3000u, 0, 0, pl, sizeof(pl));
            memcpy(orig, pkt, (size_t)len);

            CHECK(tailrtc_srtp_protect_rtp(tx, pkt, &len, (int)sizeof(pkt)) == 0);
            if (seqs[i] == 0u) {
                memcpy(seq0_protected, pkt, (size_t)len);
                seq0_protected_len = len;
            }
            CHECK(tailrtc_srtp_unprotect_rtp(rx, pkt, &len) == 0);
            CHECK(len == 12 + (int)sizeof(pl));
            CHECK(memcmp(pkt, orig, (size_t)len) == 0);
        }

        /* Now deliver delayed pre-wrap packet seq=65533 (ROC=0) while receiver is at (ROC=1, s_l=1) */
        CHECK(tailrtc_srtp_unprotect_rtp(rx, late_pkt, &late_len) == 0);
        CHECK(late_len == late_orig_len && memcmp(late_pkt, late_orig, (size_t)late_len) == 0);

        /* Verify ROC=1 packet seq=0 is REJECTED by a fresh receiver expecting ROC=0 */
        tailrtc_srtp_t *fresh_rx = tailrtc_srtp_create(rx_keys);
        CHECK(fresh_rx != NULL);
        int tmp_len = seq0_protected_len;
        CHECK(tailrtc_srtp_unprotect_rtp(fresh_rx, seq0_protected, &tmp_len) < 0);
        tailrtc_srtp_destroy(fresh_rx);
    }

    /* 5. Out-of-order within 64-packet replay window + replay & too-old rejection */
    {
        const uint32_t ssrc = 0x33445566u;
        uint8_t pkts[65][64];
        uint8_t origs[65][64];
        int lens[65];
        int orig_lens[65];

        /* Protect seq 99..163 (65 packets) */
        for (int i = 0; i < 65; i++) {
            uint8_t pl[8];
            memset(pl, (uint8_t)i, sizeof(pl));
            orig_lens[i] = build_rtp_packet(origs[i], ssrc, (uint16_t)(99 + i), 5000u + (uint32_t)i, 0, 0, pl, sizeof(pl));
            memcpy(pkts[i], origs[i], (size_t)orig_lens[i]);
            lens[i] = orig_lens[i];
            CHECK(tailrtc_srtp_protect_rtp(tx, pkts[i], &lens[i], (int)sizeof(pkts[i])) == 0);
        }

        /* Deliver highest packet seq=163 (index 64) first */
        uint8_t dup163[64];
        int dup163_len = lens[64];
        memcpy(dup163, pkts[64], (size_t)dup163_len);
        CHECK(tailrtc_srtp_unprotect_rtp(rx, pkts[64], &lens[64]) == 0);
        CHECK(lens[64] == orig_lens[64] && memcmp(pkts[64], origs[64], (size_t)lens[64]) == 0);

        /* Replay of seq=163 MUST fail */
        CHECK(tailrtc_srtp_unprotect_rtp(rx, dup163, &dup163_len) < 0);

        /* seq=99 (index 0, delta = -64) is outside 64-packet window -> MUST fail */
        CHECK(tailrtc_srtp_unprotect_rtp(rx, pkts[0], &lens[0]) < 0);

        /* seq=100 (index 1, delta = -63) is oldest valid slot in 64-packet window -> MUST succeed */
        uint8_t dup100[64];
        int dup100_len = lens[1];
        memcpy(dup100, pkts[1], (size_t)dup100_len);
        CHECK(tailrtc_srtp_unprotect_rtp(rx, pkts[1], &lens[1]) == 0);
        CHECK(lens[1] == orig_lens[1] && memcmp(pkts[1], origs[1], (size_t)lens[1]) == 0);

        /* Replay of seq=100 MUST fail */
        CHECK(tailrtc_srtp_unprotect_rtp(rx, dup100, &dup100_len) < 0);

        /* Mid-window out-of-order packets (seq=130, 162, 101) MUST succeed */
        const int mid_indices[3] = { 31, 63, 2 };
        for (int k = 0; k < 3; k++) {
            int idx = mid_indices[k];
            CHECK(tailrtc_srtp_unprotect_rtp(rx, pkts[idx], &lens[idx]) == 0);
            CHECK(lens[idx] == orig_lens[idx] && memcmp(pkts[idx], origs[idx], (size_t)lens[idx]) == 0);
        }
    }

    /* 6. Tampered header / tampered ciphertext / tampered tag must fail WITHOUT corrupting replay state */
    {
        const uint32_t ssrc = 0x44556677u;
        const uint8_t pl[] = "tamper-integrity-check";
        uint8_t orig[128], prot[128], copy[128];
        int orig_len = build_rtp_packet(orig, ssrc, 200u, 12345u, 0, 0, pl, sizeof(pl));
        memcpy(prot, orig, (size_t)orig_len);
        int prot_len = orig_len;
        CHECK(tailrtc_srtp_protect_rtp(tx, prot, &prot_len, (int)sizeof(prot)) == 0);

        /* Tamper RTP header (timestamp byte) */
        memcpy(copy, prot, (size_t)prot_len);
        copy[5] ^= 0x01u;
        int clen = prot_len;
        CHECK(tailrtc_srtp_unprotect_rtp(rx, copy, &clen) < 0);

        /* Tamper encrypted payload */
        memcpy(copy, prot, (size_t)prot_len);
        copy[12] ^= 0x80u;
        clen = prot_len;
        CHECK(tailrtc_srtp_unprotect_rtp(rx, copy, &clen) < 0);

        /* Tamper auth tag */
        memcpy(copy, prot, (size_t)prot_len);
        copy[prot_len - 1] ^= 0x01u;
        clen = prot_len;
        CHECK(tailrtc_srtp_unprotect_rtp(rx, copy, &clen) < 0);

        /* Original untampered packet MUST still succeed */
        clen = prot_len;
        CHECK(tailrtc_srtp_unprotect_rtp(rx, prot, &clen) == 0);
        CHECK(clen == orig_len && memcmp(prot, orig, (size_t)orig_len) == 0);
    }

    /* 7. SRTCP round-trip, tamper rejection without state corruption, out-of-order, and replay rejection */
    {
        const uint32_t ssrc = 0x55667788u;
        uint8_t pkts[66][128];
        uint8_t origs[66][128];
        int lens[66];

        for (int i = 0; i < 66; i++) {
            memset(origs[i], 0, 28);
            origs[i][0] = 0x80u;
            origs[i][1] = 200u; /* SR */
            origs[i][2] = 0u;
            origs[i][3] = 6u;
            origs[i][4] = (uint8_t)(ssrc >> 24);
            origs[i][5] = (uint8_t)(ssrc >> 16);
            origs[i][6] = (uint8_t)(ssrc >> 8);
            origs[i][7] = (uint8_t)(ssrc & 0xFFu);
            for (int b = 8; b < 28; b++) {
                origs[i][b] = (uint8_t)(i + b);
            }
            memcpy(pkts[i], origs[i], 28);
            lens[i] = 28;
            CHECK(tailrtc_srtp_protect_rtcp(tx, pkts[i], &lens[i], 128) == 0);
            CHECK(lens[i] == 28 + 4 + 10);
            /* Header bytes [0..8) remain plaintext, body [8..28) encrypted, E-bit = 1 */
            CHECK(memcmp(pkts[i], origs[i], 8) == 0);
            CHECK(memcmp(pkts[i] + 8, origs[i] + 8, 20) != 0);
            CHECK((pkts[i][28] & 0x80u) != 0u);
        }

        /* Tamper header, ciphertext, SRTCP index, and tag on packet 0; all must fail */
        uint8_t bad[128];
        int blen;
        memcpy(bad, pkts[0], (size_t)lens[0]); bad[1] ^= 0x01u; blen = lens[0];
        CHECK(tailrtc_srtp_unprotect_rtcp(rx, bad, &blen) < 0);
        memcpy(bad, pkts[0], (size_t)lens[0]); bad[10] ^= 0x40u; blen = lens[0];
        CHECK(tailrtc_srtp_unprotect_rtcp(rx, bad, &blen) < 0);
        memcpy(bad, pkts[0], (size_t)lens[0]); bad[31] ^= 0x01u; blen = lens[0];
        CHECK(tailrtc_srtp_unprotect_rtcp(rx, bad, &blen) < 0);
        memcpy(bad, pkts[0], (size_t)lens[0]); bad[lens[0] - 1] ^= 0x80u; blen = lens[0];
        CHECK(tailrtc_srtp_unprotect_rtcp(rx, bad, &blen) < 0);

        /* Deliver packet 65 (index 65) first */
        uint8_t dup65[128];
        int dup65_len = lens[65];
        memcpy(dup65, pkts[65], (size_t)dup65_len);
        CHECK(tailrtc_srtp_unprotect_rtcp(rx, pkts[65], &lens[65]) == 0);
        CHECK(lens[65] == 28 && memcmp(pkts[65], origs[65], 28) == 0);

        /* Replay of packet 65 MUST fail */
        CHECK(tailrtc_srtp_unprotect_rtcp(rx, dup65, &dup65_len) < 0);

        /* Packet 1 (index 1, delta = -64) is outside 64-packet window -> MUST fail */
        CHECK(tailrtc_srtp_unprotect_rtcp(rx, pkts[1], &lens[1]) < 0);

        /* Packet 2 (index 2, delta = -63) is oldest valid slot -> MUST succeed */
        uint8_t dup2[128];
        int dup2_len = lens[2];
        memcpy(dup2, pkts[2], (size_t)dup2_len);
        CHECK(tailrtc_srtp_unprotect_rtcp(rx, pkts[2], &lens[2]) == 0);
        CHECK(lens[2] == 28 && memcmp(pkts[2], origs[2], 28) == 0);

        /* Replay of packet 2 MUST fail */
        CHECK(tailrtc_srtp_unprotect_rtcp(rx, dup2, &dup2_len) < 0);

        /* TX duplicate (ssrc, seq) MUST be rejected to prevent AES-CTR nonce reuse */
        uint8_t dup_tx[64];
        memset(dup_tx, 0, sizeof(dup_tx));
        dup_tx[0] = 0x80; dup_tx[1] = 0x60;
        dup_tx[2] = 0x00; dup_tx[3] = 0x2A; /* seq=42 */
        dup_tx[8] = 0xDE; dup_tx[9] = 0xAD; dup_tx[10] = 0xBE; dup_tx[11] = 0xEF;
        memcpy(dup_tx + 12, "first", 5);
        int dup_tx_len = 17;
        CHECK(tailrtc_srtp_protect_rtp(tx, dup_tx, &dup_tx_len, (int)sizeof(dup_tx)) == 0);
        /* Re-protecting the same (ssrc, seq=42) MUST fail */
        dup_tx[0] = 0x80; dup_tx[1] = 0x60;
        dup_tx[2] = 0x00; dup_tx[3] = 0x2A;
        dup_tx[8] = 0xDE; dup_tx[9] = 0xAD; dup_tx[10] = 0xBE; dup_tx[11] = 0xEF;
        memcpy(dup_tx + 12, "second", 6);
        dup_tx_len = 18;
        CHECK(tailrtc_srtp_protect_rtp(tx, dup_tx, &dup_tx_len, (int)sizeof(dup_tx)) < 0);

        /* Unencrypted SRTCP (E = 0) MUST be rejected per RFC 8827 */
        uint8_t k_a_rtcp[20];
        uint8_t iv[16], zeros[20];
        memset(zeros, 0, sizeof(zeros));
        memcpy(iv, tx_keys->local_key + 16, 14);
        iv[7] ^= 0x04u; /* SRTCP auth key label */
        iv[14] = 0; iv[15] = 0;
        test_aes128_ctr(tx_keys->local_key, iv, zeros, k_a_rtcp, sizeof(k_a_rtcp));

        uint8_t plain_rtcp[64];
        memset(plain_rtcp, 0, sizeof(plain_rtcp));
        plain_rtcp[0] = 0x80; plain_rtcp[1] = 201; plain_rtcp[3] = 3;
        plain_rtcp[4] = 0x33; plain_rtcp[5] = 0x44; plain_rtcp[6] = 0x55; plain_rtcp[7] = 0x66;
        memcpy(plain_rtcp + 8, "PLAIN_RTCP_BODY!", 16);
        /* E=0, index=1 */
        plain_rtcp[24] = 0x00; plain_rtcp[25] = 0x00; plain_rtcp[26] = 0x00; plain_rtcp[27] = 0x01;
        uint8_t hmac_full[20];
        CHECK(tailrtc_hmac_sha1(k_a_rtcp, sizeof(k_a_rtcp), plain_rtcp, 28, hmac_full) == 0);
        memcpy(plain_rtcp + 28, hmac_full, 10);
        int plain_rtcp_len = 38;
        CHECK(tailrtc_srtp_unprotect_rtcp(rx, plain_rtcp, &plain_rtcp_len) < 0);

        /* Encrypted SRTCP (E = 1) on the same SSRC still succeeds */
        uint8_t enc_rtcp[64];
        memset(enc_rtcp, 0, sizeof(enc_rtcp));
        enc_rtcp[0] = 0x80; enc_rtcp[1] = 201; enc_rtcp[3] = 3;
        enc_rtcp[4] = 0x33; enc_rtcp[5] = 0x44; enc_rtcp[6] = 0x55; enc_rtcp[7] = 0x66;
        memcpy(enc_rtcp + 8, "ENCR_RTCP_BODY!!", 16);
        int enc_rtcp_len = 24;
        CHECK(tailrtc_srtp_protect_rtcp(tx, enc_rtcp, &enc_rtcp_len, (int)sizeof(enc_rtcp)) == 0);
        CHECK(tailrtc_srtp_unprotect_rtcp(rx, enc_rtcp, &enc_rtcp_len) == 0);
        CHECK(enc_rtcp_len == 24);
        CHECK(memcmp(enc_rtcp + 8, "ENCR_RTCP_BODY!!", 16) == 0);
    }

    tailrtc_srtp_destroy(tx);
    tailrtc_srtp_destroy(rx);
}

#if !defined(TAILRTC_CRYPTO_OPENSSL)
static int test_prng(void *ctx, unsigned char *buf, size_t len)
{
    uint64_t *state = (uint64_t *)ctx;
    for (size_t i = 0; i < len; i++) {
        uint64_t x = *state;
        x ^= x >> 12;
        x ^= x << 25;
        x ^= x >> 27;
        *state = x;
        buf[i] = (unsigned char)((x * 0x2545F4914F6CDD1DULL) >> 56);
    }
    return 0;
}

/* Verify a long-lived P-256 keypair remains usable after >32 other keypairs are generated. */
static void test_p256_keypair_lifetime_beyond_32(void)
{
    uint64_t rng_state = 0x9E3779B97F4A7C15ULL;
    mbedtls_ecp_keypair k0, peer;
    mbedtls_ecp_keypair_init(&k0);
    mbedtls_ecp_keypair_init(&peer);

    CHECK(mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, &k0, test_prng, &rng_state) == 0);
    CHECK(mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, &peer, test_prng, &rng_state) == 0);

    for (int i = 0; i < 40; i++) {
        mbedtls_ecp_keypair tmp;
        mbedtls_ecp_keypair_init(&tmp);
        CHECK(mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, &tmp, test_prng, &rng_state) == 0);
        mbedtls_ecp_keypair_free(&tmp);
    }

    /* 1. ECDSA sign + verify with k0 */
    unsigned char digest[32];
    for (size_t i = 0; i < sizeof(digest); i++) {
        digest[i] = (unsigned char)(0xA0u + i);
    }
    mbedtls_mpi r, s;
    mbedtls_mpi_init(&r);
    mbedtls_mpi_init(&s);
    CHECK(mbedtls_ecdsa_sign(&k0.grp, &r, &s, &k0.d, digest, sizeof(digest),
                             test_prng, &rng_state) == 0);
    CHECK(mbedtls_ecdsa_verify(&k0.grp, digest, sizeof(digest), &k0.Q, &r, &s) == 0);
    mbedtls_mpi_free(&r);
    mbedtls_mpi_free(&s);

    /* 2. ECDH shared secret with k0 and peer must succeed and agree */
    mbedtls_mpi z0, z1;
    mbedtls_mpi_init(&z0);
    mbedtls_mpi_init(&z1);
    CHECK(mbedtls_ecdh_compute_shared(&k0.grp, &z0, &peer.Q, &k0.d,
                                      test_prng, &rng_state) == 0);
    CHECK(mbedtls_ecdh_compute_shared(&peer.grp, &z1, &k0.Q, &peer.d,
                                      test_prng, &rng_state) == 0);
    CHECK(mbedtls_mpi_cmp_mpi(&z0, &z1) == 0);
    mbedtls_mpi_free(&z0);
    mbedtls_mpi_free(&z1);

    /* 3. mbedtls_ecp_check_pub_priv on k0 (positive and negative) */
    CHECK(mbedtls_ecp_check_pub_priv(&k0, &k0, test_prng, &rng_state) == 0);
    CHECK(mbedtls_ecp_check_pub_priv(&peer, &k0, test_prng, &rng_state) != 0);

    /* 4. mbedtls_ecdsa_from_keypair preserves cached keypair for signing */
    mbedtls_ecdsa_context copied;
    mbedtls_ecdsa_init(&copied);
    CHECK(mbedtls_ecdsa_from_keypair(&copied, &k0) == 0);
    mbedtls_mpi_init(&r);
    mbedtls_mpi_init(&s);
    CHECK(mbedtls_ecdsa_sign(&copied.grp, &r, &s, &copied.d, digest, sizeof(digest),
                             test_prng, &rng_state) == 0);
    CHECK(mbedtls_ecdsa_verify(&k0.grp, digest, sizeof(digest), &k0.Q, &r, &s) == 0);
    mbedtls_mpi_free(&r);
    mbedtls_mpi_free(&s);
    mbedtls_ecdsa_free(&copied);

    mbedtls_ecp_keypair_free(&peer);
    mbedtls_ecp_keypair_free(&k0);
}
#endif

int main(void)
{
    CHECK(tailrtc_srtp_global_init() == 0);

    /* 1. Happy-path DTLS 1.2 handshake + SRTP RTP/RTCP round-trip */
    tailrtc_srtp_keys_t client_keys, server_keys;
    memset(&client_keys, 0, sizeof(client_keys));
    memset(&server_keys, 0, sizeof(server_keys));
    CHECK(run_dtls_handshake(NULL, NULL, &client_keys, &server_keys) == 0);

    CHECK(client_keys.local_key_len == 30 && server_keys.remote_key_len == 30);
    CHECK(memcmp(client_keys.local_key, server_keys.remote_key, 30) == 0);
    CHECK(memcmp(server_keys.local_key, client_keys.remote_key, 30) == 0);

    tailrtc_srtp_t *s_tx = tailrtc_srtp_create(&server_keys);
    tailrtc_srtp_t *c_rx = tailrtc_srtp_create(&client_keys);
    CHECK(s_tx != NULL && c_rx != NULL);

    uint8_t rtp[256];
    memset(rtp, 0, sizeof(rtp));
    rtp[0] = 0x80; rtp[1] = 0xE8; /* PT=104, M=1 */
    rtp[2] = 0x00; rtp[3] = 0x01; /* seq=1 */
    rtp[8] = 0x12; rtp[9] = 0x34; rtp[10] = 0x56; rtp[11] = 0x78; /* SSRC */
    const char *payload = "Hello TailRTC SRTP!";
    memcpy(rtp + 12, payload, strlen(payload));
    int rtp_len = 12 + (int)strlen(payload);

    CHECK(tailrtc_srtp_protect_rtp(s_tx, rtp, &rtp_len, (int)sizeof(rtp)) == 0);
    CHECK(rtp_len == 12 + (int)strlen(payload) + 10); /* 80-bit auth tag */
    CHECK(memcmp(rtp + 12, payload, strlen(payload)) != 0);

    /* Save protected copy for tamper & replay tests */
    uint8_t rtp_saved[256];
    int rtp_saved_len = rtp_len;
    memcpy(rtp_saved, rtp, (size_t)rtp_len);

    /* Tampered tag MUST be rejected */
    uint8_t rtp_tampered[256];
    int rtp_tampered_len = rtp_len;
    memcpy(rtp_tampered, rtp, (size_t)rtp_len);
    rtp_tampered[rtp_tampered_len - 1] ^= 0xFFu;
    CHECK(tailrtc_srtp_unprotect_rtp(c_rx, rtp_tampered, &rtp_tampered_len) < 0);

    /* Valid packet succeeds */
    CHECK(tailrtc_srtp_unprotect_rtp(c_rx, rtp, &rtp_len) == 0);
    CHECK(rtp_len == 12 + (int)strlen(payload));
    CHECK(memcmp(rtp + 12, payload, strlen(payload)) == 0);

    /* Replay of same protected packet MUST be rejected */
    CHECK(tailrtc_srtp_unprotect_rtp(c_rx, rtp_saved, &rtp_saved_len) < 0);

    /* RTCP round-trip + tamper rejection */
    uint8_t rtcp[128];
    memset(rtcp, 0, sizeof(rtcp));
    rtcp[0] = 0x80; rtcp[1] = 200; rtcp[2] = 0; rtcp[3] = 6;
    rtcp[4] = 0x12; rtcp[5] = 0x34; rtcp[6] = 0x56; rtcp[7] = 0x78;
    int rtcp_len = 28;
    CHECK(tailrtc_srtp_protect_rtcp(s_tx, rtcp, &rtcp_len, (int)sizeof(rtcp)) == 0);
    uint8_t rtcp_tampered[128];
    int rtcp_tampered_len = rtcp_len;
    memcpy(rtcp_tampered, rtcp, (size_t)rtcp_len);
    rtcp_tampered[rtcp_tampered_len - 1] ^= 0x80u;
    CHECK(tailrtc_srtp_unprotect_rtcp(c_rx, rtcp_tampered, &rtcp_tampered_len) < 0);
    CHECK(tailrtc_srtp_unprotect_rtcp(c_rx, rtcp, &rtcp_len) == 0);
    CHECK(rtcp_len == 28 && rtcp[1] == 200);

    tailrtc_srtp_destroy(s_tx);
    tailrtc_srtp_destroy(c_rx);

    /* 2. Adversarial DTLS: fingerprint mismatch fails closed with -4 */
    const char *wrong_fp =
        "00:00:00:00:00:00:00:00:00:00:00:00:00:00:00:00:"
        "00:00:00:00:00:00:00:00:00:00:00:00:00:00:00:00";
    CHECK(run_dtls_handshake(wrong_fp, NULL, &client_keys, &server_keys) == -4);

    /* 3. Adversarial DTLS: empty expected fingerprint fails closed with -4 */
    CHECK(run_dtls_handshake("", NULL, &client_keys, &server_keys) == -4);

    /* 4. Fragmented ClientHello reassembly (out-of-order + duplicate, and coalesced in one datagram) */
    test_fragmented_client_hello(0);
    test_fragmented_client_hello(1);

    /* 5. RFC 3711 Appendix B.3 KDF + SRTP known-answer vector */
    test_rfc3711_known_answer_vector();

    /* 6. RFC 3711 SRTP/SRTCP comprehensive edge cases */
    test_srtp_rfc3711_edge_cases(&server_keys, &client_keys);

    /* 7. Dropped DTLS flight timeout retransmission + SRTP round-trip */
    test_dtls_dropped_flight_retransmit();

    /* 8. 4,096-byte chunked unaligned AES-CTR across batch boundary */
    test_aes128_ctr_chunked_unaligned_4096();

#if !defined(TAILRTC_CRYPTO_OPENSSL)
    /* 9. P-256 keypair lifetime beyond 32 generated keypairs */
    test_p256_keypair_lifetime_beyond_32();
#endif

    printf("test_dtls_srtp: PASS\n");
    return 0;
}
