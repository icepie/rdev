#include "mdns/tr_mdns.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define TR_MDNS_ADDR "224.0.0.251"
#define TR_MDNS_PORT 5353
#define TR_MDNS_TTL 120u
#define TR_MDNS_LEGACY_TTL 10u
#define TR_MDNS_SVC_TYPE "_tailremote._tcp.local"
#define TR_MDNS_META_TYPE "_services._dns-sd._udp.local"

#define DNS_TYPE_A 1u
#define DNS_TYPE_PTR 12u
#define DNS_TYPE_TXT 16u
#define DNS_TYPE_SRV 33u
#define DNS_TYPE_ANY 255u
#define DNS_CLASS_IN 0x0001u
#define DNS_CLASS_FLUSH 0x8001u

struct tr_mdns {
    tr_mdns_config_t cfg;
    int sock_fd;
    int wake_rd;
    int wake_wr;
    pthread_t thread;
    bool thread_started;
};

typedef struct {
    uint8_t *buf;
    size_t cap;
    size_t pos;
    bool overflow;
} dns_writer_t;

static void w_u8(dns_writer_t *w, uint8_t v) {
    if (w->overflow || w->pos + 1 > w->cap) {
        w->overflow = true;
        return;
    }
    w->buf[w->pos++] = v;
}

static void w_u16(dns_writer_t *w, uint16_t v) {
    if (w->overflow || w->pos + 2 > w->cap) {
        w->overflow = true;
        return;
    }
    w->buf[w->pos++] = (uint8_t)(v >> 8);
    w->buf[w->pos++] = (uint8_t)(v & 0xFFu);
}

static void w_u32(dns_writer_t *w, uint32_t v) {
    if (w->overflow || w->pos + 4 > w->cap) {
        w->overflow = true;
        return;
    }
    w->buf[w->pos++] = (uint8_t)((v >> 24) & 0xFFu);
    w->buf[w->pos++] = (uint8_t)((v >> 16) & 0xFFu);
    w->buf[w->pos++] = (uint8_t)((v >> 8) & 0xFFu);
    w->buf[w->pos++] = (uint8_t)(v & 0xFFu);
}

static void w_bytes(dns_writer_t *w, const void *data, size_t len) {
    if (w->overflow || w->pos + len > w->cap) {
        w->overflow = true;
        return;
    }
    memcpy(w->buf + w->pos, data, len);
    w->pos += len;
}

static void w_name(dns_writer_t *w, const char *dotted) {
    const char *p = dotted;
    while (*p) {
        const char *dot = strchr(p, '.');
        size_t len = dot ? (size_t)(dot - p) : strlen(p);
        if (len == 0 || len > 63) {
            w->overflow = true;
            return;
        }
        w_u8(w, (uint8_t)len);
        w_bytes(w, p, len);
        if (!dot) break;
        p = dot + 1;
    }
    w_u8(w, 0);
}

static void sanitize_instance_label(const char *raw, char *out, size_t cap) {
    size_t n = 0;
    if (raw) {
        while (*raw == ' ' || *raw == '\t' || *raw == '\r' || *raw == '\n') raw++;
        for (const unsigned char *p = (const unsigned char *)raw; *p && n + 1 < cap && n < 63; ++p) {
            unsigned char c = *p;
            if (c < 0x20 || c == 0x7F) continue;
            out[n++] = (c == '.') ? '-' : (char)c;
        }
        while (n > 0 && (out[n - 1] == ' ' || out[n - 1] == '\t')) n--;
    }
    if (n == 0) {
        snprintf(out, cap, "Linux");
    } else {
        out[n] = '\0';
    }
}

static void sanitize_host_label(const char *raw, char *out, size_t cap) {
    size_t n = 0;
    bool prev_dash = true;
    if (raw) {
        for (const unsigned char *p = (const unsigned char *)raw; *p && n + 1 < cap && n < 63; ++p) {
            unsigned char c = *p;
            if (isalnum(c)) {
                out[n++] = (char)tolower(c);
                prev_dash = false;
            } else if (!prev_dash && (c == '-' || c == '_' || c == ' ' || c == '.')) {
                out[n++] = '-';
                prev_dash = true;
            }
        }
        while (n > 0 && out[n - 1] == '-') n--;
    }
    if (n == 0) {
        snprintf(out, cap, "linux-host");
    } else {
        out[n] = '\0';
    }
}

