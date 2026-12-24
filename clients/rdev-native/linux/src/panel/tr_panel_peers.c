#include "tr_panel_internal.h"
#include "tr_json.h"
#include "util/tr_curl.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

static bool is_desktop_os(const char *os) {
    if (!os || !os[0]) return true;
    if (strcasecmp(os, "ios") == 0 || strcasecmp(os, "android") == 0) {
        return false;
    }
    return strcasecmp(os, "macos") == 0 ||
           strcasecmp(os, "windows") == 0 ||
           strcasecmp(os, "linux") == 0;
}

static int compare_panel_peers(const void *va, const void *vb) {
    const tr_panel_peer_t *a = (const tr_panel_peer_t *)va;
    const tr_panel_peer_t *b = (const tr_panel_peer_t *)vb;
    if (a->online != b->online) return a->online ? -1 : 1;
    if (a->online) {
        if (a->is_relayed != b->is_relayed) return a->is_relayed ? 1 : -1;
        bool a_lat = (a->latency_ms >= 0);
        bool b_lat = (b->latency_ms >= 0);
        if (a_lat != b_lat) return a_lat ? -1 : 1;
        if (a_lat && a->latency_ms != b->latency_ms) {
            return (a->latency_ms < b->latency_ms) ? -1 : 1;
        }
    }
    return strcasecmp(a->hostname, b->hostname);
}

typedef struct {
    tr_ts_peer_t ts_peer;
    char probe_url[340];
} tr_probe_meta_t;

