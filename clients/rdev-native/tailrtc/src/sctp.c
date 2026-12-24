#include "sctp_internal.h"

#include <stdlib.h>
#include <string.h>

/* ---- CRC-32C (Castagnoli, reflected polynomial 0x82F63B78) ---- */
static uint32_t s_crc32c_table[256];
static tailrtc_once_t s_crc32c_once = TAILRTC_ONCE_INIT;

static void crc32c_init_table(void)
{
    for (uint32_t i = 0; i < 256u; i++) {
        uint32_t c = i;
        for (int j = 0; j < 8; j++) {
            c = (c & 1u) ? (0x82F63B78u ^ (c >> 1)) : (c >> 1);
        }
        s_crc32c_table[i] = c;
    }
}

static uint32_t crc32c_update(uint32_t crc, const uint8_t *data, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        crc = s_crc32c_table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    }
    return crc;
}

uint32_t tailrtc_crc32c(const uint8_t *data, size_t len)
{
    tailrtc_once(&s_crc32c_once, crc32c_init_table);
    if (!data && len > 0) {
        return 0;
    }
    return ~crc32c_update(0xFFFFFFFFu, data, len);
}

static uint32_t sctp_packet_crc32c(const uint8_t *pkt, size_t len)
{
    tailrtc_once(&s_crc32c_once, crc32c_init_table);
    static const uint8_t k_zero4[4] = {0, 0, 0, 0};
    uint32_t c = 0xFFFFFFFFu;
    c = crc32c_update(c, pkt, 8u);
    c = crc32c_update(c, k_zero4, 4u);
    if (len > 12u) {
        c = crc32c_update(c, pkt + 12u, len - 12u);
    }
    return ~c;
}

static int sctp_random_bytes(uint8_t *out, size_t len)
{
    return tailrtc_random_bytes(out, len);
}

static bool sctp_compute_cookie_mac(const uint8_t secret[32],
                                    const uint8_t body[32],
                                    uint8_t out_mac[16])
{
    uint8_t digest[32];
    if (tailrtc_hmac_sha256(secret, 32u, body, 32u, digest) != 0) {
        tailrtc_zeroize(digest, sizeof(digest));
        return false;
    }
    memcpy(out_mac, digest, 16u);
    tailrtc_zeroize(digest, sizeof(digest));
    return true;
}

int sctp_send_raw_packet(tailrtc_sctp_t *sctp,
                         uint32_t vtag,
                         const uint8_t *chunks,
                         size_t chunks_len)
{
    if (!sctp || !sctp->cfg.send_cb || 12u + chunks_len > 1400u) {
        return -1;
    }
    uint8_t pkt[1400];
    sctp_wr_be16(pkt + 0, sctp->cfg.local_port);
    sctp_wr_be16(pkt + 2, sctp->cfg.remote_port);
    sctp_wr_be32(pkt + 4, vtag);
    sctp_wr_le32(pkt + 8, 0u);
    memcpy(pkt + 12, chunks, chunks_len);
    size_t total_len = 12u + chunks_len;
    uint32_t crc = sctp_packet_crc32c(pkt, total_len);
    sctp_wr_le32(pkt + 8, crc);
    return sctp->cfg.send_cb(sctp->cfg.cb_ctx, pkt, total_len);
}

static void sctp_send_init(tailrtc_sctp_t *sctp, uint64_t now_ms)
{
    uint8_t chunk[24];
    chunk[0] = SCTP_CHUNK_INIT;
    chunk[1] = 0u;
    sctp_wr_be16(chunk + 2, 24u);
    sctp_wr_be32(chunk + 4, sctp->local_vtag);
    sctp_wr_be32(chunk + 8, SCTP_DEFAULT_RWND);
    sctp_wr_be16(chunk + 12, SCTP_MAX_STREAMS);
    sctp_wr_be16(chunk + 14, SCTP_MAX_STREAMS);
    sctp_wr_be32(chunk + 16, sctp->local_init_tsn);
    /* RFC 3758 §3.3.1: Forward-TSN-Supported parameter (type=0xC000, len=4) */
    sctp_wr_be16(chunk + 20, SCTP_PARAM_FORWARD_TSN_SUPPORTED);
    sctp_wr_be16(chunk + 22, 4u);

    (void)sctp_send_raw_packet(sctp, 0u, chunk, sizeof(chunk));
    sctp->t1_active = 1;
    sctp->t1_expire_ms = now_ms + sctp->rto_ms;
}

