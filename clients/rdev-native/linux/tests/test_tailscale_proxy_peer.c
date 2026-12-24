#include "host/tr_tailscale_proxy_peer.h"

#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static void write_fixture(const char *path, const char *content) {
    FILE *fp = fopen(path, "w");
    assert(fp != NULL);
    fputs(content, fp);
    fclose(fp);
}

static void test_ipv4_proc_net_tcp(void) {
    char path[] = "/tmp/tr_proc_tcp_XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);

    const char *fixture =
        "  sl  local_address rem_address   st tx_queue rx_queue tr tm->when retrnsmt   uid  timeout inode\n"
        "   0: 0100007F:E5A0 0100007F:1D12 01 00000000:00000000 00:00000000 00000000     0        0 12345 1 00000000 100 0 0 10 0\n"
        "   1: 0100007F:E5A1 0100007F:1D12 01 00000000:00000000 00:00000000 00000000  1000        0 12346 1 00000000 100 0 0 10 0\n"
        "   2: 08FB5F64:E5A2 0100007F:1D12 01 00000000:00000000 00:00000000 00000000     0        0 12347 1 00000000 100 0 0 10 0\n"
        "   3: 0100007F:E5A3 0100007F:1D12 05 00000000:00000000 00:00000000 00000000     0        0 12348 1 00000000 100 0 0 10 0\n"
        "   4: 0100007F:E5A4 0100007F:1D12 06 00000000:00000000 00:00000000 00000000     0        0 12349 1 00000000 100 0 0 10 0\n";
    write_fixture(path, fixture);

    uint32_t uid = 9999;
    assert(tr_proc_net_tcp_find_loopback_uid(path, false, 0xE5A0, 0x1D12, &uid));
    assert(uid == 0);

    uid = 0;
    assert(tr_proc_net_tcp_find_loopback_uid(path, false, 0xE5A1, 0x1D12, &uid));
    assert(uid == 1000);

    assert(!tr_proc_net_tcp_find_loopback_uid(path, false, 0xE5A2, 0x1D12, &uid));
    assert(!tr_proc_net_tcp_find_loopback_uid(path, false, 0xE5A3, 0x1D12, &uid));
    assert(!tr_proc_net_tcp_find_loopback_uid(path, false, 0xE5A4, 0x1D12, &uid));
    assert(!tr_proc_net_tcp_find_loopback_uid(path, false, 0x1D12, 0xE5A0, &uid));
    assert(!tr_proc_net_tcp_find_loopback_uid(path, false, 0xFFFF, 0x1D12, &uid));

    unlink(path);
}

static void test_ipv6_proc_net_tcp6(void) {
    char path[] = "/tmp/tr_proc_tcp6_XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);

    const char *fixture =
        "  sl  local_address                         remote_address                        st tx_queue rx_queue tr tm->when retrnsmt   uid  timeout inode\n"
        "   0: 00000000000000000000000001000000:C001 00000000000000000000000001000000:1D12 01 00000000:00000000 00:00000000 00000000     0        0 55555\n"
        "   1: 0000000000000000FFFF00000100007F:C002 0000000000000000FFFF00000100007F:1D12 01 00000000:00000000 00:00000000 00000000  1000        0 55556\n"
        "   2: 5C117AFD0000E0A10000000009FB2895:C003 00000000000000000000000001000000:1D12 01 00000000:00000000 00:00000000 00000000     0        0 55557\n"
        "   3: 00000000000000000000000001000000:C004 00000000000000000000000001000000:1D12 05 00000000:00000000 00:00000000 00000000     0        0 55558\n"
        "   4: 00000000000000000000000001000000:C005 00000000000000000000000001000000:1D12 06 00000000:00000000 00:00000000 00000000     0        0 55559\n";
    write_fixture(path, fixture);

    uint32_t uid = 9999;
    assert(tr_proc_net_tcp_find_loopback_uid(path, true, 0xC001, 0x1D12, &uid));
    assert(uid == 0);

    uid = 0;
    assert(tr_proc_net_tcp_find_loopback_uid(path, true, 0xC002, 0x1D12, &uid));
    assert(uid == 1000);

    assert(!tr_proc_net_tcp_find_loopback_uid(path, true, 0xC003, 0x1D12, &uid));
    assert(!tr_proc_net_tcp_find_loopback_uid(path, true, 0xC004, 0x1D12, &uid));
    assert(!tr_proc_net_tcp_find_loopback_uid(path, true, 0xC005, 0x1D12, &uid));

    unlink(path);
}

static void test_rejects_invalid_inputs(void) {
    assert(!tr_tailscale_is_trusted_loopback_proxy(NULL, 12345, 7442));
    assert(!tr_tailscale_is_trusted_loopback_proxy("192.168.1.5", 12345, 7442));
    assert(!tr_tailscale_is_trusted_loopback_proxy("127.0.0.1", 0, 7442));
    assert(!tr_tailscale_is_trusted_loopback_proxy("127.0.0.1", 12345, 0));
}

int main(void) {
    test_ipv4_proc_net_tcp();
    test_ipv6_proc_net_tcp6();
    test_rejects_invalid_inputs();
    printf("test_tailscale_proxy_peer: PASS\n");
    return 0;
}