static size_t probe_peers_discover(atomic_bool *stop_flag,
                                   tr_panel_peer_t *out_peers, size_t max_peers) {
    if (!out_peers || max_peers == 0) return 0;

    tr_ts_status_t ts;
    if (tr_tailscale_query(&ts, TR_TS_DEFAULT_HTTPS_PORT) != 0) {
        return 0;
    }

    tr_wol_cached_peer_t wol_updates[TR_WOL_MAX_CACHED_PEERS];
    size_t wol_update_count = 0;

    tr_probe_meta_t meta[TR_TS_MAX_PEERS];
    size_t job_count = 0;

    for (size_t i = 0; i < ts.peer_count && job_count < TR_TS_MAX_PEERS; ++i) {
        const tr_ts_peer_t *tp = &ts.peers[i];
        if (!is_desktop_os(tp->os)) continue;
        if (!tp->online) continue;
        const char *host = tp->dns[0] ? tp->dns : tp->ipv4;
        if (!host[0]) continue;

        tr_probe_meta_t *m = &meta[job_count++];
        memset(m, 0, sizeof(*m));
        m->ts_peer = *tp;
        snprintf(m->probe_url, sizeof(m->probe_url), "https://%s:%u/api/device",
                 host, (unsigned)TR_TS_DEFAULT_HTTPS_PORT);
    }

    tr_curl_probe_item_t *items = NULL;
    if (job_count > 0 && (!stop_flag || !atomic_load(stop_flag))) {
        items = (tr_curl_probe_item_t *)calloc(job_count, sizeof(*items));
        if (items) {
            for (size_t i = 0; i < job_count; ++i) {
                items[i].url = meta[i].probe_url;
            }
            tr_curl_probe_opts_t opts = {
                .max_concurrent = 16,
                .timeout_ms = 2200,
                .connect_timeout_ms = 1500,
                .deadline_ms = 0,
                .stop_flag = stop_flag,
                .measure_latency = true,
            };
            (void)tr_curl_probe_urls(items, job_count, &opts);
        }
    }

    if (stop_flag && atomic_load(stop_flag)) {
        free(items);
        return 0;
    }

    size_t out_count = 0;
    bool any_online = false;

    for (size_t i = 0; items && i < job_count && out_count < max_peers; ++i) {
        const tr_probe_meta_t *m = &meta[i];
        const tr_curl_probe_item_t *it = &items[i];
        if (!it->ok || it->http_code != 200 || it->body_len == 0) continue;

        tr_jv_t *root = tr_json_parse(it->body, it->body_len);
        if (!tr_jv_is_obj(root)) {
            tr_json_free(root);
            continue;
        }
        const char *svc = tr_jv_str(tr_jv_get(root, "service"), "");
        if (strcmp(svc, "tailremote") != 0) {
            tr_json_free(root);
            continue;
        }

        const char *name = tr_jv_str(tr_jv_get(root, "name"), "");
        const char *dev_type = tr_jv_str(tr_jv_get(root, "deviceType"), "desktop");
        bool viewing = tr_jv_bool(tr_jv_get(root, "viewing"), false);

        tr_panel_peer_t *dst = &out_peers[out_count++];
        memset(dst, 0, sizeof(*dst));
        snprintf(dst->id, sizeof(dst->id), "%s", m->ts_peer.id);
        tr_tailscale_resolve_peer_name(name, m->ts_peer.dns, m->ts_peer.hostname,
                                       dst->hostname, sizeof(dst->hostname));
        snprintf(dst->dns, sizeof(dst->dns), "%s", m->ts_peer.dns);
        snprintf(dst->ipv4, sizeof(dst->ipv4), "%s", m->ts_peer.ipv4);
        snprintf(dst->ipv6, sizeof(dst->ipv6), "%s", m->ts_peer.ipv6);
        if (m->ts_peer.dns[0]) {
            snprintf(dst->url, sizeof(dst->url), "https://%s:%u",
                     m->ts_peer.dns, (unsigned)TR_TS_DEFAULT_HTTPS_PORT);
        } else if (m->ts_peer.ipv4[0]) {
            snprintf(dst->url, sizeof(dst->url), "https://%s:%u",
                     m->ts_peer.ipv4, (unsigned)TR_TS_DEFAULT_HTTPS_PORT);
        }
        snprintf(dst->relay, sizeof(dst->relay), "%s", m->ts_peer.relay);
        dst->online = true;
        dst->viewing = viewing;
        dst->is_relayed = (m->ts_peer.cur_addr[0] == '\0' && m->ts_peer.relay[0] != '\0');
        dst->is_desktop = (strcasecmp(dev_type, "laptop") != 0);
        dst->latency_ms = it->latency_ms;
        dst->last_seen_epoch = m->ts_peer.last_seen_epoch;
        any_online = true;

        const tr_jv_t *lan = tr_jv_get(root, "lan");
        if (tr_jv_is_arr(lan) && tr_jv_len(lan) > 0) {
            tr_wol_cached_peer_t entry;
            memset(&entry, 0, sizeof(entry));
            snprintf(entry.id, sizeof(entry.id), "%s", dst->id);
            snprintf(entry.dns, sizeof(entry.dns), "%s", dst->dns);
            snprintf(entry.name, sizeof(entry.name), "%s", dst->hostname);
            snprintf(entry.host_name, sizeof(entry.host_name), "%s",
                     name[0] ? name : m->ts_peer.hostname);
            snprintf(entry.device_type, sizeof(entry.device_type), "%s",
                     dev_type[0] ? dev_type : "desktop");
            entry.updated_at = (int64_t)time(NULL);
            size_t ln = tr_jv_len(lan);
            for (size_t li = 0; li < ln && entry.lan_count < TR_WOL_MAX_PEER_LANS; ++li) {
                const tr_jv_t *item = tr_jv_at(lan, li);
                if (!tr_jv_is_obj(item)) continue;
                const char *raw_mac = tr_jv_str(tr_jv_get(item, "mac"), "");
                char norm_mac[18];
                if (!tr_wol_normalize_mac(raw_mac, norm_mac)) continue;
                tr_lan_iface_t *wl = &entry.lans[entry.lan_count++];
                memset(wl, 0, sizeof(*wl));
                snprintf(wl->mac, sizeof(wl->mac), "%s", norm_mac);
                snprintf(wl->ip, sizeof(wl->ip), "%s", tr_jv_str(tr_jv_get(item, "ip"), ""));
                snprintf(wl->broadcast, sizeof(wl->broadcast), "%s",
                         tr_jv_str(tr_jv_get(item, "broadcast"), ""));
                snprintf(wl->subnet, sizeof(wl->subnet), "%s",
                         tr_jv_str(tr_jv_get(item, "subnet"), ""));
            }
            if (entry.lan_count > 0) {
                dst->wol_lan_count = entry.lan_count;
                memcpy(dst->wol_lans, entry.lans, entry.lan_count * sizeof(entry.lans[0]));
                if (wol_update_count < TR_WOL_MAX_CACHED_PEERS) {
                    wol_updates[wol_update_count++] = entry;
                }
            }
        }
        tr_json_free(root);
    }
    free(items);

    if (wol_update_count > 0) {
        (void)tr_wol_cache_merge_and_save(wol_updates, wol_update_count);
    }
    tr_wol_cached_peer_t wol_cache[TR_WOL_MAX_CACHED_PEERS];
    size_t wol_count = tr_wol_cache_load(wol_cache, TR_WOL_MAX_CACHED_PEERS);

    /* Refresh Tailscale peer relay/address status after probing. */
    if (any_online && (!stop_flag || !atomic_load(stop_flag))) {
        tr_ts_status_t fresh;
        if (tr_tailscale_query(&fresh, TR_TS_DEFAULT_HTTPS_PORT) == 0) {
            for (size_t i = 0; i < out_count; ++i) {
                for (size_t k = 0; k < fresh.peer_count; ++k) {
                    const tr_ts_peer_t *fp = &fresh.peers[k];
                    bool match = (out_peers[i].id[0] && fp->id[0] && strcmp(out_peers[i].id, fp->id) == 0) ||
                                 (out_peers[i].dns[0] && fp->dns[0] && strcmp(out_peers[i].dns, fp->dns) == 0);
                    if (match) {
                        snprintf(out_peers[i].relay, sizeof(out_peers[i].relay), "%s", fp->relay);
                        out_peers[i].is_relayed = (fp->cur_addr[0] == '\0' && fp->relay[0] != '\0');
                        break;
                    }
                }
            }
        }
    }

    /* Include offline desktop peers only if we have saved WoL/MAC metadata */
    for (size_t i = 0; i < ts.peer_count && out_count < max_peers; ++i) {
        const tr_ts_peer_t *tp = &ts.peers[i];
        if (!is_desktop_os(tp->os) || tp->online) continue;
        const tr_wol_cached_peer_t *cached =
            tr_wol_cache_find_by_id_or_dns(wol_cache, wol_count, tp->id, tp->dns);
        if (!cached) continue;

        tr_panel_peer_t *dst = &out_peers[out_count++];
        memset(dst, 0, sizeof(*dst));
        snprintf(dst->id, sizeof(dst->id), "%s", tp->id);
        const char *raw_host = cached->host_name[0]
            ? cached->host_name
            : ((!tp->dns[0] && !tp->hostname[0]) ? cached->name : "");
        tr_tailscale_resolve_peer_name(raw_host, tp->dns, tp->hostname,
                                       dst->hostname, sizeof(dst->hostname));
        snprintf(dst->dns, sizeof(dst->dns), "%s", tp->dns);
        snprintf(dst->ipv4, sizeof(dst->ipv4), "%s", tp->ipv4);
        snprintf(dst->ipv6, sizeof(dst->ipv6), "%s", tp->ipv6);
        if (tp->dns[0]) {
            snprintf(dst->url, sizeof(dst->url), "https://%s:%u",
                     tp->dns, (unsigned)TR_TS_DEFAULT_HTTPS_PORT);
        } else if (tp->ipv4[0]) {
            snprintf(dst->url, sizeof(dst->url), "https://%s:%u",
                     tp->ipv4, (unsigned)TR_TS_DEFAULT_HTTPS_PORT);
        }
        dst->online = false;
        dst->wol_lan_count = (cached->lan_count <= TR_WOL_MAX_PEER_LANS) ? cached->lan_count : TR_WOL_MAX_PEER_LANS;
        for (size_t li = 0; li < dst->wol_lan_count; ++li) {
            dst->wol_lans[li] = cached->lans[li];
        }
        dst->can_wake = (dst->wol_lan_count > 0);
        dst->is_desktop = (strcasecmp(cached->device_type, "laptop") != 0);
        dst->latency_ms = -1;
        dst->last_seen_epoch = tp->last_seen_epoch;
    }

    if (out_count > 1) {
        qsort(out_peers, out_count, sizeof(tr_panel_peer_t), compare_panel_peers);
    }
    return out_count;
}

