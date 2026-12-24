#include "tr_host_internal.h"
#include "capture/tr_portal_session.h"
#include "tr_settings.h"
#include "wol/tr_wol.h"

#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

void tr_host_write_display_json(tr_jb_t *jb, const tr_display_t *d) {
    tr_jb_obj_begin(jb);
    tr_jb_kv_str(jb, "id", d->id);
    tr_jb_kv_str(jb, "name", d->name[0] ? d->name : d->id);
    float scale = (d->scale > 0.1f) ? d->scale : 1.0f;
    int32_t logical_w = (int32_t)lroundf((float)d->width / scale);
    int32_t logical_h = (int32_t)lroundf((float)d->height / scale);
    tr_jb_kv_int(jb, "width", logical_w > 0 ? logical_w : d->width);
    tr_jb_kv_int(jb, "height", logical_h > 0 ? logical_h : d->height);
    tr_jb_kv_int(jb, "pixelWidth", d->width);
    tr_jb_kv_int(jb, "pixelHeight", d->height);
    tr_jb_kv_int(jb, "refreshRate", d->refresh_hz > 0 ? d->refresh_hz : 60);
    tr_jb_kv_bool(jb, "primary", d->primary);
    tr_jb_kv_bool(jb, "isVirtual", d->headless);
    if (!d->headless) {
        tr_jb_kv_arr_begin(jb, "modes");
        tr_jb_arr_end(jb);
    }
    tr_jb_obj_end(jb);
}

static void write_update_json(tr_jb_t *jb, const tr_update_info_t *upd) {
    tr_jb_obj_begin(jb);
    tr_jb_kv_str(jb, "current", TAILREMOTE_VERSION);
    if (upd && upd->available && upd->latest[0]) {
        tr_jb_kv_str(jb, "available", upd->latest);
        tr_jb_kv_str(jb, "latest", upd->latest);
        tr_jb_kv_str(jb, "state", "available");
        if (upd->notes[0]) tr_jb_kv_str(jb, "notes", upd->notes);
        if (upd->release_url[0]) tr_jb_kv_str(jb, "releaseUrl", upd->release_url);
        if (upd->pkg_url[0]) tr_jb_kv_str(jb, "pkgUrl", upd->pkg_url);
        if (upd->sha256[0]) tr_jb_kv_str(jb, "sha256", upd->sha256);
    } else {
        tr_jb_kv_str(jb, "state", "idle");
    }
    tr_jb_obj_end(jb);
}