typedef struct {
    char display_name[128];
    char instance_fqdn[192];
    char host_fqdn[128];
    char host_ip[64];
    char scheme[16];
    char url[256];
    uint16_t port;
    uint32_t ipv4_net;
    bool has_ipv4;
} mdns_names_t;

static void trim_ascii_copy(const char *src, char *dst, size_t cap) {
    if (!dst || cap == 0) return;
    dst[0] = '\0';
    if (!src) return;
    while (*src == ' ' || *src == '\t' || *src == '\r' || *src == '\n') src++;
    size_t len = strlen(src);
    while (len > 0 && (src[len - 1] == ' ' || src[len - 1] == '\t' ||
                       src[len - 1] == '\r' || src[len - 1] == '\n')) {
        len--;
    }
    if (len >= cap) len = cap - 1;
    memcpy(dst, src, len);
    dst[len] = '\0';
}

static void prepare_names(const tr_mdns_config_t *cfg, mdns_names_t *out) {
    memset(out, 0, sizeof(*out));
    char inst_label[64];
    char host_label[64];
    sanitize_instance_label(cfg->display_name, inst_label, sizeof(inst_label));
    sanitize_host_label(cfg->display_name, host_label, sizeof(host_label));

    snprintf(out->display_name, sizeof(out->display_name), "%s",
             cfg->display_name[0] ? cfg->display_name : "Linux");
    snprintf(out->instance_fqdn, sizeof(out->instance_fqdn), "%s.%s", inst_label, TR_MDNS_SVC_TYPE);
    snprintf(out->host_fqdn, sizeof(out->host_fqdn), "%s.local", host_label);
    snprintf(out->scheme, sizeof(out->scheme), "%s", cfg->scheme[0] ? cfg->scheme : "http");
    trim_ascii_copy(cfg->url, out->url, sizeof(out->url));
    out->port = cfg->port;

    if (cfg->host_ip[0]) {
        struct in_addr a;
        if (inet_pton(AF_INET, cfg->host_ip, &a) == 1) {
            snprintf(out->host_ip, sizeof(out->host_ip), "%s", cfg->host_ip);
            out->ipv4_net = a.s_addr;
            out->has_ipv4 = true;
        }
    }
}

static void w_rr_ptr(dns_writer_t *w, const char *owner, const char *target, uint32_t ttl) {
    w_name(w, owner);
    w_u16(w, DNS_TYPE_PTR);
    w_u16(w, DNS_CLASS_IN);
    w_u32(w, ttl);
    size_t rdlen_pos = w->pos;
    w_u16(w, 0);
    size_t rdata_start = w->pos;
    w_name(w, target);
    if (!w->overflow) {
        uint16_t rdlen = (uint16_t)(w->pos - rdata_start);
        w->buf[rdlen_pos] = (uint8_t)(rdlen >> 8);
        w->buf[rdlen_pos + 1] = (uint8_t)(rdlen & 0xFFu);
    }
}

static void w_rr_srv(dns_writer_t *w, const mdns_names_t *n, uint32_t ttl) {
    w_name(w, n->instance_fqdn);
    w_u16(w, DNS_TYPE_SRV);
    w_u16(w, DNS_CLASS_FLUSH);
    w_u32(w, ttl);
    size_t rdlen_pos = w->pos;
    w_u16(w, 0);
    size_t rdata_start = w->pos;
    w_u16(w, 0);
    w_u16(w, 0);
    w_u16(w, n->port);
    w_name(w, n->host_fqdn);
    if (!w->overflow) {
        uint16_t rdlen = (uint16_t)(w->pos - rdata_start);
        w->buf[rdlen_pos] = (uint8_t)(rdlen >> 8);
        w->buf[rdlen_pos + 1] = (uint8_t)(rdlen & 0xFFu);
    }
}

