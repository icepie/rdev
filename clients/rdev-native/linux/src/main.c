#include "tr_capture.h"
#include "tr_encoder.h"
#include "host/tr_host.h"
#include "tr_json.h"
#include "tr_omarchy.h"
#include "panel/tr_panel.h"
#include "tr_rdev.h"
#include "tr_settings.h"
#include "tr_tailscale.h"
#include "util/tr_diag.h"
#include "util/tr_hypr.h"
#ifdef TAILREMOTE_HAS_X11
#include "x11/tr_x11.h"
#endif

#include <arpa/inet.h>
#include <dlfcn.h>
#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#ifndef TAILREMOTE_VERSION
#define TAILREMOTE_VERSION "dev"
#endif

static volatile sig_atomic_t g_stop = 0;

static void on_signal(int sig) {
    (void)sig;
    g_stop = 1;
}

static bool dir_has_index(const char *dir) {
    if (!dir || !dir[0]) return false;
    char p[PATH_MAX];
    int n = snprintf(p, sizeof(p), "%s/index.html", dir);
    if (n <= 0 || (size_t)n >= sizeof(p)) return false;
    struct stat st;
    return stat(p, &st) == 0 && S_ISREG(st.st_mode);
}

static void resolve_default_web_dir(char *out, size_t cap) {
    const char *candidates[] = {
        "web",
        "../web",
        "/usr/share/nx/web",
        "/usr/local/share/nx/web",
    };
    for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); ++i) {
        if (dir_has_index(candidates[i])) {
            snprintf(out, cap, "%s", candidates[i]);
            return;
        }
    }
    snprintf(out, cap, "web");
}

static void print_help(void) {
    printf(
        "NX %s (Linux native host)\n\n"
        "Usage:\n"
        "  rdev-client-nx                  Open the native Wayland Hub UI (or 'up' when headless)\n"
        "  rdev-client-nx panel [options]  Open the native Wayland / Omarchy Hub UI\n"
        "  rdev-client-nx up [options]     Start the NX host server\n"
        "  rdev-client-nx rdev [options]   Start host and connect it to an RDev server\n"
        "  rdev-client-nx status           Show Tailscale, display, encoder, and Omarchy status\n"
        "  rdev-client-nx --version, -v    Print version\n"
        "  rdev-client-nx --help, -h       Show this help\n\n"
        "Options for 'panel':\n"
        "  --port <N>                  Local host HTTP port to query (default: 7442)\n"
        "  --theme <colors.toml>       Override Omarchy theme palette file\n"
        "  --render-preview <out.png>  Render headless 2x HiDPI PNG screenshot and exit\n"
        "  --scale <1..4>              Scale factor for --render-preview (default: 2)\n\n"
        "Options for 'up':\n"
        "  --port <N>                  Local HTTP listen port (default: 7442)\n"
        "  --https-port <N>            Tailscale Serve HTTPS port (default: 7443)\n"
        "  --web-dir <DIR>             Path to web/ static assets\n"
        "  --headless                  Create a headless Hyprland output if no display exists\n"
        "  --direct                    Direct Network mode (0.0.0.0 + session token auth)\n"
        "  --token <TOKEN>             Custom token for --direct mode\n"
        "  --no-serve                  Do not run 'tailscale serve --bg'\n"
        "  --allow-local               Allow WebRTC offers from 127.0.0.1 (testing)\n"
        "  --rdev-server <URL>         RDev ws:// or wss:// server URL\n"
        "  --rdev-id <ID>              RDev device ID (default: persistent RDev ID)\n"
        "  --rdev-password <PWD>       RDev device/SSH password\n"
        "  --rdev-display-name <NAME>  RDev dashboard display name\n"
        "For 'rdev-client-nx rdev', --server/-s, --id/-i, --password/-p and\n"
        "--display-name are accepted as aliases for the --rdev-* options.\n",
        TAILREMOTE_VERSION);
}

static void print_rdev_help(void) {
    printf(
        "Usage: rdev-client-nx [options]\n\n"
        "Connect the NX native host to an RDev server.\n\n"
        "Options:\n"
        "  --server, -s URL           RDev server URL(s), comma-separated\n"
        "  --id, -i ID                Device ID (default: persistent RDev ID)\n"
        "  --display-name NAME        Dashboard display name\n"
        "  --password, -p PASSWORD    Device/SSH password\n"
        "  --shell, -S SHELL          Accepted for rdev-client compatibility\n"
        "  --no-gui                   Accepted for compatibility (this binary is CLI-first)\n"
        "  --gui                      Accepted for compatibility\n"
        "  --no-auto-update           Disable auto-update intent\n"
        "  --auto-update BOOL         Enable/disable auto-update (true/false)\n"
        "  --update-interval DURATION Update polling interval (default: 1m)\n"
        "  --reconnect-min DURATION   Minimum reconnect delay (default: 1s)\n"
        "  --reconnect-max DURATION   Maximum reconnect delay (default: 30s)\n"
        "  --reconnect-delay DURATION Alias for --reconnect-min\n"
        "  --version, -v              Print version and exit\n"
        "  --help, -h                 Show this help\n\n"
        "Host options:\n"
        "  --port PORT                Local HTTP port (default: 7442)\n"
        "  --web-dir DIR              Path to web viewer assets\n"
        "  --headless                 Request a headless display output\n"
        "  --no-serve                 Do not run tailscale serve\n"
        "  --allow-local              Allow local WebRTC offers\n\n"
        "Environment:\n"
        "  RDEV_SERVER, RDEV_ID, RDEV_DISPLAY_NAME, RDEV_PASSWORD, RDEV_SHELL\n"
        "  RDEV_AUTO_UPDATE, RDEV_NO_AUTO_UPDATE, RDEV_UPDATE_INTERVAL\n"
        "  RDEV_RECONNECT_MIN, RDEV_RECONNECT_MAX, RDEV_RECONNECT_DELAY\n"
        "  RDEV_IDENTITY_DIR, RDEV_NX_QUIC_HOST, RDEV_NX_QUIC_PORT (default 4433, 0 disables QUIC)\n\n"
        "Examples:\n"
        "  rdev-client-nx -s wss://rdev.example.com -i my-device -p secret\n"
        "  rdev-client-nx --server wss://rdev.example.com --reconnect-min 2s\n");
}

