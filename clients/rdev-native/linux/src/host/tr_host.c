#include "tr_host_internal.h"
#ifdef TAILREMOTE_HAS_X11
#include "x11/tr_clipboard_x11.h"
#endif
#include "tr_serve_error_log.h"
#include "tr_settings.h"
#include "wol/tr_wol.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#ifdef __linux__
#include <sys/random.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define TR_SESSION_CONNECT_TIMEOUT_MS 30000ULL
#define TR_SESSION_REAP_DISCONN_MS    5000ULL
#define TR_IDLE_VDISP_CLEANUP_MS      3000ULL

static const char *detect_device_type(void) {
    DIR *dir = opendir("/sys/class/power_supply");
    if (!dir) return "desktop";
    const char *result = "desktop";
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        if (ent->d_name[0] == '.') continue;
        if (strncmp(ent->d_name, "BAT", 3) == 0) {
            result = "laptop";
            break;
        }
        char path[PATH_MAX];
        int n = snprintf(path, sizeof(path), "/sys/class/power_supply/%s/type", ent->d_name);
        if (n <= 0 || (size_t)n >= sizeof(path)) continue;
        FILE *f = fopen(path, "r");
        if (!f) continue;
        char buf[32] = {0};
        bool is_battery = fgets(buf, sizeof(buf), f) && strncmp(buf, "Battery", 7) == 0;
        fclose(f);
        if (!is_battery) continue;
        n = snprintf(path, sizeof(path), "/sys/class/power_supply/%s/scope", ent->d_name);
        if (n > 0 && (size_t)n < sizeof(path)) {
            FILE *sf = fopen(path, "r");
            if (sf) {
                char scope[32] = {0};
                bool is_device = fgets(scope, sizeof(scope), sf) && strncmp(scope, "Device", 6) == 0;
                fclose(sf);
                if (is_device) continue;
            }
        }
        result = "laptop";
        break;
    }
    closedir(dir);
    return result;
}

uint64_t tr_host_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000ULL);
}

static const char TR_CROCKFORD_ALPHABET[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
#define TR_SHORT_DIRECT_TOKEN_LEN 6

static int read_csprng_bytes(uint8_t *buf, size_t len) {
    size_t got = 0;
#ifdef __linux__
    while (got < len) {
        ssize_t r = getrandom(buf + got, len - got, 0);
        if (r > 0) {
            got += (size_t)r;
            continue;
        }
        if (r < 0 && errno == EINTR) continue;
        if (r < 0 && errno == ENOSYS) break;
        return -1;
    }
    if (got == len) return 0;
#endif
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd < 0) return -1;
    while (got < len) {
        ssize_t r = read(fd, buf + got, len - got);
        if (r > 0) {
            got += (size_t)r;
            continue;
        }
        if (r < 0 && errno == EINTR) continue;
        close(fd);
        return -1;
    }
    close(fd);
    return 0;
}

int tr_host_generate_direct_token(char *out, size_t cap) {
    if (!out || cap < TR_SHORT_DIRECT_TOKEN_LEN + 1) {
        if (out && cap > 0) memset(out, 0, cap);
        return -1;
    }
    uint8_t raw[TR_SHORT_DIRECT_TOKEN_LEN];
    if (read_csprng_bytes(raw, sizeof(raw)) != 0) {
        memset(out, 0, cap);
        return -1;
    }
    for (size_t i = 0; i < TR_SHORT_DIRECT_TOKEN_LEN; ++i) {
        out[i] = TR_CROCKFORD_ALPHABET[raw[i] & 31];
    }
    out[TR_SHORT_DIRECT_TOKEN_LEN] = '\0';
    return 0;
}

bool tr_host_is_short_direct_token(const char *token) {
    if (!token) return false;
    size_t len = strlen(token);
    if (len != TR_SHORT_DIRECT_TOKEN_LEN) return false;
    for (size_t i = 0; i < len; ++i) {
        if (!strchr(TR_CROCKFORD_ALPHABET, token[i])) return false;
    }
    return true;
}

