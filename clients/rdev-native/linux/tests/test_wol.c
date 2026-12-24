#include "wol/tr_wol.h"
#include "tr_settings.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CHECK(cond)                                                               \
    do {                                                                          \
        if (!(cond)) {                                                            \
            fprintf(stderr, "FAIL: %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            exit(1);                                                              \
        }                                                                         \
    } while (0)

static void test_mac_parsing(void) {
    uint8_t raw[6];
    char norm[18];

    CHECK(tr_wol_parse_mac("aa:bb:cc:dd:ee:ff", raw));
    CHECK(raw[0] == 0xAA && raw[1] == 0xBB && raw[2] == 0xCC &&
          raw[3] == 0xDD && raw[4] == 0xEE && raw[5] == 0xFF);

    CHECK(tr_wol_normalize_mac("0a:1b:2c:3d:4e:5f", norm));
    CHECK(strcmp(norm, "0A:1B:2C:3D:4E:5F") == 0);

    CHECK(!tr_wol_parse_mac("", raw));
    CHECK(!tr_wol_parse_mac("AA-BB-CC-DD-EE-FF", raw));
    CHECK(!tr_wol_parse_mac("AA:BB:CC:DD:EE", raw));
    CHECK(!tr_wol_parse_mac("AA:BB:CC:DD:EE:FF:00", raw));
    CHECK(!tr_wol_parse_mac("GG:BB:CC:DD:EE:FF", raw));
    CHECK(!tr_wol_parse_mac("00:00:00:00:00:00", raw));
    CHECK(!tr_wol_parse_mac("FF:FF:FF:FF:FF:FF", raw));
    CHECK(!tr_wol_parse_mac("ff:ff:ff:ff:ff:ff", raw));
}

static void test_magic_packet(void) {
    uint8_t pkt[TR_WOL_MAGIC_PACKET_LEN];
    const uint8_t expected_mac[6] = {0x12, 0x34, 0x56, 0x78, 0x9A, 0xBC};

    CHECK(sizeof(pkt) == 102);
    CHECK(tr_wol_build_magic_packet("12:34:56:78:9a:bc", pkt));

    for (int i = 0; i < 6; ++i) {
        CHECK(pkt[i] == 0xFF);
    }
    for (int rep = 0; rep < 16; ++rep) {
        CHECK(memcmp(pkt + 6 + rep * 6, expected_mac, 6) == 0);
    }

    CHECK(!tr_wol_build_magic_packet("00:00:00:00:00:00", pkt));
    CHECK(!tr_wol_build_magic_packet("invalid", pkt));
}

static void test_subnet_and_broadcast(void) {
    uint32_t ip = 0, mask = 0, net = 0, bcast = 0;
    int prefix = 0;
    char cidr[20];
    char bcast_str[16];

    CHECK(tr_wol_parse_ipv4("192.168.3.11", &ip));
    CHECK(tr_wol_parse_ipv4("255.255.255.0", &mask));
    CHECK(tr_wol_compute_subnet(ip, mask, &net, &bcast, &prefix, cidr));
    CHECK(prefix == 24);
    CHECK(strcmp(cidr, "192.168.3.0/24") == 0);
    tr_wol_format_ipv4(bcast, bcast_str);
    CHECK(strcmp(bcast_str, "192.168.3.255") == 0);

    CHECK(tr_wol_parse_ipv4("10.20.5.77", &ip));
    CHECK(tr_wol_parse_ipv4("255.255.252.0", &mask));
    CHECK(tr_wol_compute_subnet(ip, mask, &net, &bcast, &prefix, cidr));
    CHECK(prefix == 22);
    CHECK(strcmp(cidr, "10.20.4.0/22") == 0);
    tr_wol_format_ipv4(bcast, bcast_str);
    CHECK(strcmp(bcast_str, "10.20.7.255") == 0);

    CHECK(!tr_wol_compute_subnet(ip, 0x00000000u, NULL, NULL, NULL, NULL));
    CHECK(!tr_wol_compute_subnet(ip, 0xFFFFFFFEu, NULL, NULL, NULL, NULL));
    CHECK(!tr_wol_compute_subnet(ip, 0xFFFFFFFFu, NULL, NULL, NULL, NULL));
    CHECK(!tr_wol_compute_subnet(ip, 0xFF00FF00u, NULL, NULL, NULL, NULL));

    CHECK(!tr_wol_parse_ipv4("01.2.3.4", &ip));
    CHECK(!tr_wol_is_valid_broadcast_ipv4("0.0.0.0"));
    CHECK(!tr_wol_is_valid_broadcast_ipv4("127.0.0.1"));
    CHECK(!tr_wol_is_valid_broadcast_ipv4("127.255.255.255"));
    CHECK(tr_wol_is_valid_broadcast_ipv4("255.255.255.255"));
    CHECK(tr_wol_is_valid_broadcast_ipv4("192.168.3.255"));

    tr_lan_iface_t lan = {
        .name = "wlp1s0",
        .mac = "AA:BB:CC:DD:EE:FF",
        .ip = "192.168.3.11",
        .broadcast = "192.168.3.255",
        .subnet = "192.168.3.0/24",
    };
    CHECK(tr_wol_is_allowed_local_broadcast("255.255.255.255", &lan, 1));
    CHECK(tr_wol_is_allowed_local_broadcast("192.168.3.255", &lan, 1));
    CHECK(!tr_wol_is_allowed_local_broadcast("192.168.4.255", &lan, 1));
    CHECK(!tr_wol_is_allowed_local_broadcast("127.0.0.1", &lan, 1));
}

static void test_request_validation(void) {
    tr_lan_iface_t lan = {
        .name = "wlp1s0",
        .mac = "AA:BB:CC:DD:EE:FF",
        .ip = "192.168.3.11",
        .broadcast = "192.168.3.255",
        .subnet = "192.168.3.0/24",
    };

    char mac[18], bcast[16], err[128];
    int status = 0;

    const char *valid_body = "{\"mac\":\"aa:bb:cc:dd:ee:01\",\"broadcast\":\"192.168.3.255\"}";
    CHECK(tr_wol_validate_request(true, false, valid_body, strlen(valid_body),
                                  &lan, 1, mac, bcast, err, sizeof(err), &status) == -1);
    CHECK(status == 403);

    CHECK(tr_wol_validate_request(false, false, valid_body, strlen(valid_body),
                                  &lan, 1, mac, bcast, err, sizeof(err), &status) == 0);
    CHECK(strcmp(mac, "AA:BB:CC:DD:EE:01") == 0);
    CHECK(strcmp(bcast, "192.168.3.255") == 0);

    const char *bad_json = "not-json";
    CHECK(tr_wol_validate_request(false, false, bad_json, strlen(bad_json),
                                  &lan, 1, mac, bcast, err, sizeof(err), &status) == -1);
    CHECK(status == 400);

    const char *bad_mac = "{\"mac\":\"00:00:00:00:00:00\"}";
    CHECK(tr_wol_validate_request(false, false, bad_mac, strlen(bad_mac),
                                  &lan, 1, mac, bcast, err, sizeof(err), &status) == -1);
    CHECK(status == 400);

    const char *bad_bcast = "{\"mac\":\"aa:bb:cc:dd:ee:01\",\"broadcast\":\"10.0.0.255\"}";
    CHECK(tr_wol_validate_request(false, false, bad_bcast, strlen(bad_bcast),
                                  &lan, 1, mac, bcast, err, sizeof(err), &status) == -1);
    CHECK(status == 400);
}

typedef struct {
    int local_calls;
    int relay_calls;
    bool fail_relay;
    char last_mac[18];
    char last_bcast[16];
    char last_relay_dns[256];
} mock_wake_ctx_t;

static int mock_local_send(const char *mac, const char *broadcast,
                           const tr_lan_iface_t *local_lans, size_t local_lan_count,
                           char *err_buf, size_t err_cap, int *http_status_out,
                           void *ctx) {
    (void)local_lans; (void)local_lan_count; (void)err_buf; (void)err_cap; (void)http_status_out;
    mock_wake_ctx_t *m = (mock_wake_ctx_t *)ctx;
    m->local_calls++;
    snprintf(m->last_mac, sizeof(m->last_mac), "%s", mac ? mac : "");
    snprintf(m->last_bcast, sizeof(m->last_bcast), "%s", broadcast ? broadcast : "");
    return 0;
}

static int mock_relay_send(const char *peer_dns, const char *mac, const char *broadcast,
                           char *via_out, size_t via_cap,
                           char *err_buf, size_t err_cap,
                           void *ctx) {
    mock_wake_ctx_t *m = (mock_wake_ctx_t *)ctx;
    m->relay_calls++;
    snprintf(m->last_relay_dns, sizeof(m->last_relay_dns), "%s", peer_dns ? peer_dns : "");
    snprintf(m->last_mac, sizeof(m->last_mac), "%s", mac ? mac : "");
    snprintf(m->last_bcast, sizeof(m->last_bcast), "%s", broadcast ? broadcast : "");
    if (m->fail_relay) {
        snprintf(err_buf, err_cap, "Relay host returned HTTP 502.");
        return -1;
    }
    snprintf(via_out, via_cap, "relay-box");
    return 0;
}

static void test_cidr_and_relay_and_cache(void) {
    uint32_t net = 0, mask = 0;
    int pref = 0;
    CHECK(tr_wol_parse_cidr("192.168.3.0/24", &net, &mask, &pref));
    CHECK(pref == 24);
    CHECK(!tr_wol_parse_cidr("192.168.3.0/32", &net, &mask, &pref));
    CHECK(!tr_wol_parse_cidr("192.168.3.0/0", &net, &mask, &pref));
    CHECK(tr_wol_ip_in_subnet("192.168.3.42", "192.168.3.0/24"));
    CHECK(!tr_wol_ip_in_subnet("192.168.4.42", "192.168.3.0/24"));
    CHECK(tr_wol_subnets_match("192.168.3.11/24", "192.168.3.0/24"));
    CHECK(!tr_wol_subnets_match("192.168.3.0/24", "192.168.3.0/25"));

    tr_lan_iface_t local_lan = {
        .name = "eth0",
        .mac = "AA:BB:CC:DD:EE:01",
        .ip = "10.0.1.10",
        .broadcast = "10.0.1.255",
        .subnet = "10.0.1.0/24",
    };
    tr_lan_iface_t remote_target = {
        .name = "en0",
        .mac = "11:22:33:44:55:66",
        .ip = "192.168.50.20",
        .broadcast = "192.168.50.255",
        .subnet = "192.168.50.0/24",
    };
    CHECK(!tr_wol_matches_subnet(&local_lan, 1, remote_target.subnet, remote_target.ip));
    CHECK(tr_wol_matches_subnet(&local_lan, 1, "10.0.1.0/24", "10.0.1.99"));

    /* Unequal overlapping prefixes: local /25 vs cached /24 */
    tr_lan_iface_t narrow_lan = {
        .name = "eth0",
        .mac = "AA:BB:CC:DD:EE:09",
        .ip = "192.168.1.10",
        .broadcast = "192.168.1.127",
        .subnet = "192.168.1.0/25",
    };
    CHECK(!tr_wol_matches_subnet(&narrow_lan, 1, "192.168.1.0/24", "192.168.1.200"));
    CHECK(tr_wol_matches_subnet(&narrow_lan, 1, "192.168.1.0/24", "192.168.1.50"));
    CHECK(!tr_wol_matches_subnet(&narrow_lan, 1, "192.168.1.0/24", NULL));
    CHECK(tr_wol_matches_subnet(&narrow_lan, 1, "192.168.1.0/25", NULL));

    /* Local match -> direct local send */
    tr_lan_iface_t local_target = {
        .mac = "AA:BB:CC:DD:EE:02",
        .ip = "10.0.1.55",
        .broadcast = "10.0.1.255",
        .subnet = "10.0.1.0/24",
    };
    mock_wake_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    tr_wol_wake_result_t res;
    tr_wol_wake_interfaces(&local_target, 1, NULL, NULL, 0, "local-box",
                           &local_lan, 1, mock_local_send, mock_relay_send, &ctx, &res);
    CHECK(res.ok && !res.relayed && res.http_status == 200);
    CHECK(strcmp(res.mac, "AA:BB:CC:DD:EE:02") == 0);
    CHECK(strcmp(res.via, "local-box") == 0);
    CHECK(ctx.local_calls == 1 && ctx.relay_calls == 0);

    /* Unequal overlapping prefixes: sender /25 uses its own broadcast (.127), not target's cached .255 */
    tr_lan_iface_t wider_target = {
        .mac = "AA:BB:CC:DD:EE:09",
        .ip = "192.168.1.50",
        .broadcast = "192.168.1.255",
        .subnet = "192.168.1.0/24",
    };
    memset(&ctx, 0, sizeof(ctx));
    tr_wol_wake_interfaces(&wider_target, 1, NULL, NULL, 0, "narrow-box",
                           &narrow_lan, 1, mock_local_send, mock_relay_send, &ctx, &res);
    CHECK(res.ok && !res.relayed && res.http_status == 200);
    CHECK(strcmp(ctx.last_bcast, "192.168.1.127") == 0);
    CHECK(tr_wol_is_allowed_local_broadcast(ctx.last_bcast, &narrow_lan, 1));
    CHECK(!tr_wol_is_allowed_local_broadcast(wider_target.broadcast, &narrow_lan, 1));

    /* Remote target with no matching online peer -> 409 */
    memset(&ctx, 0, sizeof(ctx));
    tr_wol_wake_interfaces(&remote_target, 1, NULL, NULL, 0, "local-box",
                           &local_lan, 1, mock_local_send, mock_relay_send, &ctx, &res);
    CHECK(!res.ok && res.http_status == 409);

    /* Remote target with online peer on same subnet -> relayed */
    tr_wol_online_peer_t relay_peer;
    memset(&relay_peer, 0, sizeof(relay_peer));
    snprintf(relay_peer.id, sizeof(relay_peer.id), "node-relay");
    snprintf(relay_peer.name, sizeof(relay_peer.name), "relay-box");
    snprintf(relay_peer.dns, sizeof(relay_peer.dns), "relay-box.tail.ts.net");
    relay_peer.available = true;
    relay_peer.lan_count = 1;
    snprintf(relay_peer.lans[0].mac, sizeof(relay_peer.lans[0].mac), "22:33:44:55:66:77");
    snprintf(relay_peer.lans[0].ip, sizeof(relay_peer.lans[0].ip), "192.168.50.10");
    snprintf(relay_peer.lans[0].broadcast, sizeof(relay_peer.lans[0].broadcast), "192.168.50.255");
    snprintf(relay_peer.lans[0].subnet, sizeof(relay_peer.lans[0].subnet), "192.168.50.0/24");

    memset(&ctx, 0, sizeof(ctx));
    tr_wol_wake_interfaces(&remote_target, 1, NULL, &relay_peer, 1, "local-box",
                           &local_lan, 1, mock_local_send, mock_relay_send, &ctx, &res);
    CHECK(res.ok && res.relayed && res.http_status == 200);
    CHECK(strcmp(res.via, "relay-box") == 0);
    CHECK(strcmp(ctx.last_relay_dns, "relay-box.tail.ts.net") == 0);
    CHECK(ctx.local_calls == 0 && ctx.relay_calls == 1);

    /* Relay error -> 502 */
    memset(&ctx, 0, sizeof(ctx));
    ctx.fail_relay = true;
    tr_wol_wake_interfaces(&remote_target, 1, NULL, &relay_peer, 1, "local-box",
                           &local_lan, 1, mock_local_send, mock_relay_send, &ctx, &res);
    CHECK(!res.ok && res.http_status == 502);

    /* Expired deadline stops cleanly without invoking relay */
    memset(&ctx, 0, sizeof(ctx));
    tr_wol_wake_interfaces_deadline(&remote_target, 1, NULL, &relay_peer, 1, "local-box",
                                    &local_lan, 1, mock_local_send, mock_relay_send, &ctx,
                                    1, &res);
    CHECK(!res.ok && res.http_status == 502 && ctx.relay_calls == 0);

    /* Multiple eligible target adapters: both local and relay paths wake every eligible MAC */
    tr_lan_iface_t dual_local[2] = {
        { .mac = "AA:BB:CC:DD:EE:11", .ip = "10.0.1.55", .broadcast = "10.0.1.255", .subnet = "10.0.1.0/24" },
        { .mac = "AA:BB:CC:DD:EE:12", .ip = "10.0.1.56", .broadcast = "10.0.1.255", .subnet = "10.0.1.0/24" },
    };
    memset(&ctx, 0, sizeof(ctx));
    tr_wol_wake_interfaces(dual_local, 2, NULL, NULL, 0, "local-box",
                           &local_lan, 1, mock_local_send, mock_relay_send, &ctx, &res);
    CHECK(res.ok && !res.relayed && res.http_status == 200 && ctx.local_calls == 2);

    tr_lan_iface_t dual_remote[2] = {
        { .mac = "11:22:33:44:55:61", .ip = "192.168.50.20", .broadcast = "192.168.50.255", .subnet = "192.168.50.0/24" },
        { .mac = "11:22:33:44:55:62", .ip = "192.168.50.21", .broadcast = "192.168.50.255", .subnet = "192.168.50.0/24" },
    };
    memset(&ctx, 0, sizeof(ctx));
    tr_wol_wake_interfaces(dual_remote, 2, NULL, &relay_peer, 1, "local-box",
                           &local_lan, 1, mock_local_send, mock_relay_send, &ctx, &res);
    CHECK(res.ok && res.relayed && res.http_status == 200 && ctx.relay_calls == 2);

    /* Mixed local + remote adapters wake both local and relayed MACs */
    tr_lan_iface_t mixed_targets[2] = { local_target, remote_target };
    memset(&ctx, 0, sizeof(ctx));
    tr_wol_wake_interfaces(mixed_targets, 2, NULL, &relay_peer, 1, "local-box",
                           &local_lan, 1, mock_local_send, mock_relay_send, &ctx, &res);
    CHECK(res.ok && res.http_status == 200 && ctx.local_calls == 1 && ctx.relay_calls == 1);

    /* Persistent WoL cache + query resolution + 0600 permissions */
    char cache_tmp[128];
    snprintf(cache_tmp, sizeof(cache_tmp), "/tmp/tr_test_wol_cache_%ld.json", (long)getpid());
    setenv("TAILREMOTE_WOL_CACHE_PATH", cache_tmp, 1);

    tr_wol_cached_peer_t item;
    memset(&item, 0, sizeof(item));
    snprintf(item.id, sizeof(item.id), "n12345");
    snprintf(item.name, sizeof(item.name), "Studio-PC");
    snprintf(item.dns, sizeof(item.dns), "studio-pc.tail9a.ts.net");
    snprintf(item.device_type, sizeof(item.device_type), "desktop");
    item.lan_count = 1;
    item.lans[0] = remote_target;
    item.updated_at = 1700000000;
    CHECK(tr_wol_cache_save(&item, 1));

    struct stat sb;
    CHECK(stat(cache_tmp, &sb) == 0);
    CHECK((sb.st_mode & 0777) == 0600);

    tr_wol_cached_peer_t loaded[4];
    CHECK(tr_wol_cache_load(loaded, 4) == 1);
    CHECK(strcmp(loaded[0].id, "n12345") == 0);
    CHECK(strcmp(loaded[0].lans[0].subnet, "192.168.50.0/24") == 0);

    tr_wol_cached_peer_t found;
    CHECK(tr_wol_cache_find_query(loaded, 1, "studio-pc", &found));
    CHECK(tr_wol_cache_find_query(loaded, 1, "n12345", &found));
    CHECK(tr_wol_cache_find_query(loaded, 1, "11:22:33:44:55:66", &found));
    CHECK(!tr_wol_cache_find_query(loaded, 1, "nonexistent", &found));

    tr_lan_iface_t resolved[4];
    CHECK(tr_wol_resolve_interfaces("studio-pc", &found, resolved, 4) == 1);
    CHECK(strcmp(resolved[0].mac, "11:22:33:44:55:66") == 0);

    /* Locked merge-and-save preserves existing on-disk entries while adding new ones */
    tr_wol_cached_peer_t item2;
    memset(&item2, 0, sizeof(item2));
    snprintf(item2.id, sizeof(item2.id), "n67890");
    snprintf(item2.name, sizeof(item2.name), "Office-Box");
    snprintf(item2.dns, sizeof(item2.dns), "office-box.tail9a.ts.net");
    snprintf(item2.device_type, sizeof(item2.device_type), "desktop");
    item2.lan_count = 1;
    item2.lans[0] = local_target;
    item2.updated_at = 1700000100;
    CHECK(tr_wol_cache_merge_and_save(&item2, 1));
    CHECK(tr_wol_cache_load(loaded, 4) == 2);
    CHECK(tr_wol_cache_find_query(loaded, 2, "studio-pc", &found));
    CHECK(tr_wol_cache_find_query(loaded, 2, "office-box", &found));

    unlink(cache_tmp);
    char cache_lock[160];
    snprintf(cache_lock, sizeof(cache_lock), "%s.lock", cache_tmp);
    unlink(cache_lock);
    unsetenv("TAILREMOTE_WOL_CACHE_PATH");
}

static void check_port_json(const char *json_num, uint16_t host_port, bool expect_ok, uint16_t expect_port) {
    char buf[128];
    snprintf(buf, sizeof(buf), "{\"port\":%s}", json_num);
    tr_jv_t *doc = tr_json_parse(buf, strlen(buf));
    CHECK(doc != NULL);
    uint16_t out = 0;
    bool ok = tr_settings_parse_direct_port_jv(tr_jv_get(doc, "port"), host_port, &out);
    CHECK(ok == expect_ok);
    if (expect_ok) CHECK(out == expect_port);
    tr_json_free(doc);
}

static void test_settings_persistence(void) {
    char settings_dir[128];
    char settings_tmp[160];
    char settings_lock[192];
    snprintf(settings_dir, sizeof(settings_dir), "/tmp/tr_test_settings_%ld", (long)getpid());
    snprintf(settings_tmp, sizeof(settings_tmp), "%s/settings.json", settings_dir);
    snprintf(settings_lock, sizeof(settings_lock), "%s.lock", settings_tmp);
    setenv("TAILREMOTE_SETTINGS_PATH", settings_tmp, 1);

    CHECK(tr_settings_is_valid_direct_port(7444, 7442));
    CHECK(tr_settings_is_valid_direct_port(8444, 7442));
    CHECK(!tr_settings_is_valid_direct_port(80, 7442));
    CHECK(!tr_settings_is_valid_direct_port(7443, 7442));
    CHECK(!tr_settings_is_valid_direct_port(17581, 7442));
    CHECK(!tr_settings_is_valid_direct_port(7442, 7442));

    /* Exact JSON port validation: reject fractional, int64-truncating, non-numeric */
    check_port_json("7444", 7442, true, 7444);
    check_port_json("8444.0", 7442, true, 8444);
    check_port_json("7444.5", 7442, false, 0);
    check_port_json("4294974740", 7442, false, 0); /* (1<<32) + 7444 */
    check_port_json("1e20", 7442, false, 0);
    check_port_json("-7444", 7442, false, 0);
    check_port_json("\"7444\"", 7442, false, 0);
    check_port_json("true", 7442, false, 0);
    check_port_json("7443", 7442, false, 0);
    check_port_json("17581", 7442, false, 0);
    check_port_json("7442", 7442, false, 0);

    tr_direct_settings_t unset_cfg;
    tr_settings_load_direct(&unset_cfg);
    CHECK(!unset_cfg.has_enabled);
    CHECK(!unset_cfg.enabled);
    CHECK(tr_settings_resolve_direct_enabled(&unset_cfg, false) == true);
    CHECK(tr_settings_resolve_direct_enabled(&unset_cfg, true) == false);

    CHECK(tr_settings_save_share_tab_is_direct(true));
    tr_settings_load_direct(&unset_cfg);
    CHECK(!unset_cfg.has_enabled);
    CHECK(tr_settings_resolve_direct_enabled(&unset_cfg, false) == true);
    CHECK(tr_settings_resolve_direct_enabled(&unset_cfg, true) == false);

    tr_direct_settings_t ds;
    memset(&ds, 0, sizeof(ds));
    ds.enabled = false;
    ds.port = 7444;
    CHECK(tr_settings_save_direct(&ds));
    tr_direct_settings_t disabled_cfg;
    tr_settings_load_direct(&disabled_cfg);
    CHECK(disabled_cfg.has_enabled);
    CHECK(!disabled_cfg.enabled);
    CHECK(tr_settings_resolve_direct_enabled(&disabled_cfg, false) == false);
    CHECK(tr_settings_resolve_direct_enabled(&disabled_cfg, true) == false);

    memset(&ds, 0, sizeof(ds));
    ds.enabled = true;
    ds.port = 8444;
    snprintf(ds.token, sizeof(ds.token), "0123456789abcdef0123456789abcdef");
    CHECK(tr_settings_save_direct(&ds));

    struct stat sb;
    CHECK(stat(settings_dir, &sb) == 0);
    CHECK((sb.st_mode & 0777) == 0700);
    CHECK(stat(settings_tmp, &sb) == 0);
    CHECK((sb.st_mode & 0777) == 0600);
    CHECK(stat(settings_lock, &sb) == 0);
    CHECK((sb.st_mode & 0777) == 0600);

    CHECK(chmod(settings_dir, 0755) == 0);
    CHECK(chmod(settings_tmp, 0644) == 0);
    tr_direct_settings_t repaired;
    tr_settings_load_direct(&repaired);
    CHECK(repaired.enabled == true && repaired.port == 8444);
    CHECK(stat(settings_dir, &sb) == 0);
    CHECK((sb.st_mode & 0777) == 0700);
    CHECK(stat(settings_tmp, &sb) == 0);
    CHECK((sb.st_mode & 0777) == 0600);

    CHECK(tr_settings_save_share_tab_is_direct(true));
    CHECK(tr_settings_load_share_tab_is_direct());

    tr_direct_settings_t loaded;
    tr_settings_load_direct(&loaded);
    CHECK(loaded.enabled == true);
    CHECK(loaded.port == 8444);
    CHECK(strcmp(loaded.token, "0123456789abcdef0123456789abcdef") == 0);

    CHECK(tr_settings_save_share_tab_is_direct(false));
    CHECK(!tr_settings_load_share_tab_is_direct());
    tr_settings_load_direct(&loaded);
    CHECK(loaded.enabled == true && loaded.port == 8444);

    /* Corrupted fractional/overflow port in settings.json falls back to default 7444 */
    const char *bad_port_json = "{\"directNetwork\":{\"enabled\":true,\"port\":4294974740,\"token\":\"abc\"}}";
    CHECK(tr_settings_write_atomic_0600(settings_tmp, bad_port_json, strlen(bad_port_json)));
    tr_settings_load_direct(&loaded);
    CHECK(loaded.enabled == true && loaded.port == 7444);

    unlink(settings_tmp);
    unlink(settings_lock);
    rmdir(settings_dir);
    unsetenv("TAILREMOTE_SETTINGS_PATH");
}

int main(void) {
    test_mac_parsing();
    test_magic_packet();
    test_subnet_and_broadcast();
    test_request_validation();
    test_cidr_and_relay_and_cache();
    test_settings_persistence();
    printf("test_wol: all assertions passed\n");
    return 0;
}