typedef enum {
    STATUS_Q_OK = 0,
    STATUS_Q_NOT_RUNNING = 1,
    STATUS_Q_TIMEOUT = 2,
    STATUS_Q_BAD_RESPONSE = 3,
} status_query_err_t;

static tr_jv_t *query_local_status(uint16_t port, status_query_err_t *err_out) {
    if (err_out) *err_out = STATUS_Q_BAD_RESPONSE;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return NULL;

    struct timeval tv_conn = { .tv_sec = 0, .tv_usec = 500000 };
    struct timeval tv_recv = { .tv_sec = 3, .tv_usec = 0 };
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv_conn, sizeof(tv_conn));
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv_recv, sizeof(tv_recv));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        int e = errno;
        close(fd);
        if (err_out) {
            *err_out = (e == ECONNREFUSED || e == ENOENT) ? STATUS_Q_NOT_RUNNING : STATUS_Q_TIMEOUT;
        }
        return NULL;
    }

    char local_key[TR_LOCAL_KEY_HEX_LEN + 1] = {0};
    bool has_key = tr_settings_read_local_key(local_key, sizeof(local_key));
    char req[256];
    int rlen = 0;
    if (has_key) {
        rlen = snprintf(req, sizeof(req),
                        "GET /api/status HTTP/1.0\r\nHost: 127.0.0.1:%u\r\n"
                        "%s: %s\r\nConnection: close\r\n\r\n",
                        (unsigned)port, TR_LOCAL_KEY_HEADER, local_key);
    } else {
        rlen = snprintf(req, sizeof(req),
                        "GET /api/status HTTP/1.0\r\nHost: 127.0.0.1:%u\r\nConnection: close\r\n\r\n",
                        (unsigned)port);
    }
    if (rlen <= 0 || (size_t)rlen >= sizeof(req) || send(fd, req, (size_t)rlen, 0) != rlen) {
        int e = errno;
        close(fd);
        if (err_out) {
            *err_out = (e == EAGAIN || e == EWOULDBLOCK || e == ETIMEDOUT) ? STATUS_Q_TIMEOUT : STATUS_Q_BAD_RESPONSE;
        }
        return NULL;
    }

    const size_t cap = 65536;
    char *buf = (char *)malloc(cap);
    if (!buf) {
        close(fd);
        return NULL;
    }

    size_t total = 0;
    bool timed_out = false;
    while (total + 1 < cap) {
        ssize_t n = recv(fd, buf + total, cap - 1 - total, 0);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == ETIMEDOUT) timed_out = true;
            break;
        }
        if (n == 0) break;
        total += (size_t)n;
    }
    close(fd);
    buf[total] = '\0';

    if (timed_out) {
        free(buf);
        if (err_out) *err_out = STATUS_Q_TIMEOUT;
        return NULL;
    }

    if (strncmp(buf, "HTTP/1.", 7) != 0) {
        free(buf);
        return NULL;
    }
    const char *sp = strchr(buf, ' ');
    if (!sp || atoi(sp + 1) != 200) {
        free(buf);
        return NULL;
    }

    const char *body = strstr(buf, "\r\n\r\n");
    if (!body) {
        free(buf);
        return NULL;
    }
    body += 4;

    tr_jv_t *root = tr_json_parse(body, strlen(body));
    free(buf);
    if (root && tr_jv_is_obj(root)) {
        if (err_out) *err_out = STATUS_Q_OK;
        return root;
    }
    tr_json_free(root);
    return NULL;
}

static bool has_executable_in_path(const char *name) {
    const char *path = getenv("PATH");
    if (!path || !path[0]) return false;
    const char *p = path;
    while (*p) {
        const char *colon = strchr(p, ':');
        size_t dir_len = colon ? (size_t)(colon - p) : strlen(p);
        if (dir_len > 0 && dir_len + 1 + strlen(name) + 1 < PATH_MAX) {
            char full[PATH_MAX];
            memcpy(full, p, dir_len);
            full[dir_len] = '/';
            strcpy(full + dir_len + 1, name);
            if (access(full, X_OK) == 0) return true;
        }
        if (!colon) break;
        p = colon + 1;
    }
    return false;
}