static void w_txt_kv(dns_writer_t *w, const char *k, const char *v) {
    char entry[256];
    int len = snprintf(entry, sizeof(entry), "%s=%s", k, v);
    if (len <= 0) return;
    if (len > 255) len = 255;
    w_u8(w, (uint8_t)len);
    w_bytes(w, entry, (size_t)len);
}

static void w_rr_txt(dns_writer_t *w, const mdns_names_t *n, uint32_t ttl) {
    char port_str[16];
    snprintf(port_str, sizeof(port_str), "%u", (unsigned)n->port);

    w_name(w, n->instance_fqdn);
    w_u16(w, DNS_TYPE_TXT);
    w_u16(w, DNS_CLASS_FLUSH);
    w_u32(w, ttl);
    size_t rdlen_pos = w->pos;
    w_u16(w, 0);
    size_t rdata_start = w->pos;

    w_txt_kv(w, "name", n->display_name);
    w_txt_kv(w, "os", "Linux");
    if (n->url[0]) {
        w_txt_kv(w, "url", n->url);
    } else {
        if (n->has_ipv4) {
            w_txt_kv(w, "host", n->host_ip);
        }
        w_txt_kv(w, "port", port_str);
        w_txt_kv(w, "scheme", n->scheme);
    }

    if (!w->overflow) {
        uint16_t rdlen = (uint16_t)(w->pos - rdata_start);
        w->buf[rdlen_pos] = (uint8_t)(rdlen >> 8);
        w->buf[rdlen_pos + 1] = (uint8_t)(rdlen & 0xFFu);
    }
}

static void w_rr_a(dns_writer_t *w, const mdns_names_t *n, uint32_t ttl) {
    if (!n->has_ipv4) return;
    w_name(w, n->host_fqdn);
    w_u16(w, DNS_TYPE_A);
    w_u16(w, DNS_CLASS_FLUSH);
    w_u32(w, ttl);
    w_u16(w, 4);
    w_bytes(w, &n->ipv4_net, 4);
}

size_t tr_mdns_build_announce(const tr_mdns_config_t *cfg, uint32_t ttl,
                              uint8_t *out, size_t out_cap) {
    if (!cfg || cfg->port == 0 || !out || out_cap < 12) return 0;
    mdns_names_t n;
    prepare_names(cfg, &n);

    uint16_t ancount = (uint16_t)(3u + (n.has_ipv4 ? 1u : 0u));
    dns_writer_t w = {out, out_cap, 0, false};
    w_u16(&w, 0);
    w_u16(&w, 0x8400u);
    w_u16(&w, 0);
    w_u16(&w, ancount);
    w_u16(&w, 0);
    w_u16(&w, 0);

    w_rr_ptr(&w, TR_MDNS_SVC_TYPE, n.instance_fqdn, ttl);
    w_rr_srv(&w, &n, ttl);
    w_rr_txt(&w, &n, ttl);
    if (n.has_ipv4) {
        w_rr_a(&w, &n, ttl);
    }
    return w.overflow ? 0 : w.pos;
}

static bool dns_read_name(const uint8_t *pkt, size_t pkt_len, size_t *offset,
                          char *out, size_t out_cap) {
    size_t pos = *offset;
    size_t next_after = 0;
    bool jumped = false;
    size_t out_pos = 0;
    int jumps = 0;

    while (pos < pkt_len) {
        uint8_t len = pkt[pos];
        if (len == 0) {
            if (!jumped) next_after = pos + 1;
            if (out_pos < out_cap) out[out_pos] = '\0';
            *offset = next_after;
            return true;
        }
        if ((len & 0xC0u) == 0xC0u) {
            if (pos + 1 >= pkt_len || ++jumps > 16) return false;
            size_t ptr = ((size_t)(len & 0x3Fu) << 8) | (size_t)pkt[pos + 1];
            if (ptr >= pkt_len) return false;
            if (!jumped) {
                next_after = pos + 2;
                jumped = true;
            }
            pos = ptr;
            continue;
        }
        if ((len & 0xC0u) != 0 || pos + 1 + len > pkt_len) return false;
        if (out_pos > 0) {
            if (out_pos + 1 >= out_cap) return false;
            out[out_pos++] = '.';
        }
        if (out_pos + len >= out_cap) return false;
        for (uint8_t i = 0; i < len; ++i) {
            out[out_pos++] = (char)tolower(pkt[pos + 1 + i]);
        }
        pos += 1u + len;
    }
    return false;
}

