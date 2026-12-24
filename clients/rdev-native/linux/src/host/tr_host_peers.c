#include "tr_host_internal.h"
#include "tr_json.h"
#include "util/tr_curl.h"
#include "wol/tr_wol.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

typedef struct {
    char id[128];
    char name[128];
    char dns[256];
    char os[32];
    char url[320];
    char device_type[32];
    bool available;
    bool can_wake;
    bool viewing;
    char mac[18];
    char broadcast[64];
    char subnet[64];
    int latency_ms;
    char network_path[96];
    char last_seen[64];
} tr_host_peer_row_t;

typedef struct {
    tr_ts_peer_t ts_peer;
    char probe_url[340];
} tr_host_probe_meta_t;

static bool is_desktop_os(const char *os) {
    if (!os || !os[0]) return true;
    if (strcasecmp(os, "ios") == 0 || strcasecmp(os, "android") == 0) {
        return false;
    }
    return strcasecmp(os, "macos") == 0 ||
           strcasecmp(os, "windows") == 0 ||
           strcasecmp(os, "linux") == 0;
}

static int compare_peer_rows(const void *va, const void *vb) {
    const tr_host_peer_row_t *a = (const tr_host_peer_row_t *)va;
    const tr_host_peer_row_t *b = (const tr_host_peer_row_t *)vb;
    if (a->available != b->available) return a->available ? -1 : 1;
    return strcasecmp(a->name, b->name);
}

static void format_peer_url(const tr_ts_peer_t *tp, char *out, size_t cap) {
    if (tp->dns[0]) {
        snprintf(out, cap, "https://%s:%u", tp->dns, (unsigned)TR_TS_DEFAULT_HTTPS_PORT);
    } else if (tp->ipv4[0]) {
        snprintf(out, cap, "https://%s:%u", tp->ipv4, (unsigned)TR_TS_DEFAULT_HTTPS_PORT);
    } else if (cap > 0) {
        out[0] = '\0';
    }
}

static void format_network_path(const tr_ts_peer_t *tp, char *out, size_t cap) {
    if (tp->cur_addr[0]) {
        snprintf(out, cap, "direct");
    } else if (tp->relay[0]) {
        snprintf(out, cap, "relay:%s", tp->relay);
    } else if (cap > 0) {
        out[0] = '\0';
    }
}