static const char *probe_pipewire_state(void) {
#ifndef TAILREMOTE_HAS_PIPEWIRE
    return "disabled";
#else
    const char *remote = getenv("PIPEWIRE_REMOTE");
    if (!remote || !remote[0]) remote = "pipewire-0";
    const char *dirs[2] = { getenv("PIPEWIRE_RUNTIME_DIR"), getenv("XDG_RUNTIME_DIR") };
    for (int i = 0; i < 2; ++i) {
        if (!dirs[i] || !dirs[i][0]) continue;
        char sock[PATH_MAX];
        int n = snprintf(sock, sizeof(sock), "%s/%s", dirs[i], remote);
        if (n > 0 && (size_t)n < sizeof(sock) && access(sock, F_OK) == 0) {
            return "ok";
        }
    }
    return "no-socket";
#endif
}

static bool probe_gbm_available(void) {
    bool has_rw_node = false;
    for (int idx = 128; idx <= 135; ++idx) {
        char dev[32];
        snprintf(dev, sizeof(dev), "/dev/dri/renderD%d", idx);
        if (access(dev, R_OK | W_OK) == 0) {
            has_rw_node = true;
            break;
        }
    }
    if (!has_rw_node) return false;
    void *gbm = dlopen("libgbm.so.1", RTLD_LAZY | RTLD_LOCAL);
    if (!gbm) return false;
    dlclose(gbm);
    return true;
}

static void print_local_diagnostics(void) {
    char sys_line[256];
    tr_diag_format_system_line(sys_line, sizeof(sys_line));
    printf("System:     %s\n", sys_line);

    const char *sess_type = getenv("XDG_SESSION_TYPE");
    const char *desktop = getenv("XDG_CURRENT_DESKTOP");
    const char *wl_dpy = getenv("WAYLAND_DISPLAY");
    const char *hypr_sig = getenv("HYPRLAND_INSTANCE_SIGNATURE");
    printf("Env:        %s/%s, WAYLAND_DISPLAY=%s, hyprland=%s\n",
           (sess_type && sess_type[0]) ? sess_type : "unset",
           (desktop && desktop[0]) ? desktop : "unset",
           (wl_dpy && wl_dpy[0]) ? wl_dpy : "unset",
           (hypr_sig && hypr_sig[0]) ? "yes" : "no");

    char render_nodes[192];
    tr_diag_format_render_nodes(render_nodes, sizeof(render_nodes));

    tr_encoder_probe_t enc;
    tr_encoder_probe(&enc);
    const char *codecs = "none";
    if (enc.hevc && enc.h264) codecs = "H265,H264";
    else if (enc.hevc) codecs = "H265";
    else if (enc.h264) codecs = "H264";

    const char *gbm_state = probe_gbm_available() ? "yes" : "no";
    if (enc.vendor[0]) {
        printf("GPU/Enc:    %s, encoder=%s (%s), codecs=%s, gbm=%s\n",
               render_nodes, enc.backend, enc.vendor, codecs, gbm_state);
    } else {
        printf("GPU/Enc:    %s, encoder=%s, codecs=%s, gbm=%s\n",
               render_nodes, enc.backend, codecs, gbm_state);
    }

    const char *pw_state = probe_pipewire_state();
    bool has_wl_clip = has_executable_in_path("wl-copy") && has_executable_in_path("wl-paste");
    const char *portal_state = tr_diag_probe_portal();
    printf("Subsystems: pipewire=%s, portal=%s, wl-clipboard=%s\n",
           pw_state, portal_state, has_wl_clip ? "ok" : "missing");
    printf("Logs:       journalctl --user -u rdev-client-nx in the current terminal -n 50 --no-pager\n");
}

static void append_meta(char *buf, size_t cap, size_t *len, const char *part) {
    if (!part || !part[0] || *len + 1 >= cap) return;
    int n = snprintf(buf + *len, cap - *len, "%s%s", *len > 0 ? ", " : "", part);
    if (n > 0) {
        size_t added = (size_t)n;
        *len = (*len + added < cap) ? (*len + added) : (cap - 1);
    }
}

static const char *detect_platform_tag(const tr_jv_t *status_root) {
#ifdef TAILREMOTE_HAS_X11
    if (status_root) {
        const char *backend = tr_jv_str(tr_jv_get(status_root, "desktopBackend"), "");
        if (strcmp(backend, "x11") == 0) return "linux/x11";
    } else if (tr_x11_active()) {
        return "linux/x11";
    }
#endif
    if (status_root != NULL) {
        if (tr_jv_is_obj(tr_jv_get(status_root, "omarchy"))) {
            return "linux/omarchy";
        }
    } else {
        tr_omarchy_theme_t omarchy;
        if (tr_omarchy_read_theme(&omarchy) && omarchy.detected) {
            return "linux/omarchy";
        }
    }
    if (tr_hypr_detect()) {
        return "linux/hyprland";
    }
    return "linux/wayland";
}

