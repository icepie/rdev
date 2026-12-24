#include "tr_panel_state.h"
#include "tr_capture.h"
#include "tr_json.h"
#include "tr_proc.h"
#include "tr_settings.h"

#include <arpa/inet.h>
#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

int64_t tr_panel_monotonic_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000LL);
}

static void update_qr_cache(tr_panel_state_t *st) {
    if (!st->url[0]) {
        st->qr_valid = false;
        st->qr_url[0] = '\0';
        return;
    }
    if (st->qr_valid && strcmp(st->qr_url, st->url) == 0) {
        return;
    }
    size_t len = strlen(st->url);
    st->qr_valid = miniqr_encode((const uint8_t *)st->url, len, st->qr_buf);
    if (st->qr_valid) {
        snprintf(st->qr_url, sizeof(st->qr_url), "%s", st->url);
    } else {
        st->qr_url[0] = '\0';
    }
}

static bool is_short_direct_token(const char *tok) {
    static const char alphabet[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
    if (!tok || strlen(tok) != 6) return false;
    for (int i = 0; i < 6; ++i) {
        if (!strchr(alphabet, tok[i])) return false;
    }
    return true;
}

void tr_panel_update_direct_url_and_qr(tr_panel_state_t *st) {
    if (st->direct_port == 0) st->direct_port = 7444;

    if (!st->direct_enabled || !st->direct_token[0] || st->direct_addr_count == 0) {
        st->direct_url[0] = '\0';
        st->direct_qr_valid = false;
        st->direct_qr_url[0] = '\0';
        return;
    }
    if (st->direct_addr_index >= st->direct_addr_count) {
        st->direct_addr_index = 0;
    }
    const char *addr = st->direct_addrs[st->direct_addr_index];
    char qr_target[300];
    if (is_short_direct_token(st->direct_token)) {
        snprintf(st->direct_url, sizeof(st->direct_url), "http://%s:%u/t/%s",
                 addr, (unsigned)st->direct_port, st->direct_token);
        snprintf(qr_target, sizeof(qr_target), "HTTP://%s:%u/T/%s",
                 addr, (unsigned)st->direct_port, st->direct_token);
    } else {
        snprintf(st->direct_url, sizeof(st->direct_url), "http://%s:%u/?token=%s",
                 addr, (unsigned)st->direct_port, st->direct_token);
        snprintf(qr_target, sizeof(qr_target), "%s", st->direct_url);
    }

    if (st->direct_qr_valid && strcmp(st->direct_qr_url, qr_target) == 0) {
        return;
    }
    size_t len = strlen(qr_target);
    st->direct_qr_valid = miniqr_encode((const uint8_t *)qr_target, len, st->direct_qr_buf);
    if (st->direct_qr_valid) {
        snprintf(st->direct_qr_url, sizeof(st->direct_qr_url), "%s", qr_target);
    } else {
        st->direct_qr_url[0] = '\0';
    }
}

static const char *const k_systemd_service_name = "tailremote-host.service";

typedef enum {
    AUTOSTART_SD_UNAVAILABLE = 0,
    AUTOSTART_SD_DISABLED = 1,
    AUTOSTART_SD_ENABLED = 2,
} autostart_sd_state_t;

static autostart_sd_state_t autostart_sd_query(void) {
    if (!tr_proc_find_in_path("systemctl")) return AUTOSTART_SD_UNAVAILABLE;
    const char *argv[] = { "systemctl", "--user", "is-enabled", k_systemd_service_name, NULL };
    char *out = NULL;
    size_t out_len = 0;
    int rc = -1;
    if (tr_proc_capture(argv, 1500, 512, false, &out, &out_len, &rc) != 0 || !out) {
        free(out);
        return AUTOSTART_SD_UNAVAILABLE;
    }
    while (out_len > 0 &&
           (out[out_len - 1] == '\n' || out[out_len - 1] == '\r' ||
            out[out_len - 1] == ' ' || out[out_len - 1] == '\t')) {
        out[--out_len] = '\0';
    }
    autostart_sd_state_t st = AUTOSTART_SD_UNAVAILABLE;
    if (rc == 0 && (strcmp(out, "enabled") == 0 || strcmp(out, "enabled-runtime") == 0)) {
        st = AUTOSTART_SD_ENABLED;
    } else if (strcmp(out, "disabled") == 0 || strcmp(out, "static") == 0 ||
               strcmp(out, "indirect") == 0 || strcmp(out, "masked") == 0 ||
               strcmp(out, "masked-runtime") == 0) {
        st = AUTOSTART_SD_DISABLED;
    }
    free(out);
    return st;
}

static bool autostart_sd_run(const char *action, const char *unit) {
    if (!action || !action[0] || !tr_proc_find_in_path("systemctl")) return false;
    const char *argv[5];
    int argc = 0;
    argv[argc++] = "systemctl";
    argv[argc++] = "--user";
    argv[argc++] = action;
    if (unit && unit[0]) argv[argc++] = unit;
    argv[argc] = NULL;

    char *out = NULL;
    int rc = -1;
    int cap_rc = tr_proc_capture(argv, 3000, 512, true, &out, NULL, &rc);
    free(out);
    return cap_rc == 0 && rc == 0;
}

static bool autostart_desktop_path(char *out, size_t cap) {
    const char *xdg = getenv("XDG_CONFIG_HOME");
    if (xdg && xdg[0]) {
        int n = snprintf(out, cap, "%s/autostart/tailremote.desktop", xdg);
        return n > 0 && (size_t)n < cap;
    }
    const char *home = getenv("HOME");
    if (!home || !home[0]) return false;
    int n = snprintf(out, cap, "%s/.config/autostart/tailremote.desktop", home);
    return n > 0 && (size_t)n < cap;
}

static bool autostart_desktop_enabled(void) {
    char path[PATH_MAX];
    if (!autostart_desktop_path(path, sizeof(path))) return false;
    struct stat sb;
    if (stat(path, &sb) != 0 || !S_ISREG(sb.st_mode)) return false;

    FILE *fp = fopen(path, "r");
    if (!fp) return false;
    char line[256];
    bool enabled = true;
    while (fgets(line, sizeof(line), fp)) {
        if (strncmp(line, "Hidden=true", 11) == 0 ||
            strncmp(line, "X-GNOME-Autostart-enabled=false", 31) == 0) {
            enabled = false;
            break;
        }
    }
    fclose(fp);
    return enabled;
}

static void mkdir_parents(const char *dir) {
    char tmp[PATH_MAX];
    int n = snprintf(tmp, sizeof(tmp), "%s", dir);
    if (n <= 0 || (size_t)n >= sizeof(tmp)) return;
    for (char *p = tmp + 1; *p; ++p) {
        if (*p == '/') {
            *p = '\0';
            (void)mkdir(tmp, 0755);
            *p = '/';
        }
    }
    (void)mkdir(tmp, 0755);
}

bool tr_panel_autostart_is_enabled(void) {
    if (autostart_sd_query() == AUTOSTART_SD_ENABLED) return true;
    return autostart_desktop_enabled();
}

bool tr_panel_autostart_set_enabled(bool enable) {
    char path[PATH_MAX];
    bool has_desktop_path = autostart_desktop_path(path, sizeof(path));

    if (!enable) {
        bool ok = true;
        if (has_desktop_path && unlink(path) != 0 && errno != ENOENT) {
            ok = false;
        }
        if (autostart_sd_query() == AUTOSTART_SD_ENABLED) {
            if (!autostart_sd_run("disable", k_systemd_service_name)) {
                ok = false;
            }
        }
        return ok;
    }

    autostart_sd_state_t sd = autostart_sd_query();
    if (sd != AUTOSTART_SD_UNAVAILABLE) {
        (void)autostart_sd_run("daemon-reload", NULL);
        bool ok = autostart_sd_run("reenable", k_systemd_service_name);
        if (!ok) {
            ok = autostart_sd_run("enable", k_systemd_service_name);
        }
        if (ok && has_desktop_path) {
            (void)unlink(path);
        }
        return ok;
    }

    if (!has_desktop_path) return false;
    char dir[PATH_MAX];
    snprintf(dir, sizeof(dir), "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash) {
        *slash = '\0';
        mkdir_parents(dir);
    }
    const char *exec_bin = (access("/usr/bin/tailremote", X_OK) == 0)
                               ? "/usr/bin/tailremote"
                               : "tailremote";
    FILE *fp = fopen(path, "w");
    if (!fp) return false;
    fprintf(fp,
            "[Desktop Entry]\n"
            "Type=Application\n"
            "Name=TailRemote\n"
            "Exec=%s up\n"
            "X-GNOME-Autostart-enabled=true\n",
            exec_bin);
    fclose(fp);
    return true;
}

void tr_panel_sync_peer_incoming_flags(tr_panel_state_t *st) {
    if (!st) return;
    for (size_t i = 0; i < st->peer_count; ++i) {
        tr_panel_peer_t *peer = &st->peers[i];
        peer->incoming = false;
        for (size_t j = 0; j < st->incoming_ip_count; ++j) {
            const char *ip = st->incoming_ips[j];
            if (!ip[0]) continue;
            if ((peer->ipv4[0] && strcmp(peer->ipv4, ip) == 0) ||
                (peer->ipv6[0] && strcmp(peer->ipv6, ip) == 0)) {
                peer->incoming = true;
                break;
            }
        }
    }
}

/* Shared non-blocking loopback HTTP client for 127.0.0.1:<port> */
bool tr_panel_local_http_request(uint16_t port, const char *method, const char *path,
                                 const char *json_body, int timeout_ms,
                                 char *resp_buf, size_t resp_cap,
                                 const char **body_out, size_t *body_len_out,
                                 int *http_status_out) {
    if (http_status_out) *http_status_out = 0;
    if (body_out) *body_out = NULL;
    if (body_len_out) *body_len_out = 0;
    if (!resp_buf || resp_cap < 32) return false;

    int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return false;

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    int rc = connect(fd, (struct sockaddr *)&addr, sizeof(addr));
    if (rc < 0 && errno != EINPROGRESS) {
        close(fd);
        return false;
    }

    struct pollfd pfd = { .fd = fd, .events = POLLOUT };
    if (poll(&pfd, 1, 300) <= 0) {
        close(fd);
        return false;
    }
    int so_err = 0;
    socklen_t so_len = sizeof(so_err);
    if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &so_len) != 0 || so_err != 0) {
        close(fd);
        return false;
    }

    char local_key[TR_LOCAL_KEY_HEX_LEN + 1] = {0};
    char local_hdr[128] = {0};
    if (tr_settings_read_local_key(local_key, sizeof(local_key))) {
        snprintf(local_hdr, sizeof(local_hdr), "%s: %s\r\n", TR_LOCAL_KEY_HEADER, local_key);
    }

    char req[1280];
    int rlen = 0;
    if (json_body) {
        size_t blen = strlen(json_body);
        rlen = snprintf(req, sizeof(req),
                        "%s %s HTTP/1.1\r\n"
                        "Host: 127.0.0.1:%u\r\n"
                        "Origin: http://127.0.0.1:%u\r\n"
                        "%s"
                        "Content-Type: application/json\r\n"
                        "Content-Length: %zu\r\n"
                        "Connection: close\r\n\r\n%s",
                        method, path, (unsigned)port, (unsigned)port, local_hdr, blen, json_body);
    } else {
        rlen = snprintf(req, sizeof(req),
                        "%s %s HTTP/1.1\r\n"
                        "Host: 127.0.0.1:%u\r\n"
                        "%s"
                        "Connection: close\r\n\r\n",
                        method, path, (unsigned)port, local_hdr);
    }
    if (rlen <= 0 || (size_t)rlen >= sizeof(req) ||
        send(fd, req, (size_t)rlen, MSG_NOSIGNAL) != rlen) {
        close(fd);
        return false;
    }

    size_t total = 0;
    int64_t deadline = tr_panel_monotonic_ms() + timeout_ms;
    while (total + 1 < resp_cap) {
        int64_t rem = deadline - tr_panel_monotonic_ms();
        if (rem <= 0) break;
        pfd.events = POLLIN;
        if (poll(&pfd, 1, (int)rem) <= 0) break;
        ssize_t n = recv(fd, resp_buf + total, resp_cap - 1 - total, 0);
        if (n <= 0) break;
        total += (size_t)n;
    }
    close(fd);
    resp_buf[total] = '\0';

    int status = 0;
    if (strncmp(resp_buf, "HTTP/1.", 7) == 0) {
        const char *sp = strchr(resp_buf, ' ');
        if (sp) status = atoi(sp + 1);
    }
    if (http_status_out) *http_status_out = status;

    const char *body = strstr(resp_buf, "\r\n\r\n");
    if (!body) return false;
    body += 4;
    if (body_out) *body_out = body;
    if (body_len_out) *body_len_out = total - (size_t)(body - resp_buf);
    return status > 0;
}