static bool ascii_ieq(const char *a, const char *b) {
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

size_t tr_mdns_handle_query(const tr_mdns_config_t *cfg,
                            const uint8_t *query, size_t query_len,
                            uint16_t src_port,
                            uint8_t *resp, size_t resp_cap,
                            bool *out_unicast) {
    if (out_unicast) *out_unicast = false;
    if (!cfg || cfg->port == 0 || !query || query_len < 12 || !resp || resp_cap < 12) return 0;

    uint16_t qid = (uint16_t)((query[0] << 8) | query[1]);
    uint16_t flags = (uint16_t)((query[2] << 8) | query[3]);
    uint16_t qdcount = (uint16_t)((query[4] << 8) | query[5]);

    if ((flags & 0x8000u) != 0 || (flags & 0x7800u) != 0 || qdcount == 0) return 0;

    mdns_names_t n;
    prepare_names(cfg, &n);

    bool ans_meta = false;
    bool ans_ptr = false;
    bool ans_srv = false;
    bool ans_txt = false;
    bool ans_a = false;
    bool qu_requested = false;

    size_t off = 12;
    for (uint16_t i = 0; i < qdcount; ++i) {
        char qname[256];
        if (!dns_read_name(query, query_len, &off, qname, sizeof(qname))) return 0;
        if (off + 4 > query_len) return 0;
        uint16_t qtype = (uint16_t)((query[off] << 8) | query[off + 1]);
        uint16_t qclass_raw = (uint16_t)((query[off + 2] << 8) | query[off + 3]);
        off += 4;

        uint16_t qclass = (uint16_t)(qclass_raw & 0x7FFFu);
        if (qclass != DNS_CLASS_IN && qclass != DNS_TYPE_ANY) continue;

        bool matched = false;
        if (ascii_ieq(qname, TR_MDNS_META_TYPE) &&
            (qtype == DNS_TYPE_PTR || qtype == DNS_TYPE_ANY)) {
            ans_meta = true;
            matched = true;
        } else if (ascii_ieq(qname, TR_MDNS_SVC_TYPE) &&
                   (qtype == DNS_TYPE_PTR || qtype == DNS_TYPE_ANY)) {
            ans_ptr = true;
            matched = true;
        } else if (ascii_ieq(qname, n.instance_fqdn)) {
            if (qtype == DNS_TYPE_SRV || qtype == DNS_TYPE_ANY) {
                ans_srv = true;
                matched = true;
            }
            if (qtype == DNS_TYPE_TXT || qtype == DNS_TYPE_ANY) {
                ans_txt = true;
                matched = true;
            }
        } else if (n.has_ipv4 && ascii_ieq(qname, n.host_fqdn) &&
                   (qtype == DNS_TYPE_A || qtype == DNS_TYPE_ANY)) {
            ans_a = true;
            matched = true;
        }

        if (matched && (qclass_raw & 0x8000u) != 0) {
            qu_requested = true;
        }
    }

    if (!ans_meta && !ans_ptr && !ans_srv && !ans_txt && !ans_a) return 0;

    bool legacy_unicast = (src_port != 0 && src_port != TR_MDNS_PORT);
    bool unicast = legacy_unicast || qu_requested;
    if (out_unicast) *out_unicast = unicast;

    uint32_t ttl = legacy_unicast ? TR_MDNS_LEGACY_TTL : TR_MDNS_TTL;
    bool add_srv = (ans_ptr || ans_txt) && !ans_srv;
    bool add_txt = (ans_ptr || ans_srv) && !ans_txt;
    bool add_a = n.has_ipv4 && (ans_ptr || ans_srv || ans_txt) && !ans_a;

    uint16_t ancount = (uint16_t)((ans_meta ? 1 : 0) + (ans_ptr ? 1 : 0) +
                                  (ans_srv ? 1 : 0) + (ans_txt ? 1 : 0) + (ans_a ? 1 : 0));
    uint16_t arcount = (uint16_t)((add_srv ? 1 : 0) + (add_txt ? 1 : 0) + (add_a ? 1 : 0));

    dns_writer_t w = {resp, resp_cap, 0, false};
    w_u16(&w, legacy_unicast ? qid : 0);
    w_u16(&w, 0x8400u);
    w_u16(&w, 0);
    w_u16(&w, ancount);
    w_u16(&w, 0);
    w_u16(&w, arcount);

    if (ans_meta) w_rr_ptr(&w, TR_MDNS_META_TYPE, TR_MDNS_SVC_TYPE, ttl);
    if (ans_ptr) w_rr_ptr(&w, TR_MDNS_SVC_TYPE, n.instance_fqdn, ttl);
    if (ans_srv) w_rr_srv(&w, &n, ttl);
    if (ans_txt) w_rr_txt(&w, &n, ttl);
    if (ans_a) w_rr_a(&w, &n, ttl);

    if (add_srv) w_rr_srv(&w, &n, ttl);
    if (add_txt) w_rr_txt(&w, &n, ttl);
    if (add_a) w_rr_a(&w, &n, ttl);

    return w.overflow ? 0 : w.pos;
}

static void mdns_send_multicast(int fd, const uint8_t *pkt, size_t len) {
    if (fd < 0 || !pkt || len == 0) return;
    struct sockaddr_in dst;
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons(TR_MDNS_PORT);
    inet_pton(AF_INET, TR_MDNS_ADDR, &dst.sin_addr);
    (void)sendto(fd, pkt, len, 0, (const struct sockaddr *)&dst, sizeof(dst));
}

static int64_t monotonic_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void *mdns_thread_main(void *arg) {
    tr_mdns_t *m = (tr_mdns_t *)arg;
    uint8_t pkt[1500];

    size_t ann_len = tr_mdns_build_announce(&m->cfg, TR_MDNS_TTL, pkt, sizeof(pkt));
    if (ann_len > 0) {
        mdns_send_multicast(m->sock_fd, pkt, ann_len);
    }

    int64_t second_ann_at = monotonic_ms() + 1000;
    bool sent_second = false;

    for (;;) {
        int timeout_ms = -1;
        if (!sent_second) {
            int64_t rem = second_ann_at - monotonic_ms();
            if (rem <= 0) {
                if (ann_len > 0) mdns_send_multicast(m->sock_fd, pkt, ann_len);
                sent_second = true;
            } else {
                timeout_ms = (int)rem;
            }
        }

        struct pollfd fds[2];
        fds[0].fd = m->sock_fd;
        fds[0].events = POLLIN;
        fds[0].revents = 0;
        fds[1].fd = m->wake_rd;
        fds[1].events = POLLIN;
        fds[1].revents = 0;

        int rc = poll(fds, 2, timeout_ms);
        if (rc < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (fds[1].revents & (POLLIN | POLLHUP | POLLERR)) {
            break;
        }
        if (rc == 0) {
            continue;
        }
        if (fds[0].revents & POLLIN) {
            uint8_t rx[1500];
            struct sockaddr_in src;
            socklen_t srclen = sizeof(src);
            ssize_t n = recvfrom(m->sock_fd, rx, sizeof(rx), 0,
                                 (struct sockaddr *)&src, &srclen);
            if (n > 0) {
                uint8_t tx[1500];
                bool unicast = false;
                size_t tx_len = tr_mdns_handle_query(&m->cfg, rx, (size_t)n,
                                                     ntohs(src.sin_port),
                                                     tx, sizeof(tx), &unicast);
                if (tx_len > 0) {
                    if (unicast) {
                        (void)sendto(m->sock_fd, tx, tx_len, 0,
                                     (const struct sockaddr *)&src, srclen);
                    } else {
                        mdns_send_multicast(m->sock_fd, tx, tx_len);
                    }
                }
            }
        }
    }

    size_t bye_len = tr_mdns_build_announce(&m->cfg, 0, pkt, sizeof(pkt));
    if (bye_len > 0) {
        mdns_send_multicast(m->sock_fd, pkt, bye_len);
    }
    return NULL;
}

tr_mdns_t *tr_mdns_start(const tr_mdns_config_t *cfg) {
    if (!cfg || cfg->port == 0) return NULL;

    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, IPPROTO_UDP);
    if (fd < 0) return NULL;

    int one = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
#ifdef SO_REUSEPORT
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &one, sizeof(one));
#endif

    struct sockaddr_in bind_addr;
    memset(&bind_addr, 0, sizeof(bind_addr));
    bind_addr.sin_family = AF_INET;
    bind_addr.sin_port = htons(TR_MDNS_PORT);
    bind_addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(fd, (const struct sockaddr *)&bind_addr, sizeof(bind_addr)) != 0) {
        close(fd);
        return NULL;
    }

    unsigned char ttl = 255;
    unsigned char loop = 1;
    (void)setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
    (void)setsockopt(fd, IPPROTO_IP, IP_MULTICAST_LOOP, &loop, sizeof(loop));

    struct ip_mreq mreq;
    memset(&mreq, 0, sizeof(mreq));
    inet_pton(AF_INET, TR_MDNS_ADDR, &mreq.imr_multiaddr);
    mreq.imr_interface.s_addr = htonl(INADDR_ANY);
    if (setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq)) != 0) {
        close(fd);
        return NULL;
    }

    if (cfg->host_ip[0]) {
        struct in_addr if_addr;
        if (inet_pton(AF_INET, cfg->host_ip, &if_addr) == 1) {
            (void)setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF, &if_addr, sizeof(if_addr));
        }
    }

    int pipes[2] = {-1, -1};
    if (pipe2(pipes, O_NONBLOCK | O_CLOEXEC) != 0) {
        close(fd);
        return NULL;
    }

    tr_mdns_t *m = calloc(1, sizeof(*m));
    if (!m) {
        close(pipes[0]);
        close(pipes[1]);
        close(fd);
        return NULL;
    }
    m->cfg = *cfg;
    m->sock_fd = fd;
    m->wake_rd = pipes[0];
    m->wake_wr = pipes[1];

    if (pthread_create(&m->thread, NULL, mdns_thread_main, m) != 0) {
        close(m->wake_rd);
        close(m->wake_wr);
        close(m->sock_fd);
        free(m);
        return NULL;
    }
    m->thread_started = true;
    return m;
}

void tr_mdns_stop(tr_mdns_t *mdns) {
    if (!mdns) return;
    if (mdns->thread_started) {
        uint8_t b = 1;
        ssize_t ignored = write(mdns->wake_wr, &b, 1);
        (void)ignored;
        pthread_join(mdns->thread, NULL);
        mdns->thread_started = false;
    }
    if (mdns->wake_rd >= 0) close(mdns->wake_rd);
    if (mdns->wake_wr >= 0) close(mdns->wake_wr);
    if (mdns->sock_fd >= 0) close(mdns->sock_fd);
    free(mdns);
}

bool tr_mdns_matches(const tr_mdns_t *mdns, const tr_mdns_config_t *cfg) {
    if (!mdns || !cfg) return false;
    return mdns->cfg.port == cfg->port &&
           strcmp(mdns->cfg.display_name, cfg->display_name) == 0 &&
           strcmp(mdns->cfg.host_ip, cfg->host_ip) == 0 &&
           strcmp(mdns->cfg.scheme, cfg->scheme) == 0 &&
           strcmp(mdns->cfg.url, cfg->url) == 0;
}
