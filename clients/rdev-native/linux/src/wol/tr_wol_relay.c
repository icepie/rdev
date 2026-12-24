#include "tr_wol_internal.h"
#include "util/tr_curl.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int64_t wol_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
}

static bool is_valid_relay_host(const char *dns) {
    if (!dns || !dns[0]) return false;
    for (const char *p = dns; *p; ++p) {
        unsigned char c = (unsigned char)*p;
        if (!(isalnum(c) || c == '.' || c == '-')) return false;
    }
    return true;
}

int tr_wol_relay_https_timeout(const char *peer_dns, const char *mac, const char *broadcast,
                               int timeout_ms,
                               char *via_out, size_t via_cap,
                               char *err_buf, size_t err_cap) {
    if (via_out && via_cap > 0) via_out[0] = '\0';
    if (!is_valid_relay_host(peer_dns)) {
        wol_set_error(err_buf, err_cap, NULL, 502, "Invalid relay host name.");
        return -1;
    }
    if (timeout_ms <= 0) {
        wol_set_error(err_buf, err_cap, NULL, 502, "Wake-on-LAN relay timed out.");
        return -1;
    }
    long total_ms = timeout_ms > 5000 ? 5000L : (long)timeout_ms;
    long conn_ms = total_ms < 2000L ? total_ms : 2000L;

    const tr_curl_api_t *curl = tr_curl_get();
    if (!curl) {
        wol_set_error(err_buf, err_cap, NULL, 502, "libcurl is not available for WoL relay.");
        return -1;
    }

    void *easy = curl->easy_init();
    if (!easy) {
        wol_set_error(err_buf, err_cap, NULL, 502, "Could not initialize HTTP client for WoL relay.");
        return -1;
    }

    tr_jb_t jb;
    tr_jb_init(&jb, 128);
    tr_jb_obj_begin(&jb);
    tr_jb_kv_str(&jb, "mac", mac);
    if (broadcast && broadcast[0]) {
        tr_jb_kv_str(&jb, "broadcast", broadcast);
    }
    tr_jb_obj_end(&jb);
    size_t blen = 0;
    char *body = tr_jb_take(&jb, &blen);

    char url[340];
    char origin_hdr[340];
    snprintf(url, sizeof(url), "https://%s:7443/api/wake", peer_dns);
    snprintf(origin_hdr, sizeof(origin_hdr), "Origin: https://%s:7443", peer_dns);

    void *hdrs = NULL;
    hdrs = curl->slist_append(hdrs, origin_hdr);
    hdrs = curl->slist_append(hdrs, "Content-Type: application/json");

    char resp_buf[8192];
    resp_buf[0] = '\0';
    tr_curl_buf_t resp = { .buf = resp_buf, .cap = sizeof(resp_buf), .len = 0 };

    (void)curl->easy_setopt(easy, TR_CURLOPT_URL, url);
    (void)curl->easy_setopt(easy, TR_CURLOPT_POST, 1L);
    (void)curl->easy_setopt(easy, TR_CURLOPT_POSTFIELDS, body ? body : "{}");
    (void)curl->easy_setopt(easy, TR_CURLOPT_POSTFIELDSIZE, (long)blen);
    (void)curl->easy_setopt(easy, TR_CURLOPT_HTTPHEADER, hdrs);
    (void)curl->easy_setopt(easy, TR_CURLOPT_FOLLOWLOCATION, 0L);
    (void)curl->easy_setopt(easy, TR_CURLOPT_NOSIGNAL, 1L);
    (void)curl->easy_setopt(easy, TR_CURLOPT_PROXY, "");
    (void)curl->easy_setopt(easy, TR_CURLOPT_CONNECTTIMEOUT_MS, conn_ms);
    (void)curl->easy_setopt(easy, TR_CURLOPT_TIMEOUT_MS, total_ms);
    (void)curl->easy_setopt(easy, TR_CURLOPT_WRITEFUNCTION, tr_curl_write_buf_cb);
    (void)curl->easy_setopt(easy, TR_CURLOPT_WRITEDATA, &resp);

    int rc = curl->easy_perform(easy);
    long code = 0;
    (void)curl->easy_getinfo(easy, TR_CURLINFO_RESPONSE_CODE, &code);

    curl->slist_free_all(hdrs);
    curl->easy_cleanup(easy);
    free(body);

    if (rc != 0) {
        wol_set_error(err_buf, err_cap, NULL, 502, "Relay peer did not respond.");
        return -1;
    }

    tr_jv_t *parsed = tr_json_parse(resp.buf, resp.len);
    if (code != 200) {
        const char *e = tr_jv_is_obj(parsed) ? tr_jv_str(tr_jv_get(parsed, "error"), NULL) : NULL;
        if (e && e[0]) {
            wol_set_error(err_buf, err_cap, NULL, 502, e);
        } else {
            char msg[96];
            snprintf(msg, sizeof(msg), "Relay peer returned HTTP %ld.", code);
            wol_set_error(err_buf, err_cap, NULL, 502, msg);
        }
        tr_json_free(parsed);
        return -1;
    }

    const char *via = tr_jv_is_obj(parsed) ? tr_jv_str(tr_jv_get(parsed, "via"), NULL) : NULL;
    if (via_out && via_cap > 0) {
        snprintf(via_out, via_cap, "%s", (via && via[0]) ? via : peer_dns);
    }
    tr_json_free(parsed);
    return 0;
}