static bool fetch_local_status_port(uint16_t port, tr_panel_state_t *st) {
    char buf[32768];
    const char *body = NULL;
    size_t blen = 0;
    int status = 0;
    if (!tr_panel_local_http_request(port, "GET", "/api/status", NULL, 350,
                                     buf, sizeof(buf), &body, &blen, &status) ||
        status != 200 || blen == 0) {
        return false;
    }

    tr_jv_t *root = tr_json_parse(body, blen);
    if (!root || !tr_jv_is_obj(root)) {
        tr_json_free(root);
        return false;
    }

    st->host_running = true;
    st->host_port = port;
    const char *name = tr_jv_str(tr_jv_get(root, "name"), NULL);
    if (name && name[0]) snprintf(st->hostname, sizeof(st->hostname), "%s", name);

    const char *url = tr_jv_str(tr_jv_get(root, "url"), NULL);
    if (url && url[0]) snprintf(st->url, sizeof(st->url), "%s", url);

    const char *nerr = tr_jv_str(tr_jv_get(root, "networkError"), NULL);
    snprintf(st->network_error, sizeof(st->network_error), "%s", nerr ? nerr : "");

    st->active_sessions = (int)tr_jv_i64(tr_jv_get(root, "connections"), 0);
    st->incoming_ip_count = 0;
    const tr_jv_t *sessions = tr_jv_get(root, "sessions");
    if (tr_jv_is_arr(sessions)) {
        size_t sn = tr_jv_len(sessions);
        for (size_t si = 0; si < sn && st->incoming_ip_count < 16; ++si) {
            const tr_jv_t *item = tr_jv_at(sessions, si);
            if (!tr_jv_is_obj(item)) continue;
            const char *cip = tr_jv_str(tr_jv_get(item, "clientIp"), NULL);
            if (!cip || !cip[0]) cip = tr_jv_str(tr_jv_get(item, "owner"), NULL);
            if (cip && cip[0]) {
                snprintf(st->incoming_ips[st->incoming_ip_count++],
                         sizeof(st->incoming_ips[0]), "%s", cip);
            }
        }
    }
    tr_panel_sync_peer_incoming_flags(st);

    const tr_jv_t *dn = tr_jv_get(root, "direct");
    if (tr_jv_is_obj(dn)) {
        st->direct_enabled = tr_jv_bool(tr_jv_get(dn, "enabled"), false);
        int64_t dp = tr_jv_i64(tr_jv_get(dn, "port"), 7444);
        if (dp > 0 && dp <= 65535) st->direct_port = (uint16_t)dp;
        const char *dtok = tr_jv_str(tr_jv_get(dn, "token"), NULL);
        if (dtok) snprintf(st->direct_token, sizeof(st->direct_token), "%s", dtok);
        const char *derr = tr_jv_str(tr_jv_get(dn, "error"), NULL);
        snprintf(st->direct_error, sizeof(st->direct_error), "%s", derr ? derr : "");
    }

    const tr_jv_t *upd = tr_jv_get(root, "update");
    const char *ver = tr_jv_str(tr_jv_get(upd, "current"), NULL);
    if (ver && ver[0]) snprintf(st->version, sizeof(st->version), "%s", ver);
    const char *ustate = tr_jv_str(tr_jv_get(upd, "state"), NULL);
    const char *ulatest = tr_jv_str(tr_jv_get(upd, "latest"), NULL);
    if (ustate && strcmp(ustate, "available") == 0 && ulatest && ulatest[0]) {
        st->update_available = true;
        snprintf(st->update_latest, sizeof(st->update_latest), "%s", ulatest);
        const char *unotes = tr_jv_str(tr_jv_get(upd, "notes"), NULL);
        snprintf(st->update_notes, sizeof(st->update_notes), "%s", unotes ? unotes : "");
        const char *urel = tr_jv_str(tr_jv_get(upd, "releaseUrl"), NULL);
        snprintf(st->update_release_url, sizeof(st->update_release_url), "%s", urel ? urel : "");
        const char *upkg = tr_jv_str(tr_jv_get(upd, "pkgUrl"), NULL);
        snprintf(st->update_pkg_url, sizeof(st->update_pkg_url), "%s", upkg ? upkg : "");
        const char *usha = tr_jv_str(tr_jv_get(upd, "sha256"), NULL);
        snprintf(st->update_sha256, sizeof(st->update_sha256), "%s", usha ? usha : "");
    } else {
        st->update_available = false;
        st->update_latest[0] = '\0';
        st->update_notes[0] = '\0';
        st->update_release_url[0] = '\0';
        st->update_pkg_url[0] = '\0';
        st->update_sha256[0] = '\0';
    }

    const tr_jv_t *disps = tr_jv_get(root, "displays");
    if (tr_jv_is_arr(disps)) {
        st->display_count = (int)tr_jv_len(disps);
    }

    tr_json_free(root);
    return true;
}