bool tr_host_direct_token_matches(const char *candidate, const char *expected) {
    if (!candidate || !expected || !expected[0]) return false;
    if (!tr_host_is_short_direct_token(expected)) {
        return tailhttp_const_time_eq(candidate, expected);
    }
    char norm[64];
    size_t n = 0;
    for (const unsigned char *p = (const unsigned char *)candidate; *p; ++p) {
        unsigned char c = *p;
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '-') continue;
        if (c >= 'a' && c <= 'z') c = (unsigned char)(c - 32);
        if (c == 'O') c = '0';
        else if (c == 'I' || c == 'L') c = '1';
        if (n + 1 >= sizeof(norm)) return false;
        norm[n++] = (char)c;
    }
    norm[n] = '\0';
    return tailhttp_const_time_eq(norm, expected);
}

void tr_host_format_direct_share_url(const char *ip, uint16_t port, const char *token,
                                     char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (tr_host_is_short_direct_token(token)) {
        snprintf(out, cap, "http://%s:%u/t/%s", ip, (unsigned)port, token);
    } else {
        snprintf(out, cap, "http://%s:%u/?token=%s", ip, (unsigned)port, token);
    }
}

bool tr_host_generate_random_hex(char *out, size_t nbytes) {
    if (!out || nbytes == 0 || nbytes > 32) {
        if (out) out[0] = '\0';
        return false;
    }
    uint8_t raw[32];
    if (read_csprng_bytes(raw, nbytes) != 0) {
        out[0] = '\0';
        return false;
    }
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < nbytes; ++i) {
        out[i * 2]     = hex[raw[i] >> 4];
        out[i * 2 + 1] = hex[raw[i] & 0xF];
    }
    out[nbytes * 2] = '\0';
    return true;
}

static bool host_any_session_connected_locked(const tr_host_t *host) {
    if (!host || host->stopping) return false;
    for (int i = 0; i < TR_MAX_SESSIONS; ++i) {
        if (host->sessions[i] && atomic_load(&host->sessions[i]->connected)) {
            return true;
        }
    }
    return false;
}

void tr_host_refresh_idle_inhibit_locked(tr_host_t *host) {
    if (!host) return;
    bool any_connected = host_any_session_connected_locked(host);
    if (host->input) {
        tr_input_set_idle_inhibit(host->input, any_connected);
    }
}

void tr_host_sync_sleep_inhibit(tr_host_t *host) {
    if (!host) return;
    pthread_mutex_lock(&host->sleep_inhibit_mu);
    pthread_mutex_lock(&host->mu);
    bool any_connected = host_any_session_connected_locked(host);
    pthread_mutex_unlock(&host->mu);
    tr_sleep_inhibit_set(&host->sleep_inhibit, any_connected);
    pthread_mutex_unlock(&host->sleep_inhibit_mu);
}

bool tr_host_detach_session_locked(tr_host_t *host, tr_session_t *s) {
    if (!host || !s) return false;
    for (int i = 0; i < TR_MAX_SESSIONS; ++i) {
        if (host->sessions[i] == s) {
            host->sessions[i] = NULL;
            atomic_store(&s->tearing_down, true);
            atomic_store(&s->connected, false);
            return true;
        }
    }
    return false;
}

void tr_host_wake_reaper(tr_host_t *host) {
    if (!host) return;
    pthread_mutex_lock(&host->reaper_mu);
    pthread_cond_signal(&host->reaper_cv);
    pthread_mutex_unlock(&host->reaper_mu);
}

static bool host_has_active_sessions_locked(const tr_host_t *host) {
    if (!host) return false;
    if (host->pending_offers > 0) return true;
    for (int i = 0; i < TR_MAX_SESSIONS; ++i) {
        if (host->sessions[i]) return true;
    }
    return false;
}

