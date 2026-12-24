#include "tr_host_internal.h"
#include "util/tr_curl.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static bool check_peer_reverse_control(const char *peer_dns, uint16_t https_port, bool switch_direction) {
    if (!peer_dns || !peer_dns[0]) return false;
    const tr_curl_api_t *curl = tr_curl_get();
    if (!curl) return false;

    void *easy = curl->easy_init();
    if (!easy) return false;

    char origin[320];
    char url[384];
    if (https_port == 443) {
        snprintf(origin, sizeof(origin), "https://%s", peer_dns);
    } else {
        snprintf(origin, sizeof(origin), "https://%s:%u", peer_dns, (unsigned)https_port);
    }
    snprintf(url, sizeof(url), "%s/api/control-state", origin);

    char resp_buf[512];
    resp_buf[0] = '\0';
    tr_curl_buf_t resp = { .buf = resp_buf, .cap = sizeof(resp_buf), .len = 0 };
    void *hdrs = NULL;

    (void)curl->easy_setopt(easy, TR_CURLOPT_URL, url);
    (void)curl->easy_setopt(easy, TR_CURLOPT_PROXY, "");
    (void)curl->easy_setopt(easy, TR_CURLOPT_NOSIGNAL, 1L);
    (void)curl->easy_setopt(easy, TR_CURLOPT_TIMEOUT_MS, 3000L);
    (void)curl->easy_setopt(easy, TR_CURLOPT_CONNECTTIMEOUT_MS, 2000L);
    (void)curl->easy_setopt(easy, TR_CURLOPT_WRITEFUNCTION, tr_curl_write_buf_cb);
    (void)curl->easy_setopt(easy, TR_CURLOPT_WRITEDATA, &resp);

    if (switch_direction) {
        char origin_hdr[352];
        snprintf(origin_hdr, sizeof(origin_hdr), "Origin: %s", origin);
        hdrs = curl->slist_append(hdrs, origin_hdr);
        (void)curl->easy_setopt(easy, TR_CURLOPT_POST, 1L);
        (void)curl->easy_setopt(easy, TR_CURLOPT_POSTFIELDSIZE, 0L);
        (void)curl->easy_setopt(easy, TR_CURLOPT_HTTPHEADER, hdrs);
    }

    bool viewing = false;
    if (curl->easy_perform(easy) == 0) {
        long code = 0;
        (void)curl->easy_getinfo(easy, TR_CURLINFO_RESPONSE_CODE, &code);
        if (code == 200 && resp.len > 0) {
            tr_jv_t *root = tr_json_parse(resp.buf, resp.len);
            if (tr_jv_is_obj(root)) {
                viewing = tr_jv_bool(tr_jv_get(root, "viewing"), false);
            }
            tr_json_free(root);
        }
    }

    if (hdrs) curl->slist_free_all(hdrs);
    curl->easy_cleanup(easy);
    return viewing && !switch_direction;
}

static void release_pending_offer_locked(tr_host_t *host, uint64_t offer_id,
                                         bool *out_invalidated, bool *out_replaced) {
    bool invalidated = false;
    bool replaced = false;
    for (int i = 0; i < TR_MAX_SESSIONS; ++i) {
        if (host->pending_offers_list[i].active && host->pending_offers_list[i].id == offer_id) {
            invalidated = host->pending_offers_list[i].invalidated;
            replaced = host->pending_offers_list[i].replaced;
            memset(&host->pending_offers_list[i], 0, sizeof(host->pending_offers_list[i]));
            if (host->pending_offers > 0) host->pending_offers--;
            if (out_invalidated) *out_invalidated = invalidated;
            if (out_replaced) *out_replaced = replaced;
            return;
        }
    }
    if (out_invalidated) *out_invalidated = true;
    if (out_replaced) *out_replaced = false;
}

static void release_pending_offer(tr_host_t *host, uint64_t offer_id) {
    if (!host) return;
    pthread_mutex_lock(&host->mu);
    release_pending_offer_locked(host, offer_id, NULL, NULL);
    bool need_wake = tr_host_update_idle_state_locked(host);
    pthread_mutex_unlock(&host->mu);
    if (need_wake) tr_host_wake_reaper(host);
}

static bool is_desktop_peer_os(const char *os) {
    if (!os || !os[0]) return false;
    return strcasecmp(os, "macos") == 0 ||
           strcasecmp(os, "windows") == 0 ||
           strcasecmp(os, "linux") == 0;
}