bool tr_panel_post_local_direct(uint16_t port, const char *json_body, tr_panel_state_t *st,
                                char *err_out, size_t err_cap) {
    if (err_out && err_cap > 0) err_out[0] = '\0';
    if (port == 0) return false;

    char buf[4096];
    const char *body = NULL;
    size_t blen = 0;
    int status = 0;
    if (!tr_panel_local_http_request(port, "POST", "/api/direct", json_body, 1500,
                                     buf, sizeof(buf), &body, &blen, &status)) {
        return false;
    }
    tr_jv_t *root = (body && blen > 0) ? tr_json_parse(body, blen) : NULL;
    if (status != 200) {
        if (err_out && err_cap > 0 && tr_jv_is_obj(root)) {
            const char *e = tr_jv_str(tr_jv_get(root, "error"), NULL);
            if (e && e[0]) snprintf(err_out, err_cap, "%s", e);
        }
        tr_json_free(root);
        return false;
    }
    if (!root || !tr_jv_is_obj(root)) {
        tr_json_free(root);
        return false;
    }
    st->direct_enabled = tr_jv_bool(tr_jv_get(root, "enabled"), false);
    int64_t dp = tr_jv_i64(tr_jv_get(root, "port"), TR_DIRECT_DEFAULT_PORT);
    if (dp > 0 && dp <= 65535) st->direct_port = (uint16_t)dp;
    const char *dtok = tr_jv_str(tr_jv_get(root, "token"), NULL);
    if (dtok) snprintf(st->direct_token, sizeof(st->direct_token), "%s", dtok);
    st->direct_error[0] = '\0';
    tr_json_free(root);
    return true;
}