bool tr_host_update_idle_state_locked(tr_host_t *host) {
    if (!host) return false;
    return tr_vdisp_update_idle(&host->vdisp, host_has_active_sessions_locked(host), tr_host_now_ms());
}

void tr_host_reap_stale_sessions(tr_host_t *host) {
    if (!host) return;
    uint64_t now = tr_host_now_ms();
    tr_session_t *dead[TR_MAX_SESSIONS];
    int dead_count = 0;
    bool need_wake = false;

    pthread_mutex_lock(&host->mu);
    for (int i = 0; i < TR_MAX_SESSIONS; ++i) {
        tr_session_t *s = host->sessions[i];
        if (!s || atomic_load(&s->connected)) continue;
        uint64_t disc = atomic_load(&s->disconnected_ms);
        bool expired = false;
        if (disc > 0) {
            expired = (now >= disc && (now - disc) >= TR_SESSION_REAP_DISCONN_MS);
        } else {
            expired = (now >= s->created_ms && (now - s->created_ms) >= TR_SESSION_CONNECT_TIMEOUT_MS);
        }
        if (expired) {
            host->sessions[i] = NULL;
            atomic_store(&s->tearing_down, true);
            atomic_store(&s->connected, false);
            dead[dead_count++] = s;
        }
    }
    if (dead_count > 0) {
        tr_host_refresh_idle_inhibit_locked(host);
        need_wake = tr_host_update_idle_state_locked(host);
    }
    pthread_mutex_unlock(&host->mu);

    if (dead_count > 0) {
        tr_host_sync_sleep_inhibit(host);
    }
    for (int i = 0; i < dead_count; ++i) {
        tr_host_teardown_session_resources(dead[i]);
    }
    if (need_wake) {
        tr_host_wake_reaper(host);
    }
}

static bool refresh_tailscale_state(tr_host_t *host, bool force_query) {
    if (!host || host->cfg.direct_mode) return false;

    pthread_mutex_lock(&host->mu);
    bool stopping = host->stopping;
    bool serve_started = host->serve_started;
    bool no_serve = host->cfg.no_serve;
    uint16_t bound_port = host->http ? tailhttp_port(host->http) : host->cfg.port;
    uint16_t https_port = host->cfg.https_port;
    bool was_ready = host->ts.running && host->ts.url[0] != '\0' &&
                     (no_serve || serve_started) && host->ts.error[0] == '\0';
    pthread_mutex_unlock(&host->mu);

    if (stopping) return false;
    if (was_ready && !force_query) return false;

    tr_ts_status_t fresh;
    tr_tailscale_query(&fresh, https_port);
    if (fresh.running && fresh.url[0] == '\0' && fresh.error[0] == '\0') {
        snprintf(fresh.error, sizeof(fresh.error), "Tailscale MagicDNS URL unavailable");
    }

    pthread_mutex_lock(&host->mu);
    stopping = host->stopping;
    serve_started = host->serve_started;
    pthread_mutex_unlock(&host->mu);
    if (stopping) return false;

    if (fresh.running && fresh.url[0] != '\0') {
        if (!no_serve && !serve_started) {
            char serr[256] = {0};
            int serve_rc = tr_tailscale_serve_start(bound_port, https_port, serr, sizeof(serr));

            char prev_err[sizeof(host->ts.error)];
            const char *cur_err = serr[0] ? serr : "tailscale serve failed";
            pthread_mutex_lock(&host->mu);
            if (host->stopping) {
                pthread_mutex_unlock(&host->mu);
                if (serve_rc == 0) {
                    tr_tailscale_serve_stop(https_port);
                }
                return false;
            }
            snprintf(prev_err, sizeof(prev_err), "%s", host->ts.error);
            host->ts = fresh;
            if (fresh.hostname[0]) {
                snprintf(host->hostname, sizeof(host->hostname), "%s", fresh.hostname);
            }
            if (serve_rc == 0) {
                host->serve_started = true;
                host->serve_owned = true;
                snprintf(host->url, sizeof(host->url), "%s", fresh.url);
                pthread_mutex_unlock(&host->mu);
                if (!was_ready) {
                    char note[384];
                    snprintf(note, sizeof(note), "Listening at %s", fresh.url);
                    tr_omarchy_notify("TailRemote ready", note);
                }
                return false;
            }
            snprintf(host->ts.error, sizeof(host->ts.error), "%s", cur_err);
            host->serve_started = false;
            snprintf(host->url, sizeof(host->url), "http://127.0.0.1:%u", (unsigned)bound_port);
            pthread_mutex_unlock(&host->mu);
            tr_serve_log_error_if_changed(stderr, prev_err, cur_err);
            return true;
        }

        pthread_mutex_lock(&host->mu);
        if (!host->stopping) {
            host->ts = fresh;
            snprintf(host->url, sizeof(host->url), "%s", fresh.url);
            if (fresh.hostname[0]) {
                snprintf(host->hostname, sizeof(host->hostname), "%s", fresh.hostname);
            }
        }
        pthread_mutex_unlock(&host->mu);
        return false;
    }

    pthread_mutex_lock(&host->mu);
    if (!host->stopping) {
        host->ts = fresh;
        host->serve_started = false;
        snprintf(host->url, sizeof(host->url), "http://127.0.0.1:%u", (unsigned)bound_port);
        if (fresh.hostname[0]) {
            snprintf(host->hostname, sizeof(host->hostname), "%s", fresh.hostname);
        }
    }
    pthread_mutex_unlock(&host->mu);
    return true;
}