static int cmd_status(int argc, char **argv) {
    uint16_t port = 7442;
    for (int i = 0; i < argc; ++i) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            int v = atoi(argv[++i]);
            if (v > 0 && v <= 65535) port = (uint16_t)v;
        }
    }

    status_query_err_t qerr = STATUS_Q_OK;
    tr_jv_t *root = query_local_status(port, &qerr);

    printf("NX %s (%s)\n", TAILREMOTE_VERSION, detect_platform_tag(root));

    if (!root) {
        if (qerr == STATUS_Q_NOT_RUNNING) {
            printf("Status:     Not running (start with: systemctl --user start rdev-client-nx in the current terminal)\n");
        } else if (qerr == STATUS_Q_TIMEOUT) {
            printf("Status:     Unresponsive (timed out querying 127.0.0.1:%u/api/status)\n", (unsigned)port);
        } else {
            printf("Status:     Error (invalid response from 127.0.0.1:%u/api/status)\n", (unsigned)port);
        }
        print_local_diagnostics();
        return 1;
    }

    printf("Status:     Running\n");

    const char *url = tr_jv_str(tr_jv_get(root, "url"), "");
    printf("URL:        %s\n", url[0] ? url : "(unavailable)");

    const tr_jv_t *direct = tr_jv_get(root, "direct");
    bool direct_enabled = tr_jv_bool(tr_jv_get(direct, "enabled"), false);
    int64_t direct_port = tr_jv_i64(tr_jv_get(direct, "port"), 7444);
    if (direct_enabled) {
        printf("Direct:     enabled (port %lld)\n", (long long)direct_port);
    } else {
        printf("Direct:     disabled\n");
    }

    const tr_jv_t *displays = tr_jv_get(root, "displays");
    size_t disp_count = tr_jv_is_arr(displays) ? tr_jv_len(displays) : 0;
    if (disp_count > 0) {
        printf("Displays:   %zu\n", disp_count);
        for (size_t i = 0; i < disp_count; ++i) {
            const tr_jv_t *d = tr_jv_at(displays, i);
            const char *name = tr_jv_str(tr_jv_get(d, "name"), "");
            if (!name[0]) name = tr_jv_str(tr_jv_get(d, "id"), "Display");
            int64_t w = tr_jv_i64(tr_jv_get(d, "width"), 0);
            int64_t h = tr_jv_i64(tr_jv_get(d, "height"), 0);
            int64_t pw = tr_jv_i64(tr_jv_get(d, "pixelWidth"), 0);
            int64_t ph = tr_jv_i64(tr_jv_get(d, "pixelHeight"), 0);
            int64_t hz = tr_jv_i64(tr_jv_get(d, "refreshRate"), 0);

            char meta[256];
            meta[0] = '\0';
            size_t mlen = 0;
            char tmp[64];
            if (w > 0 && h > 0) {
                snprintf(tmp, sizeof(tmp), "%lldx%lld", (long long)w, (long long)h);
                append_meta(meta, sizeof(meta), &mlen, tmp);
            }
            if (pw > 0 && ph > 0 && (pw != w || ph != h)) {
                snprintf(tmp, sizeof(tmp), "%lldx%lld px", (long long)pw, (long long)ph);
                append_meta(meta, sizeof(meta), &mlen, tmp);
            }
            if (hz > 0) {
                snprintf(tmp, sizeof(tmp), "%lldHz", (long long)hz);
                append_meta(meta, sizeof(meta), &mlen, tmp);
            }
            if (tr_jv_bool(tr_jv_get(d, "primary"), false)) append_meta(meta, sizeof(meta), &mlen, "primary");
            if (tr_jv_bool(tr_jv_get(d, "isVirtual"), false)) append_meta(meta, sizeof(meta), &mlen, "virtual");
            if (mlen > 0) {
                printf("  - %s (%s)\n", name, meta);
            } else {
                printf("  - %s\n", name);
            }
        }
    } else {
        printf("Displays:   none\n");
    }

    const tr_jv_t *sessions = tr_jv_get(root, "sessions");
    size_t sess_count = tr_jv_is_arr(sessions) ? tr_jv_len(sessions) : 0;
    int64_t conns = tr_jv_i64(tr_jv_get(root, "connections"), 0);
    bool any_relayed = false;
    char relay_regions[128];
    relay_regions[0] = '\0';
    size_t rlen = 0;

    if (sess_count > 0) {
        printf("Sessions:\n");
        for (size_t i = 0; i < sess_count; ++i) {
            const tr_jv_t *s = tr_jv_at(sessions, i);
            int64_t w = tr_jv_i64(tr_jv_get(s, "width"), 0);
            int64_t h = tr_jv_i64(tr_jv_get(s, "height"), 0);
            int64_t fps = tr_jv_i64(tr_jv_get(s, "fps"), 0);
            const char *enc = tr_jv_str(tr_jv_get(s, "encoder"), "");
            const char *cap = tr_jv_str(tr_jv_get(s, "capture"), "");
            const char *npath = tr_jv_str(tr_jv_get(s, "networkPath"), "");
            bool is_direct = tr_jv_bool(tr_jv_get(s, "direct"), false);
            const char *cstate = tr_jv_str(tr_jv_get(s, "connectionState"), "");
            const char *istate = tr_jv_str(tr_jv_get(s, "iceState"), "");
            const tr_jv_t *frames_v = tr_jv_get(s, "framesEncoded");

            if (strncmp(npath, "relay:", 6) == 0) {
                any_relayed = true;
                const char *reg = npath + 6;
                if (reg[0] && !strstr(relay_regions, reg)) {
                    append_meta(relay_regions, sizeof(relay_regions), &rlen, reg);
                }
            }

            char meta[384];
            meta[0] = '\0';
            size_t mlen = 0;
            char tmp[64];
            if (w > 0 && h > 0) {
                snprintf(tmp, sizeof(tmp), "%lldx%lld", (long long)w, (long long)h);
                append_meta(meta, sizeof(meta), &mlen, tmp);
            }
            if (fps > 0) {
                snprintf(tmp, sizeof(tmp), "%lldfps", (long long)fps);
                append_meta(meta, sizeof(meta), &mlen, tmp);
            }
            if (enc[0]) append_meta(meta, sizeof(meta), &mlen, enc);
            if (cap[0]) append_meta(meta, sizeof(meta), &mlen, cap);
            if (npath[0]) append_meta(meta, sizeof(meta), &mlen, npath);
            else if (is_direct) append_meta(meta, sizeof(meta), &mlen, "direct");
            if (cstate[0]) append_meta(meta, sizeof(meta), &mlen, cstate);
            if (istate[0] && strcmp(istate, "connected") != 0) {
                snprintf(tmp, sizeof(tmp), "ice=%s", istate);
                append_meta(meta, sizeof(meta), &mlen, tmp);
            }
            if (tr_jv_is_num(frames_v)) {
                snprintf(tmp, sizeof(tmp), "frames=%lld", (long long)tr_jv_i64(frames_v, 0));
                append_meta(meta, sizeof(meta), &mlen, tmp);
            }
            if (mlen > 0) {
                printf("  - %s\n", meta);
            } else {
                const char *sid = tr_jv_str(tr_jv_get(s, "id"), "active");
                printf("  - %s\n", sid[0] ? sid : "active");
            }
        }
    } else if (conns > 0) {
        printf("Sessions:   %lld\n", (long long)conns);
    } else {
        printf("Sessions:   none\n");
    }

    const char *last_err = tr_jv_str(tr_jv_get(root, "lastSessionError"), "");
    if (last_err[0]) {
        printf("LastError:  %s\n", last_err);
    }
    const char *net_err = tr_jv_str(tr_jv_get(root, "networkError"), "");
    if (net_err[0]) {
        printf("NetworkError: %s\n", net_err);
    }

    print_local_diagnostics();

    if (any_relayed) {
        printf("\nHints:\n");
        if (relay_regions[0]) {
            printf("  - Active session is relayed via DERP (%s). Run `tailscale netcheck` and check proxy bypass (Tailscale app, 100.64.0.0/10, fd7a:115c:a1e0::/48), IPv6, or router UPnP/NAT-PMP.\n",
                   relay_regions);
        } else {
            printf("  - Active session is relayed via DERP. Run `tailscale netcheck` and check proxy bypass (Tailscale app, 100.64.0.0/10, fd7a:115c:a1e0::/48), IPv6, or router UPnP/NAT-PMP.\n");
        }
    }

    tr_json_free(root);
    return 0;
}