typedef struct {
    char id[128];
    char name[128];
    char dns[256];
    char url[340];
} wol_probe_meta_t;

size_t tr_wol_probe_online_peers_deadline(const char *const *peer_ids,
                                          const char *const *peer_names,
                                          const char *const *peer_dns,
                                          size_t peer_count,
                                          int64_t deadline_ms,
                                          tr_wol_online_peer_t *out, size_t cap) {
    if (!out || cap == 0 || !peer_dns || peer_count == 0) return 0;
    if (deadline_ms > 0 && wol_now_ms() >= deadline_ms) return 0;

    wol_probe_meta_t meta[TR_WOL_MAX_CACHED_PEERS];
    size_t job_count = 0;
    for (size_t i = 0; i < peer_count && job_count < TR_WOL_MAX_CACHED_PEERS; ++i) {
        if (!is_valid_relay_host(peer_dns[i])) continue;
        wol_probe_meta_t *m = &meta[job_count++];
        memset(m, 0, sizeof(*m));
        snprintf(m->id, sizeof(m->id), "%s", (peer_ids && peer_ids[i]) ? peer_ids[i] : "");
        snprintf(m->name, sizeof(m->name), "%s", (peer_names && peer_names[i]) ? peer_names[i] : "");
        snprintf(m->dns, sizeof(m->dns), "%s", peer_dns[i]);
        snprintf(m->url, sizeof(m->url), "https://%s:7443/api/device", peer_dns[i]);
    }
    if (job_count == 0) return 0;

    tr_curl_probe_item_t *items = (tr_curl_probe_item_t *)calloc(job_count, sizeof(*items));
    if (!items) return 0;
    for (size_t i = 0; i < job_count; ++i) {
        items[i].url = meta[i].url;
    }

    tr_curl_probe_opts_t opts = {
        .max_concurrent = 16,
        .timeout_ms = 2200,
        .connect_timeout_ms = 1500,
        .deadline_ms = deadline_ms,
        .stop_flag = NULL,
        .measure_latency = false,
    };
    if (!tr_curl_probe_urls(items, job_count, &opts)) {
        free(items);
        return 0;
    }

    tr_wol_cached_peer_t pending_updates[TR_WOL_MAX_CACHED_PEERS];
    size_t pending_n = 0;
    int64_t now_sec = (int64_t)time(NULL);

    size_t out_n = 0;
    for (size_t i = 0; i < job_count && out_n < cap; ++i) {
        const wol_probe_meta_t *m = &meta[i];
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
        char dev_type_buf[32];
        snprintf(dev_type_buf, sizeof(dev_type_buf), "%s",
                 tr_jv_str(tr_jv_get(root, "deviceType"), "desktop"));

        tr_wol_online_peer_t *op = &out[out_n];
        memset(op, 0, sizeof(*op));
        snprintf(op->id, sizeof(op->id), "%s", m->id);
        snprintf(op->name, sizeof(op->name), "%s",
                 name[0] ? name : (m->name[0] ? m->name : m->dns));
        snprintf(op->dns, sizeof(op->dns), "%s", m->dns);
        op->available = true;
        tr_wol_parse_lan_array(tr_jv_get(root, "lan"), op->lans, &op->lan_count, TR_WOL_MAX_PEER_LANS);
        tr_json_free(root);

        if (op->lan_count > 0 && pending_n < TR_WOL_MAX_CACHED_PEERS) {
            tr_wol_cached_peer_t *ce = &pending_updates[pending_n++];
            memset(ce, 0, sizeof(*ce));
            snprintf(ce->id, sizeof(ce->id), "%s", op->id);
            snprintf(ce->dns, sizeof(ce->dns), "%s", op->dns);
            snprintf(ce->name, sizeof(ce->name), "%s", op->name);
            snprintf(ce->device_type, sizeof(ce->device_type), "%s", dev_type_buf);
            ce->lan_count = op->lan_count;
            memcpy(ce->lans, op->lans, op->lan_count * sizeof(op->lans[0]));
            ce->updated_at = now_sec;
        }
        out_n++;
    }

    free(items);
    if (pending_n > 0) {
        (void)tr_wol_cache_merge_and_save(pending_updates, pending_n);
    }
    return out_n;
}