static void sctp_send_init_ack(tailrtc_sctp_t *sctp,
                               uint32_t peer_vtag,
                               uint32_t peer_init_tsn,
                               uint32_t peer_rwnd,
                               uint64_t now_ms)
{
    uint8_t cookie[SCTP_COOKIE_SIZE];
    sctp_wr_be32(cookie + 0, SCTP_COOKIE_MAGIC);
    sctp_wr_be32(cookie + 4, sctp->local_vtag);
    sctp_wr_be32(cookie + 8, peer_vtag);
    sctp_wr_be32(cookie + 12, sctp->local_init_tsn);
    sctp_wr_be32(cookie + 16, peer_init_tsn);
    sctp_wr_be32(cookie + 20, peer_rwnd);
    sctp_wr_be32(cookie + 24, (uint32_t)(now_ms >> 32));
    sctp_wr_be32(cookie + 28, (uint32_t)(now_ms & 0xFFFFFFFFu));
    if (!sctp_compute_cookie_mac(sctp->cookie_secret, cookie, cookie + 32)) {
        return; /* fail closed: drop INIT if HMAC fails */
    }

    uint8_t chunk[20 + 4 + SCTP_COOKIE_SIZE + 4];
    chunk[0] = SCTP_CHUNK_INIT_ACK;
    chunk[1] = 0u;
    sctp_wr_be16(chunk + 2, (uint16_t)sizeof(chunk));
    sctp_wr_be32(chunk + 4, sctp->local_vtag);
    sctp_wr_be32(chunk + 8, SCTP_DEFAULT_RWND);
    sctp_wr_be16(chunk + 12, SCTP_MAX_STREAMS);
    sctp_wr_be16(chunk + 14, SCTP_MAX_STREAMS);
    sctp_wr_be32(chunk + 16, sctp->local_init_tsn);
    /* State Cookie parameter (TLV) */
    sctp_wr_be16(chunk + 20, SCTP_PARAM_STATE_COOKIE);
    sctp_wr_be16(chunk + 22, (uint16_t)(4u + SCTP_COOKIE_SIZE));
    memcpy(chunk + 24, cookie, SCTP_COOKIE_SIZE);
    /* RFC 3758 §3.3.1: Forward-TSN-Supported parameter (type=0xC000, len=4) */
    sctp_wr_be16(chunk + 24 + SCTP_COOKIE_SIZE, SCTP_PARAM_FORWARD_TSN_SUPPORTED);
    sctp_wr_be16(chunk + 26 + SCTP_COOKIE_SIZE, 4u);

    (void)sctp_send_raw_packet(sctp, peer_vtag, chunk, sizeof(chunk));
}

static void sctp_send_cookie_echo(tailrtc_sctp_t *sctp, uint64_t now_ms)
{
    if (sctp->peer_cookie_len == 0 || sctp->peer_cookie_len > sizeof(sctp->peer_cookie)) {
        return;
    }
    uint8_t chunk[4 + sizeof(sctp->peer_cookie) + 4];
    size_t clen = 4u + sctp->peer_cookie_len;
    size_t padded = (clen + 3u) & ~3u;
    memset(chunk, 0, padded);
    chunk[0] = SCTP_CHUNK_COOKIE_ECHO;
    chunk[1] = 0u;
    sctp_wr_be16(chunk + 2, (uint16_t)clen);
    memcpy(chunk + 4, sctp->peer_cookie, sctp->peer_cookie_len);

    (void)sctp_send_raw_packet(sctp, sctp->peer_vtag, chunk, padded);
    sctp->t1_active = 1;
    sctp->t1_expire_ms = now_ms + sctp->rto_ms;
}

static void sctp_send_cookie_ack(tailrtc_sctp_t *sctp)
{
    uint8_t chunk[4];
    chunk[0] = SCTP_CHUNK_COOKIE_ACK;
    chunk[1] = 0u;
    sctp_wr_be16(chunk + 2, 4u);
    (void)sctp_send_raw_packet(sctp, sctp->peer_vtag, chunk, sizeof(chunk));
}

