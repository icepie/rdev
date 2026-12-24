#ifndef TAILRTC_SCTP_INTERNAL_H
#define TAILRTC_SCTP_INTERNAL_H

#include "tailrtc_internal.h"

/* RFC 4960 chunk types */
#define SCTP_CHUNK_DATA              0u
#define SCTP_CHUNK_INIT              1u
#define SCTP_CHUNK_INIT_ACK          2u
#define SCTP_CHUNK_SACK              3u
#define SCTP_CHUNK_HEARTBEAT         4u
#define SCTP_CHUNK_HEARTBEAT_ACK     5u
#define SCTP_CHUNK_ABORT             6u
#define SCTP_CHUNK_SHUTDOWN          7u
#define SCTP_CHUNK_SHUTDOWN_ACK      8u
#define SCTP_CHUNK_COOKIE_ECHO       10u
#define SCTP_CHUNK_COOKIE_ACK        11u
#define SCTP_CHUNK_SHUTDOWN_COMPLETE 14u
#define SCTP_CHUNK_FORWARD_TSN       192u

/* DATA chunk flags */
#define SCTP_DATA_FLAG_E 0x01u
#define SCTP_DATA_FLAG_B 0x02u
#define SCTP_DATA_FLAG_U 0x04u

/* WebRTC DataChannel PPIDs (RFC 8831) */
#define SCTP_PPID_DCEP         50u
#define SCTP_PPID_STRING       51u
#define SCTP_PPID_BINARY       53u
#define SCTP_PPID_STRING_EMPTY 56u
#define SCTP_PPID_BINARY_EMPTY 57u

/* DCEP message types (RFC 8832) */
#define DCEP_TYPE_ACK  0x02u
#define DCEP_TYPE_OPEN 0x03u

#define SCTP_COOKIE_MAGIC                0x54524331u /* "TRC1" */
#define SCTP_COOKIE_SIZE                 48u
#define SCTP_PARAM_STATE_COOKIE          0x0007u
#define SCTP_PARAM_FORWARD_TSN_SUPPORTED 0xC000u

#define SCTP_MAX_CHUNK_PAYLOAD 1024u
#define SCTP_TX_WINDOW         512u
#define SCTP_TX_MASK           (SCTP_TX_WINDOW - 1u)
#define SCTP_RX_OOO_SLOTS      128u
#define SCTP_RX_OOO_MASK       (SCTP_RX_OOO_SLOTS - 1u)
#define SCTP_TX_MSG_RING_CAP   32u
#define SCTP_TX_MSG_BUF_CAP    524288u /* 512 KiB zero-alloc message queue */
#define SCTP_MAX_STREAMS       64u
#define SCTP_DEFAULT_RWND      262144u

typedef enum {
    SCTP_STATE_CLOSED = 0,
    SCTP_STATE_LISTEN,
    SCTP_STATE_COOKIE_WAIT,
    SCTP_STATE_COOKIE_ECHOED,
    SCTP_STATE_ESTABLISHED
} sctp_state_t;

typedef struct sctp_tx_chunk_s {
    uint32_t tsn;
    uint32_t ppid;
    uint16_t stream_id;
    uint16_t stream_seq;
    uint16_t len;
    uint8_t flags;
    uint8_t sent;
    uint8_t sacked;
    uint8_t miss_indications;
    uint64_t send_ms;
    uint8_t data[SCTP_MAX_CHUNK_PAYLOAD];
} sctp_tx_chunk_t;

typedef struct sctp_rx_ooo_s {
    uint8_t valid;
    uint8_t delivered;
    uint8_t flags;
    uint16_t stream_id;
    uint16_t stream_seq;
    uint16_t len;
    uint32_t tsn;
    uint32_t ppid;
    uint8_t data[1200];
} sctp_rx_ooo_t;

typedef struct sctp_tx_msg_desc_s {
    uint32_t buf_offset;
    uint32_t len;
    uint32_t ppid;
    uint16_t stream_id;
} sctp_tx_msg_desc_t;

struct tailrtc_sctp_s {
    tailrtc_sctp_config_t cfg;
    sctp_state_t state;

    uint32_t local_vtag;
    uint32_t peer_vtag;
    uint32_t local_init_tsn;
    uint32_t next_tsn;
    uint32_t peer_cum_tsn;
    int has_peer_tsn;

    uint32_t peer_a_rwnd;
    uint32_t cwnd;
    uint32_t ssthresh;
    uint32_t flight_bytes;

    uint8_t cookie_secret[32];
    uint8_t peer_cookie[512];
    size_t peer_cookie_len;