static bool parse_bool_default(const char *value, bool fallback) {
    if (!value) return fallback;
    while (*value == ' ' || *value == '\t') value++;
    if (strcasecmp(value, "1") == 0 || strcasecmp(value, "true") == 0 ||
        strcasecmp(value, "yes") == 0 || strcasecmp(value, "y") == 0 ||
        strcasecmp(value, "on") == 0 || strcasecmp(value, "enable") == 0 ||
        strcasecmp(value, "enabled") == 0) {
        return true;
    }
    if (strcasecmp(value, "0") == 0 || strcasecmp(value, "false") == 0 ||
        strcasecmp(value, "no") == 0 || strcasecmp(value, "n") == 0 ||
        strcasecmp(value, "off") == 0 || strcasecmp(value, "disable") == 0 ||
        strcasecmp(value, "disabled") == 0) {
        return false;
    }
    return fallback;
}

static bool parse_duration_ms(const char *value, int64_t *out_ms) {
    if (!value || !value[0] || !out_ms) return false;
    const char *p = value;
    int64_t total = 0;
    while (*p) {
        while (*p == ' ') p++;
        if (!*p) break;
        errno = 0;
        char *end = NULL;
        long long n = strtoll(p, &end, 10);
        if (end == p || errno != 0 || n < 0) return false;
        p = end;
        int64_t unit = 0;
        if (strncmp(p, "ms", 2) == 0) {
            unit = 1;
            p += 2;
        } else if (*p == 's') {
            unit = 1000;
            p++;
        } else if (*p == 'm') {
            unit = 60000;
            p++;
        } else if (*p == 'h') {
            unit = 3600000;
            p++;
        } else {
            return false;
        }
        if (n > (LLONG_MAX - total) / unit) return false;
        total += (int64_t)n * unit;
    }
    if (total <= 0) return false;
    *out_ms = total;
    return true;
}

