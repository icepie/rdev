#include "sctp_internal.h"

#include <string.h>

static void sctp_advance_in_ssn(tailrtc_sctp_t *sctp, uint16_t stream_id, uint16_t completed_ssn)
{
    uint16_t *cur = &sctp->in_ssn[stream_id % SCTP_MAX_STREAMS];
    uint16_t next = (uint16_t)(completed_ssn + 1u);
    if ((int16_t)(next - *cur) > 0) {
        *cur = next;
    }
}

void sctp_send_sack(tailrtc_sctp_t *sctp)
{
    if (!sctp->has_peer_tsn || sctp->state != SCTP_STATE_ESTABLISHED) {
        return;
    }
    uint16_t gap_starts[32];
    uint16_t gap_ends[32];
    uint16_t gap_count = 0;

    int in_gap = 0;
    for (uint32_t d = 1u; d < SCTP_RX_OOO_SLOTS; d++) {
        uint32_t tsn = sctp->peer_cum_tsn + d;
        const sctp_rx_ooo_t *slot = &sctp->rx_ooo[tsn & SCTP_RX_OOO_MASK];
        int present = (slot->valid && slot->tsn == tsn);
        if (present && !in_gap) {
            if (gap_count < 32u) {
                gap_starts[gap_count] = (uint16_t)d;
                gap_ends[gap_count] = (uint16_t)d;
                in_gap = 1;
            }
        } else if (present && in_gap) {
            gap_ends[gap_count] = (uint16_t)d;
        } else if (!present && in_gap) {
            gap_count++;
            in_gap = 0;
        }
    }
    if (in_gap) {
        gap_count++;
    }

    uint16_t dup_count = (uint16_t)sctp->dup_tsn_count;
    size_t clen = 16u + (size_t)gap_count * 4u + (size_t)dup_count * 4u;
    uint8_t chunk[16 + 32 * 4 + 8 * 4];
    chunk[0] = SCTP_CHUNK_SACK;
    chunk[1] = 0u;
    sctp_wr_be16(chunk + 2, (uint16_t)clen);
    sctp_wr_be32(chunk + 4, sctp->peer_cum_tsn);
    uint32_t rwnd = SCTP_DEFAULT_RWND;
    if (sctp->rx_msg_len < SCTP_DEFAULT_RWND - 65536u) {
        rwnd = (uint32_t)(SCTP_DEFAULT_RWND - sctp->rx_msg_len);
    } else {
        rwnd = 65536u;
    }
    sctp_wr_be32(chunk + 8, rwnd);
    sctp_wr_be16(chunk + 12, gap_count);
    sctp_wr_be16(chunk + 14, dup_count);

    size_t off = 16u;
    for (uint16_t i = 0; i < gap_count; i++) {
        sctp_wr_be16(chunk + off, gap_starts[i]);
        sctp_wr_be16(chunk + off + 2u, gap_ends[i]);
        off += 4u;
    }
    for (uint16_t i = 0; i < dup_count; i++) {
        sctp_wr_be32(chunk + off, sctp->dup_tsns[i]);
        off += 4u;
    }

    sctp->dup_tsn_count = 0;
    sctp->rx_unacked_pkts = 0;
    sctp->sack_pending = 0;
    (void)sctp_send_raw_packet(sctp, sctp->peer_vtag, chunk, clen);
}

int sctp_send_data_chunk(tailrtc_sctp_t *sctp, const sctp_tx_chunk_t *c)
{
    uint8_t chunk[16 + SCTP_MAX_CHUNK_PAYLOAD + 4];
    size_t clen = 16u + (size_t)c->len;
    size_t padded = (clen + 3u) & ~3u;
    memset(chunk + clen, 0, padded - clen);

    chunk[0] = SCTP_CHUNK_DATA;
    chunk[1] = c->flags;
    sctp_wr_be16(chunk + 2, (uint16_t)clen);
    sctp_wr_be32(chunk + 4, c->tsn);
    sctp_wr_be16(chunk + 8, c->stream_id);
    sctp_wr_be16(chunk + 10, c->stream_seq);
    sctp_wr_be32(chunk + 12, c->ppid);
    if (c->len > 0) {
        memcpy(chunk + 16, c->data, c->len);
    }
    return sctp_send_raw_packet(sctp, sctp->peer_vtag, chunk, padded);
}