static char *build_status_json(tr_host_t *host, const tailhttp_req_t *req, bool is_direct_req, size_t *out_len) {
    tr_display_t displays[TR_MAX_DISPLAYS];
    int disp_count = tr_capture_list_displays(displays, TR_MAX_DISPLAYS);
    if (disp_count < 0) disp_count = 0;

    bool local = tr_host_is_local_request(host, req, is_direct_req);
    bool hevc = tr_encoder_supports_hevc();
    bool cap_vdisp = tr_capture_supports_virtual_display();
    bool cap_modes = cap_vdisp;
    tr_capture_backend_t backend = tr_capture_detect_backend();
    if (!cap_vdisp && backend == TR_CAPTURE_BACKEND_PORTAL) {
        tr_portal_vdisp_caps_t pcaps = tr_portal_detect_vdisp_caps();
        cap_vdisp = pcaps.virtual_displays;
        cap_modes = pcaps.display_modes;
    }

    tr_jb_t jb;
    tr_jb_init(&jb, 2048);
    tr_jb_obj_begin(&jb);

    pthread_mutex_lock(&host->mu);
    tr_jb_kv_str(&jb, "name", host->hostname);
    tr_jb_kv_str(&jb, "platform", "linux");
    tr_jb_kv_str(&jb, "deviceType", host->device_type ? host->device_type : "desktop");
    tr_jb_kv_str(&jb, "language", "en");
    tr_jb_kv_str(&jb, "url", host->url);
    tr_jb_kv_bool(&jb, "screenRecording", disp_count > 0);
    tr_jb_kv_bool(&jb, "accessibility", true);

    tr_jb_kv_arr_begin(&jb, "codecs");
    if (hevc) tr_jb_str(&jb, "H265");
    tr_jb_str(&jb, "H264");
    tr_jb_arr_end(&jb);

    tr_jb_kv_bool(&jb, "sameDevice", local && !host->cfg.allow_local_offer);
    tr_jb_kv_bool(&jb, "localSettings", local);
    if (backend == TR_CAPTURE_BACKEND_X11) tr_jb_kv_str(&jb, "desktopBackend", "x11");

    tr_jb_kv_arr_begin(&jb, "displays");
    for (int i = 0; i < disp_count; ++i) {
        tr_host_write_display_json(&jb, &displays[i]);
    }
    tr_jb_arr_end(&jb);

    uint64_t active_count = 0;
    for (int i = 0; i < TR_MAX_SESSIONS; ++i) {
        if (host->sessions[i]) active_count++;
    }
    tr_jb_kv_uint(&jb, "connections", active_count);
    tr_jb_kv_str(&jb, "networkError", host->ts.error);
    tr_jb_kv_bool(&jb, "launchAtLogin", false);
    tr_jb_kv_bool(&jb, "remoteUnlock", false);
    tr_jb_kv_bool(&jb, "displayModes", cap_modes);
    tr_jb_kv_bool(&jb, "virtualDisplays", cap_vdisp);
    tr_jb_kv_bool(&jb, "virtualDisplayDriverInstalled", cap_vdisp);

    tr_jb_kv_arr_begin(&jb, "sessions");
    for (int i = 0; i < TR_MAX_SESSIONS; ++i) {
        tr_session_t *s = host->sessions[i];
        if (!s) continue;
        tailrtc_stats_t rstats;
        memset(&rstats, 0, sizeof(rstats));
        if (s->rtc) tailrtc_get_stats(s->rtc, &rstats);

        pthread_mutex_lock(&s->media_mu);
        uint32_t frame_w = s->frame_width;
        uint32_t frame_h = s->frame_height;
        char backend[sizeof(s->backend)];
        memcpy(backend, s->backend, sizeof(backend));
        pthread_mutex_unlock(&s->media_mu);

        tr_jb_obj_begin(&jb);
        tr_jb_kv_str(&jb, "id", s->id);
        if (s->owner[0]) tr_jb_kv_str(&jb, "clientIp", s->owner);
        tr_jb_kv_bool(&jb, "direct", s->direct);
        tr_jb_kv_str(&jb, "connectionState", rstats.connected ? "connected" : "connecting");
        tr_jb_kv_str(&jb, "iceState", rstats.ice_connected ? "connected" : "checking");
        tr_jb_kv_uint(&jb, "width", frame_w);
        tr_jb_kv_uint(&jb, "height", frame_h);
        tr_jb_kv_int(&jb, "fps", s->fps);
        tr_jb_kv_uint(&jb, "framesEncoded", atomic_load(&s->frames_encoded));
        if (backend[0]) tr_jb_kv_str(&jb, "encoder", backend);
        tr_jb_kv_str(&jb, "capture", atomic_load(&s->capture_dmabuf) ? "dmabuf" : "shm");
        if (!s->direct) {
            char npath[96] = {0};
            if (tr_tailscale_peer_network_path(&host->ts, s->owner, npath, sizeof(npath))) {
                tr_jb_kv_str(&jb, "networkPath", npath);
            }
        }
        tr_jb_obj_end(&jb);
    }
    tr_jb_arr_end(&jb);

    if (host->last_session_error[0]) {
        tr_jb_kv_str(&jb, "lastSessionError", host->last_session_error);
    }

    tr_jb_key(&jb, "update");
    write_update_json(&jb, &host->update);

    if (local && !host->cfg.direct_mode) {
        bool dn_enabled = (host->direct_http != NULL);
        uint16_t dn_port = host->direct_port ? host->direct_port : TR_DIRECT_DEFAULT_PORT;
        tr_jb_kv_obj_begin(&jb, "direct");
        tr_jb_kv_bool(&jb, "enabled", dn_enabled);
        tr_jb_kv_uint(&jb, "port", dn_port);
        tr_jb_kv_str(&jb, "token", host->direct_token);
        if (host->direct_error[0]) tr_jb_kv_str(&jb, "error", host->direct_error);
        tr_jb_obj_end(&jb);
    } else if (local && host->cfg.direct_mode) {
        tr_jb_kv_obj_begin(&jb, "direct");
        tr_jb_kv_bool(&jb, "enabled", true);
        tr_jb_kv_uint(&jb, "port", host->http ? tailhttp_port(host->http) : host->cfg.port);
        tr_jb_kv_str(&jb, "token", host->direct_token);
        tr_jb_obj_end(&jb);
    }

    if (host->omarchy.detected) {
        tr_jb_kv_obj_begin(&jb, "omarchy");
        tr_jb_kv_str(&jb, "theme", host->omarchy.theme_name);
        if (host->omarchy.bg[0]) tr_jb_kv_str(&jb, "bg", host->omarchy.bg);
        if (host->omarchy.fg[0]) tr_jb_kv_str(&jb, "fg", host->omarchy.fg);
        if (host->omarchy.accent[0]) tr_jb_kv_str(&jb, "accent", host->omarchy.accent);
        if (host->omarchy.surface[0]) tr_jb_kv_str(&jb, "surface", host->omarchy.surface);
        tr_jb_obj_end(&jb);
    }
    tr_ts_status_t ts_snap = host->ts;
    pthread_mutex_unlock(&host->mu);

    tr_lan_iface_t lans[16];
    size_t lan_n = tr_wol_active_lan_interfaces(lans, 16);
    tr_jb_kv_arr_begin(&jb, "lan");
    for (size_t i = 0; i < lan_n; ++i) {
        tr_jb_obj_begin(&jb);
        tr_jb_kv_str(&jb, "mac", lans[i].mac);
        tr_jb_kv_str(&jb, "ip", lans[i].ip);
        tr_jb_kv_str(&jb, "broadcast", lans[i].broadcast);
        tr_jb_kv_str(&jb, "subnet", lans[i].subnet);
        tr_jb_obj_end(&jb);
    }
    tr_jb_arr_end(&jb);

    if (!host->cfg.rdev_mode && !is_direct_req && lan_n > 0) {
        tr_wol_cached_peer_t cached[TR_WOL_MAX_CACHED_PEERS];
        size_t cached_n = tr_wol_cache_load(cached, TR_WOL_MAX_CACHED_PEERS);
        typedef struct {
            const tr_wol_cached_peer_t *entry;
            const tr_lan_iface_t *iface;
            const tr_lan_iface_t *local_lan;
            const char *last_seen;
        } wakeable_row_t;
        wakeable_row_t rows[TR_WOL_MAX_CACHED_PEERS];
        size_t row_n = 0;

        for (size_t i = 0; i < cached_n; ++i) {
            bool is_online = false;
            const char *last_seen = NULL;
            for (size_t p = 0; p < ts_snap.peer_count; ++p) {
                const tr_ts_peer_t *tp = &ts_snap.peers[p];
                bool match = (cached[i].id[0] && tp->id[0] && strcmp(cached[i].id, tp->id) == 0) ||
                             (cached[i].dns[0] && tp->dns[0] && strcmp(cached[i].dns, tp->dns) == 0);
                if (match) {
                    is_online = tp->online;
                    if (tp->last_seen[0] && strncmp(tp->last_seen, "0001-", 5) != 0 &&
                        tp->last_seen_epoch > 0) {
                        last_seen = tp->last_seen;
                    }
                    break;
                }
            }
            if (is_online) continue;
            for (size_t li = 0; li < cached[i].lan_count; ++li) {
                const tr_lan_iface_t *matched_lan = NULL;
                for (size_t k = 0; k < lan_n; ++k) {
                    if (tr_wol_matches_subnet(&lans[k], 1, cached[i].lans[li].subnet, cached[i].lans[li].ip)) {
                        matched_lan = &lans[k];
                        break;
                    }
                }
                if (matched_lan) {
                    rows[row_n].entry = &cached[i];
                    rows[row_n].iface = &cached[i].lans[li];
                    rows[row_n].local_lan = matched_lan;
                    rows[row_n].last_seen = last_seen;
                    row_n++;
                    break;
                }
            }
        }

        if (row_n > 0) {
            for (size_t i = 1; i < row_n; ++i) {
                wakeable_row_t key = rows[i];
                size_t j = i;
                while (j > 0 && strcasecmp(rows[j - 1].entry->name, key.entry->name) > 0) {
                    rows[j] = rows[j - 1];
                    j--;
                }
                rows[j] = key;
            }
            tr_jb_kv_arr_begin(&jb, "wakeablePeers");
            for (size_t i = 0; i < row_n; ++i) {
                const tr_wol_cached_peer_t *e = rows[i].entry;
                const tr_lan_iface_t *ifp = rows[i].iface;
                tr_jb_obj_begin(&jb);
                tr_jb_kv_str(&jb, "id", e->id);
                tr_jb_kv_str(&jb, "name", e->name);
                tr_jb_kv_str(&jb, "mac", ifp->mac);
                const char *bcast = (rows[i].local_lan && rows[i].local_lan->broadcast[0])
                                        ? rows[i].local_lan->broadcast
                                        : ifp->broadcast;
                tr_jb_kv_str(&jb, "broadcast", bcast);
                tr_jb_kv_str(&jb, "subnet", ifp->subnet);
                if (e->device_type[0]) tr_jb_kv_str(&jb, "deviceType", e->device_type);
                if (rows[i].last_seen) tr_jb_kv_str(&jb, "lastSeen", rows[i].last_seen);
                tr_jb_obj_end(&jb);
            }
            tr_jb_arr_end(&jb);
        }
    }

    tr_jb_obj_end(&jb);
    return tr_jb_take(&jb, out_len);
}