static int cmd_up(int argc, char **argv, bool rdev_command) {
    tr_host_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.port = 7442;
    cfg.https_port = TR_TS_DEFAULT_HTTPS_PORT;
    bool port_explicit = false;
    const char *rdev_server = NULL;
    const char *rdev_id = NULL;
    const char *rdev_password = NULL;
    const char *rdev_display_name = NULL;
    const char *rdev_shell = NULL;
    int64_t reconnect_min_ms = 1000;
    int64_t reconnect_max_ms = 30000;
    bool reconnect_min_set = false;
    bool reconnect_max_set = false;
    bool auto_update = true;
    int64_t update_interval_ms = 60000;
    bool gui_requested = false;
    bool no_gui_requested = false;

    char default_web[PATH_MAX];
    resolve_default_web_dir(default_web, sizeof(default_web));
    cfg.web_dir = default_web;

    for (int i = 0; i < argc; ++i) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            int p = atoi(argv[++i]);
            if (p <= 0 || p > 65535) {
                fprintf(stderr, "Invalid --port value\n");
                return 1;
            }
            cfg.port = (uint16_t)p;
            port_explicit = true;
        } else if (strcmp(argv[i], "--https-port") == 0 && i + 1 < argc) {
            int p = atoi(argv[++i]);
            if (p <= 0 || p > 65535) {
                fprintf(stderr, "Invalid --https-port value\n");
                return 1;
            }
            cfg.https_port = (uint16_t)p;
        } else if (strcmp(argv[i], "--web-dir") == 0 && i + 1 < argc) {
            cfg.web_dir = argv[++i];
        } else if (strcmp(argv[i], "--headless") == 0) {
            cfg.headless = true;
        } else if (strcmp(argv[i], "--direct") == 0) {
            cfg.direct_mode = true;
        } else if (strcmp(argv[i], "--token") == 0 && i + 1 < argc) {
            cfg.direct_token = argv[++i];
        } else if (strcmp(argv[i], "--no-serve") == 0) {
            cfg.no_serve = true;
        } else if (strcmp(argv[i], "--allow-local") == 0) {
            cfg.allow_local_offer = true;
        } else if ((strcmp(argv[i], "--rdev-server") == 0 || strcmp(argv[i], "--server") == 0 ||
                    strcmp(argv[i], "-s") == 0) &&
                   i + 1 < argc) {
            rdev_server = argv[++i];
        } else if ((strcmp(argv[i], "--rdev-id") == 0 || strcmp(argv[i], "--id") == 0 ||
                    strcmp(argv[i], "-i") == 0) &&
                   i + 1 < argc) {
            rdev_id = argv[++i];
        } else if ((strcmp(argv[i], "--rdev-password") == 0 || strcmp(argv[i], "--password") == 0 ||
                    strcmp(argv[i], "-p") == 0) &&
                   i + 1 < argc) {
            rdev_password = argv[++i];
        } else if ((strcmp(argv[i], "--rdev-display-name") == 0 || strcmp(argv[i], "--display-name") == 0) &&
                   i + 1 < argc) {
            rdev_display_name = argv[++i];
        } else if ((strcmp(argv[i], "--shell") == 0 || strcmp(argv[i], "-S") == 0) && i + 1 < argc) {
            rdev_shell = argv[++i];
        } else if (strcmp(argv[i], "--no-gui") == 0) {
            no_gui_requested = true;
        } else if (strcmp(argv[i], "--gui") == 0) {
            gui_requested = true;
        } else if (strcmp(argv[i], "--no-auto-update") == 0) {
            auto_update = false;
        } else if (strcmp(argv[i], "--no-desktop") == 0 || strcmp(argv[i], "--no-airhand") == 0 ||
                   strcmp(argv[i], "--no-gpu-desktop-tunnel") == 0 || strcmp(argv[i], "--gpu-desktop-wayland") == 0 ||
                   strcmp(argv[i], "--gpu-desktop-kms") == 0 || strcmp(argv[i], "--gpu-desktop-nvfbc") == 0) {
            /* Accepted for CLI compatibility when switching from Rust clients. */
        } else if ((strcmp(argv[i], "--ssh-port") == 0 || strcmp(argv[i], "--instance-id") == 0 ||
                    strcmp(argv[i], "--gpu-desktop-local") == 0 ||
                    strcmp(argv[i], "--airhand-local") == 0 || strcmp(argv[i], "--airhand-quic-port") == 0 ||
                    strcmp(argv[i], "--gpu-desktop-kms-device") == 0 || strcmp(argv[i], "--gpu-desktop-vaapi") == 0 ||
                    strcmp(argv[i], "--gpu-desktop-nvenc") == 0 || strcmp(argv[i], "--gpu-desktop-vulkan-video") == 0) &&
                   i + 1 < argc) {
            ++i;
        } else if (strncmp(argv[i], "--ssh-port=", 11) == 0) {
            /* Ignore Go compatibility flag. */
        } else if (strncmp(argv[i], "--server=", 9) == 0) {
            rdev_server = argv[i] + 9;
        } else if (strncmp(argv[i], "--id=", 5) == 0) {
            rdev_id = argv[i] + 5;
        } else if (strncmp(argv[i], "--password=", 11) == 0) {
            rdev_password = argv[i] + 11;
        } else if (strncmp(argv[i], "--display-name=", 15) == 0) {
            rdev_display_name = argv[i] + 15;
        } else if (strncmp(argv[i], "--shell=", 8) == 0) {
            rdev_shell = argv[i] + 8;
        } else if (strncmp(argv[i], "--gpu-desktop-", 14) == 0 || strncmp(argv[i], "--airhand-", 10) == 0) {
            /* Ignore inline Rust desktop/airhand options when switching flavors. */
        } else if (strcmp(argv[i], "--auto-update") == 0 && i + 1 < argc) {
            auto_update = parse_bool_default(argv[++i], true);
        } else if (strcmp(argv[i], "--update-interval") == 0 && i + 1 < argc) {
            int64_t ms = 0;
            if (parse_duration_ms(argv[++i], &ms)) update_interval_ms = ms;
        } else if (strcmp(argv[i], "--reconnect-min") == 0 && i + 1 < argc) {
            int64_t ms = 0;
            if (parse_duration_ms(argv[++i], &ms)) {
                reconnect_min_ms = ms;
                reconnect_min_set = true;
            }
        } else if (strcmp(argv[i], "--reconnect-max") == 0 && i + 1 < argc) {
            int64_t ms = 0;
            if (parse_duration_ms(argv[++i], &ms)) {
                reconnect_max_ms = ms;
                reconnect_max_set = true;
            }
        } else if (strcmp(argv[i], "--reconnect-delay") == 0 && i + 1 < argc) {
            int64_t ms = 0;
            if (parse_duration_ms(argv[++i], &ms)) {
                reconnect_min_ms = ms;
                reconnect_min_set = true;
            }
        } else if (strcmp(argv[i], "--version") == 0 || strcmp(argv[i], "-v") == 0) {
            printf("rdev-client-nx %s (%s)\n", TAILREMOTE_VERSION, detect_platform_tag(NULL));
            return 0;
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            if (rdev_command) print_rdev_help();
            else print_help();
            return 0;
        } else {
            fprintf(stderr, "Unknown option: %s\n", argv[i]);
            return 1;
        }
    }
    if (!rdev_server || !rdev_server[0]) rdev_server = getenv("RDEV_SERVER");
    if (!rdev_id || !rdev_id[0]) rdev_id = getenv("RDEV_ID");
    if (!rdev_password || !rdev_password[0]) rdev_password = getenv("RDEV_PASSWORD");
    if (!rdev_display_name || !rdev_display_name[0]) rdev_display_name = getenv("RDEV_DISPLAY_NAME");
    if (!rdev_shell || !rdev_shell[0]) rdev_shell = getenv("RDEV_SHELL");
    if (!reconnect_min_set) {
        int64_t ms = 0;
        const char *env = getenv("RDEV_RECONNECT_MIN");
        if (!env || !env[0]) env = getenv("RDEV_RECONNECT_DELAY");
        if (env && parse_duration_ms(env, &ms)) reconnect_min_ms = ms;
    }
    if (!reconnect_max_set) {
        int64_t ms = 0;
        const char *env = getenv("RDEV_RECONNECT_MAX");
        if (env && parse_duration_ms(env, &ms)) reconnect_max_ms = ms;
    }
    if (reconnect_max_ms < reconnect_min_ms) reconnect_max_ms = reconnect_min_ms;
    if (getenv("RDEV_NO_AUTO_UPDATE") && parse_bool_default(getenv("RDEV_NO_AUTO_UPDATE"), false)) {
        auto_update = false;
    }
    if (getenv("RDEV_AUTO_UPDATE")) auto_update = parse_bool_default(getenv("RDEV_AUTO_UPDATE"), auto_update);
    if (getenv("RDEV_UPDATE_INTERVAL")) {
        int64_t ms = 0;
        if (parse_duration_ms(getenv("RDEV_UPDATE_INTERVAL"), &ms)) update_interval_ms = ms;
    }
    (void)rdev_shell;
    (void)auto_update;
    (void)update_interval_ms;
    (void)gui_requested;
    (void)no_gui_requested;
    if (rdev_command && (!rdev_server || !rdev_server[0])) {
        fprintf(stderr, "RDev mode requires --server <ws://|wss://>\n");
        print_rdev_help();
        return 1;
    }
    if (rdev_server && rdev_server[0]) {
        cfg.rdev_mode = true;
    }

    signal(SIGPIPE, SIG_IGN);
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    tr_host_t *host = tr_host_create(&cfg);
    if (!host) {
        fprintf(stderr, "Failed to initialize %s host\n", "NX");
        return 1;
    }
    if (tr_host_start(host) != 0) {
        if (cfg.rdev_mode && !port_explicit) {
            tr_host_destroy(host);
            cfg.port = 0;
            host = tr_host_create(&cfg);
            if (!host || tr_host_start(host) != 0) {
                fprintf(stderr, "Failed to start HTTP server on fallback ephemeral port\n");
                if (host) tr_host_destroy(host);
                return 1;
            }
        } else {
            fprintf(stderr, "Failed to start HTTP server on port %u\n", (unsigned)cfg.port);
            tr_host_destroy(host);
            return 1;
        }
    }

    printf("%s %s running\n", "NX", TAILREMOTE_VERSION);
    printf("  Local HTTP: http://%s:%u\n",
           cfg.direct_mode ? "0.0.0.0" : "127.0.0.1",
           (unsigned)tr_host_http_port(host));
    printf("  Viewer URL: %s\n", tr_host_url(host));
    if (cfg.direct_mode) {
        printf("  Auth Token: %s\n", tr_host_direct_token(host));
    }
    tr_rdev_t *rdev = NULL;
    if (rdev_server && rdev_server[0]) {
        tr_rdev_config_t rcfg;
        memset(&rcfg, 0, sizeof(rcfg));
        rcfg.server = rdev_server;
        rcfg.client_id = rdev_id;
        rcfg.password = rdev_password;
        rcfg.display_name = rdev_display_name;
        rcfg.reconnect_min_ms = (int)(reconnect_min_ms > INT_MAX ? INT_MAX : reconnect_min_ms);
        rcfg.reconnect_max_ms = (int)(reconnect_max_ms > INT_MAX ? INT_MAX : reconnect_max_ms);
        rdev = tr_rdev_start(&rcfg, tr_host_http_port(host), tr_host_local_key(host));
        if (!rdev) {
            fprintf(stderr, "Failed to start RDev adapter for %s\n", rdev_server);
            tr_host_destroy(host);
            return 1;
        }
        printf("  RDev:     %s\n", rdev_server);
    }
    printf("Press Ctrl+C to stop.\n");
    fflush(stdout);

    struct timespec ts = { .tv_sec = 0, .tv_nsec = 200000000L };
    while (!g_stop) {
        nanosleep(&ts, NULL);
    }

    printf("\nShutting down NX...\n");
    tr_rdev_stop(rdev);
    tr_host_destroy(host);
    return 0;
}