void sctp_flush_tx(tailrtc_sctp_t *sctp, uint64_t now_ms)
{
    if (sctp->state != SCTP_STATE_ESTABLISHED) {
        return;
    }

    uint32_t limit = sctp->cwnd;
    if (sctp->peer_a_rwnd < limit) {
        limit = sctp->peer_a_rwnd;
    }

    while (sctp->tx_next_send != sctp->tx_head) {
        sctp_tx_chunk_t *c = &sctp->tx_chunks[sctp->tx_next_send & SCTP_TX_MASK];
        if (sctp->peer_a_rwnd == 0u) {
            /* RFC 9260 §6.1: zero-window probe — allow at most 1 packet in flight */
            if (sctp->flight_bytes > 0u) {
                break;
            }
        } else if (sctp->flight_bytes > 0u && sctp->flight_bytes + c->len > limit) {
            break;
        }
        int rc = sctp_send_data_chunk(sctp, c);
        if (rc <= 0) {
            break;
        }
        c->sent = 1u;
        c->send_ms = now_ms;
        sctp->flight_bytes += c->len;
        sctp->tx_next_send++;
        if (!sctp->t3_active) {
            sctp->t3_active = 1;
            sctp->t3_expire_ms = now_ms + sctp->rto_ms;
        }
        if (sctp->peer_a_rwnd == 0u) {
            break; /* sent the single zero-window probe */
        }
    }
}

static sctp_tx_chunk_t *sctp_alloc_tx_chunk(tailrtc_sctp_t *sctp,
                                            uint16_t stream_id,
                                            uint16_t ssn,
                                            uint32_t ppid,
                                            uint16_t clen,
                                            uint8_t flags)
{
    sctp_tx_chunk_t *c = &sctp->tx_chunks[sctp->tx_head & SCTP_TX_MASK];
    c->tsn = sctp->next_tsn++;
    c->ppid = ppid;
    c->stream_id = stream_id;
    c->stream_seq = ssn;
    c->len = clen;
    c->flags = flags;
    c->sent = 0u;
    c->sacked = 0u;
    c->miss_indications = 0u;
    c->send_ms = 0u;
    sctp->tx_head++;
    return c;
}

int sctp_enqueue_chunks(tailrtc_sctp_t *sctp,
                        uint16_t stream_id,
                        uint32_t ppid,
                        const uint8_t *data,
                        size_t len,
                        uint64_t now_ms)
{
    if (len > TAILRTC_SCTP_MAX_MSG_SIZE) {
        return -1;
    }
    uint8_t zero_byte = 0u;
    if (len == 0) {
        /* RFC 8831 §6.6: empty DataChannel message uses 1 zero byte with PPID 56/57 */
        data = &zero_byte;
        len = 1u;
        if (ppid == SCTP_PPID_STRING) {
            ppid = SCTP_PPID_STRING_EMPTY;
        } else if (ppid == SCTP_PPID_BINARY) {
            ppid = SCTP_PPID_BINARY_EMPTY;
        }
    }

    uint32_t n_chunks = (uint32_t)((len + SCTP_MAX_CHUNK_PAYLOAD - 1u) / SCTP_MAX_CHUNK_PAYLOAD);
    uint32_t used = sctp->tx_head - sctp->tx_tail;
    if (used + n_chunks > SCTP_TX_WINDOW) {
        return -2; /* ring temporarily full */
    }

    uint16_t ssn = sctp->out_ssn[stream_id % SCTP_MAX_STREAMS]++;
    size_t off = 0;
    for (uint32_t i = 0; i < n_chunks; i++) {
        size_t rem = len - off;
        size_t clen = rem > SCTP_MAX_CHUNK_PAYLOAD ? SCTP_MAX_CHUNK_PAYLOAD : rem;
        uint8_t flags = (uint8_t)((i == 0u ? SCTP_DATA_FLAG_B : 0u) |
                                  (i + 1u == n_chunks ? SCTP_DATA_FLAG_E : 0u));
        sctp_tx_chunk_t *c = sctp_alloc_tx_chunk(sctp, stream_id, ssn, ppid, (uint16_t)clen, flags);
        memcpy(c->data, data + off, clen);
        off += clen;
    }

    sctp_flush_tx(sctp, now_ms);
    return 0;
}