void tr_host_handle_offer(tr_host_t *host, tailhttp_conn_t *conn, const tailhttp_req_t *req,
                          bool is_direct_req, uint64_t offer_direct_gen) {
    if (!is_direct_req && !host->cfg.allow_local_offer && tr_host_is_local_request(host, req, is_direct_req)) {
        tailhttp_send_error(conn, 403, "Open TailRemote from another tailnet device", NULL, false);
        return;
    }
    tr_jv_t *body = tr_json_parse(req->body ? req->body : "", req->body_len);
    if (!tr_jv_is_obj(body)) {
        tr_json_free(body);
        tailhttp_send_error(conn, 400, "Invalid JSON body", NULL, false);
        return;
    }

    const char *offer_sdp = tr_jv_str(tr_jv_get(body, "sdp"), NULL);
    const char *display_id = tr_jv_str(tr_jv_get(body, "displayID"), NULL);
    if (!offer_sdp || !offer_sdp[0] || !display_id || !display_id[0]) {
        tr_json_free(body);
        tailhttp_send_error(conn, 400, "Missing sdp or displayID", NULL, false);
        return;
    }

    int fps = 60;
    uint32_t max_bps = 50000000u;
    const tr_jv_t *fps_v = tr_jv_get(body, "fps");
    if (fps_v && !tr_host_parse_valid_fps(fps_v, &fps)) {
        tr_json_free(body);
        tailhttp_send_error(conn, 400, "Unsupported frame rate", NULL, false);
        return;
    }
    if (!tr_host_parse_bitrate_limit(body, &max_bps)) {
        tr_json_free(body);
        tailhttp_send_error(conn, 400, "Invalid maxBitrateMbps", NULL, false);
        return;
    }
    bool want_audio = tr_jv_bool(tr_jv_get(body, "audio"), false);
    bool show_cursor = tr_jv_bool(tr_jv_get(body, "showCursor"), false);
    bool switch_direction = tr_jv_bool(tr_jv_get(body, "switchDirection"), false);
    char client_id[65] = {0};
    const char *raw_cid = tr_jv_str(tr_jv_get(body, "clientId"), NULL);
    if (raw_cid) {
        while (*raw_cid == ' ' || *raw_cid == '\t' || *raw_cid == '\r' || *raw_cid == '\n') raw_cid++;
        size_t cid_len = strlen(raw_cid);
        while (cid_len > 0 && (raw_cid[cid_len - 1] == ' ' || raw_cid[cid_len - 1] == '\t' ||
                               raw_cid[cid_len - 1] == '\r' || raw_cid[cid_len - 1] == '\n')) {
            cid_len--;
        }
        if (cid_len > sizeof(client_id) - 1) cid_len = sizeof(client_id) - 1;
        if (cid_len > 0) {
            memcpy(client_id, raw_cid, cid_len);
            client_id[cid_len] = '\0';
        }
    }
    const char *codec_req = tr_jv_str(tr_jv_get(body, "codec"), "");
    const char *pref_codec = tr_jv_str(tr_jv_get(body, "preferredCodec"), "");
    int hevc_level = 0;
    const tr_jv_t *hlv = tr_jv_get(body, "hevcLevel");
    if (tr_jv_is_int(hlv)) {
        int lvl = (int)tr_jv_i64(hlv, 0);
        if (tr_capture_fit_is_valid_hevc_level(lvl)) hevc_level = lvl;
    }
    uint32_t max_capture_w = 0;
    uint32_t max_capture_h = 0;
    const tr_jv_t *mwv = tr_jv_get(body, "maxWidth");
    const tr_jv_t *mhv = tr_jv_get(body, "maxHeight");
    if (tr_jv_is_int(mwv) && tr_jv_is_int(mhv)) {
        int64_t mw = tr_jv_i64(mwv, 0);
        int64_t mh = tr_jv_i64(mhv, 0);
        if (mw >= 320 && mh >= 320 && mw <= 16384 && mh <= 16384) {
            max_capture_w = (uint32_t)mw;
            max_capture_h = (uint32_t)mh;
        }
    }

    char owner[64];
    tr_host_get_caller_ip(host, req, is_direct_req, owner, sizeof(owner));

    /* Check capacity and reserve pending offer before reverse-control probe and display enumeration */
    tr_host_reap_stale_sessions(host);

    bool has_slot = false;
    bool is_stopping = false;
    bool direct_revoked = false;
    uint64_t offer_id = 0;
    pthread_mutex_lock(&host->vdisp_mu);
    pthread_mutex_lock(&host->mu);
    is_stopping = host->stopping;
    if (is_direct_req &&
        ((!host->cfg.direct_mode && !host->direct_http) ||
         host->direct_auth_gen != offer_direct_gen)) {
        direct_revoked = true;
    }
    if (!is_stopping && !direct_revoked) {
        int sess_slot = -1;
        int pend_slot = -1;
        bool replaceable = false;
        for (int i = 0; i < TR_MAX_SESSIONS; ++i) {
            if (!host->sessions[i] && sess_slot < 0) sess_slot = i;
            if (client_id[0] && host->sessions[i] && strcmp(host->sessions[i]->client_id, client_id) != 0) {
                replaceable = true;
            }
            if (!host->pending_offers_list[i].active && pend_slot < 0) pend_slot = i;
        }
        if ((sess_slot >= 0 || replaceable) && pend_slot >= 0) {
            has_slot = true;
            offer_id = ++host->next_pending_offer_id;
            host->pending_offers_list[pend_slot].active = true;
            host->pending_offers_list[pend_slot].id = offer_id;
            snprintf(host->pending_offers_list[pend_slot].owner,
                     sizeof(host->pending_offers_list[pend_slot].owner), "%s", owner);
            snprintf(host->pending_offers_list[pend_slot].client_id,
                     sizeof(host->pending_offers_list[pend_slot].client_id), "%s", client_id);
            host->pending_offers_list[pend_slot].invalidated = false;
            host->pending_offers_list[pend_slot].replaced = false;
            host->pending_offers++;
            host->vdisp.idle_since_ms = 0;
        }
    }
    pthread_mutex_unlock(&host->mu);
    pthread_mutex_unlock(&host->vdisp_mu);

    if (is_stopping || direct_revoked || !has_slot) {
        tr_json_free(body);
        if (direct_revoked) {
            tailhttp_send_error(conn, 401, "Direct Network token revoked", NULL, false);
        } else {
            tailhttp_send_error(conn, is_stopping ? 503 : 429,
                                is_stopping ? "Host shutting down" : "Host session limit reached",
                                NULL, false);
        }
        return;
    }

    if (!is_direct_req && !host->cfg.direct_mode) {
        char peer_dns[256] = {0};
        uint16_t https_port = host->cfg.https_port;
        pthread_mutex_lock(&host->mu);
        bool is_self = (host->ts.ipv4[0] && strcmp(host->ts.ipv4, owner) == 0) ||
                       (host->ts.ipv6[0] && strcmp(host->ts.ipv6, owner) == 0);
        if (!is_self && host->ts.running) {
            for (size_t i = 0; i < host->ts.peer_count; ++i) {
                const tr_ts_peer_t *p = &host->ts.peers[i];
                bool ip_match = (p->ipv4[0] && strcmp(p->ipv4, owner) == 0) ||
                                (p->ipv6[0] && strcmp(p->ipv6, owner) == 0);
                if (ip_match && p->dns[0] && is_desktop_peer_os(p->os)) {
                    snprintf(peer_dns, sizeof(peer_dns), "%s", p->dns);
                    break;
                }
            }
        }
        pthread_mutex_unlock(&host->mu);
        if (peer_dns[0] && check_peer_reverse_control(peer_dns, https_port, switch_direction)) {
            release_pending_offer(host, offer_id);
            tr_json_free(body);
            tailhttp_send_error(conn, 409, "The other desktop is controlling this one.",
                                "reverse-control", false);
            return;
        }
    }

    /* Verify display exists */
    tr_display_t displays[TR_MAX_DISPLAYS];
    int dcount = tr_capture_list_displays(displays, TR_MAX_DISPLAYS);
    bool disp_found = false;
    for (int i = 0; i < dcount; ++i) {
        if (strcmp(displays[i].id, display_id) == 0) {
            disp_found = true;
            break;
        }
    }
    if (!disp_found) {
        release_pending_offer(host, offer_id);
        tr_json_free(body);
        tailhttp_send_error(conn, 404, "Display unavailable", NULL, false);
        return;
    }

    /* Collect host IPs for ICE answer */
    char ip_storage[8][64];
    const char *host_ips[8];
    size_t ip_count = 0;
    char ts_ipv4[64] = {0};
    if (!is_direct_req) {
        pthread_mutex_lock(&host->mu);
        snprintf(ts_ipv4, sizeof(ts_ipv4), "%s", host->ts.ipv4);
        pthread_mutex_unlock(&host->mu);
    }
    if (!is_direct_req && ts_ipv4[0]) {
        snprintf(ip_storage[ip_count], 64, "%s", ts_ipv4);
        host_ips[ip_count] = ip_storage[ip_count];
        ip_count++;
    } else {
        size_t n = tr_tailscale_local_ipv4s(ip_storage, 7);
        for (size_t i = 0; i < n; ++i) {
            host_ips[ip_count] = ip_storage[i];
            ip_count++;
        }
        if (ip_count == 0) {
            snprintf(ip_storage[0], 64, "127.0.0.1");
            host_ips[0] = ip_storage[0];
            ip_count = 1;
        }
    }

    tr_session_t *s = (tr_session_t *)calloc(1, sizeof(*s));
    if (!s) {
        release_pending_offer(host, offer_id);
        tr_json_free(body);
        tailhttp_send_error(conn, 500, "Out of memory", NULL, false);
        return;
    }
    s->in_use = true;
    if (!tr_host_generate_random_hex(s->id, 16)) {
        free(s);
        release_pending_offer(host, offer_id);
        tr_json_free(body);
        tailhttp_send_error(conn, 500, "Failed to initialize session", NULL, false);
        return;
    }
    snprintf(s->owner, sizeof(s->owner), "%s", owner);
    snprintf(s->client_id, sizeof(s->client_id), "%s", client_id);
    snprintf(s->display_id, sizeof(s->display_id), "%s", display_id);
    snprintf(s->host_ip, sizeof(s->host_ip), "%s", host_ips[0]);
    s->direct = is_direct_req;
    s->fps = fps;
    s->max_bitrate_bps = max_bps;
    s->target_bitrate_bps = max_bps > 12000000u ? 12000000u : max_bps;
    s->show_cursor = show_cursor;
    s->audio_enabled = want_audio;
    s->host = host;
    s->created_ms = tr_host_now_ms();
    pthread_mutex_init(&s->media_mu, NULL);
    atomic_init(&s->force_idr, true);
    atomic_init(&s->connected, false);
    atomic_init(&s->pacer_active, false);
    atomic_init(&s->tearing_down, false);
    atomic_init(&s->codec_mismatch, false);
    atomic_init(&s->pending_bitrate_bps, 0u);
    atomic_init(&s->pending_bitrate_dirty, false);
    atomic_init(&s->frames_encoded, 0);
    atomic_init(&s->disconnected_ms, 0);
    s->input = tr_input_create_for_display(s->display_id);

    s->rtc = tr_host_create_rtc(s);
    if (!s->rtc) {
        tr_host_teardown_session_resources(s);
        release_pending_offer(host, offer_id);
        tr_json_free(body);
        tailhttp_send_error(conn, 500, "TailRTC initialization failed", NULL, false);
        return;
    }

    const char *want_codec = codec_req[0] ? codec_req : (pref_codec[0] ? pref_codec : "H264");
    if ((strcasecmp(want_codec, "H265") == 0 || strcasecmp(want_codec, "HEVC") == 0) &&
        tr_encoder_supports_hevc()) {
        tailrtc_set_preferred_codec(s->rtc, "H265");
    } else {
        tailrtc_set_preferred_codec(s->rtc, "H264");
    }

    char answer_sdp[16384];
    int rc = tailrtc_handle_offer(s->rtc, offer_sdp, host_ips, ip_count,
                                  answer_sdp, sizeof(answer_sdp));
    tr_json_free(body);

    if (rc != 0) {
        pthread_mutex_lock(&host->mu);
        snprintf(host->last_session_error, sizeof(host->last_session_error),
                 "tailrtc_handle_offer failed (%d)", rc);
        pthread_mutex_unlock(&host->mu);
        tr_host_teardown_session_resources(s);
        release_pending_offer(host, offer_id);
        tailhttp_send_error(conn, 400, "SDP offer negotiation failed", NULL, false);
        return;
    }

    tailrtc_stats_t rstats;
    tailrtc_get_stats(s->rtc, &rstats);
    s->codec = (rstats.negotiated_codec == TAILRTC_CODEC_H265) ? TR_CODEC_HEVC : TR_CODEC_H264;
    s->capture_limits = (s->codec == TR_CODEC_HEVC)
        ? tr_capture_fit_resolve_hevc(rstats.negotiated_fmtp, hevc_level)
        : tr_capture_fit_resolve_h264(rstats.negotiated_profile_level_id);
    s->max_capture_width = max_capture_w;
    s->max_capture_height = max_capture_h;

    tr_capture_t *new_cap = tr_host_create_capture(s);
    if (!new_cap || tr_capture_start(new_cap) != 0) {
        if (new_cap) tr_capture_destroy(new_cap);
        pthread_mutex_lock(&host->mu);
        snprintf(host->last_session_error, sizeof(host->last_session_error),
                 "Wayland capture failed to start");
        pthread_mutex_unlock(&host->mu);
        tr_host_teardown_session_resources(s);
        release_pending_offer(host, offer_id);
        tailhttp_send_error(conn, 500, "Screen capture failed to start", NULL, false);
        return;
    }
    pthread_mutex_lock(&s->media_mu);
    s->cap = new_cap;
    if (atomic_load(&s->connected)) {
        tr_capture_request_settle(new_cap);
    }
    pthread_mutex_unlock(&s->media_mu);
    if (s->input) {
        tr_input_set_portal_session(s->input, tr_capture_get_portal_session(new_cap));
    }

    if (want_audio && rstats.audio_enabled) {
        tr_host_start_audio(s);
    }

    char sid_copy[40];
    snprintf(sid_copy, sizeof(sid_copy), "%s", s->id);

    bool published = false;
    bool stopping_now = false;
    bool offer_invalidated = false;
    bool offer_replaced = false;
    direct_revoked = false;
    bool need_wake = false;
    tr_session_t *displaced[TR_MAX_SESSIONS];
    int displaced_count = 0;
    pthread_mutex_lock(&host->mu);
    stopping_now = host->stopping;
    release_pending_offer_locked(host, offer_id, &offer_invalidated, &offer_replaced);
    if (is_direct_req &&
        ((!host->cfg.direct_mode && !host->direct_http) ||
         host->direct_auth_gen != offer_direct_gen)) {
        direct_revoked = true;
    }
    if (!stopping_now && !direct_revoked && !offer_invalidated && !offer_replaced) {
        if (s->client_id[0]) {
            for (int i = 0; i < TR_MAX_SESSIONS; ++i) {
                tr_session_t *existing = host->sessions[i];
                if (existing && strcmp(existing->client_id, s->client_id) != 0) {
                    tr_host_detach_session_locked(host, existing);
                    displaced[displaced_count++] = existing;
                }
                pending_offer_t *po = &host->pending_offers_list[i];
                if (po->active && strcmp(po->client_id, s->client_id) != 0) {
                    po->replaced = true;
                }
            }
        }
        for (int i = 0; i < TR_MAX_SESSIONS; ++i) {
            if (!host->sessions[i]) {
                s->created_ms = tr_host_now_ms();
                host->sessions[i] = s;
                tr_vdisp_on_session_attached(&host->vdisp, s->display_id);
                published = true;
                tr_host_refresh_idle_inhibit_locked(host);
                break;
            }
        }
    }
    if (!published) {
        need_wake = tr_host_update_idle_state_locked(host);
    }
    pthread_mutex_unlock(&host->mu);
    if (published || displaced_count > 0) tr_host_sync_sleep_inhibit(host);
    for (int i = 0; i < displaced_count; ++i) {
        if (displaced[i]->rtc) {
            tailrtc_send_datachannel(displaced[i]->rtc, "session-replaced", 16);
        }
        tr_host_teardown_session_resources(displaced[i]);
    }
    if (need_wake) tr_host_wake_reaper(host);

    if (!published) {
        tr_host_teardown_session_resources(s);
        if (direct_revoked) {
            tailhttp_send_error(conn, 401, "Direct Network token revoked", NULL, false);
        } else if (offer_invalidated) {
            tailhttp_send_error(conn, 409, "The other desktop is controlling this one.",
                                "reverse-control", false);
        } else if (offer_replaced) {
            tailhttp_send_error(conn, 404, "Session closed", NULL, false);
        } else {
            tailhttp_send_error(conn, stopping_now ? 503 : 429,
                                stopping_now ? "Host shutting down" : "Host session limit reached",
                                NULL, false);
        }
        return;
    }

    tr_jb_t jb;
    tr_jb_init(&jb, strlen(answer_sdp) + 128);
    tr_jb_obj_begin(&jb);
    tr_jb_kv_str(&jb, "sessionID", sid_copy);
    tr_jb_kv_str(&jb, "sdp", answer_sdp);
    tr_jb_obj_end(&jb);
    size_t jlen = 0;
    char *json = tr_jb_take(&jb, &jlen);
    tailhttp_send_json(conn, 200, json, jlen, NULL);
    free(json);
}