tailrtc_sctp_t *tailrtc_sctp_create(const tailrtc_sctp_config_t *cfg)
{
    if (!cfg || !cfg->send_cb) {
        return NULL;
    }
    tailrtc_sctp_t *sctp = (tailrtc_sctp_t *)calloc(1, sizeof(*sctp));
    if (!sctp) {
        return NULL;
    }
    sctp->cfg = *cfg;
    if (sctp->cfg.local_port == 0) sctp->cfg.local_port = 5000u;
    if (sctp->cfg.remote_port == 0) sctp->cfg.remote_port = 5000u;
    sctp->state = sctp->cfg.is_client ? SCTP_STATE_CLOSED : SCTP_STATE_LISTEN;
    sctp->peer_a_rwnd = SCTP_DEFAULT_RWND;
    sctp->cwnd = 65536u;
    sctp->ssthresh = SCTP_DEFAULT_RWND;
    sctp->rto_ms = 200ULL;

    tailrtc_mutex_init(&sctp->tx_msg_lock);
    atomic_init(&sctp->established_atomic, 0);
    atomic_init(&sctp->dc_open_atomic, 0);
    atomic_init(&sctp->dc_stream_id_atomic, 0);

    if (sctp_random_bytes((uint8_t *)&sctp->local_vtag, sizeof(sctp->local_vtag)) != 0 ||
        sctp_random_bytes((uint8_t *)&sctp->local_init_tsn, sizeof(sctp->local_init_tsn)) != 0 ||
        sctp_random_bytes(sctp->cookie_secret, sizeof(sctp->cookie_secret)) != 0) {
        tailrtc_sctp_destroy(sctp);
        return NULL;
    }
    if (sctp->local_vtag == 0u) sctp->local_vtag = 0x54524301u;
    sctp->next_tsn = sctp->local_init_tsn;

    return sctp;
}

void tailrtc_sctp_destroy(tailrtc_sctp_t *sctp)
{
    if (!sctp) {
        return;
    }
    tailrtc_zeroize(sctp->cookie_secret, sizeof(sctp->cookie_secret));
    tailrtc_mutex_destroy(&sctp->tx_msg_lock);
    free(sctp);
}

void tailrtc_sctp_start(tailrtc_sctp_t *sctp, uint64_t now_ms)
{
    if (!sctp) {
        return;
    }
    if (sctp->cfg.is_client && sctp->state == SCTP_STATE_CLOSED) {
        sctp->state = SCTP_STATE_COOKIE_WAIT;
        sctp_send_init(sctp, now_ms);
    }
}