void sctp_drain_user_queue(tailrtc_sctp_t *sctp, uint64_t now_ms)
{
    if (sctp->state != SCTP_STATE_ESTABLISHED) {
        return;
    }

    for (;;) {
        sctp_tx_msg_desc_t desc;
        tailrtc_mutex_lock(&sctp->tx_msg_lock);
        if (sctp->tx_msg_tail == sctp->tx_msg_head) {
            tailrtc_mutex_unlock(&sctp->tx_msg_lock);
            break;
        }
        desc = sctp->tx_msgs[sctp->tx_msg_tail % SCTP_TX_MSG_RING_CAP];

        uint32_t eff_len = desc.len == 0u ? 1u : desc.len;
        uint32_t n_chunks = (eff_len + SCTP_MAX_CHUNK_PAYLOAD - 1u) / SCTP_MAX_CHUNK_PAYLOAD;
        uint32_t used = sctp->tx_head - sctp->tx_tail;
        if (used + n_chunks > SCTP_TX_WINDOW) {
            tailrtc_mutex_unlock(&sctp->tx_msg_lock);
            break;
        }

        /* Copy directly from circular buffer into chunk ring while holding lock */
        uint16_t ssn = sctp->out_ssn[desc.stream_id % SCTP_MAX_STREAMS]++;
        uint32_t ppid = desc.ppid;
        if (desc.len == 0u) {
            uint32_t empty_ppid = (ppid == SCTP_PPID_STRING) ? SCTP_PPID_STRING_EMPTY : ppid;
            sctp_tx_chunk_t *c = sctp_alloc_tx_chunk(
                sctp, desc.stream_id, ssn, empty_ppid, 1u, SCTP_DATA_FLAG_B | SCTP_DATA_FLAG_E);
            c->data[0] = 0u;
        } else {
            uint32_t off = 0u;
            for (uint32_t i = 0u; i < n_chunks; i++) {
                uint32_t rem = desc.len - off;
                uint32_t clen = rem > SCTP_MAX_CHUNK_PAYLOAD ? SCTP_MAX_CHUNK_PAYLOAD : rem;
                uint8_t flags = (uint8_t)((i == 0u ? SCTP_DATA_FLAG_B : 0u) |
                                          (i + 1u == n_chunks ? SCTP_DATA_FLAG_E : 0u));
                sctp_tx_chunk_t *c = sctp_alloc_tx_chunk(
                    sctp, desc.stream_id, ssn, ppid, (uint16_t)clen, flags);

                uint32_t bpos = (desc.buf_offset + off) % SCTP_TX_MSG_BUF_CAP;
                uint32_t first = SCTP_TX_MSG_BUF_CAP - bpos;
                if (first >= clen) {
                    memcpy(c->data, sctp->tx_msg_buf + bpos, clen);
                } else {
                    memcpy(c->data, sctp->tx_msg_buf + bpos, first);
                    memcpy(c->data + first, sctp->tx_msg_buf, clen - first);
                }
                off += clen;
            }
        }

        sctp->tx_buf_tail += desc.len;
        sctp->tx_msg_tail++;
        tailrtc_mutex_unlock(&sctp->tx_msg_lock);

        sctp_flush_tx(sctp, now_ms);
    }
}

