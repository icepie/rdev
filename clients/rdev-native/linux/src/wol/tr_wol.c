#include "tr_wol_internal.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool tr_wol_parse_mac(const char *raw, uint8_t out[6]) {
    if (!raw || !out) return false;
    if (strlen(raw) != 17) return false;

    uint8_t mac[6];
    bool all_zero = true;
    bool all_ff = true;

    for (int i = 0; i < 6; ++i) {
        if (i > 0 && raw[i * 3 - 1] != ':') return false;
        int hi = hex_nibble(raw[i * 3]);
        int lo = hex_nibble(raw[i * 3 + 1]);
        if (hi < 0 || lo < 0) return false;
        mac[i] = (uint8_t)((hi << 4) | lo);
        if (mac[i] != 0x00) all_zero = false;
        if (mac[i] != 0xFF) all_ff = false;
    }

    if (all_zero || all_ff) return false;
    memcpy(out, mac, 6);
    return true;
}

bool tr_wol_normalize_mac(const char *raw, char out[18]) {
    uint8_t mac[6];
    if (!out || !tr_wol_parse_mac(raw, mac)) return false;
    snprintf(out, 18, "%02X:%02X:%02X:%02X:%02X:%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return true;
}

bool tr_wol_build_magic_packet(const char *mac_str, uint8_t out[TR_WOL_MAGIC_PACKET_LEN]) {
    uint8_t mac[6];
    if (!out || !tr_wol_parse_mac(mac_str, mac)) return false;
    memset(out, 0xFF, 6);
    for (int i = 0; i < 16; ++i) {
        memcpy(out + 6 + (size_t)i * 6, mac, 6);
    }
    return true;
}

void tr_wol_format_ipv4(uint32_t ip_host_order, char out[16]) {
    if (!out) return;
    snprintf(out, 16, "%u.%u.%u.%u",
             (ip_host_order >> 24) & 0xFFu,
             (ip_host_order >> 16) & 0xFFu,
             (ip_host_order >> 8) & 0xFFu,
             ip_host_order & 0xFFu);
}

bool tr_wol_parse_ipv4(const char *ip, uint32_t *out_host_order) {
    if (!ip || !ip[0]) return false;
    struct in_addr addr;
    if (inet_pton(AF_INET, ip, &addr) != 1) return false;
    uint32_t val = ntohl(addr.s_addr);
    char canonical[16];
    tr_wol_format_ipv4(val, canonical);
    if (strcmp(canonical, ip) != 0) return false;
    if (out_host_order) *out_host_order = val;
    return true;
}

bool tr_wol_compute_subnet(uint32_t ip, uint32_t mask,
                           uint32_t *out_network, uint32_t *out_broadcast,
                           int *out_prefix, char cidr_out[20]) {
    int prefix = 0;
    for (uint32_t m = mask; m != 0; m &= (m - 1)) {
        prefix++;
    }
    if (prefix < 1 || prefix > 30) return false;
    uint32_t expected_mask = (~0u) << (32 - prefix);
    if (mask != expected_mask) return false;

    uint32_t network = ip & mask;
    uint32_t broadcast = network | ~mask;

    if (out_network) *out_network = network;
    if (out_broadcast) *out_broadcast = broadcast;
    if (out_prefix) *out_prefix = prefix;
    if (cidr_out) {
        char net_str[16];
        tr_wol_format_ipv4(network, net_str);
        snprintf(cidr_out, 20, "%s/%d", net_str, prefix);
    }
    return true;
}

bool tr_wol_parse_cidr(const char *cidr, uint32_t *out_network,
                       uint32_t *out_mask, int *out_prefix) {
    if (!cidr || !cidr[0]) return false;
    const char *slash = strchr(cidr, '/');
    if (!slash || slash == cidr || !slash[1] || strchr(slash + 1, '/') != NULL) return false;

    size_t ip_len = (size_t)(slash - cidr);
    if (ip_len >= 16) return false;
    char ip_buf[16];
    memcpy(ip_buf, cidr, ip_len);
    ip_buf[ip_len] = '\0';

    uint32_t ip = 0;
    if (!tr_wol_parse_ipv4(ip_buf, &ip)) return false;

    int prefix = 0;
    for (const char *p = slash + 1; *p; ++p) {
        if (*p < '0' || *p > '9' || prefix > 30) return false;
        prefix = prefix * 10 + (*p - '0');
    }
    if (prefix < 1 || prefix > 30) return false;

    uint32_t mask = (~0u) << (32 - prefix);
    if (out_network) *out_network = ip & mask;
    if (out_mask) *out_mask = mask;
    if (out_prefix) *out_prefix = prefix;
    return true;
}

bool tr_wol_ip_in_subnet(const char *ip, const char *cidr) {
    uint32_t addr = 0, net = 0, mask = 0;
    if (!tr_wol_parse_ipv4(ip, &addr)) return false;
    if (!tr_wol_parse_cidr(cidr, &net, &mask, NULL)) return false;
    return (addr & mask) == net;
}

bool tr_wol_subnets_match(const char *a, const char *b) {
    uint32_t net_a = 0, net_b = 0;
    int pref_a = 0, pref_b = 0;
    if (!tr_wol_parse_cidr(a, &net_a, NULL, &pref_a)) return false;
    if (!tr_wol_parse_cidr(b, &net_b, NULL, &pref_b)) return false;
    return net_a == net_b && pref_a == pref_b;
}

bool tr_wol_is_valid_broadcast_ipv4(const char *ip) {
    uint32_t addr = 0;
    if (!tr_wol_parse_ipv4(ip, &addr)) return false;
    return addr != 0 && ((addr >> 24) & 0xFFu) != 127u;
}

bool tr_wol_is_allowed_local_broadcast(const char *ip,
                                       const tr_lan_iface_t *lans, size_t lan_count) {
    if (!tr_wol_is_valid_broadcast_ipv4(ip)) return false;
    if (strcmp(ip, "255.255.255.255") == 0) return true;
    if (!lans) return false;
    for (size_t i = 0; i < lan_count; ++i) {
        if (strcmp(lans[i].broadcast, ip) == 0) return true;
    }
    return false;
}

static bool is_excluded_iface_name(const char *name) {
    static const char *const k_prefixes[] = {
        "lo", "tailscale", "utun", "wg", "zt", "tun", "tap",
        "docker", "br-", "veth", "virbr", "podman", "cni",
        "flannel", "cali", "cilium", "kube", "bridge",
        "dummy", "sit", "ip6tnl", "gre", "ppp", NULL
    };
    if (!name || !name[0]) return true;
    for (size_t i = 0; k_prefixes[i]; ++i) {
        size_t n = strlen(k_prefixes[i]);
        if (strncmp(name, k_prefixes[i], n) == 0) return true;
    }
    return false;
}

static bool read_sysfs_mac(const char *ifname, char mac_out[18]) {
    if (!ifname || !ifname[0] || strchr(ifname, '/') != NULL) return false;
    char path[128];
    int n = snprintf(path, sizeof(path), "/sys/class/net/%s/address", ifname);
    if (n <= 0 || (size_t)n >= sizeof(path)) return false;

    FILE *f = fopen(path, "r");
    if (!f) return false;
    char buf[64];
    bool ok = (fgets(buf, sizeof(buf), f) != NULL);
    fclose(f);
    if (!ok) return false;

    size_t len = strlen(buf);
    while (len > 0 && isspace((unsigned char)buf[len - 1])) {
        buf[--len] = '\0';
    }

    uint8_t raw[6];
    if (!tr_wol_parse_mac(buf, raw)) return false;
    if ((raw[0] & 0x01u) != 0) return false;
    return tr_wol_normalize_mac(buf, mac_out);
}

typedef struct {
    tr_lan_iface_t iface;
    int rank;
} ranked_iface_t;

static int cmp_ranked_iface(const void *a, const void *b) {
    const ranked_iface_t *lhs = (const ranked_iface_t *)a;
    const ranked_iface_t *rhs = (const ranked_iface_t *)b;
    if (lhs->rank != rhs->rank) return lhs->rank < rhs->rank ? -1 : 1;
    int c = strcmp(lhs->iface.name, rhs->iface.name);
    if (c != 0) return c;
    return strcmp(lhs->iface.ip, rhs->iface.ip);
}

size_t tr_wol_active_lan_interfaces(tr_lan_iface_t *out, size_t cap) {
    if (!out || cap == 0) return 0;

    struct ifaddrs *ifap = NULL;
    if (getifaddrs(&ifap) != 0 || !ifap) return 0;

    ranked_iface_t items[32];
    size_t count = 0;

    for (struct ifaddrs *cur = ifap; cur != NULL && count < 32; cur = cur->ifa_next) {
        if (!cur->ifa_name || !cur->ifa_addr || !cur->ifa_netmask) continue;
        if (cur->ifa_addr->sa_family != AF_INET || cur->ifa_netmask->sa_family != AF_INET) continue;

        unsigned int flags = cur->ifa_flags;
        if ((flags & (IFF_UP | IFF_RUNNING)) != (IFF_UP | IFF_RUNNING)) continue;
        if ((flags & (IFF_LOOPBACK | IFF_POINTOPOINT)) != 0) continue;
        if (is_excluded_iface_name(cur->ifa_name)) continue;

        char mac[18];
        if (!read_sysfs_mac(cur->ifa_name, mac)) continue;

        uint32_t ip_val = ntohl(((const struct sockaddr_in *)cur->ifa_addr)->sin_addr.s_addr);
        uint32_t mask_val = ntohl(((const struct sockaddr_in *)cur->ifa_netmask)->sin_addr.s_addr);
        uint32_t a = (ip_val >> 24) & 0xFFu;
        uint32_t b = (ip_val >> 16) & 0xFFu;
        bool excluded_ip = (a == 0) || (a == 127) ||
                           (a == 169 && b == 254) ||
                           (a == 100 && b >= 64 && b <= 127) ||
                           (a == 198 && (b == 18 || b == 19));
        if (excluded_ip) continue;

        uint32_t bcast_val = 0;
        char cidr[20];
        if (!tr_wol_compute_subnet(ip_val, mask_val, NULL, &bcast_val, NULL, cidr)) continue;

        char ip_str[16];
        char bcast_str[16];
        tr_wol_format_ipv4(ip_val, ip_str);
        tr_wol_format_ipv4(bcast_val, bcast_str);

        bool dup = false;
        for (size_t i = 0; i < count; ++i) {
            if (strcmp(items[i].iface.mac, mac) == 0 &&
                strcmp(items[i].iface.ip, ip_str) == 0) {
                dup = true;
                break;
            }
        }
        if (dup) continue;

        bool is_primary_kind = (strncmp(cur->ifa_name, "en", 2) == 0 ||
                                strncmp(cur->ifa_name, "eth", 3) == 0 ||
                                strncmp(cur->ifa_name, "wl", 2) == 0);
        bool is_priv = (a == 10) || (a == 172 && b >= 16 && b <= 31) || (a == 192 && b == 168);

        ranked_iface_t *dst = &items[count++];
        memset(dst, 0, sizeof(*dst));
        snprintf(dst->iface.name, sizeof(dst->iface.name), "%s", cur->ifa_name);
        snprintf(dst->iface.mac, sizeof(dst->iface.mac), "%s", mac);
        snprintf(dst->iface.ip, sizeof(dst->iface.ip), "%s", ip_str);
        snprintf(dst->iface.broadcast, sizeof(dst->iface.broadcast), "%s", bcast_str);
        snprintf(dst->iface.subnet, sizeof(dst->iface.subnet), "%s", cidr);
        dst->rank = (is_primary_kind ? 0 : 2) + (is_priv ? 0 : 1);
    }

    freeifaddrs(ifap);

    if (count > 1) {
        qsort(items, count, sizeof(items[0]), cmp_ranked_iface);
    }

    size_t out_n = count < cap ? count : cap;
    for (size_t i = 0; i < out_n; ++i) {
        out[i] = items[i].iface;
    }
    return out_n;
}

int tr_wol_validate_request(bool is_direct, bool is_local,
                            const char *body_json, size_t body_len,
                            const tr_lan_iface_t *local_lans, size_t local_lan_count,
                            char out_mac[18], char out_broadcast[16],
                            char *err_buf, size_t err_cap, int *http_status_out) {
    if (out_mac) out_mac[0] = '\0';
    if (out_broadcast) out_broadcast[0] = '\0';

    if (is_direct) {
        wol_set_error(err_buf, err_cap, http_status_out, 403, "Tailnet access required.");
        return -1;
    }

    tr_jv_t *body = tr_json_parse(body_json ? body_json : "", body_len);
    if (!body || body->type != TR_JV_OBJECT) {
        tr_json_free(body);
        wol_set_error(err_buf, err_cap, http_status_out, 400, "Invalid JSON body.");
        return -1;
    }

    const char *raw_mac = tr_jv_str(tr_jv_get(body, "mac"), NULL);
    const char *raw_peer = is_local ? tr_jv_str(tr_jv_get(body, "peer"), NULL) : NULL;
    const char *raw_bcast = tr_jv_str(tr_jv_get(body, "broadcast"), NULL);

    char norm_mac[18] = {0};
    if (raw_mac && raw_mac[0]) {
        if (!tr_wol_normalize_mac(raw_mac, norm_mac)) {
            tr_json_free(body);
            wol_set_error(err_buf, err_cap, http_status_out, 400,
                          "Invalid MAC address. Expected XX:XX:XX:XX:XX:XX.");
            return -1;
        }
    } else if (raw_peer && raw_peer[0]) {
        if (!tr_wol_normalize_mac(raw_peer, norm_mac)) {
            tr_json_free(body);
            wol_set_error(err_buf, err_cap, http_status_out, 404,
                          "No cached MAC address found for peer.");
            return -1;
        }
    } else {
        tr_json_free(body);
        wol_set_error(err_buf, err_cap, http_status_out, 400,
                      "Invalid MAC address. Expected XX:XX:XX:XX:XX:XX.");
        return -1;
    }

    char bcast_copy[16] = {0};
    if (raw_bcast && raw_bcast[0]) {
        tr_lan_iface_t discovered[16];
        const tr_lan_iface_t *lans = local_lans;
        size_t lan_n = local_lan_count;
        if (!lans) {
            lan_n = tr_wol_active_lan_interfaces(discovered, 16);
            lans = discovered;
        }
        if (!tr_wol_is_allowed_local_broadcast(raw_bcast, lans, lan_n)) {
            tr_json_free(body);
            wol_set_error(err_buf, err_cap, http_status_out, 400,
                          "Broadcast address must match a local LAN broadcast address or 255.255.255.255.");
            return -1;
        }
        snprintf(bcast_copy, sizeof(bcast_copy), "%s", raw_bcast);
    }

    tr_json_free(body);
    if (out_mac) snprintf(out_mac, 18, "%s", norm_mac);
    if (out_broadcast) snprintf(out_broadcast, 16, "%s", bcast_copy);
    return 0;
}

static void push_target(char targets[][16], size_t *count, size_t cap, const char *ip) {
    if (!ip || !ip[0] || *count >= cap) return;
    for (size_t i = 0; i < *count; ++i) {
        if (strcmp(targets[i], ip) == 0) return;
    }
    snprintf(targets[*count], 16, "%s", ip);
    (*count)++;
}

int tr_wol_send_magic_packet(const char *mac, const char *broadcast,
                             const tr_lan_iface_t *local_lans, size_t local_lan_count,
                             char *err_buf, size_t err_cap, int *http_status_out) {
    uint8_t packet[TR_WOL_MAGIC_PACKET_LEN];
    if (!tr_wol_build_magic_packet(mac, packet)) {
        wol_set_error(err_buf, err_cap, http_status_out, 400,
                      "Invalid MAC address. Expected XX:XX:XX:XX:XX:XX.");
        return -1;
    }

    tr_lan_iface_t discovered[16];
    const tr_lan_iface_t *lans = local_lans;
    size_t lan_n = local_lan_count;
    if (!lans) {
        lan_n = tr_wol_active_lan_interfaces(discovered, 16);
        lans = discovered;
    }

    char targets[18][16];
    size_t target_n = 0;

    if (broadcast && broadcast[0]) {
        if (!tr_wol_is_allowed_local_broadcast(broadcast, lans, lan_n)) {
            wol_set_error(err_buf, err_cap, http_status_out, 400,
                          "Broadcast address must match a local LAN broadcast address or 255.255.255.255.");
            return -1;
        }
        push_target(targets, &target_n, 18, broadcast);
    } else {
        for (size_t i = 0; i < lan_n; ++i) {
            push_target(targets, &target_n, 18, lans[i].broadcast);
        }
    }
    push_target(targets, &target_n, 18, "255.255.255.255");

    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) {
        char msg[128];
        snprintf(msg, sizeof(msg), "Could not create UDP socket: %s", strerror(errno));
        wol_set_error(err_buf, err_cap, http_status_out, 500, msg);
        return -1;
    }

    int enable = 1;
    if (setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &enable, sizeof(enable)) != 0) {
        char msg[128];
        snprintf(msg, sizeof(msg), "Could not enable UDP broadcast: %s", strerror(errno));
        close(fd);
        wol_set_error(err_buf, err_cap, http_status_out, 500, msg);
        return -1;
    }

    int sent_count = 0;
    int last_err = 0;
    for (size_t i = 0; i < target_n; ++i) {
        struct sockaddr_in dst;
        memset(&dst, 0, sizeof(dst));
        dst.sin_family = AF_INET;
        dst.sin_port = htons(TR_WOL_PORT);
        if (inet_pton(AF_INET, targets[i], &dst.sin_addr) != 1) continue;

        ssize_t n = sendto(fd, packet, sizeof(packet), 0,
                           (const struct sockaddr *)&dst, sizeof(dst));
        if (n == (ssize_t)sizeof(packet)) {
            sent_count++;
        } else {
            last_err = errno;
        }
    }

    close(fd);

    if (sent_count == 0) {
        char msg[128];
        snprintf(msg, sizeof(msg), "Could not send Wake-on-LAN packet: %s",
                 last_err != 0 ? strerror(last_err) : "UDP send failed");
        wol_set_error(err_buf, err_cap, http_status_out, 500, msg);
        return -1;
    }
    return 0;
}