int tailrtc_sctp_feed_packet(tailrtc_sctp_t *sctp, const uint8_t *pkt, size_t len, uint64_t now_ms)
{
    if (!sctp || !pkt || len < 16u) {
        return -1;
    }

    uint32_t rx_vtag = sctp_rd_be32(pkt + 4u);
    uint32_t rx_crc = sctp_rd_le32(pkt + 8u);
    uint32_t calc_crc = sctp_packet_crc32c(pkt, len);
    if (rx_crc != calc_crc) {
        return -2;
    }

    size_t off = 12u;
    while (off + 4u <= len) {
        uint8_t ctype = pkt[off + 0u];
        uint8_t cflags = pkt[off + 1u];
        uint16_t clen = sctp_rd_be16(pkt + off + 2u);
        if (clen < 4u || off + clen > len) {
            return -3;
        }
        const uint8_t *body = pkt + off + 4u;
        size_t body_len = (size_t)clen - 4u;

        if (ctype == SCTP_CHUNK_INIT) {
            if (rx_vtag != 0u || body_len < 16u) {
                return -4;
            }
            uint32_t peer_vtag = sctp_rd_be32(body + 0u);
            uint32_t peer_rwnd = sctp_rd_be32(body + 4u);
            uint32_t peer_init_tsn = sctp_rd_be32(body + 12u);
            if (peer_vtag == 0u) {
                return -4;
            }
            sctp_send_init_ack(sctp, peer_vtag, peer_init_tsn, peer_rwnd, now_ms);
        } else if (ctype == SCTP_CHUNK_INIT_ACK) {
            if (rx_vtag != sctp->local_vtag || body_len < 16u) {
                return -4;
            }
            if (sctp->state == SCTP_STATE_COOKIE_WAIT) {
                uint32_t peer_vtag = sctp_rd_be32(body + 0u);
                uint32_t peer_rwnd = sctp_rd_be32(body + 4u);
                uint32_t peer_init_tsn = sctp_rd_be32(body + 12u);
                if (peer_vtag == 0u) {
                    return -4;
                }
                /* Find State Cookie TLV (0x0007) */
                size_t poff = 16u;
                const uint8_t *cookie_ptr = NULL;
                size_t cookie_len = 0u;
                while (poff + 4u <= body_len) {
                    uint16_t ptype = sctp_rd_be16(body + poff);
                    uint16_t plen = sctp_rd_be16(body + poff + 2u);
                    if (plen < 4u || poff + plen > body_len) {
                        break;
                    }
                    if (ptype == SCTP_PARAM_STATE_COOKIE) {
                        cookie_ptr = body + poff + 4u;
                        cookie_len = (size_t)plen - 4u;
                        break;
                    }
                    size_t step = ((size_t)plen + 3u) & ~3u;
                    if (step > body_len - poff) {
                        break;
                    }
                    poff += step;
                }
                if (cookie_ptr && cookie_len > 0 && cookie_len <= sizeof(sctp->peer_cookie)) {
                    sctp->peer_vtag = peer_vtag;
                    sctp->peer_a_rwnd = peer_rwnd > 0 ? peer_rwnd : SCTP_DEFAULT_RWND;
                    sctp->peer_cum_tsn = peer_init_tsn - 1u;
                    sctp->has_peer_tsn = 1;
                    memcpy(sctp->peer_cookie, cookie_ptr, cookie_len);
                    sctp->peer_cookie_len = cookie_len;
                    sctp->state = SCTP_STATE_COOKIE_ECHOED;
                    sctp_send_cookie_echo(sctp, now_ms);
                }
            }
        } else if (ctype == SCTP_CHUNK_COOKIE_ECHO) {
            if (sctp->state == SCTP_STATE_CLOSED) {
                return -4;
            }
            if (rx_vtag != sctp->local_vtag || body_len != SCTP_COOKIE_SIZE) {
                return -4;
            }
            if (sctp_rd_be32(body + 0u) != SCTP_COOKIE_MAGIC ||
                sctp_rd_be32(body + 4u) != sctp->local_vtag) {
                return -4;
            }
            uint8_t expected_mac[16];
            if (!sctp_compute_cookie_mac(sctp->cookie_secret, body, expected_mac)) {
                return -4; /* fail closed: reject COOKIE-ECHO if HMAC fails */
            }
            uint8_t diff = 0u;
            for (size_t i = 0; i < 16u; i++) {
                diff |= (uint8_t)(expected_mac[i] ^ body[32u + i]);
            }
            if (diff != 0u) {
                return -4;
            }
            uint64_t cookie_ts = ((uint64_t)sctp_rd_be32(body + 24u) << 32) |
                                 (uint64_t)sctp_rd_be32(body + 28u);
            if (now_ms < cookie_ts || (now_ms - cookie_ts) > 60000ULL) {
                return -4;
            }
            if (sctp->state != SCTP_STATE_ESTABLISHED) {
                sctp->peer_vtag = sctp_rd_be32(body + 8u);
                sctp->peer_cum_tsn = sctp_rd_be32(body + 16u) - 1u;
                sctp->has_peer_tsn = 1;
                uint32_t rwnd = sctp_rd_be32(body + 20u);
                sctp->peer_a_rwnd = rwnd > 0 ? rwnd : SCTP_DEFAULT_RWND;
                sctp->state = SCTP_STATE_ESTABLISHED;
                sctp->t1_active = 0;
                atomic_store_explicit(&sctp->established_atomic, 1, memory_order_release);
            }
            sctp_send_cookie_ack(sctp);
            sctp_drain_user_queue(sctp, now_ms);
        } else if (ctype == SCTP_CHUNK_COOKIE_ACK) {
            if (rx_vtag != sctp->local_vtag) {
                return -4;
            }
            if (sctp->state == SCTP_STATE_COOKIE_ECHOED) {
                sctp->state = SCTP_STATE_ESTABLISHED;
                sctp->t1_active = 0;
                atomic_store_explicit(&sctp->established_atomic, 1, memory_order_release);
                sctp_drain_user_queue(sctp, now_ms);
            }
        } else if (ctype == SCTP_CHUNK_DATA) {
            if (rx_vtag != sctp->local_vtag) {
                return -4;
            }
            sctp_handle_data(sctp, cflags, body, body_len, now_ms);
        } else if (ctype == SCTP_CHUNK_SACK) {
            if (rx_vtag != sctp->local_vtag) {
                return -4;
            }
            sctp_handle_sack(sctp, body, body_len, now_ms);
        } else if (ctype == SCTP_CHUNK_FORWARD_TSN) {
            if (rx_vtag != sctp->local_vtag) {
                return -4;
            }
            sctp_handle_forward_tsn(sctp, body, body_len, now_ms);
        } else if (ctype == SCTP_CHUNK_HEARTBEAT) {
            if (rx_vtag != sctp->local_vtag) {
                return -4;
            }
            /* Cap HEARTBEAT-ACK echo packet to <= 1120 B (under DTLS 1200 B MTU payload
             * limit); silently drop larger PMTU probes per RFC 4821. */
            size_t hlen = 4u + body_len;
            size_t padded = (hlen + 3u) & ~3u;
            if (12u + padded <= 1120u) {
                uint8_t hb[1120];
                memset(hb + hlen, 0, padded - hlen);
                hb[0] = SCTP_CHUNK_HEARTBEAT_ACK;
                hb[1] = 0u;
                sctp_wr_be16(hb + 2u, (uint16_t)hlen);
                if (body_len > 0) {
                    memcpy(hb + 4u, body, body_len);
                }
                (void)sctp_send_raw_packet(sctp, sctp->peer_vtag, hb, padded);
            }
        } else if (ctype == SCTP_CHUNK_SHUTDOWN) {
            if (rx_vtag == sctp->local_vtag) {
                uint8_t ack[4] = {SCTP_CHUNK_SHUTDOWN_ACK, 0u, 0u, 4u};
                (void)sctp_send_raw_packet(sctp, sctp->peer_vtag, ack, sizeof(ack));
                sctp->state = SCTP_STATE_CLOSED;
                atomic_store_explicit(&sctp->established_atomic, 0, memory_order_release);
                atomic_store_explicit(&sctp->dc_open_atomic, 0, memory_order_release);
            }
        } else if (ctype == SCTP_CHUNK_SHUTDOWN_ACK) {
            if (rx_vtag == sctp->local_vtag) {
                uint8_t comp[4] = {SCTP_CHUNK_SHUTDOWN_COMPLETE, 0u, 0u, 4u};
                (void)sctp_send_raw_packet(sctp, sctp->peer_vtag, comp, sizeof(comp));
                sctp->state = SCTP_STATE_CLOSED;
                atomic_store_explicit(&sctp->established_atomic, 0, memory_order_release);
                atomic_store_explicit(&sctp->dc_open_atomic, 0, memory_order_release);
            }
        } else if (ctype == SCTP_CHUNK_ABORT) {
            sctp->state = SCTP_STATE_CLOSED;
            atomic_store_explicit(&sctp->established_atomic, 0, memory_order_release);
            atomic_store_explicit(&sctp->dc_open_atomic, 0, memory_order_release);
            return 0;
        }

        size_t padded = ((size_t)clen + 3u) & ~3u;
        if (padded > len - off) {
            break;
        }
        off += padded;
    }

    return 0;
}