static const tr_lan_iface_t *find_matching_lan(const tr_lan_iface_t *ifaces, size_t count,
                                               const char *subnet, const char *ip) {
    if (!ifaces || count == 0) return NULL;
    bool has_sub = (subnet && subnet[0] != '\0');
    bool has_ip = (ip && ip[0] != '\0');
    if (!has_sub && !has_ip) return NULL;

    for (size_t i = 0; i < count; ++i) {
        const tr_lan_iface_t *l = &ifaces[i];
        if (!l->subnet[0]) continue;
        if (has_ip) {
            if (tr_wol_ip_in_subnet(ip, l->subnet)) return l;
        } else if (has_sub) {
            if (tr_wol_subnets_match(l->subnet, subnet)) return l;
        }
    }
    return NULL;
}

bool tr_wol_matches_subnet(const tr_lan_iface_t *ifaces, size_t count,
                           const char *subnet, const char *ip) {
    return find_matching_lan(ifaces, count, subnet, ip) != NULL;
}

static int default_local_send(const char *mac, const char *broadcast,
                              const tr_lan_iface_t *local_lans, size_t local_lan_count,
                              char *err_buf, size_t err_cap, int *http_status_out,
                              void *ctx) {
    (void)ctx;
    return tr_wol_send_magic_packet(mac, broadcast, local_lans, local_lan_count,
                                    err_buf, err_cap, http_status_out);
}

