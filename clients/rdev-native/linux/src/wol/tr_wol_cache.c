#include "tr_wol_internal.h"
#include "tr_settings.h"

#include <ctype.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static bool wol_cache_file_path(char *out, size_t cap) {
    const char *override = getenv("TAILREMOTE_WOL_CACHE_PATH");
    if (override && override[0]) {
        int n = snprintf(out, cap, "%s", override);
        return n > 0 && (size_t)n < cap;
    }
    char dir[PATH_MAX];
    if (!tr_settings_config_dir(dir, sizeof(dir))) return false;
    int n = snprintf(out, cap, "%s/peer-wol-cache.json", dir);
    return n > 0 && (size_t)n < cap;
}

void tr_wol_parse_lan_array(const tr_jv_t *lan_arr, tr_lan_iface_t *out,
                            size_t *count_out, size_t cap) {
    *count_out = 0;
    if (!tr_jv_is_arr(lan_arr)) return;
    size_t ln = tr_jv_len(lan_arr);
    for (size_t j = 0; j < ln && *count_out < cap; ++j) {
        const tr_jv_t *li = tr_jv_at(lan_arr, j);
        if (!tr_jv_is_obj(li)) continue;
        const char *raw_mac = tr_jv_str(tr_jv_get(li, "mac"), "");
        char norm_mac[18];
        if (!tr_wol_normalize_mac(raw_mac, norm_mac)) continue;

        tr_lan_iface_t *dst = &out[(*count_out)++];
        memset(dst, 0, sizeof(*dst));
        snprintf(dst->mac, sizeof(dst->mac), "%s", norm_mac);
        const char *ip = tr_jv_str(tr_jv_get(li, "ip"), "");
        if (ip[0] && tr_wol_parse_ipv4(ip, NULL)) {
            snprintf(dst->ip, sizeof(dst->ip), "%s", ip);
        }
        const char *bcast = tr_jv_str(tr_jv_get(li, "broadcast"), "");
        if (bcast[0] && tr_wol_is_valid_broadcast_ipv4(bcast)) {
            snprintf(dst->broadcast, sizeof(dst->broadcast), "%s", bcast);
        }
        const char *sub = tr_jv_str(tr_jv_get(li, "subnet"), "");
        if (sub[0] && tr_wol_parse_cidr(sub, NULL, NULL, NULL)) {
            snprintf(dst->subnet, sizeof(dst->subnet), "%s", sub);
        }
    }
}

size_t tr_wol_cache_load(tr_wol_cached_peer_t *out, size_t cap) {
    if (!out || cap == 0) return 0;
    char path[PATH_MAX];
    if (!wol_cache_file_path(path, sizeof(path))) return 0;

    FILE *fp = fopen(path, "rb");
    if (!fp) return 0;
    enum { kMaxBytes = 131072 };
    char *buf = (char *)malloc(kMaxBytes);
    if (!buf) {
        fclose(fp);
        return 0;
    }
    size_t n = fread(buf, 1, kMaxBytes - 1, fp);
    fclose(fp);
    if (n == 0) {
        free(buf);
        return 0;
    }
    buf[n] = '\0';

    tr_jv_t *root = tr_json_parse(buf, n);
    free(buf);
    if (!tr_jv_is_arr(root)) {
        tr_json_free(root);
        return 0;
    }

    size_t count = 0;
    size_t total = tr_jv_len(root);
    for (size_t i = 0; i < total && count < cap; ++i) {
        const tr_jv_t *it = tr_jv_at(root, i);
        if (!tr_jv_is_obj(it)) continue;

        tr_wol_cached_peer_t entry;
        memset(&entry, 0, sizeof(entry));
        snprintf(entry.id, sizeof(entry.id), "%s", tr_jv_str(tr_jv_get(it, "id"), ""));
        snprintf(entry.dns, sizeof(entry.dns), "%s", tr_jv_str(tr_jv_get(it, "dns"), ""));
        snprintf(entry.name, sizeof(entry.name), "%s", tr_jv_str(tr_jv_get(it, "name"), ""));
        snprintf(entry.host_name, sizeof(entry.host_name), "%s", tr_jv_str(tr_jv_get(it, "hostName"), ""));
        snprintf(entry.device_type, sizeof(entry.device_type), "%s",
                 tr_jv_str(tr_jv_get(it, "deviceType"), "desktop"));
        entry.updated_at = tr_jv_i64(tr_jv_get(it, "updatedAt"), 0);

        tr_wol_parse_lan_array(tr_jv_get(it, "lan"), entry.lans, &entry.lan_count, TR_WOL_MAX_PEER_LANS);
        if (entry.lan_count == 0) {
            const char *raw_mac = tr_jv_str(tr_jv_get(it, "mac"), "");
            char norm_mac[18];
            if (tr_wol_normalize_mac(raw_mac, norm_mac)) {
                snprintf(entry.lans[0].mac, sizeof(entry.lans[0].mac), "%s", norm_mac);
                const char *ip = tr_jv_str(tr_jv_get(it, "ip"), "");
                if (ip[0] && tr_wol_parse_ipv4(ip, NULL)) {
                    snprintf(entry.lans[0].ip, sizeof(entry.lans[0].ip), "%s", ip);
                }
                const char *bcast = tr_jv_str(tr_jv_get(it, "broadcast"), "");
                if (bcast[0] && tr_wol_is_valid_broadcast_ipv4(bcast)) {
                    snprintf(entry.lans[0].broadcast, sizeof(entry.lans[0].broadcast), "%s", bcast);
                }
                const char *sub = tr_jv_str(tr_jv_get(it, "subnet"), "");
                if (sub[0] && tr_wol_parse_cidr(sub, NULL, NULL, NULL)) {
                    snprintf(entry.lans[0].subnet, sizeof(entry.lans[0].subnet), "%s", sub);
                }
                entry.lan_count = 1;
            }
        }
        if (entry.lan_count == 0) continue;
        out[count++] = entry;
    }

    tr_json_free(root);
    return count;
}