static void merge_probed_peers(tr_panel_state_t *st, const tr_panel_peer_t *fresh, size_t fresh_count) {
    tr_panel_peer_t prev[TR_TS_MAX_PEERS];
    size_t prev_count = st->peer_count;
    if (prev_count > TR_TS_MAX_PEERS) prev_count = TR_TS_MAX_PEERS;
    if (prev_count > 0) {
        memcpy(prev, st->peers, prev_count * sizeof(tr_panel_peer_t));
    }

    if (fresh_count > TR_TS_MAX_PEERS) fresh_count = TR_TS_MAX_PEERS;
    bool matched_prev[TR_TS_MAX_PEERS];
    memset(matched_prev, 0, sizeof(matched_prev));
    st->peer_count = fresh_count;
    for (size_t i = 0; i < fresh_count; ++i) {
        st->peers[i] = fresh[i];
        tr_panel_peer_t *dst = &st->peers[i];
        dst->probe_misses = 0;
        for (size_t k = 0; k < prev_count; ++k) {
            bool match = (dst->id[0] && prev[k].id[0] && strcmp(dst->id, prev[k].id) == 0) ||
                         (dst->dns[0] && strcmp(dst->dns, prev[k].dns) == 0) ||
                         (!dst->dns[0] && strcmp(dst->hostname, prev[k].hostname) == 0);
            if (match) {
                matched_prev[k] = true;
                dst->connecting_until_ms = prev[k].connecting_until_ms;
                dst->waking_until_ms = prev[k].waking_until_ms;
                dst->copied_until_ms = prev[k].copied_until_ms;
                dst->pending_wake_is_err = prev[k].pending_wake_is_err;
                snprintf(dst->pending_wake_feedback, sizeof(dst->pending_wake_feedback), "%s",
                         prev[k].pending_wake_feedback);
                dst->wake_feedback_is_err = prev[k].wake_feedback_is_err;
                dst->wake_feedback_until_ms = prev[k].wake_feedback_until_ms;
                snprintf(dst->wake_feedback, sizeof(dst->wake_feedback), "%s", prev[k].wake_feedback);
                break;
            }
        }
    }

    bool kept_any = false;
    for (size_t k = 0; k < prev_count && st->peer_count < TR_TS_MAX_PEERS; ++k) {
        if (!matched_prev[k] && prev[k].online && prev[k].probe_misses < 1) {
            tr_panel_peer_t kept = prev[k];
            kept.probe_misses++;
            st->peers[st->peer_count++] = kept;
            kept_any = true;
        }
    }
    if (kept_any && st->peer_count > 1) {
        qsort(st->peers, st->peer_count, sizeof(tr_panel_peer_t), compare_panel_peers);
    }
    tr_panel_sync_peer_incoming_flags(st);
}