static void cleanup_idle_virtual_display(tr_host_t *host) {
    if (!host) return;
    char vdisp[64] = {0};
    uint64_t now = tr_host_now_ms();

    pthread_mutex_lock(&host->vdisp_mu);
    pthread_mutex_lock(&host->mu);
    bool should_remove = tr_vdisp_poll_cleanup(&host->vdisp, host_has_active_sessions_locked(host),
                                               now, TR_IDLE_VDISP_CLEANUP_MS, vdisp, sizeof(vdisp));
    pthread_mutex_unlock(&host->mu);

    if (should_remove && vdisp[0]) {
        tr_capture_remove_headless(vdisp);
    }
    pthread_mutex_unlock(&host->vdisp_mu);
}

static uint64_t run_update_check(tr_host_t *host, uint64_t now) {
    tr_update_info_t info;
    if (!tr_update_fetch(TAILREMOTE_VERSION, &host->update_stop, &info)) {
        return now + 30ULL * 60ULL * 1000ULL;
    }

    char notify_ver[64] = {0};
    pthread_mutex_lock(&host->mu);
    if (!host->stopping) {
        host->update = info;
        if (info.available && info.latest[0] &&
            strcmp(host->notified_update_version, info.latest) != 0) {
            snprintf(host->notified_update_version, sizeof(host->notified_update_version),
                     "%s", info.latest);
            snprintf(notify_ver, sizeof(notify_ver), "%s", info.latest);
        }
    }
    pthread_mutex_unlock(&host->mu);

    if (notify_ver[0]) {
        char body[192];
        snprintf(body, sizeof(body),
                 "TailRemote v%s is available. Click Update in the TailRemote panel to upgrade.",
                 notify_ver);
        (void)tr_omarchy_notify("TailRemote update available", body);
    }
    return now + 6ULL * 3600ULL * 1000ULL;
}