static void sctp_dispatch_message(tailrtc_sctp_t *sctp,
                                  uint16_t stream_id,
                                  uint32_t ppid,
                                  const uint8_t *data,
                                  size_t len,
                                  uint64_t now_ms)
{
    if (ppid == SCTP_PPID_DCEP) {
        if (len >= 12u && data[0] == DCEP_TYPE_OPEN) {
            uint16_t label_len = sctp_rd_be16(data + 8u);
            uint16_t proto_len = sctp_rd_be16(data + 10u);
            if (12u + (size_t)label_len + (size_t)proto_len <= len) {
                char label[128];
                size_t copy_n = label_len < (sizeof(label) - 1u) ? label_len : (sizeof(label) - 1u);
                memcpy(label, data + 12u, copy_n);
                label[copy_n] = '\0';

                if (strcmp(label, "mouse") != 0) {
                    if (!atomic_load_explicit(&sctp->dc_open_atomic, memory_order_acquire) ||
                        strcmp(label, "input") == 0) {
                        atomic_store_explicit(&sctp->dc_stream_id_atomic, stream_id, memory_order_release);
                    }
                    atomic_store_explicit(&sctp->dc_open_atomic, 1, memory_order_release);
                }

                uint8_t ack = DCEP_TYPE_ACK;
                (void)sctp_enqueue_chunks(sctp, stream_id, SCTP_PPID_DCEP, &ack, 1u, now_ms);

                if (sctp->cfg.on_dc_open) {
                    sctp->cfg.on_dc_open(sctp->cfg.cb_ctx, stream_id, label);
                }
            }
        } else if (len >= 1u && data[0] == DCEP_TYPE_ACK) {
            if (!atomic_load_explicit(&sctp->dc_open_atomic, memory_order_acquire)) {
                atomic_store_explicit(&sctp->dc_stream_id_atomic, stream_id, memory_order_release);
            }
            atomic_store_explicit(&sctp->dc_open_atomic, 1, memory_order_release);
        }
        return;
    }

    if (ppid == SCTP_PPID_STRING || ppid == SCTP_PPID_BINARY) {
        if (sctp->cfg.on_dc_message) {
            sctp->cfg.on_dc_message(sctp->cfg.cb_ctx, stream_id, ppid, data, len);
        }
    } else if (ppid == SCTP_PPID_STRING_EMPTY || ppid == SCTP_PPID_BINARY_EMPTY) {
        if (sctp->cfg.on_dc_message) {
            sctp->cfg.on_dc_message(sctp->cfg.cb_ctx, stream_id, ppid, (const uint8_t *)"", 0u);
        }
    }
}

static void sctp_deliver_ordered_chunk(tailrtc_sctp_t *sctp,
                                       uint16_t stream_id,
                                       uint16_t stream_seq,
                                       uint32_t ppid,
                                       uint8_t flags,
                                       const uint8_t *payload,
                                       size_t payload_len,
                                       uint64_t now_ms)
{
    int is_u = (flags & SCTP_DATA_FLAG_U) != 0;
    int is_b = (flags & SCTP_DATA_FLAG_B) != 0;
    int is_e = (flags & SCTP_DATA_FLAG_E) != 0;

    if (is_b && is_e) {
        /* Fast path: unfragmented single-chunk message */
        if (!is_u) {
            sctp_advance_in_ssn(sctp, stream_id, stream_seq);
        }
        sctp_dispatch_message(sctp, stream_id, ppid, payload, payload_len, now_ms);
        return;
    }

    if (is_b) {
        sctp->rx_msg_in_progress = 1;
        sctp->rx_msg_stream_id = stream_id;
        sctp->rx_msg_stream_seq = stream_seq;
        sctp->rx_msg_ppid = ppid;
        sctp->rx_msg_len = 0u;
    } else if (!sctp->rx_msg_in_progress ||
               stream_id != sctp->rx_msg_stream_id ||
               (!is_u && stream_seq != sctp->rx_msg_stream_seq)) {
        sctp->rx_msg_in_progress = 0;
        sctp->rx_msg_len = 0u;
        return;
    }
    if (sctp->rx_msg_len + payload_len > TAILRTC_SCTP_MAX_MSG_SIZE) {
        sctp->rx_msg_in_progress = 0;
        sctp->rx_msg_len = 0u;
        return;
    }
    if (payload_len > 0) {
        memcpy(sctp->rx_msg_buf + sctp->rx_msg_len, payload, payload_len);
        sctp->rx_msg_len += payload_len;
    }

    if (is_e) {
        size_t total = sctp->rx_msg_len;
        uint16_t sid = sctp->rx_msg_stream_id;
        uint16_t sseq = sctp->rx_msg_stream_seq;
        uint32_t mppid = sctp->rx_msg_ppid;
        sctp->rx_msg_in_progress = 0;
        sctp->rx_msg_len = 0u;
        if (!is_u) {
            sctp_advance_in_ssn(sctp, sid, sseq);
        }
        sctp_dispatch_message(sctp, sid, mppid, sctp->rx_msg_buf, total, now_ms);
    }
}

