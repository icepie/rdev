#include "tr_tailscale_proxy_peer.h"

#include <arpa/inet.h>
#include <stdio.h>
#include <string.h>

static bool is_v6_loopback_words(const uint32_t w[4], const uint32_t lo6[4], const uint32_t lo4m[4]) {
    return memcmp(w, lo6, 16) == 0 || memcmp(w, lo4m, 16) == 0;
}

bool tr_proc_net_tcp_find_loopback_uid(const char *proc_path, bool ipv6,
                                       uint16_t client_port, uint16_t server_port,
                                       uint32_t *uid_out) {
    if (!proc_path || !proc_path[0] || client_port == 0 || server_port == 0 || !uid_out) {
        return false;
    }

    FILE *fp = fopen(proc_path, "r");
    if (!fp) return false;

    uint32_t lo4 = 0;
    struct in_addr a4;
    if (inet_pton(AF_INET, "127.0.0.1", &a4) == 1) {
        lo4 = a4.s_addr;
    }

    uint32_t lo6[4] = {0};
    uint32_t lo4m[4] = {0};
    struct in6_addr a6;
    if (inet_pton(AF_INET6, "::1", &a6) == 1) {
        memcpy(lo6, &a6, 16);
    }
    if (inet_pton(AF_INET6, "::ffff:127.0.0.1", &a6) == 1) {
        memcpy(lo4m, &a6, 16);
    }

    char line[512];
    bool first = true;
    bool found = false;
    while (fgets(line, sizeof(line), fp) != NULL) {
        if (first) {
            first = false;
            continue;
        }
        if (!ipv6) {
            unsigned int laddr = 0, lport = 0, raddr = 0, rport = 0, state = 0, uid = 0;
            if (sscanf(line,
                       " %*u: %8x:%4x %8x:%4x %2x %*8x:%*8x %*2x:%*8x %*8x %u",
                       &laddr, &lport, &raddr, &rport, &state, &uid) == 6) {
                if (state == 0x01u &&
                    (uint32_t)laddr == lo4 && (uint32_t)raddr == lo4 &&
                    lport == (unsigned int)client_port &&
                    rport == (unsigned int)server_port) {
                    *uid_out = (uint32_t)uid;
                    found = true;
                    break;
                }
            }
        } else {
            uint32_t la[4] = {0}, ra[4] = {0};
            unsigned int lport = 0, rport = 0, state = 0, uid = 0;
            if (sscanf(line,
                       " %*u: %8x%8x%8x%8x:%4x %8x%8x%8x%8x:%4x %2x %*8x:%*8x %*2x:%*8x %*8x %u",
                       &la[0], &la[1], &la[2], &la[3], &lport,
                       &ra[0], &ra[1], &ra[2], &ra[3], &rport, &state, &uid) == 12) {
                if (state == 0x01u &&
                    is_v6_loopback_words(la, lo6, lo4m) &&
                    is_v6_loopback_words(ra, lo6, lo4m) &&
                    lport == (unsigned int)client_port &&
                    rport == (unsigned int)server_port) {
                    *uid_out = (uint32_t)uid;
                    found = true;
                    break;
                }
            }
        }
    }

    fclose(fp);
    return found;
}

bool tr_tailscale_is_trusted_loopback_proxy(const char *peer_ip, uint16_t peer_port,
                                            uint16_t server_port) {
    if (!peer_ip || peer_port == 0 || server_port == 0) return false;

    uint32_t uid = 0;
    if (strcmp(peer_ip, "127.0.0.1") == 0) {
        if (!tr_proc_net_tcp_find_loopback_uid("/proc/net/tcp", false, peer_port, server_port, &uid)) {
            return false;
        }
        return uid == 0;
    }
    if (strcmp(peer_ip, "::1") == 0 || strcmp(peer_ip, "::ffff:127.0.0.1") == 0) {
        if (!tr_proc_net_tcp_find_loopback_uid("/proc/net/tcp6", true, peer_port, server_port, &uid)) {
            return false;
        }
        return uid == 0;
    }
    return false;
}