static void *reaper_thread_main(void *arg) {
    tr_host_t *host = (tr_host_t *)arg;
    uint64_t start_ms = tr_host_now_ms();
    uint64_t last_ts_check_ms = start_ms;
    const char *upd_env = getenv("TAILREMOTE_UPDATE_URL");
    uint64_t next_update_check_ms = start_ms + ((upd_env && upd_env[0]) ? 1000ULL : 5000ULL);
    bool ts_needs_recovery = false;

    pthread_mutex_lock(&host->mu);
    if (!host->cfg.direct_mode) {
        ts_needs_recovery = !host->ts.running || !host->ts.url[0] ||
                            (!host->cfg.no_serve && !host->serve_started) ||
                            host->ts.error[0] != '\0';
    }
    pthread_mutex_unlock(&host->mu);

    pthread_mutex_lock(&host->reaper_mu);
    while (!host->reaper_stop) {
        pthread_mutex_unlock(&host->reaper_mu);
        pthread_mutex_lock(&host->mu);
        bool idle_pending = tr_vdisp_idle_pending(&host->vdisp);
        pthread_mutex_unlock(&host->mu);
        pthread_mutex_lock(&host->reaper_mu);
        if (host->reaper_stop) break;

        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        uint64_t cur_ms = tr_host_now_ms();
        bool update_soon = !host->cfg.rdev_mode && (next_update_check_ms <= cur_ms + 2000ULL);
        ts.tv_sec += (idle_pending || update_soon) ? 1 : (ts_needs_recovery ? 4 : 5);
        pthread_cond_timedwait(&host->reaper_cv, &host->reaper_mu, &ts);
        if (host->reaper_stop) break;
        pthread_mutex_unlock(&host->reaper_mu);

        tr_host_reap_stale_sessions(host);
        cleanup_idle_virtual_display(host);
        uint64_t now = tr_host_now_ms();
        bool periodic_check = (now >= last_ts_check_ms && (now - last_ts_check_ms) >= 30000ULL);
        if (ts_needs_recovery || periodic_check) {
            last_ts_check_ms = now;
            ts_needs_recovery = refresh_tailscale_state(host, periodic_check);
            tr_host_sync_direct_mdns(host);
        }
        if (!host->cfg.rdev_mode && now >= next_update_check_ms) {
            next_update_check_ms = run_update_check(host, tr_host_now_ms());
        }

        pthread_mutex_lock(&host->reaper_mu);
    }
    pthread_mutex_unlock(&host->reaper_mu);
    return NULL;
}

tr_host_t *tr_host_create(const tr_host_config_t *cfg) {
    if (!cfg) return NULL;
    tr_host_t *host = (tr_host_t *)calloc(1, sizeof(*host));
    if (!host) return NULL;

    host->cfg = *cfg;
    if (host->cfg.https_port == 0) host->cfg.https_port = TR_TS_DEFAULT_HTTPS_PORT;
    if (host->cfg.port == 0) host->cfg.port = 7442;

    if (cfg->web_dir && cfg->web_dir[0]) {
        snprintf(host->web_dir, sizeof(host->web_dir), "%s", cfg->web_dir);
    } else {
        snprintf(host->web_dir, sizeof(host->web_dir), "web");
    }

    if (gethostname(host->hostname, sizeof(host->hostname) - 1) != 0 || !host->hostname[0]) {
        snprintf(host->hostname, sizeof(host->hostname), "linux-host");
    }
    host->device_type = detect_device_type();

    host->direct_port = TR_DIRECT_DEFAULT_PORT;
    if (!cfg->direct_mode) {
        tr_direct_settings_t ds;
        tr_settings_load_direct(&ds);
        host->direct_want_enabled = tr_settings_resolve_direct_enabled(&ds, tr_tailscale_is_installed());
        if (tr_settings_is_valid_direct_port((int)ds.port, cfg->port)) {
            host->direct_port = ds.port;
        }
        if (ds.token[0]) {
            snprintf(host->direct_token, sizeof(host->direct_token), "%s", ds.token);
        }
    }
    if (cfg->direct_token && cfg->direct_token[0]) {
        snprintf(host->direct_token, sizeof(host->direct_token), "%s", cfg->direct_token);
    } else if (!host->direct_token[0]) {
        if (tr_host_generate_direct_token(host->direct_token, sizeof(host->direct_token)) != 0) {
            free(host);
            return NULL;
        }
    }

    pthread_mutex_init(&host->mu, NULL);
    pthread_mutex_init(&host->direct_ctrl_mu, NULL);
    pthread_mutex_init(&host->vdisp_mu, NULL);
    pthread_mutex_init(&host->sleep_inhibit_mu, NULL);
    pthread_mutex_init(&host->reaper_mu, NULL);
    pthread_condattr_t cv_attr;
    pthread_condattr_init(&cv_attr);
    pthread_condattr_setclock(&cv_attr, CLOCK_MONOTONIC);
    pthread_cond_init(&host->reaper_cv, &cv_attr);
    pthread_condattr_destroy(&cv_attr);
    tr_sleep_inhibit_init(&host->sleep_inhibit);
    host->transfer = tr_transfer_create();
    host->input = tr_input_create();
    tr_omarchy_read_theme(&host->omarchy);
    return host;
}