static void populate_mock_peers(tr_panel_state_t *st) {
    st->peer_count = 3;
    memset(st->peers, 0, 3 * sizeof(tr_panel_peer_t));

    snprintf(st->peers[0].hostname, sizeof(st->peers[0].hostname), "macbook-pro");
    snprintf(st->peers[0].dns, sizeof(st->peers[0].dns), "macbook-pro.tail9a2f.ts.net");
    snprintf(st->peers[0].url, sizeof(st->peers[0].url), "https://macbook-pro.tail9a2f.ts.net:7443");
    st->peers[0].online = true;
    st->peers[0].is_relayed = false;
    st->peers[0].latency_ms = 11;

    snprintf(st->peers[1].hostname, sizeof(st->peers[1].hostname), "studio-desktop");
    snprintf(st->peers[1].dns, sizeof(st->peers[1].dns), "studio-desktop.tail9a2f.ts.net");
    snprintf(st->peers[1].url, sizeof(st->peers[1].url), "https://studio-desktop.tail9a2f.ts.net:7443");
    snprintf(st->peers[1].relay, sizeof(st->peers[1].relay), "sjc");
    st->peers[1].online = true;
    st->peers[1].is_relayed = true;
    st->peers[1].is_desktop = true;
    st->peers[1].latency_ms = 42;

    snprintf(st->peers[2].hostname, sizeof(st->peers[2].hostname), "thinkpad-x1");
    snprintf(st->peers[2].dns, sizeof(st->peers[2].dns), "thinkpad-x1.tail9a2f.ts.net");
    snprintf(st->peers[2].url, sizeof(st->peers[2].url), "https://thinkpad-x1.tail9a2f.ts.net:7443");
    st->peers[2].online = false;
    st->peers[2].can_wake = true;
    st->peers[2].latency_ms = -1;
    st->peers[2].last_seen_epoch = (int64_t)time(NULL) - 7200;
}