void tailrtc_sctp_tick(tailrtc_sctp_t *sctp, uint64_t now_ms)
{
    if (!sctp) {
        return;
    }

    /* Handshake T1-init / T1-cookie retransmit */
    if (sctp->t1_active && now_ms >= sctp->t1_expire_ms) {
        if (sctp->rto_ms < 1000ULL) {
            sctp->rto_ms *= 2ULL;
            if (sctp->rto_ms > 1000ULL) sctp->rto_ms = 1000ULL;
        }
        if (sctp->state == SCTP_STATE_COOKIE_WAIT) {
            sctp_send_init(sctp, now_ms);
        } else if (sctp->state == SCTP_STATE_COOKIE_ECHOED) {
            sctp_send_cookie_echo(sctp, now_ms);
        } else {
            sctp->t1_active = 0;
        }
    }

    /* Delayed SACK timer (20 ms) */
    if (sctp->sack_pending && now_ms >= sctp->sack_expire_ms) {
        sctp_send_sack(sctp);
    }

    /* T3-rtx retransmission timer */
    if (sctp->state == SCTP_STATE_ESTABLISHED && sctp->t3_active && now_ms >= sctp->t3_expire_ms) {
        if (sctp->tx_tail == sctp->tx_next_send) {
            sctp->t3_active = 0;
        } else {
            sctp->ssthresh = sctp->cwnd / 2u;
            if (sctp->ssthresh < 4u * SCTP_MAX_CHUNK_PAYLOAD) {
                sctp->ssthresh = 4u * SCTP_MAX_CHUNK_PAYLOAD;
            }
            sctp->cwnd = 4u * SCTP_MAX_CHUNK_PAYLOAD;

            int rtx_budget = 16;
            for (uint32_t idx = sctp->tx_tail; idx != sctp->tx_next_send && rtx_budget > 0; idx++) {
                sctp_tx_chunk_t *c = &sctp->tx_chunks[idx & SCTP_TX_MASK];
                if (!c->sacked) {
                    (void)sctp_send_data_chunk(sctp, c);
                    c->send_ms = now_ms;
                    c->miss_indications = 0u;
                    rtx_budget--;
                }
            }
            if (sctp->rto_ms < 1000ULL) {
                sctp->rto_ms *= 2ULL;
                if (sctp->rto_ms > 1000ULL) sctp->rto_ms = 1000ULL;
            }
            sctp->t3_expire_ms = now_ms + sctp->rto_ms;
        }
    }

    sctp_drain_user_queue(sctp, now_ms);
    sctp_flush_tx(sctp, now_ms);
}