int tr_host_start(tr_host_t *host) {
    if (!host) return -1;

    pthread_mutex_lock(&host->mu);
    host->stopping = false;
    pthread_mutex_unlock(&host->mu);

    if (!host->cfg.direct_mode) {
        const char *provided_key = getenv("TAILREMOTE_LOCAL_KEY");
        if (provided_key && tr_settings_is_valid_local_key(provided_key)) {
            snprintf(host->local_key, sizeof(host->local_key), "%s", provided_key);
            host->local_key_written = false;
        } else {
            if (!tr_host_generate_random_hex(host->local_key, TR_LOCAL_KEY_BYTES) ||
                !tr_settings_write_local_key(host->local_key)) {
                host->local_key[0] = '\0';
                return -1;
            }
            host->local_key_written = true;
        }
    }

    if (host->cfg.headless) {
        tr_display_t d[4];
        if (tr_capture_list_displays(d, 4) <= 0) {
            char name[64] = {0};
            if (tr_capture_ensure_headless(1920, 1080, 60, 1.0f,
                                           name, sizeof(name), NULL) == 0) {
                tr_vdisp_record_startup(&host->vdisp, name);
            }
        }
    }

    tr_tailscale_query(&host->ts, host->cfg.https_port);
    if (host->ts.hostname[0]) {
        snprintf(host->hostname, sizeof(host->hostname), "%s", host->ts.hostname);
    }

    if (tr_host_start_http(host) != 0) {
        if (host->local_key_written) {
            tr_settings_remove_local_key(host->local_key);
            host->local_key_written = false;
        }
        return -1;
    }

    uint16_t bound_port = tailhttp_port(host->http);
    if (host->cfg.direct_mode) {
        char ips[4][64];
        size_t n = tr_tailscale_local_ipv4s(ips, 4);
        tr_host_format_direct_share_url(n > 0 ? ips[0] : "127.0.0.1", bound_port,
                                        host->direct_token, host->url, sizeof(host->url));
    } else if (host->ts.running && host->ts.url[0] && !host->cfg.no_serve) {
        char serr[256] = {0};
        if (tr_tailscale_serve_start(bound_port, host->cfg.https_port, serr, sizeof(serr)) == 0) {
            host->serve_started = true;
            host->serve_owned = true;
            snprintf(host->url, sizeof(host->url), "%s", host->ts.url);
        } else {
            const char *cur_err = serr[0] ? serr : "tailscale serve failed";
            pthread_mutex_lock(&host->mu);
            snprintf(host->ts.error, sizeof(host->ts.error), "%s", cur_err);
            snprintf(host->url, sizeof(host->url), "http://127.0.0.1:%u", (unsigned)bound_port);
            pthread_mutex_unlock(&host->mu);
            tr_serve_log_error_if_changed(stderr, "", cur_err);
        }
    } else if (host->ts.running && host->ts.url[0]) {
        snprintf(host->url, sizeof(host->url), "%s", host->ts.url);
    } else {
        if (host->ts.running && !host->ts.url[0] && !host->ts.error[0]) {
            snprintf(host->ts.error, sizeof(host->ts.error), "Tailscale MagicDNS URL unavailable");
        }
        snprintf(host->url, sizeof(host->url), "http://127.0.0.1:%u", (unsigned)bound_port);
    }

    if (!host->cfg.direct_mode && host->direct_want_enabled) {
        uint16_t dp = host->direct_port ? host->direct_port : TR_DIRECT_DEFAULT_PORT;
        tailhttp_server_t *srv = tr_host_start_direct_listener(host, dp);
        pthread_mutex_lock(&host->mu);
        if (srv) {
            host->direct_http = srv;
            host->direct_port = tailhttp_port(srv);
            host->direct_error[0] = '\0';
        } else {
            snprintf(host->direct_error, sizeof(host->direct_error),
                     "Failed to bind Direct Network port %u.", (unsigned)dp);
        }
        pthread_mutex_unlock(&host->mu);
    }

    tr_host_sync_direct_mdns(host);

    host->reaper_stop = false;
    atomic_store(&host->update_stop, false);
    if (pthread_create(&host->reaper_thread, NULL, reaper_thread_main, host) == 0) {
        host->reaper_started = true;
    }

    char note[384];
    snprintf(note, sizeof(note), "Listening at %s", host->url);
    tr_omarchy_notify("TailRemote ready", note);
    return 0;
}