void tr_panel_init_state_defaults(tr_panel_state_t *st) {
    if (!st) return;
    if (!st->version[0]) {
        snprintf(st->version, sizeof(st->version), "%s", TAILREMOTE_VERSION);
    }
    if (st->direct_port == 0) {
        st->direct_port = 7444;
    }
    if (!st->hostname[0]) {
        char hbuf[128] = { 0 };
        if (gethostname(hbuf, sizeof(hbuf) - 1) == 0 && hbuf[0]) {
            snprintf(st->hostname, sizeof(st->hostname), "%s", hbuf);
        } else {
            snprintf(st->hostname, sizeof(st->hostname), "linux-host");
        }
    }
}

void tr_panel_refresh_live_state(tr_panel_state_t *st, uint16_t host_port, bool fuzz_mode) {
    if (!st->version[0]) {
        snprintf(st->version, sizeof(st->version), "%s", TAILREMOTE_VERSION);
    }
    if (st->direct_port == 0) {
        st->direct_port = 7444;
    }

    if (!fuzz_mode) {
        st->launch_at_login = tr_panel_autostart_is_enabled();
    }

    st->host_running = false;
    uint16_t p1 = host_port ? host_port : 7442;
    if (!fetch_local_status_port(p1, st) && p1 != TR_TS_DEFAULT_HTTPS_PORT) {
        (void)fetch_local_status_port(TR_TS_DEFAULT_HTTPS_PORT, st);
    }

    /* Refresh displays directly if host HTTP wasn't reachable */
    if (!st->host_running) {
        st->network_error[0] = '\0';
        tr_display_t disps[16];
        int n = tr_capture_list_displays(disps, 16);
        st->display_count = (n > 0) ? n : 0;
    }

    /* Collect local non-loopback IPv4 interfaces for Direct Network (LAN / VPN) */
    st->direct_addr_count = tr_tailscale_local_ipv4s(st->direct_addrs, 8);
    if (st->direct_addr_index >= st->direct_addr_count) {
        st->direct_addr_index = 0;
    }

    if (fuzz_mode) {
        if (st->peer_count == 0) populate_mock_peers(st);
    } else if (!st->host_running || !st->hostname[0] || !st->url[0]) {
        /* Query live Tailscale status for fallback URL/hostname */
        tr_ts_status_t ts;
        if (tr_tailscale_query(&ts, TR_TS_DEFAULT_HTTPS_PORT) == 0) {
            if (!st->hostname[0] && ts.hostname[0]) {
                snprintf(st->hostname, sizeof(st->hostname), "%s", ts.hostname);
            }
            if (!st->url[0] && ts.url[0]) {
                snprintf(st->url, sizeof(st->url), "%s", ts.url);
            }
        } else if (!st->network_error[0] && ts.error[0]) {
            snprintf(st->network_error, sizeof(st->network_error), "%s", ts.error);
        }
    }

    tr_panel_init_state_defaults(st);
    update_qr_cache(st);
    tr_panel_update_direct_url_and_qr(st);
}