void tr_host_handle_status(tr_host_t *host, tailhttp_conn_t *conn,
                           const tailhttp_req_t *req, bool is_direct_req) {
    tr_host_reap_stale_sessions(host);
    size_t jlen = 0;
    char *json = build_status_json(host, req, is_direct_req, &jlen);
    tailhttp_send_json(conn, 200, json, jlen, NULL);
    free(json);
}

#define TR_UPDATE_LAUNCH_COOLDOWN_MS 15000ULL

void tr_host_handle_update_install(tr_host_t *host, tailhttp_conn_t *conn) {
    tr_update_info_t upd;
    bool already_launched = false;

    pthread_mutex_lock(&host->mu);
    uint64_t now = tr_host_now_ms();
    upd = host->update;
    if (upd.available && upd.latest[0]) {
        if (host->update_launching ||
            (host->update_launch_ms > 0 &&
             (now < host->update_launch_ms ||
              now - host->update_launch_ms < TR_UPDATE_LAUNCH_COOLDOWN_MS))) {
            already_launched = true;
        } else {
            host->update_launching = true;
        }
    }
    pthread_mutex_unlock(&host->mu);

    if (!upd.available || !upd.latest[0]) {
        tailhttp_send_error(conn, 409, "No update available.", NULL, false);
        return;
    }

    if (!already_launched) {
        bool ok = tr_update_launch_terminal(upd.latest,
                                            upd.pkg_url[0] ? upd.pkg_url : NULL,
                                            upd.sha256[0] ? upd.sha256 : NULL);
        pthread_mutex_lock(&host->mu);
        host->update_launching = false;
        if (ok) {
            host->update_launch_ms = tr_host_now_ms();
        }
        pthread_mutex_unlock(&host->mu);
        if (!ok) {
            tailhttp_send_error(conn, 500, "Could not open a terminal on the host.", NULL, false);
            return;
        }
    }

    tr_jb_t jb;
    tr_jb_init(&jb, 512);
    tr_jb_obj_begin(&jb);
    tr_jb_kv_bool(&jb, "ok", true);
    tr_jb_kv_bool(&jb, "launched", !already_launched);
    tr_jb_key(&jb, "update");
    write_update_json(&jb, &upd);
    tr_jb_obj_end(&jb);
    size_t jlen = 0;
    char *json = tr_jb_take(&jb, &jlen);
    if (!json) {
        tailhttp_send_error(conn, 500, "Out of memory", NULL, false);
        return;
    }
    tailhttp_send_json(conn, 200, json, jlen, NULL);
    free(json);
}