static int cmd_panel(int argc, char **argv) {
    tr_panel_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.host_port = 7442;
    cfg.preview_scale = 2;

    for (int i = 0; i < argc; ++i) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            int p = atoi(argv[++i]);
            if (p <= 0 || p > 65535) {
                fprintf(stderr, "Invalid --port value\n");
                return 1;
            }
            cfg.host_port = (uint16_t)p;
        } else if (strcmp(argv[i], "--theme") == 0 && i + 1 < argc) {
            cfg.theme_path = argv[++i];
        } else if (strcmp(argv[i], "--render-preview") == 0 && i + 1 < argc) {
            cfg.render_preview_path = argv[++i];
        } else if (strcmp(argv[i], "--preview-update-sheet") == 0) {
            cfg.preview_update_sheet = true;
        } else if (strcmp(argv[i], "--scale") == 0 && i + 1 < argc) {
            int s = atoi(argv[++i]);
            if (s < 1 || s > 4) {
                fprintf(stderr, "Invalid --scale value (expected 1..4)\n");
                return 1;
            }
            cfg.preview_scale = s;
        } else if (strcmp(argv[i], "--fuzz-seed") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "Invalid --fuzz-seed value\n");
                return 1;
            }
            const char *s = argv[++i];
            char *end = NULL;
            errno = 0;
            unsigned long long v = strtoull(s, &end, 0);
            if (s[0] < '0' || s[0] > '9' || errno != 0 || !end || *end != '\0') {
                fprintf(stderr, "Invalid --fuzz-seed value\n");
                return 1;
            }
            cfg.fuzz_seed = (uint64_t)v;
        } else if (strcmp(argv[i], "--fuzz-steps") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "Invalid --fuzz-steps value\n");
                return 1;
            }
            const char *s = argv[++i];
            char *end = NULL;
            errno = 0;
            long long v = strtoll(s, &end, 10);
            if (s[0] < '0' || s[0] > '9' || errno != 0 || !end || *end != '\0' || v < 1 || v > INT_MAX) {
                fprintf(stderr, "Invalid --fuzz-steps value\n");
                return 1;
            }
            cfg.fuzz_steps = (int)v;
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            print_help();
            return 0;
        } else {
            fprintf(stderr, "Unknown option: %s\n", argv[i]);
            return 1;
        }
    }

    if (cfg.render_preview_path && cfg.render_preview_path[0]) {
        return tr_panel_render_preview(&cfg);
    }
    return tr_panel_run(&cfg);
}