void tr_panel_merge_live_state(tr_panel_state_t *dst, const tr_panel_state_t *src) {
    if (!dst || !src) return;

    if (src->hostname[0]) snprintf(dst->hostname, sizeof(dst->hostname), "%s", src->hostname);
    if (src->url[0]) snprintf(dst->url, sizeof(dst->url), "%s", src->url);
    if (src->version[0]) snprintf(dst->version, sizeof(dst->version), "%s", src->version);
    snprintf(dst->network_error, sizeof(dst->network_error), "%s", src->network_error);

    dst->host_running = src->host_running;
    dst->display_count = src->display_count;
    dst->launch_at_login = src->launch_at_login;

    if (src->host_running) {
        dst->host_port = src->host_port;
        dst->active_sessions = src->active_sessions;
        dst->direct_enabled = src->direct_enabled;
        dst->direct_port = src->direct_port;
        snprintf(dst->direct_token, sizeof(dst->direct_token), "%s", src->direct_token);
        snprintf(dst->direct_error, sizeof(dst->direct_error), "%s", src->direct_error);

        dst->incoming_ip_count = src->incoming_ip_count;
        memcpy(dst->incoming_ips, src->incoming_ips, sizeof(dst->incoming_ips));

        dst->update_available = src->update_available;
        if (!src->update_available) dst->update_sheet_open = false;
        snprintf(dst->update_latest, sizeof(dst->update_latest), "%s", src->update_latest);
        snprintf(dst->update_notes, sizeof(dst->update_notes), "%s", src->update_notes);
        snprintf(dst->update_release_url, sizeof(dst->update_release_url), "%s", src->update_release_url);
        snprintf(dst->update_pkg_url, sizeof(dst->update_pkg_url), "%s", src->update_pkg_url);
        snprintf(dst->update_sha256, sizeof(dst->update_sha256), "%s", src->update_sha256);
    }

    dst->direct_addr_count = src->direct_addr_count;
    memcpy(dst->direct_addrs, src->direct_addrs, sizeof(dst->direct_addrs));
    if (dst->direct_addr_index >= dst->direct_addr_count) {
        dst->direct_addr_index = 0;
    }

    if (dst->peer_count == 0 && src->peer_count > 0) {
        size_t n = src->peer_count <= TR_TS_MAX_PEERS ? src->peer_count : TR_TS_MAX_PEERS;
        memcpy(dst->peers, src->peers, n * sizeof(dst->peers[0]));
        dst->peer_count = n;
    }

    tr_panel_init_state_defaults(dst);
    tr_panel_sync_peer_incoming_flags(dst);
    update_qr_cache(dst);
    tr_panel_update_direct_url_and_qr(dst);
}