static void sctp_release_stream_ooo(tailrtc_sctp_t *sctp,
                                    uint16_t stream_id,
                                    uint64_t now_ms)
{
    if (stream_id >= SCTP_MAX_STREAMS || sctp->rx_msg_in_progress) {
        return;
    }
    for (;;) {
        int progressed = 0;
        for (uint32_t k = 1u; k < SCTP_RX_OOO_SLOTS; k++) {
            uint32_t t = sctp->peer_cum_tsn + k;
            sctp_rx_ooo_t *s = &sctp->rx_ooo[t & SCTP_RX_OOO_MASK];
            if (!s->valid || s->delivered || s->tsn != t) {
                continue;
            }
            if (s->stream_id != stream_id ||
                (s->flags & SCTP_DATA_FLAG_U) ||
                !(s->flags & SCTP_DATA_FLAG_B) ||
                !(s->flags & SCTP_DATA_FLAG_E)) {
                continue;
            }
            if (s->stream_seq == sctp->in_ssn[stream_id]) {
                uint32_t ppid = s->ppid;
                uint16_t len = s->len;
                sctp->in_ssn[stream_id]++;
                s->delivered = 1u;
                s->len = 0u;
                sctp_dispatch_message(sctp, stream_id, ppid, s->data, len, now_ms);
                progressed = 1;
                if (sctp->rx_msg_in_progress) {
                    return;
                }
            }
        }
        if (!progressed) {
            break;
        }
    }
}

static void sctp_drain_rx_ooo(tailrtc_sctp_t *sctp, uint64_t now_ms)
{
    uint64_t ordered_streams = 0u;
    for (;;) {
        uint32_t next_tsn = sctp->peer_cum_tsn + 1u;
        sctp_rx_ooo_t *slot = &sctp->rx_ooo[next_tsn & SCTP_RX_OOO_MASK];
        if (!slot->valid || slot->tsn != next_tsn) {
            break;
        }
        uint8_t was_delivered = slot->delivered;
        uint8_t sflags = slot->flags;
        uint16_t sid = slot->stream_id;
        slot->valid = 0u;
        slot->delivered = 0u;
        sctp->peer_cum_tsn = next_tsn;
        if (!was_delivered) {
            sctp_deliver_ordered_chunk(sctp, sid, slot->stream_seq,
                                       slot->ppid, sflags,
                                       slot->data, slot->len, now_ms);
            if (!(sflags & SCTP_DATA_FLAG_U) && sid < SCTP_MAX_STREAMS) {
                ordered_streams |= (1ULL << sid);
            }
        }
    }
    if (ordered_streams != 0u) {
        for (uint16_t sid = 0u; sid < SCTP_MAX_STREAMS && ordered_streams != 0u; sid++) {
            if (ordered_streams & (1ULL << sid)) {
                ordered_streams &= ~(1ULL << sid);
                sctp_release_stream_ooo(sctp, sid, now_ms);
            }
        }
    }
}