    /* Timers */
    uint64_t t1_expire_ms;
    int t1_active;
    uint64_t t3_expire_ms;
    int t3_active;
    uint64_t rto_ms;
    uint64_t sack_expire_ms;
    int sack_pending;
    uint32_t rx_unacked_pkts;
    uint32_t dup_tsns[8];
    size_t dup_tsn_count;

    /* Per-stream outbound and inbound SSN */
    uint16_t out_ssn[SCTP_MAX_STREAMS];
    uint16_t in_ssn[SCTP_MAX_STREAMS];

    /* DataChannel state */
    _Atomic int established_atomic;
    _Atomic int dc_open_atomic;
    _Atomic uint16_t dc_stream_id_atomic;

    /* Outbound in-flight chunk ring (I/O-thread-only) */
    sctp_tx_chunk_t tx_chunks[SCTP_TX_WINDOW];
    uint32_t tx_tail;      /* oldest unacked */
    uint32_t tx_next_send; /* next unsent */
    uint32_t tx_head;      /* next free slot */

    /* Thread-safe outbound user message queue (API thread -> I/O thread) */
    tailrtc_mutex_t tx_msg_lock;
    sctp_tx_msg_desc_t tx_msgs[SCTP_TX_MSG_RING_CAP];
    uint32_t tx_msg_head;
    uint32_t tx_msg_tail;
    uint32_t tx_buf_head;
    uint32_t tx_buf_tail;
    uint8_t tx_msg_buf[SCTP_TX_MSG_BUF_CAP];

    /* Inbound out-of-order chunk buffer & ordered message reassembly */
    sctp_rx_ooo_t rx_ooo[SCTP_RX_OOO_SLOTS];
    int rx_msg_in_progress;
    uint16_t rx_msg_stream_id;
    uint16_t rx_msg_stream_seq;
    uint32_t rx_msg_ppid;
    size_t rx_msg_len;
    uint8_t rx_msg_buf[TAILRTC_SCTP_MAX_MSG_SIZE];
};

static inline uint16_t sctp_rd_be16(const uint8_t *p) { return tailrtc_rd_be16(p); }
static inline uint32_t sctp_rd_be32(const uint8_t *p) { return tailrtc_rd_be32(p); }

static inline uint32_t sctp_rd_le32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static inline void sctp_wr_be16(uint8_t *p, uint16_t v) { tailrtc_wr_be16(p, v); }
static inline void sctp_wr_be32(uint8_t *p, uint32_t v) { tailrtc_wr_be32(p, v); }

static inline void sctp_wr_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

/* Serial number arithmetic (RFC 1982) for 32-bit TSNs */
static inline int sctp_tsn_lt(uint32_t a, uint32_t b)
{
    return (int32_t)(a - b) < 0;
}

static inline int sctp_tsn_le(uint32_t a, uint32_t b)
{
    return (int32_t)(a - b) <= 0;
}

static inline int sctp_tsn_gt(uint32_t a, uint32_t b)
{
    return (int32_t)(a - b) > 0;
}

/* Framing & packet send (sctp.c) */
int sctp_send_raw_packet(tailrtc_sctp_t *sctp,
                         uint32_t vtag,
                         const uint8_t *chunks,
                         size_t chunks_len);

/* DATA / SACK / FORWARD-TSN / DCEP / TX queue (sctp_data.c) */
void sctp_send_sack(tailrtc_sctp_t *sctp);
int sctp_send_data_chunk(tailrtc_sctp_t *sctp, const sctp_tx_chunk_t *c);
void sctp_flush_tx(tailrtc_sctp_t *sctp, uint64_t now_ms);
int sctp_enqueue_chunks(tailrtc_sctp_t *sctp,
                        uint16_t stream_id,
                        uint32_t ppid,
                        const uint8_t *data,
                        size_t len,
                        uint64_t now_ms);
void sctp_drain_user_queue(tailrtc_sctp_t *sctp, uint64_t now_ms);
void sctp_handle_data(tailrtc_sctp_t *sctp,
                      uint8_t flags,
                      const uint8_t *body,
                      size_t body_len,
                      uint64_t now_ms);
void sctp_handle_forward_tsn(tailrtc_sctp_t *sctp,
                             const uint8_t *body,
                             size_t body_len,
                             uint64_t now_ms);
void sctp_handle_sack(tailrtc_sctp_t *sctp,
                      const uint8_t *body,
                      size_t body_len,
                      uint64_t now_ms);

#endif /* TAILRTC_SCTP_INTERNAL_H */