void tr_host_stop(tr_host_t *host) {
    if (!host) return;
    atomic_store(&host->update_stop, true);
    pthread_mutex_lock(&host->mu);
    host->stopping = true;
    pthread_mutex_unlock(&host->mu);
    if (host->reaper_started) {
        pthread_mutex_lock(&host->reaper_mu);
        host->reaper_stop = true;
        pthread_cond_broadcast(&host->reaper_cv);
        pthread_mutex_unlock(&host->reaper_mu);
        pthread_join(host->reaper_thread, NULL);
        host->reaper_started = false;
    }
    /* Stop main control server before direct_http */
    if (host->http) {
        tailhttp_stop(host->http);
        tailhttp_destroy(host->http);
        host->http = NULL;
    }
    if (host->local_key_written) {
        tr_settings_remove_local_key(host->local_key);
        host->local_key_written = false;
    }
    tr_host_sync_direct_mdns(host);
    if (host->direct_http) {
        tailhttp_stop(host->direct_http);
        tailhttp_destroy(host->direct_http);
        host->direct_http = NULL;
        host->direct_port = 0;
    }
    if (host->serve_owned || host->serve_started) {
        tr_tailscale_serve_stop(host->cfg.https_port);
        host->serve_started = false;
        host->serve_owned = false;
    }
    tr_session_t *to_close[TR_MAX_SESSIONS];
    int close_count = 0;
    pthread_mutex_lock(&host->mu);
    for (int i = 0; i < TR_MAX_SESSIONS; ++i) {
        if (host->sessions[i]) {
            tr_session_t *s = host->sessions[i];
            tr_host_detach_session_locked(host, s);
            to_close[close_count++] = s;
        }
    }
    tr_host_refresh_idle_inhibit_locked(host);
    pthread_mutex_unlock(&host->mu);

    for (int i = 0; i < close_count; ++i) {
        tr_host_teardown_session_resources(to_close[i]);
    }
    tr_host_sync_sleep_inhibit(host);

    if (host->vdisp.name[0]) {
        tr_capture_remove_headless(host->vdisp.name);
        tr_vdisp_clear(&host->vdisp);
    }
}

void tr_host_destroy(tr_host_t *host) {
    if (!host) return;
    tr_host_stop(host);
    if (host->input) tr_input_destroy(host->input);
    if (host->transfer) tr_transfer_destroy(host->transfer);
#ifdef TAILREMOTE_HAS_X11
    tr_clipboard_x11_shutdown();
#endif
    pthread_cond_destroy(&host->reaper_cv);
    pthread_mutex_destroy(&host->reaper_mu);
    pthread_mutex_destroy(&host->sleep_inhibit_mu);
    pthread_mutex_destroy(&host->vdisp_mu);
    pthread_mutex_destroy(&host->direct_ctrl_mu);
    pthread_mutex_destroy(&host->mu);
    free(host);
}

