#include "tr_tailscale.h"
#include "tr_json.h"
#include "tr_proc.h"

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <limits.h>
#include <net/if.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

enum {
    TR_TS_CMD_TIMEOUT_MS = 5000,
};

static bool parse_digits(const char *s, size_t n, int *out) {
    int v = 0;
    for (size_t i = 0; i < n; ++i) {
        if (s[i] < '0' || s[i] > '9') return false;
        v = v * 10 + (s[i] - '0');
    }
    *out = v;
    return true;
}

int64_t tr_parse_rfc3339_utc(const char *s) {
    if (!s || !s[0]) return 0;
    size_t len = strlen(s);
    if (len < 20 || s[4] != '-' || s[7] != '-' ||
        (s[10] != 'T' && s[10] != 't' && s[10] != ' ') ||
        s[13] != ':' || s[16] != ':') {
        return 0;
    }
    int year = 0, mon = 0, day = 0, hour = 0, min = 0, sec = 0;
    if (!parse_digits(s + 0, 4, &year) || year < 2000 ||
        !parse_digits(s + 5, 2, &mon) || mon < 1 || mon > 12 ||
        !parse_digits(s + 8, 2, &day) || day < 1 || day > 31 ||
        !parse_digits(s + 11, 2, &hour) || hour < 0 || hour > 23 ||
        !parse_digits(s + 14, 2, &min) || min < 0 || min > 59 ||
        !parse_digits(s + 17, 2, &sec) || sec < 0 || sec > 60) {
        return 0;
    }
    size_t idx = 19;
    if (idx < len && s[idx] == '.') {
        ++idx;
        while (idx < len && s[idx] >= '0' && s[idx] <= '9') ++idx;
    }
    int64_t tz_offset = 0;
    if (idx >= len) return 0;
    if (s[idx] == 'Z' || s[idx] == 'z') {
        ++idx;
    } else if (s[idx] == '+' || s[idx] == '-') {
        int sign = (s[idx] == '+') ? 1 : -1;
        int tzh = 0, tzm = 0;
        if (idx + 6 > len || s[idx + 3] != ':' ||
            !parse_digits(s + idx + 1, 2, &tzh) ||
            !parse_digits(s + idx + 4, 2, &tzm)) {
            return 0;
        }
        tz_offset = (int64_t)sign * ((int64_t)tzh * 3600 + (int64_t)tzm * 60);
        idx += 6;
    } else {
        return 0;
    }
    if (idx != len) return 0;
    struct tm t;
    memset(&t, 0, sizeof(t));
    t.tm_year = year - 1900;
    t.tm_mon = mon - 1;
    t.tm_mday = day;
    t.tm_hour = hour;
    t.tm_min = min;
    t.tm_sec = sec > 59 ? 59 : sec;
    time_t epoch = timegm(&t);
    if (epoch <= 0) return 0;
    return (int64_t)epoch - tz_offset;
}

static void strip_trailing_dot(char *s) {
    if (!s) return;
    size_t len = strlen(s);
    while (len > 0 && s[len - 1] == '.') {
        s[--len] = '\0';
    }
}