void sctp_handle_data(tailrtc_sctp_t *sctp,
                      uint8_t flags,
                      const uint8_t *body,
                      size_t body_len,
                      uint64_t now_ms)
{
    if (sctp->state != SCTP_STATE_ESTABLISHED || body_len < 12u) {
        return;
    }
    uint32_t tsn = sctp_rd_be32(body + 0);
    uint16_t stream_id = sctp_rd_be16(body + 4);
    uint16_t stream_seq = sctp_rd_be16(body + 6);
    uint32_t ppid = sctp_rd_be32(body + 8);
    const uint8_t *payload = body + 12u;
    size_t payload_len = body_len - 12u;

    if (!sctp->has_peer_tsn) {
        sctp->peer_cum_tsn = tsn - 1u;
        sctp->has_peer_tsn = 1;
    }

    if (sctp_tsn_le(tsn, sctp->peer_cum_tsn)) {
        /* Duplicate TSN */
        if (sctp->dup_tsn_count < 8u) {
            sctp->dup_tsns[sctp->dup_tsn_count++] = tsn;
        }
        sctp_send_sack(sctp);
        return;
    }

    uint32_t diff = tsn - sctp->peer_cum_tsn;
    if (diff == 1u) {
        sctp->peer_cum_tsn = tsn;
        sctp_deliver_ordered_chunk(sctp, stream_id, stream_seq, ppid, flags,
                                   payload, payload_len, now_ms);
        /* Drain contiguous out-of-order buffered chunks */
        sctp_drain_rx_ooo(sctp, now_ms);
        if (!(flags & SCTP_DATA_FLAG_U) && stream_id < SCTP_MAX_STREAMS) {
            sctp_release_stream_ooo(sctp, stream_id, now_ms);
        }

        sctp->rx_unacked_pkts++;
        if (sctp->rx_unacked_pkts >= 2u) {
            sctp_send_sack(sctp);
        } else if (!sctp->sack_pending) {
            sctp->sack_pending = 1;
            sctp->sack_expire_ms = now_ms + 20ULL;
        }
    } else if (diff < SCTP_RX_OOO_SLOTS) {
        sctp_rx_ooo_t *slot = &sctp->rx_ooo[tsn & SCTP_RX_OOO_MASK];
        if (slot->valid && slot->tsn == tsn) {
            if (sctp->dup_tsn_count < 8u) {
                sctp->dup_tsns[sctp->dup_tsn_count++] = tsn;
            }
        } else if ((flags & SCTP_DATA_FLAG_U) &&
                   (flags & SCTP_DATA_FLAG_B) &&
                   (flags & SCTP_DATA_FLAG_E)) {
            /* Fast-path A: unordered single-fragment delivered immediately (0 ms HoL) */
            slot->valid = 1u;
            slot->delivered = 1u;
            slot->tsn = tsn;
            slot->len = 0u;
            sctp_dispatch_message(sctp, stream_id, ppid, payload, payload_len, now_ms);
        } else if (!(flags & SCTP_DATA_FLAG_U) &&
                   (flags & SCTP_DATA_FLAG_B) &&
                   (flags & SCTP_DATA_FLAG_E) &&
                   !sctp->rx_msg_in_progress &&
                   stream_id < SCTP_MAX_STREAMS &&
                   stream_seq == sctp->in_ssn[stream_id]) {
            /* Fast-path B: ordered single-fragment on independent stream delivered immediately */
            sctp->in_ssn[stream_id]++;
            slot->valid = 1u;
            slot->delivered = 1u;
            slot->tsn = tsn;
            slot->len = 0u;
            sctp_dispatch_message(sctp, stream_id, ppid, payload, payload_len, now_ms);
            sctp_release_stream_ooo(sctp, stream_id, now_ms);
        } else if (payload_len <= sizeof(slot->data)) {
            slot->valid = 1u;
            slot->delivered = 0u;
            slot->tsn = tsn;
            slot->stream_id = stream_id;
            slot->stream_seq = stream_seq;
            slot->ppid = ppid;
            slot->flags = flags;
            slot->len = (uint16_t)payload_len;
            if (payload_len > 0) {
                memcpy(slot->data, payload, payload_len);
            }
        }
        /* Immediate SACK on out-of-order arrival to trigger fast retransmit */
        sctp_send_sack(sctp);
    } else {
        /* Outside receive window: send SACK with current cum_tsn */
        sctp_send_sack(sctp);
    }
}