void tr_host_handle_index_html(tr_host_t *host, tailhttp_conn_t *conn, const tailhttp_req_t *req,
                               bool is_direct_req, bool inline_status, const char *extra_headers) {
    static const char kFrameHeaders[] =
        "X-Frame-Options: DENY\r\n"
        "Content-Security-Policy: frame-ancestors 'none'\r\n";
    char hdr_buf[512];
    const char *base_hdrs = extra_headers ? extra_headers : "Cache-Control: no-store\r\n";
    snprintf(hdr_buf, sizeof(hdr_buf), "%s%s", base_hdrs, kFrameHeaders);

    char idx_path[PATH_MAX];
    snprintf(idx_path, sizeof(idx_path), "%s/index.html", host->web_dir);
    if (!inline_status || strcmp(req->method, "GET") != 0) {
        if (tailhttp_send_file(conn, idx_path, "text/html; charset=utf-8", hdr_buf) != 0) {
            tailhttp_send_error(conn, 404, "Web UI index.html not found", NULL, false);
        }
        return;
    }

    int fd = open(idx_path, O_RDONLY);
    if (fd < 0) {
        tailhttp_send_error(conn, 404, "Web UI index.html not found", NULL, false);
        return;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size <= 0 || st.st_size > 512 * 1024) {
        close(fd);
        tailhttp_send_error(conn, 404, "Web UI index.html not found", NULL, false);
        return;
    }
    char *html = (char *)malloc((size_t)st.st_size + 1);
    if (!html) {
        close(fd);
        tailhttp_send_error(conn, 500, "Out of memory", NULL, false);
        return;
    }
    ssize_t r = read(fd, html, (size_t)st.st_size);
    close(fd);
    if (r != st.st_size) {
        free(html);
        tailhttp_send_error(conn, 500, "Failed to read index.html", NULL, false);
        return;
    }
    html[r] = '\0';

    char *script_pos = strstr(html, "<script");
    if (!script_pos) {
        tailhttp_send_bytes(conn, 200, "text/html; charset=utf-8", html, (size_t)r, hdr_buf);
        free(html);
        return;
    }

    size_t status_len = 0;
    char *status_json = build_status_json(host, req, is_direct_req, &status_len);
    size_t safe_len = 0;
    char *safe_json = status_json ? tr_json_escape_inline_script(status_json, status_len, &safe_len) : NULL;
    free(status_json);

    if (!safe_json) {
        tailhttp_send_bytes(conn, 200, "text/html; charset=utf-8", html, (size_t)r, hdr_buf);
        free(html);
        return;
    }

    const char *prefix = "<script>window.__trInitialStatus=";
    const char *suffix = ";</script>";
    size_t head_len = (size_t)(script_pos - html);
    size_t tail_len = (size_t)r - head_len;
    size_t total = head_len + strlen(prefix) + safe_len + strlen(suffix) + tail_len;
    char *out = (char *)malloc(total + 1);
    if (out) {
        char *w = out;
        memcpy(w, html, head_len); w += head_len;
        memcpy(w, prefix, strlen(prefix)); w += strlen(prefix);
        memcpy(w, safe_json, safe_len); w += safe_len;
        memcpy(w, suffix, strlen(suffix)); w += strlen(suffix);
        memcpy(w, script_pos, tail_len); w += tail_len;
        *w = '\0';
        tailhttp_send_bytes(conn, 200, "text/html; charset=utf-8", out, total, hdr_buf);
        free(out);
    } else {
        tailhttp_send_bytes(conn, 200, "text/html; charset=utf-8", html, (size_t)r, hdr_buf);
    }
    free(safe_json);
    free(html);
}