static void *peer_probe_worker(void *arg) {
    tr_wl_panel_t *p = (tr_wl_panel_t *)arg;
    tr_panel_peer_t found[TR_TS_MAX_PEERS];
    size_t count = probe_peers_discover(&p->probe_stop, found, TR_TS_MAX_PEERS);

    pthread_mutex_lock(&p->probe_mu);
    if (!atomic_load(&p->probe_stop)) {
        if (count > TR_TS_MAX_PEERS) count = TR_TS_MAX_PEERS;
        if (count > 0) {
            memcpy(p->probe_result, found, count * sizeof(tr_panel_peer_t));
        }
        p->probe_result_count = count;
        p->probe_has_result = true;
    }
    p->probe_done = true;
    pthread_mutex_unlock(&p->probe_mu);
    return NULL;
}

void tr_panel_start_peer_probe_async(tr_wl_panel_t *p) {
    if (p->cfg.fuzz_steps > 0 || !p->probe_mu_init) return;
    if (p->probe_thread_active) {
        pthread_mutex_lock(&p->probe_mu);
        bool finished = p->probe_done;
        pthread_mutex_unlock(&p->probe_mu);
        if (!finished) return;
        pthread_join(p->probe_thread, NULL);
        p->probe_thread_active = false;
    }
    pthread_mutex_lock(&p->probe_mu);
    p->probe_done = false;
    p->probe_has_result = false;
    pthread_mutex_unlock(&p->probe_mu);
    atomic_store(&p->probe_stop, false);
    if (pthread_create(&p->probe_thread, NULL, peer_probe_worker, p) == 0) {
        p->probe_thread_active = true;
        if (p->state.peer_count == 0) {
            p->state.peers_scanning = true;
            p->dirty = true;
        }
    }
}

void tr_panel_poll_peer_probe_result(tr_wl_panel_t *p) {
    if (!p->probe_thread_active || !p->probe_mu_init) return;
    bool done = false;
    bool has_res = false;
    tr_panel_peer_t fresh[TR_TS_MAX_PEERS];
    size_t fresh_count = 0;

    pthread_mutex_lock(&p->probe_mu);
    done = p->probe_done;
    has_res = p->probe_has_result;
    if (has_res) {
        fresh_count = p->probe_result_count;
        if (fresh_count > TR_TS_MAX_PEERS) fresh_count = TR_TS_MAX_PEERS;
        if (fresh_count > 0) {
            memcpy(fresh, p->probe_result, fresh_count * sizeof(tr_panel_peer_t));
        }
        p->probe_has_result = false;
    }
    pthread_mutex_unlock(&p->probe_mu);

    if (done) {
        pthread_join(p->probe_thread, NULL);
        p->probe_thread_active = false;
        p->state.peers_scanning = false;
        if (has_res) {
            merge_probed_peers(&p->state, fresh, fresh_count);
            if (p->pressed.kind == TR_HIT_PEER_ACTION ||
                p->pressed.kind == TR_HIT_PEER_NAME ||
                p->pressed.kind == TR_HIT_PEER_ROW) {
                p->pressed.kind = TR_HIT_NONE;
                p->pressed.peer_index = -1;
            }
            if (p->hovered.kind == TR_HIT_PEER_ACTION ||
                p->hovered.kind == TR_HIT_PEER_NAME ||
                p->hovered.kind == TR_HIT_PEER_ROW) {
                p->hovered.kind = TR_HIT_NONE;
                p->hovered.peer_index = -1;
            }
            double max_sc = tr_panel_max_peers_scroll(&p->layout, p->state.peer_count);
            if (p->scroll_y > max_sc) p->scroll_y = max_sc;
        }
        p->next_probe_ms = tr_panel_monotonic_ms() + 8000;
        p->dirty = true;
    }
}