static int sctp_enqueue_user(tailrtc_sctp_t *sctp, const uint8_t *data, size_t len, bool is_binary)
{
    if (!sctp || (!data && len > 0) || len > TAILRTC_SCTP_MAX_MSG_SIZE) {
        return -1;
    }
    if (!atomic_load_explicit(&sctp->dc_open_atomic, memory_order_acquire)) {
        return -2;
    }
    uint16_t sid = atomic_load_explicit(&sctp->dc_stream_id_atomic, memory_order_acquire);

    tailrtc_mutex_lock(&sctp->tx_msg_lock);
    uint32_t msg_used = sctp->tx_msg_head - sctp->tx_msg_tail;
    uint32_t buf_used = sctp->tx_buf_head - sctp->tx_buf_tail;
    if (msg_used >= SCTP_TX_MSG_RING_CAP || buf_used + (uint32_t)len > SCTP_TX_MSG_BUF_CAP) {
        tailrtc_mutex_unlock(&sctp->tx_msg_lock);
        return -3;
    }

    uint32_t bpos = sctp->tx_buf_head % SCTP_TX_MSG_BUF_CAP;
    if (len > 0) {
        uint32_t first = SCTP_TX_MSG_BUF_CAP - bpos;
        if (first >= (uint32_t)len) {
            memcpy(sctp->tx_msg_buf + bpos, data, len);
        } else {
            memcpy(sctp->tx_msg_buf + bpos, data, first);
            memcpy(sctp->tx_msg_buf, data + first, len - first);
        }
        sctp->tx_buf_head += (uint32_t)len;
    }

    sctp_tx_msg_desc_t *d = &sctp->tx_msgs[sctp->tx_msg_head % SCTP_TX_MSG_RING_CAP];
    d->buf_offset = bpos;
    d->len = (uint32_t)len;
    if (is_binary) {
        d->ppid = (len == 0u) ? SCTP_PPID_BINARY_EMPTY : SCTP_PPID_BINARY;
    } else {
        d->ppid = (len == 0u) ? SCTP_PPID_STRING_EMPTY : SCTP_PPID_STRING;
    }
    d->stream_id = sid;
    sctp->tx_msg_head++;
    tailrtc_mutex_unlock(&sctp->tx_msg_lock);
    return 0;
}

int tailrtc_sctp_enqueue_text(tailrtc_sctp_t *sctp, const char *utf8, size_t len)
{
    return sctp_enqueue_user(sctp, (const uint8_t *)utf8, len, false);
}

int tailrtc_sctp_enqueue_binary(tailrtc_sctp_t *sctp, const uint8_t *data, size_t len)
{
    return sctp_enqueue_user(sctp, data, len, true);
}

int tailrtc_sctp_send_message(tailrtc_sctp_t *sctp,
                              uint16_t stream_id,
                              uint32_t ppid,
                              const uint8_t *data,
                              size_t len,
                              uint64_t now_ms)
{
    if (!sctp || sctp->state != SCTP_STATE_ESTABLISHED) {
        return -1;
    }
    return sctp_enqueue_chunks(sctp, stream_id, ppid, data, len, now_ms);
}

int tailrtc_sctp_is_established(const tailrtc_sctp_t *sctp)
{
    return sctp ? atomic_load_explicit(&sctp->established_atomic, memory_order_acquire) : 0;
}

int tailrtc_sctp_is_dc_open(const tailrtc_sctp_t *sctp)
{
    return sctp ? atomic_load_explicit(&sctp->dc_open_atomic, memory_order_acquire) : 0;
}