void tr_host_handle_device(tr_host_t *host, tailhttp_conn_t *conn,
                           const tailhttp_req_t *req, bool is_direct_req) {
    char caller[64];
    tr_host_get_caller_ip(host, req, is_direct_req, caller, sizeof(caller));
    tr_host_reap_stale_sessions(host);
    bool viewing = false;
    char hostname[128] = {0};
    pthread_mutex_lock(&host->mu);
    snprintf(hostname, sizeof(hostname), "%s", host->hostname);
    for (int i = 0; i < TR_MAX_SESSIONS; ++i) {
        if (host->sessions[i] && strcmp(host->sessions[i]->owner, caller) == 0) {
            viewing = true;
            break;
        }
    }
    pthread_mutex_unlock(&host->mu);
    tr_jb_t jb;
    tr_jb_init(&jb, 256);
    tr_jb_obj_begin(&jb);
    tr_jb_kv_str(&jb, "service", "tailremote");
    tr_jb_kv_str(&jb, "name", hostname);
    tr_jb_kv_str(&jb, "deviceType", host->device_type ? host->device_type : "desktop");
    tr_jb_kv_str(&jb, "language", "en");
    tr_jb_kv_bool(&jb, "viewing", viewing);
    if (!is_direct_req) {
        tr_lan_iface_t lans[16];
        size_t lan_n = tr_wol_active_lan_interfaces(lans, 16);
        tr_jb_kv_arr_begin(&jb, "lan");
        for (size_t i = 0; i < lan_n; ++i) {
            tr_jb_obj_begin(&jb);
            tr_jb_kv_str(&jb, "mac", lans[i].mac);
            tr_jb_kv_str(&jb, "ip", lans[i].ip);
            tr_jb_kv_str(&jb, "broadcast", lans[i].broadcast);
            tr_jb_kv_str(&jb, "subnet", lans[i].subnet);
            tr_jb_obj_end(&jb);
        }
        tr_jb_arr_end(&jb);
    }
    tr_jb_obj_end(&jb);
    size_t jlen = 0;
    char *json = tr_jb_take(&jb, &jlen);
    tailhttp_send_json(conn, 200, json, jlen, NULL);
    free(json);
}