int main(int argc, char **argv) {
    const char *prog = argv[0] ? strrchr(argv[0], '/') : NULL;
    prog = prog ? prog + 1 : (argv[0] ? argv[0] : "");
    if (strcmp(prog, "rdev-client-nx") == 0 || strncmp(prog, "rdev-native-", 12) == 0) {
        if (argc >= 2 && (strcmp(argv[1], "status") == 0 || strcmp(argv[1], "panel") == 0)) {
            if (strcmp(argv[1], "status") == 0) return cmd_status(argc - 2, argv + 2);
            return cmd_panel(argc - 2, argv + 2);
        }
        if (argc >= 2 && (strcmp(argv[1], "up") == 0 || strcmp(argv[1], "rdev") == 0)) {
            return cmd_up(argc - 2, argv + 2, true);
        }
        return cmd_up(argc - 1, argv + 1, true);
    }
    if (argc < 2) {
        const char *wl = getenv("WAYLAND_DISPLAY");
        if (wl && wl[0] != '\0') {
            return cmd_panel(0, NULL);
        }
        return cmd_up(0, NULL, false);
    }
    if (strcmp(argv[1], "--version") == 0 || strcmp(argv[1], "-v") == 0) {
        printf("nx/%s (%s)\n", TAILREMOTE_VERSION, detect_platform_tag(NULL));
        return 0;
    }
    if (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0) {
        print_help();
        return 0;
    }
    if (strcmp(argv[1], "status") == 0) {
        return cmd_status(argc - 2, argv + 2);
    }
    if (strcmp(argv[1], "panel") == 0) {
        return cmd_panel(argc - 2, argv + 2);
    }
    if (strcmp(argv[1], "--render-preview") == 0) {
        return cmd_panel(argc - 1, argv + 1);
    }
    if (strcmp(argv[1], "up") == 0) {
        return cmd_up(argc - 2, argv + 2, false);
    }
    if (strcmp(argv[1], "rdev") == 0) {
        return cmd_up(argc - 2, argv + 2, true);
    }
    /* When switched in-place from Go or Rust clients, argv[0] keeps the
     * original binary name (e.g. "rdev-client" or "rdev-client-rs") while
     * argv[1] is a flag like "--server" or "-s". Enter RDev mode directly. */
    if (argv[1][0] == '-') {
        return cmd_up(argc - 1, argv + 1, true);
    }
    fprintf(stderr, "Unknown command: %s\n\n", argv[1]);
    print_help();
    return 1;
}