void sctp_handle_forward_tsn(tailrtc_sctp_t *sctp,
                             const uint8_t *body,
                             size_t body_len,
                             uint64_t now_ms)
{
    if (sctp->state != SCTP_STATE_ESTABLISHED || body_len < 4u) {
        return;
    }
    uint32_t new_cum_tsn = sctp_rd_be32(body + 0u);
    if (!sctp->has_peer_tsn) {
        sctp->peer_cum_tsn = new_cum_tsn;
        sctp->has_peer_tsn = 1;
        sctp_send_sack(sctp);
        return;
    }

    if (sctp_tsn_gt(new_cum_tsn, sctp->peer_cum_tsn)) {
        if (sctp->rx_msg_in_progress) {
            sctp->rx_msg_in_progress = 0;
            sctp->rx_msg_len = 0u;
        }
        uint32_t gap = new_cum_tsn - sctp->peer_cum_tsn;
        uint32_t limit = gap < (uint32_t)SCTP_RX_OOO_SLOTS ? gap : (uint32_t)(SCTP_RX_OOO_SLOTS - 1u);
        for (uint32_t k = 1u; k <= limit; k++) {
            uint32_t t = sctp->peer_cum_tsn + k;
            sctp_rx_ooo_t *slot = &sctp->rx_ooo[t & SCTP_RX_OOO_MASK];
            if (slot->valid && slot->tsn == t) {
                uint8_t was_delivered = slot->delivered;
                slot->valid = 0u;
                slot->delivered = 0u;
                if (!was_delivered) {
                    sctp_deliver_ordered_chunk(sctp, slot->stream_id, slot->stream_seq,
                                               slot->ppid, slot->flags,
                                               slot->data, slot->len, now_ms);
                }
            } else {
                sctp->rx_msg_in_progress = 0;
                sctp->rx_msg_len = 0u;
            }
        }
        if (gap >= (uint32_t)SCTP_RX_OOO_SLOTS) {
            sctp->rx_msg_in_progress = 0;
            sctp->rx_msg_len = 0u;
        }
        sctp->peer_cum_tsn = new_cum_tsn;

        /* Advance per-stream in_ssn for any skipped ordered streams (RFC 3758 §3.6) */
        for (size_t off = 4u; off + 4u <= body_len; off += 4u) {
            uint16_t sid = sctp_rd_be16(body + off);
            uint16_t sseq = sctp_rd_be16(body + off + 2u);
            sctp_advance_in_ssn(sctp, sid, sseq);
        }

        sctp_drain_rx_ooo(sctp, now_ms);
    }

    sctp_send_sack(sctp);
}