void tr_wol_wake_interfaces_deadline(const tr_lan_iface_t *interfaces, size_t iface_count,
                                     const char *broadcast_override,
                                     const tr_wol_online_peer_t *online_peers, size_t online_peer_count,
                                     const char *local_device_name,
                                     const tr_lan_iface_t *local_lans, size_t local_lan_count,
                                     tr_wol_local_send_fn local_fn,
                                     tr_wol_relay_send_fn relay_fn,
                                     void *fn_ctx,
                                     int64_t deadline_ms,
                                     tr_wol_wake_result_t *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));

    if (!interfaces || iface_count == 0) {
        out->http_status = 404;
        snprintf(out->error, sizeof(out->error),
                 "No cached LAN interfaces available for Wake-on-LAN.");
        return;
    }

    if (broadcast_override && broadcast_override[0] &&
        !tr_wol_is_valid_broadcast_ipv4(broadcast_override)) {
        out->http_status = 400;
        snprintf(out->error, sizeof(out->error), "Invalid broadcast IPv4 address.");
        return;
    }

    tr_lan_iface_t discovered[16];
    const tr_lan_iface_t *lans = local_lans;
    size_t lan_n = local_lan_count;
    if (!lans) {
        lan_n = tr_wol_active_lan_interfaces(discovered, 16);
        lans = discovered;
    }

    tr_wol_local_send_fn send_local = local_fn ? local_fn : default_local_send;

    bool sent_any = false;
    bool timed_out = false;
    int last_local_status = 0;
    char last_local_err[192] = {0};
    char last_relay_err[192] = {0};

    for (size_t i = 0; i < iface_count; ++i) {
        const tr_lan_iface_t *iface = &interfaces[i];
        bool no_subnet_info = (!iface->subnet[0] && !iface->ip[0]);
        const tr_lan_iface_t *matched =
            no_subnet_info ? NULL : find_matching_lan(lans, lan_n, iface->subnet, iface->ip);
        if (no_subnet_info || matched != NULL) {
            const char *bcast = NULL;
            if (broadcast_override && broadcast_override[0]) {
                bcast = broadcast_override;
            } else if (matched && matched->broadcast[0]) {
                bcast = matched->broadcast;
            }
            int status = 500;
            char err[192] = {0};
            if (send_local(iface->mac, bcast, lans, lan_n, err, sizeof(err), &status, fn_ctx) == 0) {
                if (!sent_any) {
                    sent_any = true;
                    out->ok = true;
                    out->relayed = false;
                    out->http_status = 200;
                    snprintf(out->mac, sizeof(out->mac), "%s", iface->mac);
                    snprintf(out->via, sizeof(out->via), "%s",
                             (local_device_name && local_device_name[0]) ? local_device_name : "This PC");
                }
            } else if (!last_local_err[0]) {
                last_local_status = status;
                snprintf(last_local_err, sizeof(last_local_err), "%s",
                         err[0] ? err : "Could not send Wake-on-LAN packet.");
            }
            continue;
        }

        if (timed_out) continue;
        const char *bcast = (broadcast_override && broadcast_override[0])
                                ? broadcast_override
                                : NULL;
        for (size_t p = 0; p < online_peer_count; ++p) {
            const tr_wol_online_peer_t *peer = &online_peers[p];
            if (!peer->available || !peer->dns[0]) continue;
            if (!tr_wol_matches_subnet(peer->lans, peer->lan_count, iface->subnet, iface->ip)) {
                continue;
            }
            int64_t rem = (deadline_ms > 0) ? (deadline_ms - wol_now_ms()) : 5000;
            if (deadline_ms > 0 && rem <= 0) {
                if (!last_relay_err[0]) {
                    snprintf(last_relay_err, sizeof(last_relay_err), "Wake-on-LAN relay timed out.");
                }
                timed_out = true;
                break;
            }
            char via[128] = {0};
            char err[192] = {0};
            int rc = 0;
            if (relay_fn) {
                rc = relay_fn(peer->dns, iface->mac, bcast, via, sizeof(via),
                              err, sizeof(err), fn_ctx);
            } else {
                int tms = (rem < 5000) ? (int)rem : 5000;
                rc = tr_wol_relay_https_timeout(peer->dns, iface->mac, bcast, tms,
                                                via, sizeof(via), err, sizeof(err));
            }
            if (rc == 0) {
                if (!sent_any) {
                    sent_any = true;
                    out->ok = true;
                    out->relayed = true;
                    out->http_status = 200;
                    snprintf(out->mac, sizeof(out->mac), "%s", iface->mac);
                    snprintf(out->via, sizeof(out->via), "%s",
                             via[0] ? via : (peer->name[0] ? peer->name : peer->dns));
                }
                break;
            }
            if (err[0]) snprintf(last_relay_err, sizeof(last_relay_err), "%s", err);
        }
    }

    if (sent_any) return;

    if (last_local_err[0]) {
        out->http_status = last_local_status ? last_local_status : 500;
        snprintf(out->error, sizeof(out->error), "%s", last_local_err);
        return;
    }

    if (last_relay_err[0]) {
        out->http_status = 502;
        snprintf(out->error, sizeof(out->error), "%s", last_relay_err);
        return;
    }

    char subnets[128] = {0};
    size_t slen = 0;
    for (size_t i = 0; i < iface_count && slen + 2 < sizeof(subnets); ++i) {
        const char *label = interfaces[i].subnet[0] ? interfaces[i].subnet : interfaces[i].ip;
        if (!label[0]) continue;
        int n = snprintf(subnets + slen, sizeof(subnets) - slen, "%s%s",
                         slen > 0 ? ", " : "", label);
        if (n > 0) slen += (size_t)n;
    }
    out->http_status = 409;
    snprintf(out->error, sizeof(out->error),
             "Not on %s and no online TailRemote peer on that LAN is available to relay Wake-on-LAN.",
             subnets[0] ? subnets : "target LAN");
}

void tr_wol_wake_interfaces(const tr_lan_iface_t *interfaces, size_t iface_count,
                            const char *broadcast_override,
                            const tr_wol_online_peer_t *online_peers, size_t online_peer_count,
                            const char *local_device_name,
                            const tr_lan_iface_t *local_lans, size_t local_lan_count,
                            tr_wol_local_send_fn local_fn,
                            tr_wol_relay_send_fn relay_fn,
                            void *fn_ctx,
                            tr_wol_wake_result_t *out) {
    tr_wol_wake_interfaces_deadline(interfaces, iface_count, broadcast_override,
                                    online_peers, online_peer_count, local_device_name,
                                    local_lans, local_lan_count, local_fn, relay_fn, fn_ctx,
                                    wol_now_ms() + TR_WOL_WAKE_DEADLINE_MS, out);
}
