#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TR_WOL_MAGIC_PACKET_LEN 102
#define TR_WOL_PORT             9
#define TR_WOL_MAX_PEER_LANS    4
#define TR_WOL_MAX_CACHED_PEERS 64
#define TR_WOL_WAKE_DEADLINE_MS 12000

typedef struct {
    char name[32];
    char mac[18];
    char ip[16];
    char broadcast[16];
    char subnet[20];
} tr_lan_iface_t;

typedef struct {
    char id[128];
    char dns[256];
    char name[128];
    char host_name[128];
    char device_type[32];
    tr_lan_iface_t lans[TR_WOL_MAX_PEER_LANS];
    size_t lan_count;
    int64_t updated_at;
} tr_wol_cached_peer_t;

typedef struct {
    char id[128];
    char name[128];
    char dns[256];
    tr_lan_iface_t lans[TR_WOL_MAX_PEER_LANS];
    size_t lan_count;
    bool available;
} tr_wol_online_peer_t;

typedef struct {
    bool ok;
    bool relayed;
    char mac[18];
    char via[128];
    char error[192];
    int http_status;
} tr_wol_wake_result_t;

typedef int (*tr_wol_local_send_fn)(const char *mac, const char *broadcast,
                                    const tr_lan_iface_t *local_lans, size_t local_lan_count,
                                    char *err_buf, size_t err_cap, int *http_status_out,
                                    void *ctx);

typedef int (*tr_wol_relay_send_fn)(const char *peer_dns, const char *mac, const char *broadcast,
                                    char *via_out, size_t via_cap,
                                    char *err_buf, size_t err_cap,
                                    void *ctx);

bool tr_wol_parse_mac(const char *raw, uint8_t out[6]);
bool tr_wol_normalize_mac(const char *raw, char out[18]);
bool tr_wol_build_magic_packet(const char *mac_str, uint8_t out[TR_WOL_MAGIC_PACKET_LEN]);

bool tr_wol_parse_ipv4(const char *ip, uint32_t *out_host_order);
void tr_wol_format_ipv4(uint32_t ip_host_order, char out[16]);
bool tr_wol_compute_subnet(uint32_t ip, uint32_t mask,
                           uint32_t *out_network, uint32_t *out_broadcast,
                           int *out_prefix, char cidr_out[20]);

bool tr_wol_parse_cidr(const char *cidr, uint32_t *out_network,
                       uint32_t *out_mask, int *out_prefix);
bool tr_wol_ip_in_subnet(const char *ip, const char *cidr);
bool tr_wol_subnets_match(const char *a, const char *b);
bool tr_wol_matches_subnet(const tr_lan_iface_t *ifaces, size_t count,
                           const char *subnet, const char *ip);

bool tr_wol_is_valid_broadcast_ipv4(const char *ip);
bool tr_wol_is_allowed_local_broadcast(const char *ip,
                                       const tr_lan_iface_t *lans, size_t lan_count);

size_t tr_wol_active_lan_interfaces(tr_lan_iface_t *out, size_t cap);

size_t tr_wol_cache_load(tr_wol_cached_peer_t *out, size_t cap);
bool tr_wol_cache_save(const tr_wol_cached_peer_t *entries, size_t count);
bool tr_wol_cache_merge_and_save(const tr_wol_cached_peer_t *updates, size_t update_count);
const tr_wol_cached_peer_t *tr_wol_cache_find_by_id_or_dns(const tr_wol_cached_peer_t *entries,
                                                           size_t count,
                                                           const char *id, const char *dns);
void tr_wol_cache_upsert(tr_wol_cached_peer_t *entries, size_t *count, size_t cap,
                         const tr_wol_cached_peer_t *item);
bool tr_wol_cache_find_query(const tr_wol_cached_peer_t *entries, size_t count,
                             const char *query, tr_wol_cached_peer_t *out);
size_t tr_wol_resolve_interfaces(const char *query, const tr_wol_cached_peer_t *cached,
                                 tr_lan_iface_t *out, size_t cap);

int tr_wol_validate_request(bool is_direct, bool is_local,
                            const char *body_json, size_t body_len,
                            const tr_lan_iface_t *local_lans, size_t local_lan_count,
                            char out_mac[18], char out_broadcast[16],
                            char *err_buf, size_t err_cap, int *http_status_out);

int tr_wol_send_magic_packet(const char *mac, const char *broadcast,
                             const tr_lan_iface_t *local_lans, size_t local_lan_count,
                             char *err_buf, size_t err_cap, int *http_status_out);

int tr_wol_relay_https_timeout(const char *peer_dns, const char *mac, const char *broadcast,
                               int timeout_ms,
                               char *via_out, size_t via_cap,
                               char *err_buf, size_t err_cap);

size_t tr_wol_probe_online_peers_deadline(const char *const *peer_ids,
                                          const char *const *peer_names,
                                          const char *const *peer_dns,
                                          size_t peer_count,
                                          int64_t deadline_ms,
                                          tr_wol_online_peer_t *out, size_t cap);

void tr_wol_wake_interfaces(const tr_lan_iface_t *interfaces, size_t iface_count,
                            const char *broadcast_override,
                            const tr_wol_online_peer_t *online_peers, size_t online_peer_count,
                            const char *local_device_name,
                            const tr_lan_iface_t *local_lans, size_t local_lan_count,
                            tr_wol_local_send_fn local_fn,
                            tr_wol_relay_send_fn relay_fn,
                            void *fn_ctx,
                            tr_wol_wake_result_t *out);
void tr_wol_wake_interfaces_deadline(const tr_lan_iface_t *interfaces, size_t iface_count,
                                     const char *broadcast_override,
                                     const tr_wol_online_peer_t *online_peers, size_t online_peer_count,
                                     const char *local_device_name,
                                     const tr_lan_iface_t *local_lans, size_t local_lan_count,
                                     tr_wol_local_send_fn local_fn,
                                     tr_wol_relay_send_fn relay_fn,
                                     void *fn_ctx,
                                     int64_t deadline_ms,
                                     tr_wol_wake_result_t *out);

#ifdef __cplusplus
}
#endif