void tr_host_handle_peers(tr_host_t *host, tailhttp_conn_t *conn, const tailhttp_req_t *req) {
    (void)req;

    tr_ts_status_t ts;
    pthread_mutex_lock(&host->mu);
    ts = host->ts;
    pthread_mutex_unlock(&host->mu);

    if (!ts.running || !ts.url[0]) {
        tailhttp_send_json(conn, 200, "[]", 2, "X-Discovery-Complete: 1\r\n");
        return;
    }

    tr_host_probe_meta_t meta[TR_TS_MAX_PEERS];
    size_t job_count = 0;

    for (size_t i = 0; i < ts.peer_count && job_count < TR_TS_MAX_PEERS; ++i) {
        const tr_ts_peer_t *tp = &ts.peers[i];
        if (!is_desktop_os(tp->os) || !tp->online) continue;
        const char *target = tp->dns[0] ? tp->dns : tp->ipv4;
        if (!target[0]) continue;

        tr_host_probe_meta_t *m = &meta[job_count++];
        memset(m, 0, sizeof(*m));
        m->ts_peer = *tp;
        snprintf(m->probe_url, sizeof(m->probe_url), "https://%s:%u/api/device",
                 target, (unsigned)TR_TS_DEFAULT_HTTPS_PORT);
    }

    tr_curl_probe_item_t *items = NULL;
    if (job_count > 0) {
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
                .stop_flag = NULL,
                .measure_latency = true,
            };
            (void)tr_curl_probe_urls(items, job_count, &opts);
        }
    }

    tr_host_peer_row_t rows[TR_TS_MAX_PEERS];
    size_t row_count = 0;
    tr_wol_cached_peer_t wol_updates[TR_WOL_MAX_CACHED_PEERS];
    size_t wol_update_count = 0;

    for (size_t i = 0; items && i < job_count && row_count < TR_TS_MAX_PEERS; ++i) {
        const tr_host_probe_meta_t *m = &meta[i];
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

        tr_host_peer_row_t *dst = &rows[row_count++];
        memset(dst, 0, sizeof(*dst));
        snprintf(dst->id, sizeof(dst->id), "%s", m->ts_peer.id);
        tr_tailscale_resolve_peer_name(name, m->ts_peer.dns, m->ts_peer.hostname,
                                       dst->name, sizeof(dst->name));
        snprintf(dst->dns, sizeof(dst->dns), "%s", m->ts_peer.dns);
        snprintf(dst->os, sizeof(dst->os), "%s", m->ts_peer.os);
        format_peer_url(&m->ts_peer, dst->url, sizeof(dst->url));
        snprintf(dst->device_type, sizeof(dst->device_type), "%s", dev_type[0] ? dev_type : "desktop");
        dst->available = true;
        dst->viewing = viewing;
        dst->latency_ms = it->latency_ms;
        format_network_path(&m->ts_peer, dst->network_path, sizeof(dst->network_path));
        snprintf(dst->last_seen, sizeof(dst->last_seen), "%s", m->ts_peer.last_seen);

        const tr_jv_t *lan = tr_jv_get(root, "lan");
        if (tr_jv_is_arr(lan) && tr_jv_len(lan) > 0) {
            tr_wol_cached_peer_t entry;
            memset(&entry, 0, sizeof(entry));
            snprintf(entry.id, sizeof(entry.id), "%s", dst->id);
            snprintf(entry.dns, sizeof(entry.dns), "%s", dst->dns);
            snprintf(entry.name, sizeof(entry.name), "%s", dst->name);
            snprintf(entry.host_name, sizeof(entry.host_name), "%s",
                     name[0] ? name : m->ts_peer.hostname);
            snprintf(entry.device_type, sizeof(entry.device_type), "%s", dst->device_type);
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
                dst->can_wake = true;
                snprintf(dst->mac, sizeof(dst->mac), "%s", entry.lans[0].mac);
                snprintf(dst->broadcast, sizeof(dst->broadcast), "%s", entry.lans[0].broadcast);
                snprintf(dst->subnet, sizeof(dst->subnet), "%s", entry.lans[0].subnet);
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

    for (size_t i = 0; i < ts.peer_count && row_count < TR_TS_MAX_PEERS; ++i) {
        const tr_ts_peer_t *tp = &ts.peers[i];
        if (!is_desktop_os(tp->os) || tp->online) continue;
        const tr_wol_cached_peer_t *cached =
            tr_wol_cache_find_by_id_or_dns(wol_cache, wol_count, tp->id, tp->dns);
        if (!cached) continue;

        tr_host_peer_row_t *dst = &rows[row_count++];
        memset(dst, 0, sizeof(*dst));
        snprintf(dst->id, sizeof(dst->id), "%s", tp->id);
        const char *raw_host = cached->host_name[0]
            ? cached->host_name
            : ((!tp->dns[0] && !tp->hostname[0]) ? cached->name : "");
        tr_tailscale_resolve_peer_name(raw_host, tp->dns, tp->hostname,
                                       dst->name, sizeof(dst->name));
        snprintf(dst->dns, sizeof(dst->dns), "%s", tp->dns);
        snprintf(dst->os, sizeof(dst->os), "%s", tp->os);
        format_peer_url(tp, dst->url, sizeof(dst->url));
        snprintf(dst->device_type, sizeof(dst->device_type), "%s",
                 cached->device_type[0] ? cached->device_type : "desktop");
        dst->available = false;
        dst->viewing = false;
        dst->latency_ms = -1;
        snprintf(dst->last_seen, sizeof(dst->last_seen), "%s", tp->last_seen);
        if (cached->lan_count > 0) {
            dst->can_wake = true;
            snprintf(dst->mac, sizeof(dst->mac), "%s", cached->lans[0].mac);
            snprintf(dst->broadcast, sizeof(dst->broadcast), "%s", cached->lans[0].broadcast);
            snprintf(dst->subnet, sizeof(dst->subnet), "%s", cached->lans[0].subnet);
        }
    }

    if (row_count > 1) {
        qsort(rows, row_count, sizeof(rows[0]), compare_peer_rows);
    }

    tr_jb_t jb;
    tr_jb_init(&jb, 512);
    tr_jb_arr_begin(&jb);
    for (size_t i = 0; i < row_count; ++i) {
        const tr_host_peer_row_t *p = &rows[i];
        tr_jb_obj_begin(&jb);
        tr_jb_kv_str(&jb, "id", p->id);
        tr_jb_kv_str(&jb, "name", p->name);
        tr_jb_kv_str(&jb, "dns", p->dns);
        tr_jb_kv_str(&jb, "os", p->os);
        tr_jb_kv_str(&jb, "url", p->url);
        tr_jb_kv_str(&jb, "deviceType", p->device_type);
        tr_jb_kv_bool(&jb, "available", p->available);
        tr_jb_kv_bool(&jb, "canWake", p->can_wake);
        tr_jb_kv_bool(&jb, "viewing", p->viewing);
        if (p->can_wake && p->mac[0]) {
            tr_jb_kv_str(&jb, "mac", p->mac);
            tr_jb_kv_str(&jb, "broadcast", p->broadcast);
            tr_jb_kv_str(&jb, "subnet", p->subnet);
        }
        if (p->available && p->latency_ms >= 0) {
            tr_jb_kv_int(&jb, "latencyMs", p->latency_ms);
        }
        if (p->network_path[0]) {
            tr_jb_kv_str(&jb, "networkPath", p->network_path);
        }
        if (p->last_seen[0]) {
            tr_jb_kv_str(&jb, "lastSeen", p->last_seen);
        }
        tr_jb_obj_end(&jb);
    }
    tr_jb_arr_end(&jb);

    size_t jlen = 0;
    char *json = tr_jb_take(&jb, &jlen);
    if (!json) {
        tailhttp_send_error(conn, 500, "Failed to encode peers.", NULL, false);
        return;
    }
    tailhttp_send_json(conn, 200, json, jlen, "X-Discovery-Complete: 1\r\n");
    free(json);
}