static bool wol_cache_save_unlocked(const char *path,
                                    const tr_wol_cached_peer_t *entries, size_t count) {
    tr_jb_t jb;
    tr_jb_init(&jb, 1024);
    tr_jb_arr_begin(&jb);
    for (size_t i = 0; i < count; ++i) {
        if (entries[i].lan_count == 0) continue;
        tr_jb_obj_begin(&jb);
        tr_jb_kv_str(&jb, "id", entries[i].id);
        tr_jb_kv_str(&jb, "dns", entries[i].dns);
        tr_jb_kv_str(&jb, "name", entries[i].name);
        if (entries[i].host_name[0]) {
            tr_jb_kv_str(&jb, "hostName", entries[i].host_name);
        }
        tr_jb_kv_str(&jb, "deviceType",
                     entries[i].device_type[0] ? entries[i].device_type : "desktop");
        if (entries[i].updated_at > 0) {
            tr_jb_kv_int(&jb, "updatedAt", entries[i].updated_at);
        }
        tr_jb_kv_arr_begin(&jb, "lan");
        for (size_t j = 0; j < entries[i].lan_count && j < TR_WOL_MAX_PEER_LANS; ++j) {
            const tr_lan_iface_t *l = &entries[i].lans[j];
            if (!l->mac[0]) continue;
            tr_jb_obj_begin(&jb);
            tr_jb_kv_str(&jb, "mac", l->mac);
            if (l->ip[0]) tr_jb_kv_str(&jb, "ip", l->ip);
            if (l->broadcast[0]) tr_jb_kv_str(&jb, "broadcast", l->broadcast);
            if (l->subnet[0]) tr_jb_kv_str(&jb, "subnet", l->subnet);
            tr_jb_obj_end(&jb);
        }
        tr_jb_arr_end(&jb);
        tr_jb_obj_end(&jb);
    }
    tr_jb_arr_end(&jb);

    size_t jlen = 0;
    char *json = tr_jb_take(&jb, &jlen);
    if (!json) return false;
    bool ok = tr_settings_write_atomic_0600(path, json, jlen);
    free(json);
    return ok;
}

bool tr_wol_cache_save(const tr_wol_cached_peer_t *entries, size_t count) {
    char path[PATH_MAX];
    if (!wol_cache_file_path(path, sizeof(path))) return false;
    int lock_fd = tr_settings_lock_acquire(path);
    if (lock_fd < 0) return false;
    bool ok = wol_cache_save_unlocked(path, entries, count);
    tr_settings_lock_release(lock_fd);
    return ok;
}

bool tr_wol_cache_merge_and_save(const tr_wol_cached_peer_t *updates, size_t update_count) {
    if (!updates || update_count == 0) return true;
    char path[PATH_MAX];
    if (!wol_cache_file_path(path, sizeof(path))) return false;
    int lock_fd = tr_settings_lock_acquire(path);
    if (lock_fd < 0) return false;

    tr_wol_cached_peer_t cache[TR_WOL_MAX_CACHED_PEERS];
    size_t cache_n = tr_wol_cache_load(cache, TR_WOL_MAX_CACHED_PEERS);
    for (size_t i = 0; i < update_count; ++i) {
        tr_wol_cache_upsert(cache, &cache_n, TR_WOL_MAX_CACHED_PEERS, &updates[i]);
    }
    bool ok = wol_cache_save_unlocked(path, cache, cache_n);
    tr_settings_lock_release(lock_fd);
    return ok;
}