uint16_t tr_host_http_port(const tr_host_t *host) {
    return (host && host->http) ? tailhttp_port(host->http) : 0;
}

const char *tr_host_url(const tr_host_t *host) {
    return host ? host->url : "";
}

const char *tr_host_local_key(const tr_host_t *host) {
    return host ? host->local_key : "";
}

static void pick_primary_lan_ip(char *out, size_t cap) {
    out[0] = '\0';
    tr_lan_iface_t lans[16];
    if (tr_wol_active_lan_interfaces(lans, 16) > 0 && lans[0].ip[0]) {
        snprintf(out, cap, "%s", lans[0].ip);
        return;
    }
    char ips[8][64];
    size_t n = tr_tailscale_local_ipv4s(ips, 8);
    for (size_t i = 0; i < n; ++i) {
        unsigned a = 0, b = 0, c = 0, d = 0;
        if (sscanf(ips[i], "%u.%u.%u.%u", &a, &b, &c, &d) == 4 &&
            !(a == 169 && b == 254) && !(a == 100 && b >= 64 && b <= 127)) {
            snprintf(out, cap, "%s", ips[i]);
            return;
        }
    }
    if (n > 0) snprintf(out, cap, "%s", ips[0]);
}

void tr_host_sync_direct_mdns(tr_host_t *host) {
    if (!host) return;
    pthread_mutex_lock(&host->direct_ctrl_mu);
    pthread_mutex_lock(&host->mu);
    bool ts_active = !host->stopping && !host->cfg.direct_mode && host->ts.running &&
                     host->ts.url[0] != '\0' && (host->cfg.no_serve || host->serve_started) &&
                     host->ts.error[0] == '\0';
    bool direct_active = !host->stopping &&
                         ((host->cfg.direct_mode && host->http != NULL) || host->direct_http != NULL);
    uint16_t ts_port = host->cfg.https_port ? host->cfg.https_port : TR_TS_DEFAULT_HTTPS_PORT;
    uint16_t direct_port = host->cfg.direct_mode
                               ? (host->http ? tailhttp_port(host->http) : host->cfg.port)
                               : (host->direct_http ? tailhttp_port(host->direct_http) : host->direct_port);
    char ts_url[256] = {0};
    if (ts_active) snprintf(ts_url, sizeof(ts_url), "%s", host->ts.url);
    char hostname[128];
    snprintf(hostname, sizeof(hostname), "%s", host->hostname);
    pthread_mutex_unlock(&host->mu);

    if (ts_active && !tr_tailscale_serve_is_active(ts_port)) {
        ts_active = false;
        ts_url[0] = '\0';
    }
    uint16_t port = ts_active ? ts_port : (direct_active ? direct_port : 0);
    if ((!ts_active && !direct_active) || port == 0) {
        tr_mdns_stop(host->direct_mdns);
        host->direct_mdns = NULL;
        pthread_mutex_unlock(&host->direct_ctrl_mu);
        return;
    }

    tr_mdns_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    snprintf(cfg.display_name, sizeof(cfg.display_name), "%s", hostname);
    pick_primary_lan_ip(cfg.host_ip, sizeof(cfg.host_ip));
    cfg.port = port;
    if (ts_url[0]) snprintf(cfg.url, sizeof(cfg.url), "%s", ts_url);
    else snprintf(cfg.scheme, sizeof(cfg.scheme), "http");
    if (!tr_mdns_matches(host->direct_mdns, &cfg)) {
        tr_mdns_stop(host->direct_mdns);
        host->direct_mdns = tr_mdns_start(&cfg);
    }
    pthread_mutex_unlock(&host->direct_ctrl_mu);
}

const char *tr_host_direct_token(const tr_host_t *host) {
    return host ? host->direct_token : "";
}