void tr_panel_populate_preview_state(tr_panel_state_t *st) {
    memset(st, 0, sizeof(*st));
    snprintf(st->hostname, sizeof(st->hostname), "omarchy-workstation");
    snprintf(st->url, sizeof(st->url), "https://omarchy-workstation.tail9a2f.ts.net:7443");
    snprintf(st->version, sizeof(st->version), "%s", TAILREMOTE_VERSION);
    st->host_running = true;
    st->active_sessions = 0;
    st->display_count = 1;
    st->launch_at_login = true;

    const char *preview_upd = getenv("TAILREMOTE_PREVIEW_UPDATE");
    if (preview_upd && preview_upd[0]) {
        st->update_available = true;
        snprintf(st->update_latest, sizeof(st->update_latest), "%s", preview_upd);
        snprintf(st->update_notes, sizeof(st->update_notes),
                 "Native Wayland fractional scaling, PipeWire portal capture, and panel visual polish.");
        snprintf(st->update_release_url, sizeof(st->update_release_url),
                 "https://github.com/LewisOrton/tailremote/releases/tag/v%s", preview_upd);
    }

    st->share_tab = TR_TAB_TAILSCALE;
    st->direct_enabled = false;
    st->direct_port = 7444;
    snprintf(st->direct_token, sizeof(st->direct_token), "a8f3c92e1b4d7065");
    snprintf(st->direct_addrs[0], sizeof(st->direct_addrs[0]), "192.168.1.42");
    st->direct_addr_count = 1;
    st->direct_addr_index = 0;

    st->peer_count = 3;

    /* Peer 0: Online direct low-latency */
    snprintf(st->peers[0].hostname, sizeof(st->peers[0].hostname), "macbook-pro");
    snprintf(st->peers[0].dns, sizeof(st->peers[0].dns), "macbook-pro.tail9a2f.ts.net");
    snprintf(st->peers[0].url, sizeof(st->peers[0].url), "https://macbook-pro.tail9a2f.ts.net:7443");
    st->peers[0].online = true;
    st->peers[0].is_relayed = false;
    st->peers[0].latency_ms = 11;

    /* Peer 1: Online DERP relayed */
    snprintf(st->peers[1].hostname, sizeof(st->peers[1].hostname), "studio-desktop");
    snprintf(st->peers[1].dns, sizeof(st->peers[1].dns), "studio-desktop.tail9a2f.ts.net");
    snprintf(st->peers[1].url, sizeof(st->peers[1].url), "https://studio-desktop.tail9a2f.ts.net:7443");
    snprintf(st->peers[1].relay, sizeof(st->peers[1].relay), "sjc");
    st->peers[1].online = true;
    st->peers[1].is_relayed = true;
    st->peers[1].is_desktop = true;
    st->peers[1].latency_ms = 42;

    /* Peer 2: Offline wakeable */
    snprintf(st->peers[2].hostname, sizeof(st->peers[2].hostname), "thinkpad-x1");
    snprintf(st->peers[2].dns, sizeof(st->peers[2].dns), "thinkpad-x1.tail9a2f.ts.net");
    snprintf(st->peers[2].url, sizeof(st->peers[2].url), "https://thinkpad-x1.tail9a2f.ts.net:7443");
    st->peers[2].online = false;
    st->peers[2].can_wake = true;
    st->peers[2].latency_ms = -1;
    st->peers[2].last_seen_epoch = (int64_t)time(NULL) - 7200;

    update_qr_cache(st);
    tr_panel_update_direct_url_and_qr(st);
}

void tr_panel_apply_preview_update_sheet(tr_panel_state_t *st, bool force_open) {
    if (!st) return;
    const char *env = getenv("TAILREMOTE_PREVIEW_UPDATE_SHEET");
    if (!force_open && (!env || !env[0] || env[0] == '0')) return;
    if (!st->update_available) {
        st->update_available = true;
        snprintf(st->update_latest, sizeof(st->update_latest), "2.4.0");
        snprintf(st->update_notes, sizeof(st->update_notes),
                 "Native Wayland fractional scaling, PipeWire portal capture, and panel visual polish.");
    }
    st->update_sheet_open = true;
}