void sctp_handle_sack(tailrtc_sctp_t *sctp,
                      const uint8_t *body,
                      size_t body_len,
                      uint64_t now_ms)
{
    if (sctp->state != SCTP_STATE_ESTABLISHED || body_len < 12u) {
        return;
    }
    uint32_t cum_tsn = sctp_rd_be32(body + 0);
    uint32_t a_rwnd = sctp_rd_be32(body + 4);
    uint16_t num_gaps = sctp_rd_be16(body + 8);
    if (12u + (size_t)num_gaps * 4u > body_len) {
        return;
    }

    /* Ignore stale SACKs whose cumulative TSN is behind our already-acked tail */
    if (sctp->tx_tail != sctp->tx_next_send) {
        uint32_t last_cum_acked = sctp->tx_chunks[sctp->tx_tail & SCTP_TX_MASK].tsn - 1u;
        if (sctp_tsn_lt(cum_tsn, last_cum_acked)) {
            return;
        }
    }

    sctp->peer_a_rwnd = a_rwnd;

    /* Advance cumulative ack tail */
    uint32_t newly_acked_bytes = 0u;
    int cum_advanced = 0;
    while (sctp->tx_tail != sctp->tx_next_send) {
        sctp_tx_chunk_t *c = &sctp->tx_chunks[sctp->tx_tail & SCTP_TX_MASK];
        if (!sctp_tsn_le(c->tsn, cum_tsn)) {
            break;
        }
        if (c->sent && !c->sacked) {
            if (sctp->flight_bytes >= c->len) {
                sctp->flight_bytes -= c->len;
            } else {
                sctp->flight_bytes = 0u;
            }
            newly_acked_bytes += c->len;
        }
        sctp->tx_tail++;
        cum_advanced = 1;
    }

    /* RFC 9260 §6.2: mark previously gap-acked slots as pending re-confirmation (2)
     * so any TSN withdrawn (reneged) by the peer is cleared back to sacked = 0. */
    for (uint32_t idx = sctp->tx_tail; idx != sctp->tx_next_send; idx++) {
        sctp_tx_chunk_t *c = &sctp->tx_chunks[idx & SCTP_TX_MASK];
        if (c->sacked == 1u) {
            c->sacked = 2u;
        }
    }

    /* Apply new SACK gap ACK blocks */
    uint32_t highest_gap_tsn = cum_tsn;
    for (uint16_t g = 0; g < num_gaps; g++) {
        uint16_t gstart = sctp_rd_be16(body + 12u + (size_t)g * 4u);
        uint16_t gend = sctp_rd_be16(body + 14u + (size_t)g * 4u);
        if (gstart == 0 || gend < gstart) {
            continue;
        }
        uint32_t lo = cum_tsn + gstart;
        uint32_t hi = cum_tsn + gend;
        if (sctp_tsn_lt(highest_gap_tsn, hi)) {
            highest_gap_tsn = hi;
        }
        for (uint32_t idx = sctp->tx_tail; idx != sctp->tx_next_send; idx++) {
            sctp_tx_chunk_t *c = &sctp->tx_chunks[idx & SCTP_TX_MASK];
            if (sctp_tsn_le(lo, c->tsn) && sctp_tsn_le(c->tsn, hi)) {
                if (c->sacked == 0u) {
                    if (sctp->flight_bytes >= c->len) {
                        sctp->flight_bytes -= c->len;
                    } else {
                        sctp->flight_bytes = 0u;
                    }
                    newly_acked_bytes += c->len;
                }
                c->sacked = 1u;
            }
        }
    }

    /* Any slot still at sacked == 2 was reneged by peer: clear sacked & restore flight_bytes */
    int reneged = 0;
    for (uint32_t idx = sctp->tx_tail; idx != sctp->tx_next_send; idx++) {
        sctp_tx_chunk_t *c = &sctp->tx_chunks[idx & SCTP_TX_MASK];
        if (c->sacked == 2u) {
            c->sacked = 0u;
            sctp->flight_bytes += c->len;
            reneged = 1;
        }
    }
    if (reneged && !sctp->t3_active && sctp->tx_tail != sctp->tx_next_send) {
        sctp->t3_active = 1;
        sctp->t3_expire_ms = now_ms + sctp->rto_ms;
    }

    if (num_gaps > 0) {
        int fast_rtx_budget = 8;
        for (uint32_t idx = sctp->tx_tail; idx != sctp->tx_next_send && fast_rtx_budget > 0; idx++) {
            sctp_tx_chunk_t *c = &sctp->tx_chunks[idx & SCTP_TX_MASK];
            if (!c->sacked && sctp_tsn_lt(c->tsn, highest_gap_tsn)) {
                c->miss_indications++;
                if (c->miss_indications == 3u) {
                    (void)sctp_send_data_chunk(sctp, c);
                    c->send_ms = now_ms;
                    fast_rtx_budget--;
                }
            }
        }
    }

    /* Grow cwnd on acked bytes */
    if (newly_acked_bytes > 0) {
        if (sctp->cwnd < sctp->ssthresh) {
            sctp->cwnd += newly_acked_bytes;
        } else {
            sctp->cwnd += SCTP_MAX_CHUNK_PAYLOAD;
        }
        if (sctp->cwnd > SCTP_DEFAULT_RWND) {
            sctp->cwnd = SCTP_DEFAULT_RWND;
        }
    }

    if (sctp->tx_tail == sctp->tx_next_send) {
        sctp->t3_active = 0;
        sctp->rto_ms = 200ULL;
    } else if (cum_advanced) {
        sctp->rto_ms = 200ULL;
        sctp->t3_active = 1;
        sctp->t3_expire_ms = now_ms + sctp->rto_ms;
    }

    sctp_drain_user_queue(sctp, now_ms);
    sctp_flush_tx(sctp, now_ms);
}