static bool check_trusted_parent_dirs(const char *path) {
    char raw_dir[PATH_MAX];
    snprintf(raw_dir, sizeof(raw_dir), "%s", path);
    char *slash = strrchr(raw_dir, '/');
    if (!slash) return false;
    if (slash == raw_dir) {
        raw_dir[1] = '\0';
    } else {
        *slash = '\0';
    }
    char dir[PATH_MAX];
    if (!realpath(raw_dir, dir)) return false;
    for (;;) {
        struct stat st;
        if (lstat(dir, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != 0 || (st.st_mode & 0022) != 0) {
            return false;
        }
        if (dir[0] == '/' && dir[1] == '\0') break;
        char *sep = strrchr(dir, '/');
        if (!sep) return false;
        if (sep == dir) {
            dir[1] = '\0';
        } else {
            *sep = '\0';
        }
    }
    return true;
}

static bool resolve_trusted_tailscale_bin(char *out, size_t cap) {
    static const char *const kCandidates[] = {
        "/usr/bin/tailscale",
        "/usr/local/bin/tailscale",
        "/bin/tailscale"
    };
    if (!out || cap == 0) return false;
    for (size_t i = 0; i < sizeof(kCandidates) / sizeof(kCandidates[0]); ++i) {
        const char *cand = kCandidates[i];
        char resolved[PATH_MAX];
        if (!realpath(cand, resolved)) continue;
        struct stat st;
        if (lstat(resolved, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        if (st.st_uid != 0 || (st.st_mode & 0022) != 0 || (st.st_mode & 0111) == 0) continue;
        if (access(resolved, X_OK) != 0) continue;
        if (!check_trusted_parent_dirs(cand) || !check_trusted_parent_dirs(resolved)) continue;
        int n = snprintf(out, cap, "%s", resolved);
        if (n > 0 && (size_t)n < cap) return true;
    }
    return false;
}

bool tr_tailscale_is_installed(void) {
    char ts_bin[PATH_MAX];
    return resolve_trusted_tailscale_bin(ts_bin, sizeof(ts_bin));
}

#ifdef TR_TAILSCALE_TEST_HOOKS
#define TR_TS_TESTABLE
#else
#define TR_TS_TESTABLE static
#endif

static int run_cmd_capture(const char *const argv[], bool merge_stderr,
                           char **out_buf, size_t *out_len, size_t max_bytes) {
    int exit_code = -1;
    int rc = tr_proc_capture(argv, TR_TS_CMD_TIMEOUT_MS, max_bytes,
                             merge_stderr, out_buf, out_len, &exit_code);
    return (rc == 0) ? exit_code : -1;
}

static void extract_ips(const tr_jv_t *ips_arr, char *ipv4, size_t v4_cap, char *ipv6, size_t v6_cap) {
    if (!tr_jv_is_arr(ips_arr)) return;
    size_t n = tr_jv_len(ips_arr);
    for (size_t i = 0; i < n; ++i) {
        const char *ip = tr_jv_str(tr_jv_at(ips_arr, i), NULL);
        if (!ip) continue;
        if (strchr(ip, ':') == NULL) {
            if (ipv4 && !ipv4[0]) snprintf(ipv4, v4_cap, "%s", ip);
        } else {
            if (ipv6 && !ipv6[0]) snprintf(ipv6, v6_cap, "%s", ip);
        }
    }
}

TR_TS_TESTABLE int tr_tailscale_query_with_bin(const char *ts_bin, tr_ts_status_t *out, uint16_t https_port) {
    if (!out) return -1;
    memset(out, 0, sizeof(*out));
    if (https_port == 0) https_port = TR_TS_DEFAULT_HTTPS_PORT;
    if (!ts_bin || !ts_bin[0]) {
        snprintf(out->error, sizeof(out->error), "tailscale CLI not found");
        return -1;
    }

    const char *argv[] = { ts_bin, "status", "--json", NULL };
    char *raw = NULL;
    size_t raw_len = 0;
    int rc = run_cmd_capture(argv, false, &raw, &raw_len, 2 * 1024 * 1024);
    if (rc != 0 || !raw || raw_len == 0) {
        snprintf(out->error, sizeof(out->error),
                 rc == 127 ? "tailscale CLI not found" : "tailscale is not running");
        free(raw);
        return -1;
    }

    out->available = true;
    tr_jv_t *root = tr_json_parse(raw, raw_len);
    free(raw);
    if (!tr_jv_is_obj(root)) {
        snprintf(out->error, sizeof(out->error), "Invalid tailscale status JSON");
        tr_json_free(root);
        return -1;
    }

    const char *state = tr_jv_str(tr_jv_get(root, "BackendState"), "");
    snprintf(out->backend_state, sizeof(out->backend_state), "%s", state);
    out->running = (strcmp(state, "Running") == 0);

    const tr_jv_t *self = tr_jv_get(root, "Self");
    if (tr_jv_is_obj(self)) {
        snprintf(out->hostname, sizeof(out->hostname), "%s",
                 tr_jv_str(tr_jv_get(self, "HostName"), ""));
        snprintf(out->dns, sizeof(out->dns), "%s",
                 tr_jv_str(tr_jv_get(self, "DNSName"), ""));
        strip_trailing_dot(out->dns);
        extract_ips(tr_jv_get(self, "TailscaleIPs"),
                    out->ipv4, sizeof(out->ipv4),
                    out->ipv6, sizeof(out->ipv6));
        if (out->dns[0]) {
            if (https_port == 443) {
                snprintf(out->authority, sizeof(out->authority), "%s", out->dns);
            } else {
                snprintf(out->authority, sizeof(out->authority), "%s:%u", out->dns, (unsigned)https_port);
            }
            snprintf(out->url, sizeof(out->url), "https://%s", out->authority);
        }
    }

    const tr_jv_t *peers = tr_jv_get(root, "Peer");
    if (tr_jv_is_obj(peers)) {
        for (size_t i = 0; i < peers->u.obj.count && out->peer_count < TR_TS_MAX_PEERS; ++i) {
            const tr_jv_t *p = peers->u.obj.pairs[i].val;
            if (!tr_jv_is_obj(p)) continue;
            tr_ts_peer_t *dst = &out->peers[out->peer_count];
            memset(dst, 0, sizeof(*dst));
            snprintf(dst->id, sizeof(dst->id), "%s",
                     tr_jv_str(tr_jv_get(p, "ID"), peers->u.obj.pairs[i].key));
            snprintf(dst->hostname, sizeof(dst->hostname), "%s",
                     tr_jv_str(tr_jv_get(p, "HostName"), ""));
            snprintf(dst->dns, sizeof(dst->dns), "%s",
                     tr_jv_str(tr_jv_get(p, "DNSName"), ""));
            strip_trailing_dot(dst->dns);
            snprintf(dst->os, sizeof(dst->os), "%s",
                     tr_jv_str(tr_jv_get(p, "OS"), ""));
            extract_ips(tr_jv_get(p, "TailscaleIPs"),
                        dst->ipv4, sizeof(dst->ipv4),
                        dst->ipv6, sizeof(dst->ipv6));
            snprintf(dst->cur_addr, sizeof(dst->cur_addr), "%s",
                     tr_jv_str(tr_jv_get(p, "CurAddr"), ""));
            snprintf(dst->relay, sizeof(dst->relay), "%s",
                     tr_jv_str(tr_jv_get(p, "Relay"), ""));
            snprintf(dst->last_seen, sizeof(dst->last_seen), "%s",
                     tr_jv_str(tr_jv_get(p, "LastSeen"), ""));
            dst->last_seen_epoch = tr_parse_rfc3339_utc(dst->last_seen);
            dst->online = tr_jv_bool(tr_jv_get(p, "Online"), false);
            out->peer_count++;
        }
    }

    tr_json_free(root);
    if (!out->running) {
        snprintf(out->error, sizeof(out->error), "Tailscale state: %s",
                 out->backend_state[0] ? out->backend_state : "stopped");
        return -1;
    }
    return 0;
}

int tr_tailscale_query(tr_ts_status_t *out, uint16_t https_port) {
    if (!out) return -1;
    char ts_bin[PATH_MAX];
    return tr_tailscale_query_with_bin(
        resolve_trusted_tailscale_bin(ts_bin, sizeof(ts_bin)) ? ts_bin : NULL,
        out, https_port);
}

TR_TS_TESTABLE int tr_tailscale_serve_start_with_bin(const char *ts_bin, uint16_t local_port,
                                                     uint16_t https_port, char *err_out, size_t err_cap) {
    if (https_port == 0) https_port = TR_TS_DEFAULT_HTTPS_PORT;
    if (!ts_bin || !ts_bin[0]) {
        if (err_out && err_cap > 0) {
            snprintf(err_out, err_cap, "tailscale CLI not found");
        }
        return -1;
    }
    char https_arg[32];
    char target_arg[64];
    snprintf(https_arg, sizeof(https_arg), "--https=%u", (unsigned)https_port);
    snprintf(target_arg, sizeof(target_arg), "http://127.0.0.1:%u", (unsigned)local_port);

    const char *argv[] = { ts_bin, "serve", "--bg", https_arg, target_arg, NULL };
    char *out = NULL;
    size_t out_len = 0;
    int rc = run_cmd_capture(argv, true, &out, &out_len, 8192);
    if (rc != 0) {
        if (err_out && err_cap > 0) {
            if (out && out_len > 0) {
                while (out_len > 0 && (out[out_len - 1] == '\n' || out[out_len - 1] == '\r')) {
                    out[--out_len] = '\0';
                }
                snprintf(err_out, err_cap, "%s", out);
            } else {
                snprintf(err_out, err_cap, "tailscale serve failed (exit %d)", rc);
            }
        }
        free(out);
        return -1;
    }
    free(out);
    return 0;
}

int tr_tailscale_serve_start(uint16_t local_port, uint16_t https_port, char *err_out, size_t err_cap) {
    char ts_bin[PATH_MAX];
    return tr_tailscale_serve_start_with_bin(
        resolve_trusted_tailscale_bin(ts_bin, sizeof(ts_bin)) ? ts_bin : NULL,
        local_port, https_port, err_out, err_cap);
}

int tr_tailscale_serve_stop(uint16_t https_port) {
    if (https_port == 0) https_port = TR_TS_DEFAULT_HTTPS_PORT;
    char https_arg[32];
    snprintf(https_arg, sizeof(https_arg), "--https=%u", (unsigned)https_port);
    char ts_bin[PATH_MAX];
    if (!resolve_trusted_tailscale_bin(ts_bin, sizeof(ts_bin))) {
        return -1;
    }
    const char *argv[] = { ts_bin, "serve", https_arg, "off", NULL };
    int rc = run_cmd_capture(argv, false, NULL, NULL, 4096);
    return rc == 0 ? 0 : -1;
}

bool tr_tailscale_serve_is_active(uint16_t https_port) {
    if (https_port == 0) https_port = TR_TS_DEFAULT_HTTPS_PORT;
    char ts_bin[PATH_MAX];
    if (!resolve_trusted_tailscale_bin(ts_bin, sizeof(ts_bin))) {
        return false;
    }
    const char *argv[] = { ts_bin, "serve", "status", "--json", NULL };
    char *out = NULL;
    size_t out_len = 0;
    int rc = run_cmd_capture(argv, false, &out, &out_len, 65536);
    if (rc != 0 || !out) {
        free(out);
        return false;
    }
    char port_key[24];
    snprintf(port_key, sizeof(port_key), ":%u\"", (unsigned)https_port);
    bool active = strstr(out, port_key) != NULL;
    free(out);
    return active;
}

bool tr_tailscale_peer_network_path(const tr_ts_status_t *st, const char *peer_ip,
                                    char *out, size_t out_cap) {
    if (!st || !peer_ip || !peer_ip[0] || !out || out_cap == 0) return false;
    for (size_t i = 0; i < st->peer_count; ++i) {
        const tr_ts_peer_t *p = &st->peers[i];
        if ((p->ipv4[0] && strcmp(p->ipv4, peer_ip) == 0) ||
            (p->ipv6[0] && strcmp(p->ipv6, peer_ip) == 0)) {
            if (p->cur_addr[0]) {
                snprintf(out, out_cap, "direct");
                return true;
            }
            if (p->relay[0]) {
                snprintf(out, out_cap, "relay:%s", p->relay);
                return true;
            }
            return false;
        }
    }
    return false;
}

size_t tr_tailscale_local_ipv4s(char out[][64], size_t max_out) {
    if (!out || max_out == 0) return 0;
    struct ifaddrs *ifaddr = NULL;
    if (getifaddrs(&ifaddr) != 0 || !ifaddr) return 0;

    size_t count = 0;
    for (struct ifaddrs *ifa = ifaddr; ifa && count < max_out; ifa = ifa->ifa_next) {
        if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET) continue;
        if ((ifa->ifa_flags & IFF_UP) == 0 || (ifa->ifa_flags & IFF_LOOPBACK) != 0) continue;
        struct sockaddr_in *sin = (struct sockaddr_in *)ifa->ifa_addr;
        char ip[64];
        if (!inet_ntop(AF_INET, &sin->sin_addr, ip, sizeof(ip))) continue;
        bool dup = false;
        for (size_t j = 0; j < count; ++j) {
            if (strcmp(out[j], ip) == 0) { dup = true; break; }
        }
        if (!dup) {
            snprintf(out[count++], 64, "%s", ip);
        }
    }
    freeifaddrs(ifaddr);
    return count;
}

static bool ts_is_alnum(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

static bool ts_is_separator(unsigned char c) {
    return c == ' ' || c == '.' || c == '@' || c == '_';
}

static char ts_to_lower(unsigned char c) {
    return (char)((c >= 'A' && c <= 'Z') ? (c + 32) : c);
}

static bool ts_ends_with(const char *s, size_t len, const char *suffix) {
    size_t slen = strlen(suffix);
    return len >= slen && memcmp(s + len - slen, suffix, slen) == 0;
}

/* Matches Tailscale util/dnsname/dnsname.go (SanitizeHostname / SanitizeLabel):
 * https://github.com/tailscale/tailscale/blob/main/util/dnsname/dnsname.go */
size_t tr_tailscale_sanitize_hostname(const char *hostname, char *out, size_t out_cap) {
    if (!out || out_cap == 0) return 0;
    out[0] = '\0';
    if (!hostname || !hostname[0]) return 0;

    size_t len = strlen(hostname);
    if (ts_ends_with(hostname, len, ".local")) len -= 6;
    if (ts_ends_with(hostname, len, ".localdomain")) len -= 12;
    if (ts_ends_with(hostname, len, ".lan")) len -= 4;

    size_t start = 0;
    size_t end = len > 63 ? 63 : len;
    while (start < end && !ts_is_alnum((unsigned char)hostname[start])) ++start;
    while (start < end && !ts_is_alnum((unsigned char)hostname[end - 1])) --end;
    if (start >= end) return 0;

    size_t pos = 0;
    for (size_t i = start; i < end && pos + 1 < out_cap; ++i) {
        unsigned char c = (unsigned char)hostname[i];
        bool boundary = (i == start) || (i == end - 1);
        if (!boundary && ts_is_separator(c)) {
            out[pos++] = '-';
        } else if (ts_is_alnum(c) || c == '-') {
            out[pos++] = ts_to_lower(c);
        }
    }
    out[pos] = '\0';
    return pos;
}

static size_t extract_first_dns_label(const char *dns_name, char *out, size_t out_cap) {
    if (!out || out_cap == 0) return 0;
    out[0] = '\0';
    if (!dns_name || !dns_name[0]) return 0;

    size_t start = 0;
    size_t end = strlen(dns_name);
    while (start < end && (dns_name[start] == ' ' || dns_name[start] == '\t' ||
                           dns_name[start] == '\r' || dns_name[start] == '\n')) {
        ++start;
    }
    while (start < end && (dns_name[end - 1] == ' ' || dns_name[end - 1] == '\t' ||
                           dns_name[end - 1] == '\r' || dns_name[end - 1] == '\n' ||
                           dns_name[end - 1] == '.')) {
        --end;
    }
    while (start < end && dns_name[start] == '.') {
        ++start;
    }
    if (start >= end) return 0;

    size_t label_end = start;
    while (label_end < end && dns_name[label_end] != '.') {
        ++label_end;
    }

    size_t pos = 0;
    for (size_t i = start; i < label_end && pos + 1 < out_cap; ++i) {
        out[pos++] = ts_to_lower((unsigned char)dns_name[i]);
    }
    out[pos] = '\0';
    return pos;
}

static bool is_usable_display_name(const char *name) {
    if (!name || !name[0]) return false;
    bool has_non_space = false;
    for (const unsigned char *p = (const unsigned char *)name; *p; ++p) {
        if (*p < 0x20 || *p == 0x7F) return false;
        if (*p != 0x20) has_non_space = true;
    }
    return has_non_space;
}

static bool matches_sanitized_hostname(const char *dns_label, const char *sanitized) {
    if (!dns_label || !dns_label[0] || !sanitized || !sanitized[0]) return false;
    if (strcmp(dns_label, sanitized) == 0) return true;
    size_t dlen = strlen(dns_label);
    size_t slen = strlen(sanitized);
    if (dlen <= slen + 1) return false;
    if (memcmp(dns_label, sanitized, slen) != 0) return false;
    if (dns_label[slen] != '-') return false;
    for (size_t i = slen + 1; i < dlen; ++i) {
        if (dns_label[i] < '0' || dns_label[i] > '9') return false;
    }
    return true;
}

size_t tr_tailscale_resolve_peer_name(const char *host_name, const char *dns_name,
                                      const char *ts_host_name, char *out, size_t out_cap) {
    if (!out || out_cap == 0) return 0;
    out[0] = '\0';

    char dns_label[256];
    extract_first_dns_label(dns_name, dns_label, sizeof(dns_label));

    const char *primary = is_usable_display_name(host_name) ? host_name : "";
    const char *fallback_host = is_usable_display_name(ts_host_name) ? ts_host_name : "";
    const char *candidate = primary[0] ? primary : fallback_host;

    if (!dns_label[0]) {
        const char *pick = candidate[0] ? candidate : (dns_name ? dns_name : "");
        snprintf(out, out_cap, "%s", pick);
        return strlen(out);
    }

    if (candidate[0]) {
        char san[64];
        tr_tailscale_sanitize_hostname(candidate, san, sizeof(san));
        if (matches_sanitized_hostname(dns_label, san)) {
            snprintf(out, out_cap, "%s", candidate);
            return strlen(out);
        }
        if (fallback_host[0] && strcmp(fallback_host, candidate) != 0) {
            tr_tailscale_sanitize_hostname(fallback_host, san, sizeof(san));
            if (matches_sanitized_hostname(dns_label, san)) {
                snprintf(out, out_cap, "%s", candidate);
                return strlen(out);
            }
        }
    }

    snprintf(out, out_cap, "%s", dns_label);
    return strlen(out);
}