const tr_wol_cached_peer_t *tr_wol_cache_find_by_id_or_dns(const tr_wol_cached_peer_t *entries,
                                                           size_t count,
                                                           const char *id, const char *dns) {
    if (!entries) return NULL;
    for (size_t i = 0; i < count; ++i) {
        if (id && id[0] && entries[i].id[0] && strcmp(entries[i].id, id) == 0) return &entries[i];
        if (dns && dns[0] && entries[i].dns[0] && strcmp(entries[i].dns, dns) == 0) return &entries[i];
    }
    return NULL;
}

void tr_wol_cache_upsert(tr_wol_cached_peer_t *entries, size_t *count, size_t cap,
                         const tr_wol_cached_peer_t *item) {
    if (!entries || !count || !item || item->lan_count == 0) return;
    for (size_t i = 0; i < *count; ++i) {
        bool match = (item->id[0] && entries[i].id[0] && strcmp(entries[i].id, item->id) == 0) ||
                     (item->dns[0] && entries[i].dns[0] && strcmp(entries[i].dns, item->dns) == 0);
        if (match) {
            entries[i] = *item;
            return;
        }
    }
    if (*count < cap) {
        entries[(*count)++] = *item;
    }
}

static bool str_contains_ci(const char *haystack, const char *needle) {
    if (!haystack || !needle || !needle[0]) return false;
    size_t nlen = strlen(needle);
    for (const char *p = haystack; *p; ++p) {
        if (strncasecmp(p, needle, nlen) == 0) return true;
    }
    return false;
}

static void trim_copy(const char *src, char *dst, size_t cap) {
    if (!dst || cap == 0) return;
    dst[0] = '\0';
    if (!src) return;
    while (*src && isspace((unsigned char)*src)) src++;
    size_t len = strlen(src);
    while (len > 0 && isspace((unsigned char)src[len - 1])) len--;
    if (len >= cap) len = cap - 1;
    memcpy(dst, src, len);
    dst[len] = '\0';
}

bool tr_wol_cache_find_query(const tr_wol_cached_peer_t *entries, size_t count,
                             const char *query, tr_wol_cached_peer_t *out) {
    if (!entries || count == 0 || !query) return false;
    char trimmed[256];
    trim_copy(query, trimmed, sizeof(trimmed));
    if (!trimmed[0]) return false;

    char norm_mac[18] = {0};
    bool is_mac = tr_wol_normalize_mac(trimmed, norm_mac);

    int best_rank = 7;
    const tr_wol_cached_peer_t *best = NULL;

    for (size_t i = 0; i < count; ++i) {
        const tr_wol_cached_peer_t *p = &entries[i];
        int rank = 7;
        if (is_mac) {
            for (size_t li = 0; li < p->lan_count; ++li) {
                if (strcmp(p->lans[li].mac, norm_mac) == 0) {
                    rank = 0;
                    break;
                }
            }
        } else if (p->id[0] && strcasecmp(p->id, trimmed) == 0) {
            rank = 1;
        } else if (p->name[0] && strcasecmp(p->name, trimmed) == 0) {
            rank = 2;
        } else if (p->dns[0] && strcasecmp(p->dns, trimmed) == 0) {
            rank = 3;
        } else if (p->dns[0]) {
            const char *dot = strchr(p->dns, '.');
            size_t slen = dot ? (size_t)(dot - p->dns) : strlen(p->dns);
            if (slen > 0 && slen == strlen(trimmed) && strncasecmp(p->dns, trimmed, slen) == 0) {
                rank = 4;
            }
        }
        if (rank == 7 && !is_mac) {
            if (str_contains_ci(p->name, trimmed) || str_contains_ci(p->dns, trimmed)) {
                rank = 5;
            }
        }
        if (rank < best_rank) {
            best_rank = rank;
            best = p;
        }
    }

    if (!best) return false;
    if (out) *out = *best;
    return true;
}

size_t tr_wol_resolve_interfaces(const char *query, const tr_wol_cached_peer_t *cached,
                                 tr_lan_iface_t *out, size_t cap) {
    if (!out || cap == 0 || !cached) return 0;
    char trimmed[256];
    trim_copy(query ? query : "", trimmed, sizeof(trimmed));

    char norm_mac[18];
    if (tr_wol_normalize_mac(trimmed, norm_mac)) {
        for (size_t i = 0; i < cached->lan_count; ++i) {
            if (strcmp(cached->lans[i].mac, norm_mac) == 0) {
                out[0] = cached->lans[i];
                return 1;
            }
        }
        return 0;
    }

    size_t n = cached->lan_count < cap ? cached->lan_count : cap;
    for (size_t i = 0; i < n; ++i) {
        out[i] = cached->lans[i];
    }
    return n;
}