void tr_host_handle_wake(tr_host_t *host, tailhttp_conn_t *conn,
                         const tailhttp_req_t *req, bool is_direct_req, bool local) {
    if (is_direct_req) {
        tailhttp_send_error(conn, 403, "Tailnet access required.", NULL, false);
        return;
    }
    tr_jv_t *body = tr_json_parse(req->body ? req->body : "", req->body_len);
    if (!body || !tr_jv_is_obj(body)) {
        tr_json_free(body);
        tailhttp_send_error(conn, 400, "Invalid JSON body.", NULL, false);
        return;
    }
    const char *raw_peer = local ? tr_jv_str(tr_jv_get(body, "peer"), NULL) : NULL;
    const char *raw_mac = tr_jv_str(tr_jv_get(body, "mac"), NULL);
    const char *raw_bcast = tr_jv_str(tr_jv_get(body, "broadcast"), NULL);
    char peer_query[256] = {0};
    char mac_in[32] = {0};
    char bcast_in[16] = {0};
    if (raw_peer && raw_peer[0]) snprintf(peer_query, sizeof(peer_query), "%s", raw_peer);
    if (raw_mac && raw_mac[0]) snprintf(mac_in, sizeof(mac_in), "%s", raw_mac);
    if (raw_bcast && raw_bcast[0]) snprintf(bcast_in, sizeof(bcast_in), "%s", raw_bcast);
    tr_json_free(body);

    tr_lan_iface_t lans[16];
    size_t lan_n = tr_wol_active_lan_interfaces(lans, 16);

    char hostname[128] = {0};
    pthread_mutex_lock(&host->mu);
    snprintf(hostname, sizeof(hostname), "%s", host->hostname);
    uint16_t https_port = host->cfg.https_port;
    pthread_mutex_unlock(&host->mu);

    tr_wol_wake_result_t wr;
    memset(&wr, 0, sizeof(wr));

    if (peer_query[0]) {
        tr_wol_cached_peer_t cached_list[TR_WOL_MAX_CACHED_PEERS];
        size_t cached_n = tr_wol_cache_load(cached_list, TR_WOL_MAX_CACHED_PEERS);
        tr_wol_cached_peer_t found;
        bool has_cached = tr_wol_cache_find_query(cached_list, cached_n, peer_query, &found);
        tr_lan_iface_t target_ifaces[TR_WOL_MAX_PEER_LANS];
        size_t target_n = has_cached
                              ? tr_wol_resolve_interfaces(peer_query, &found, target_ifaces, TR_WOL_MAX_PEER_LANS)
                              : 0;

        if (target_n > 0) {
            bool needs_relay = false;
            for (size_t i = 0; i < target_n; ++i) {
                bool is_local = (!target_ifaces[i].subnet[0] && !target_ifaces[i].ip[0]) ||
                                tr_wol_matches_subnet(lans, lan_n, target_ifaces[i].subnet, target_ifaces[i].ip);
                if (!is_local) {
                    needs_relay = true;
                    break;
                }
            }
            int64_t wake_deadline_ms = (int64_t)tr_host_now_ms() + TR_WOL_WAKE_DEADLINE_MS;
            tr_wol_online_peer_t online_peers[TR_WOL_MAX_CACHED_PEERS];
            size_t online_n = 0;
            if (needs_relay) {
                tr_ts_status_t fresh_ts;
                if (tr_tailscale_query(&fresh_ts, https_port) == 0) {
                    pthread_mutex_lock(&host->mu);
                    host->ts = fresh_ts;
                    pthread_mutex_unlock(&host->mu);
                } else {
                    pthread_mutex_lock(&host->mu);
                    fresh_ts = host->ts;
                    pthread_mutex_unlock(&host->mu);
                }
                const char *ids[TR_TS_MAX_PEERS];
                const char *names[TR_TS_MAX_PEERS];
                const char *dns_list[TR_TS_MAX_PEERS];
                size_t cand_n = 0;
                for (size_t i = 0; i < fresh_ts.peer_count && cand_n < TR_TS_MAX_PEERS; ++i) {
                    const tr_ts_peer_t *tp = &fresh_ts.peers[i];
                    if (!tp->online || !tp->dns[0]) continue;
                    if (tp->os[0] && (strcasecmp(tp->os, "ios") == 0 || strcasecmp(tp->os, "android") == 0)) {
                        continue;
                    }
                    ids[cand_n] = tp->id;
                    names[cand_n] = tp->hostname;
                    dns_list[cand_n] = tp->dns;
                    cand_n++;
                }
                if (cand_n > 0) {
                    int64_t probe_deadline = (int64_t)tr_host_now_ms() + (TR_WOL_WAKE_DEADLINE_MS / 2);
                    if (probe_deadline > wake_deadline_ms - 2500) {
                        probe_deadline = wake_deadline_ms - 2500;
                    }
                    online_n = tr_wol_probe_online_peers_deadline(ids, names, dns_list, cand_n,
                                                                  probe_deadline,
                                                                  online_peers, TR_WOL_MAX_CACHED_PEERS);
                }
            }
            tr_wol_wake_interfaces_deadline(target_ifaces, target_n, bcast_in[0] ? bcast_in : NULL,
                                            online_peers, online_n, hostname, lans, lan_n,
                                            NULL, NULL, NULL, wake_deadline_ms, &wr);
            if (!wr.ok) {
                tailhttp_send_error(conn, wr.http_status ? wr.http_status : 500,
                                    wr.error[0] ? wr.error : "Could not send Wake-on-LAN packet.",
                                    NULL, false);
                return;
            }
        } else {
            char norm_mac[18];
            if (!tr_wol_normalize_mac(peer_query, norm_mac)) {
                char emsg[320];
                snprintf(emsg, sizeof(emsg), "No cached MAC address found for '%s'.", peer_query);
                tailhttp_send_error(conn, 404, emsg, NULL, false);
                return;
            }
            char err[192] = {0};
            int status = 500;
            if (tr_wol_send_magic_packet(norm_mac, bcast_in[0] ? bcast_in : NULL,
                                         lans, lan_n, err, sizeof(err), &status) != 0) {
                tailhttp_send_error(conn, status,
                                    err[0] ? err : "Could not send Wake-on-LAN packet.",
                                    NULL, false);
                return;
            }
            wr.ok = true;
            wr.relayed = false;
            snprintf(wr.mac, sizeof(wr.mac), "%s", norm_mac);
            snprintf(wr.via, sizeof(wr.via), "%s", hostname);
        }
    } else {
        char norm_mac[18];
        if (!tr_wol_normalize_mac(mac_in, norm_mac)) {
            tailhttp_send_error(conn, 400, "Invalid MAC address. Expected XX:XX:XX:XX:XX:XX.",
                                NULL, false);
            return;
        }
        char err[192] = {0};
        int status = 500;
        if (tr_wol_send_magic_packet(norm_mac, bcast_in[0] ? bcast_in : NULL,
                                     lans, lan_n, err, sizeof(err), &status) != 0) {
            tailhttp_send_error(conn, status,
                                err[0] ? err : "Could not send Wake-on-LAN packet.",
                                NULL, false);
            return;
        }
        wr.ok = true;
        wr.relayed = false;
        snprintf(wr.mac, sizeof(wr.mac), "%s", norm_mac);
        snprintf(wr.via, sizeof(wr.via), "%s", hostname);
    }

    tr_jb_t jb;
    tr_jb_init(&jb, 192);
    tr_jb_obj_begin(&jb);
    tr_jb_kv_bool(&jb, "ok", true);
    tr_jb_kv_str(&jb, "mac", wr.mac);
    tr_jb_kv_str(&jb, "via", wr.via);
    tr_jb_kv_bool(&jb, "relayed", wr.relayed);
    tr_jb_obj_end(&jb);
    size_t jlen = 0;
    char *json = tr_jb_take(&jb, &jlen);
    tailhttp_send_json(conn, 200, json, jlen, NULL);
    free(json);
}
