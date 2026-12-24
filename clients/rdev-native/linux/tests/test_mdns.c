#include "mdns/tr_mdns.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#define CHECK(cond)                                                               \
    do {                                                                          \
        if (!(cond)) {                                                            \
            fprintf(stderr, "FAIL: %s (%s:%d)\n", #cond, __FILE__, __LINE__);     \
            exit(1);                                                              \
        }                                                                         \
    } while (0)

static uint16_t rd_u16(const uint8_t *p) {
    return (uint16_t)((p[0] << 8) | p[1]);
}

static uint32_t rd_u32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static size_t skip_dns_name(const uint8_t *pkt, size_t len, size_t off) {
    while (off < len) {
        uint8_t l = pkt[off];
        if (l == 0) return off + 1;
        if ((l & 0xC0u) == 0xC0u) return off + 2;
        off += 1u + l;
    }
    return len;
}

static size_t build_query(uint8_t *buf, size_t cap, uint16_t qid,
                          const char *name, uint16_t qtype, uint16_t qclass) {
    CHECK(cap >= 64);
    memset(buf, 0, 12);
    buf[0] = (uint8_t)(qid >> 8);
    buf[1] = (uint8_t)(qid & 0xFFu);
    buf[5] = 1;
    size_t pos = 12;
    const char *p = name;
    while (*p) {
        const char *dot = strchr(p, '.');
        size_t l = dot ? (size_t)(dot - p) : strlen(p);
        buf[pos++] = (uint8_t)l;
        memcpy(buf + pos, p, l);
        pos += l;
        if (!dot) break;
        p = dot + 1;
    }
    buf[pos++] = 0;
    buf[pos++] = (uint8_t)(qtype >> 8);
    buf[pos++] = (uint8_t)(qtype & 0xFFu);
    buf[pos++] = (uint8_t)(qclass >> 8);
    buf[pos++] = (uint8_t)(qclass & 0xFFu);
    return pos;
}

static bool txt_contains(const uint8_t *rdata, uint16_t rdlen, const char *needle) {
    size_t nlen = strlen(needle);
    size_t pos = 0;
    while (pos < rdlen) {
        uint8_t l = rdata[pos++];
        if (pos + l > rdlen) return false;
        if (l == nlen && memcmp(rdata + pos, needle, nlen) == 0) return true;
        pos += l;
    }
    return false;
}

static void verify_records(const uint8_t *pkt, size_t len, uint32_t expect_ttl) {
    CHECK(len >= 12);
    CHECK(rd_u16(pkt + 2) == 0x8400u);
    uint16_t total_rr = (uint16_t)(rd_u16(pkt + 6) + rd_u16(pkt + 10));
    CHECK(total_rr >= 4);

    bool saw_ptr = false, saw_srv = false, saw_txt = false, saw_a = false;
    size_t off = 12;
    for (uint16_t i = 0; i < total_rr; ++i) {
        off = skip_dns_name(pkt, len, off);
        CHECK(off + 10 <= len);
        uint16_t rtype = rd_u16(pkt + off);
        uint32_t ttl = rd_u32(pkt + off + 4);
        uint16_t rdlen = rd_u16(pkt + off + 8);
        off += 10;
        CHECK(off + rdlen <= len);
        CHECK(ttl == expect_ttl);

        if (rtype == 12) {
            saw_ptr = true;
        } else if (rtype == 33) {
            saw_srv = true;
            CHECK(rdlen >= 6);
            CHECK(rd_u16(pkt + off + 4) == 7444);
        } else if (rtype == 16) {
            saw_txt = true;
            CHECK(txt_contains(pkt + off, rdlen, "name=Omarchy Box"));
            CHECK(txt_contains(pkt + off, rdlen, "os=Linux"));
            CHECK(txt_contains(pkt + off, rdlen, "host=192.168.1.55"));
            CHECK(txt_contains(pkt + off, rdlen, "port=7444"));
            CHECK(txt_contains(pkt + off, rdlen, "scheme=http"));
            CHECK(!txt_contains(pkt + off, rdlen, "token="));
        } else if (rtype == 1) {
            saw_a = true;
            CHECK(rdlen == 4);
            CHECK(pkt[off] == 192 && pkt[off + 1] == 168 && pkt[off + 2] == 1 && pkt[off + 3] == 55);
        }
        off += rdlen;
    }
    CHECK(saw_ptr && saw_srv && saw_txt && saw_a);
}

static bool txt_has_key(const uint8_t *rdata, uint16_t rdlen, const char *key_eq) {
    size_t klen = strlen(key_eq);
    size_t pos = 0;
    while (pos < rdlen) {
        uint8_t l = rdata[pos++];
        if (pos + l > rdlen) return false;
        if (l >= klen && memcmp(rdata + pos, key_eq, klen) == 0) return true;
        pos += l;
    }
    return false;
}

static void verify_tailscale_records(const uint8_t *pkt, size_t len, uint32_t expect_ttl) {
    CHECK(len >= 12);
    CHECK(rd_u16(pkt + 2) == 0x8400u);
    uint16_t total_rr = (uint16_t)(rd_u16(pkt + 6) + rd_u16(pkt + 10));
    CHECK(total_rr >= 3);

    bool saw_ptr = false, saw_srv = false, saw_txt = false;
    size_t off = 12;
    for (uint16_t i = 0; i < total_rr; ++i) {
        off = skip_dns_name(pkt, len, off);
        CHECK(off + 10 <= len);
        uint16_t rtype = rd_u16(pkt + off);
        uint32_t ttl = rd_u32(pkt + off + 4);
        uint16_t rdlen = rd_u16(pkt + off + 8);
        off += 10;
        CHECK(off + rdlen <= len);
        CHECK(ttl == expect_ttl);

        if (rtype == 12) {
            saw_ptr = true;
        } else if (rtype == 33) {
            saw_srv = true;
            CHECK(rdlen >= 6);
            CHECK(rd_u16(pkt + off + 4) == 7443);
        } else if (rtype == 16) {
            saw_txt = true;
            CHECK(txt_contains(pkt + off, rdlen, "name=Omarchy Box"));
            CHECK(txt_contains(pkt + off, rdlen, "os=Linux"));
            CHECK(txt_contains(pkt + off, rdlen, "url=https://omarchy.tail1234.ts.net:7443"));
            CHECK(!txt_has_key(pkt + off, rdlen, "host="));
            CHECK(!txt_has_key(pkt + off, rdlen, "port="));
            CHECK(!txt_has_key(pkt + off, rdlen, "scheme="));
            CHECK(!txt_has_key(pkt + off, rdlen, "token="));
        }
        off += rdlen;
    }
    CHECK(saw_ptr && saw_srv && saw_txt);
}

int main(void) {
    tr_mdns_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    snprintf(cfg.display_name, sizeof(cfg.display_name), "Omarchy Box");
    snprintf(cfg.host_ip, sizeof(cfg.host_ip), "192.168.1.55");
    cfg.port = 7444;
    snprintf(cfg.scheme, sizeof(cfg.scheme), "http");

    uint8_t pkt[1500];
    size_t ann_len = tr_mdns_build_announce(&cfg, 120, pkt, sizeof(pkt));
    verify_records(pkt, ann_len, 120);

    size_t bye_len = tr_mdns_build_announce(&cfg, 0, pkt, sizeof(pkt));
    verify_records(pkt, bye_len, 0);

    uint8_t q[256];
    uint8_t resp[1500];
    bool unicast = false;

    size_t qlen = build_query(q, sizeof(q), 0, "_tailremote._tcp.local", 12, 1);
    size_t rlen = tr_mdns_handle_query(&cfg, q, qlen, 5353, resp, sizeof(resp), &unicast);
    CHECK(rlen > 0 && !unicast);
    verify_records(resp, rlen, 120);

    qlen = build_query(q, sizeof(q), 0x1234, "_tailremote._tcp.local", 12, 1);
    rlen = tr_mdns_handle_query(&cfg, q, qlen, 54321, resp, sizeof(resp), &unicast);
    CHECK(rlen > 0 && unicast);
    CHECK(rd_u16(resp) == 0x1234);
    verify_records(resp, rlen, 10);

    qlen = build_query(q, sizeof(q), 0, "_services._dns-sd._udp.local", 12, 0x8001);
    rlen = tr_mdns_handle_query(&cfg, q, qlen, 5353, resp, sizeof(resp), &unicast);
    CHECK(rlen > 0 && unicast);
    CHECK(rd_u16(resp + 6) == 1);

    qlen = build_query(q, sizeof(q), 0, "_other._tcp.local", 12, 1);
    rlen = tr_mdns_handle_query(&cfg, q, qlen, 5353, resp, sizeof(resp), &unicast);
    CHECK(rlen == 0);

    /* Live UDP multicast responder round-trip */
    tr_mdns_t *mdns = tr_mdns_start(&cfg);
    CHECK(mdns != NULL);
    CHECK(tr_mdns_matches(mdns, &cfg));

    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    CHECK(sock >= 0);
    struct timeval tv = {2, 0};
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    struct sockaddr_in dst;
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons(5353);
    inet_pton(AF_INET, "224.0.0.251", &dst.sin_addr);

    qlen = build_query(q, sizeof(q), 0xBEEF, "_tailremote._tcp.local", 12, 1);
    ssize_t sent = sendto(sock, q, qlen, 0, (const struct sockaddr *)&dst, sizeof(dst));
    CHECK(sent == (ssize_t)qlen);

    ssize_t got = recvfrom(sock, resp, sizeof(resp), 0, NULL, NULL);
    CHECK(got > 12);
    CHECK(rd_u16(resp) == 0xBEEF);
    verify_records(resp, (size_t)got, 10);

    close(sock);
    tr_mdns_stop(mdns);

    /* Tailscale Serve URL mode: announce, query, and live multicast round-trip */
    tr_mdns_config_t ts_cfg;
    memset(&ts_cfg, 0, sizeof(ts_cfg));
    snprintf(ts_cfg.display_name, sizeof(ts_cfg.display_name), "Omarchy Box");
    snprintf(ts_cfg.host_ip, sizeof(ts_cfg.host_ip), "192.168.1.55");
    ts_cfg.port = 7443;
    snprintf(ts_cfg.url, sizeof(ts_cfg.url), "https://omarchy.tail1234.ts.net:7443");

    ann_len = tr_mdns_build_announce(&ts_cfg, 120, pkt, sizeof(pkt));
    verify_tailscale_records(pkt, ann_len, 120);

    qlen = build_query(q, sizeof(q), 0x5678, "_tailremote._tcp.local", 12, 1);
    rlen = tr_mdns_handle_query(&ts_cfg, q, qlen, 54321, resp, sizeof(resp), &unicast);
    CHECK(rlen > 0 && unicast);
    CHECK(rd_u16(resp) == 0x5678);
    verify_tailscale_records(resp, rlen, 10);

    tr_mdns_t *ts_mdns = tr_mdns_start(&ts_cfg);
    CHECK(ts_mdns != NULL);
    CHECK(tr_mdns_matches(ts_mdns, &ts_cfg));
    CHECK(!tr_mdns_matches(ts_mdns, &cfg));

    int ts_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    CHECK(ts_sock >= 0);
    setsockopt(ts_sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    qlen = build_query(q, sizeof(q), 0xCAFE, "_tailremote._tcp.local", 12, 1);
    sent = sendto(ts_sock, q, qlen, 0, (const struct sockaddr *)&dst, sizeof(dst));
    CHECK(sent == (ssize_t)qlen);
    got = recvfrom(ts_sock, resp, sizeof(resp), 0, NULL, NULL);
    CHECK(got > 12);
    CHECK(rd_u16(resp) == 0xCAFE);
    verify_tailscale_records(resp, (size_t)got, 10);

    close(ts_sock);
    tr_mdns_stop(ts_mdns);

    printf("test_mdns: ALL PASSED\n");
    return 0;
}
