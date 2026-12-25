#include "host/tr_update.h"
#include "tr_json.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int g_checks = 0;

#define CHECK(cond)                                                                      \
    do {                                                                                 \
        ++g_checks;                                                                      \
        if (!(cond)) {                                                                   \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);              \
            exit(1);                                                                     \
        }                                                                                \
    } while (0)

static int64_t now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000LL);
}

static void nap_ms(int ms) {
    struct timespec nap = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&nap, NULL);
}

static void test_semver_comparisons(void) {
    /* Strict upgrades */
    CHECK(tr_update_semver_is_newer("2.2.0", "2.1.0"));
    CHECK(tr_update_semver_is_newer("v2.2.0", "2.1.0"));
    CHECK(tr_update_semver_is_newer("V2.2.1", "v2.2.0"));
    CHECK(tr_update_semver_is_newer("3.0.0", "2.99.99"));
    CHECK(tr_update_semver_is_newer("2.10.0", "2.2.9"));
    CHECK(tr_update_semver_is_newer("2.1.1", "2.1"));
    CHECK(tr_update_semver_is_newer(" 2.2.0 \n", "2.1.0"));
    CHECK(tr_update_semver_is_newer("2.2.0", "2.2.0-rc1"));

    /* SemVer 2.0 prerelease precedence */
    CHECK(tr_update_semver_is_newer("2.2.0-rc.2", "2.2.0-rc.1"));
    CHECK(tr_update_semver_is_newer("2.2.0-rc.10", "2.2.0-rc.2"));
    CHECK(tr_update_semver_is_newer("2.2.0-rc2", "2.2.0-rc1"));
    CHECK(tr_update_semver_is_newer("2.2.0-alpha.beta", "2.2.0-alpha.1"));
    CHECK(tr_update_semver_is_newer("2.2.0-alpha.1", "2.2.0-alpha"));
    CHECK(tr_update_semver_is_newer("2.2.0-beta", "2.2.0-alpha.9"));
    CHECK(!tr_update_semver_is_newer("2.2.0-rc.1", "2.2.0-rc.2"));
    CHECK(!tr_update_semver_is_newer("2.2.0-rc.2", "2.2.0-rc.10"));
    CHECK(!tr_update_semver_is_newer("2.2.0-alpha.1", "2.2.0-alpha.beta"));
    CHECK(!tr_update_semver_is_newer("2.2.0-alpha", "2.2.0-alpha.1"));
    CHECK(!tr_update_semver_is_newer("2.2.0-rc.1", "2.2.0-rc.1"));

    /* Equal & downgrade rejections */
    CHECK(!tr_update_semver_is_newer("2.1.0", "2.1.0"));
    CHECK(!tr_update_semver_is_newer("v2.1.0", "2.1.0"));
    CHECK(!tr_update_semver_is_newer("2.1", "2.1.0"));
    CHECK(!tr_update_semver_is_newer("2.0.9", "2.1.0"));
    CHECK(!tr_update_semver_is_newer("1.9.9", "2.0.0"));
    CHECK(!tr_update_semver_is_newer("2.2.0-rc1", "2.2.0"));

    /* Malformed inputs */
    CHECK(!tr_update_semver_is_newer("", "2.1.0"));
    CHECK(!tr_update_semver_is_newer("2.2.0", ""));
    CHECK(!tr_update_semver_is_newer(NULL, "2.1.0"));
    CHECK(!tr_update_semver_is_newer("2.2.0", NULL));
    CHECK(!tr_update_semver_is_newer("v", "2.1.0"));
    CHECK(!tr_update_semver_is_newer("2", "1.0.0"));
    CHECK(!tr_update_semver_is_newer("2..0", "2.0.0"));
    CHECK(!tr_update_semver_is_newer("2.2.0.", "2.1.0"));
    CHECK(!tr_update_semver_is_newer("2.2.0abc", "2.1.0"));
    CHECK(!tr_update_semver_is_newer("-2.2.0", "2.1.0"));
    CHECK(!tr_update_semver_is_newer("2.2.0-", "2.1.0"));
    CHECK(!tr_update_semver_is_newer("2.2.0+", "2.1.0"));
    CHECK(!tr_update_semver_is_newer("2.2.0-rc..1", "2.1.0"));
    CHECK(!tr_update_semver_is_newer("2.2.0-.rc1", "2.1.0"));
    CHECK(!tr_update_semver_is_newer("2.2.0-rc1.", "2.1.0"));
    CHECK(!tr_update_semver_is_newer("2.2.0;rm -rf /", "2.1.0"));
}

static void test_manifest_parsing(void) {
    tr_update_info_t info;

    const char *full_json =
        "{"
        "  \"version\": \"2.2.0\","
        "  \"notes\": \"Linux update notifications and bug fixes.\","
        "  \"platforms\": {"
        "    \"linux-arch-x86_64\": {"
        "      \"version\": \"2.2.0\","
        "      \"urls\": [\"https://github.com/LewisOrton/tailremote/releases/download/v2.2.0/tailremote-2.2.0-1-x86_64.pkg.tar.zst\"],"
        "      \"sha256\": \"0123456789abcdef0123456789abcdef0123456789abcdef0123456789ABCDEF\""
        "    },"
        "    \"linux-deb-amd64\": {"
        "      \"version\": \"2.2.0\","
        "      \"urls\": [\"https://github.com/LewisOrton/tailremote/releases/download/v2.2.0/tailremote_2.2.0_amd64.deb\"],"
        "      \"sha256\": \"fedcba9876543210\""
        "    },"
        "    \"linux-deb-arm64\": {"
        "      \"version\": \"2.2.1\","
        "      \"urls\": [\"https://dl.tailremote.com/releases/v2.2.1/tailremote_2.2.1_arm64.deb\"],"
        "      \"sha256\": \"1122334455667788\""
        "    }"
        "  }"
        "}";
    CHECK(tr_update_parse_manifest(full_json, strlen(full_json), "2.1.0", &info));
    CHECK(info.available == true);
    CHECK(info.pkg_url[0] != '\0');

    CHECK(tr_update_parse_manifest_for_platform(full_json, strlen(full_json), "2.1.0", "linux-arch-x86_64", &info));
    CHECK(info.available == true);
    CHECK(strcmp(info.current, "2.1.0") == 0);
    CHECK(strcmp(info.latest, "2.2.0") == 0);
    CHECK(strcmp(info.notes, "Linux update notifications and bug fixes.") == 0);
    CHECK(strcmp(info.release_url, "https://github.com/LewisOrton/tailremote/releases/tag/v2.2.0") == 0);
    CHECK(strcmp(info.pkg_url, "https://github.com/LewisOrton/tailremote/releases/download/v2.2.0/tailremote-2.2.0-1-x86_64.pkg.tar.zst") == 0);
    CHECK(strcmp(info.sha256, "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef") == 0);

    CHECK(tr_update_parse_manifest_for_platform(full_json, strlen(full_json), "2.1.0", "linux-deb-amd64", &info));
    CHECK(info.available == true);
    CHECK(strcmp(info.latest, "2.2.0") == 0);
    CHECK(strcmp(info.pkg_url, "https://github.com/LewisOrton/tailremote/releases/download/v2.2.0/tailremote_2.2.0_amd64.deb") == 0);
    CHECK(info.sha256[0] == '\0');

    CHECK(tr_update_parse_manifest_for_platform(full_json, strlen(full_json), "2.2.0", "linux-deb-arm64", &info));
    CHECK(info.available == true);
    CHECK(strcmp(info.latest, "2.2.1") == 0);
    CHECK(strcmp(info.pkg_url, "https://dl.tailremote.com/releases/v2.2.1/tailremote_2.2.1_arm64.deb") == 0);

    /* Up-to-date and downgrade cases */
    CHECK(tr_update_parse_manifest_for_platform(full_json, strlen(full_json), "2.2.0", "linux-arch-x86_64", &info));
    CHECK(info.available == false);
    CHECK(strcmp(info.latest, "2.2.0") == 0);

    CHECK(tr_update_parse_manifest_for_platform(full_json, strlen(full_json), "2.3.0", "linux-arch-x86_64", &info));
    CHECK(info.available == false);

    /* Minimal manifest with custom releaseUrl */
    const char *min_json =
        "{\"version\":\"v2.2.1\",\"releaseUrl\":\"https://tailremote.com/releases/v2.2.1\"}";
    CHECK(tr_update_parse_manifest(min_json, strlen(min_json), "2.1.0", &info));
    CHECK(info.available == true);
    CHECK(strcmp(info.latest, "2.2.1") == 0);
    CHECK(strcmp(info.release_url, "https://tailremote.com/releases/v2.2.1") == 0);

    /* Platform-specific version overrides top-level version */
    const char *plat_override =
        "{\"version\":\"2.1.0\",\"platforms\":{\"linux-arch-x86_64\":{\"version\":\"2.2.3\"}}}";
    CHECK(tr_update_parse_manifest_for_platform(plat_override, strlen(plat_override), "2.1.0", "linux-arch-x86_64", &info));
    CHECK(info.available == true);
    CHECK(strcmp(info.latest, "2.2.3") == 0);

    /* Unsafe releaseUrl is ignored and falls back to GitHub tag URL */
    const char *unsafe_url_json =
        "{\"version\":\"2.2.0\",\"releaseUrl\":\"javascript:alert(1)\"}";
    CHECK(tr_update_parse_manifest(unsafe_url_json, strlen(unsafe_url_json), "2.1.0", &info));
    CHECK(info.available == true);
    CHECK(strcmp(info.release_url, "https://github.com/LewisOrton/tailremote/releases/tag/v2.2.0") == 0);

    /* Malformed JSON & invalid manifests */
    CHECK(!tr_update_parse_manifest("", 0, "2.1.0", &info));
    CHECK(!tr_update_parse_manifest("{bad json", 9, "2.1.0", &info));
    CHECK(!tr_update_parse_manifest("[]", 2, "2.1.0", &info));
    CHECK(!tr_update_parse_manifest("{}", 2, "2.1.0", &info));
    CHECK(!tr_update_parse_manifest("{\"version\":123}", 15, "2.1.0", &info));
    CHECK(!tr_update_parse_manifest("{\"version\":\"not-a-ver\"}", 23, "2.1.0", &info));
}

static void test_command_formatting(void) {
    char cmd[768];
    const char *good_sha = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789ABCDEF";

    /* Arch: downloads into private mktemp -d, verifies sha256sum when provided, installs local file with pacman -U */
    CHECK(tr_update_format_command_for_platform(
        "2.2.0",
        "https://github.com/LewisOrton/tailremote/releases/download/v2.2.0/tailremote-2.2.0-1-x86_64.pkg.tar.zst?download=1",
        good_sha,
        "linux-arch-x86_64",
        cmd, sizeof(cmd)));
    CHECK(strstr(cmd, "d=$(mktemp -d)") != NULL);
    CHECK(strstr(cmd, "trap 'rm -rf \"$d\"' EXIT") != NULL);
    CHECK(strstr(cmd, "/tmp/tailremote") == NULL);
    CHECK(strstr(cmd, "f=\"$d/tailremote-2.2.0-1-x86_64.pkg.tar.zst\"; curl -fsSL -o \"$f\" 'https://github.com/LewisOrton/tailremote/releases/download/v2.2.0/tailremote-2.2.0-1-x86_64.pkg.tar.zst?download=1'") != NULL);
    CHECK(strstr(cmd, "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef") != NULL);
    CHECK(strstr(cmd, "sha256sum -c -") != NULL);
    CHECK(strstr(cmd, "sudo pacman -U \"$f\"") != NULL);
    CHECK(strstr(cmd, "systemctl --user daemon-reload") != NULL);
    CHECK(strstr(cmd, "systemctl --user reenable tailremote-host.service") != NULL);
    CHECK(strstr(cmd, "systemctl --user restart tailremote-host.service") != NULL);

    /* Arch without sha256 or with malformed/injection sha256 omits sha256sum cleanly */
    CHECK(tr_update_format_command_for_platform(
        "2.2.0", NULL, "bad;rm -rf /", "linux-arch-x86_64", cmd, sizeof(cmd)));
    CHECK(strstr(cmd, "d=$(mktemp -d)") != NULL);
    CHECK(strstr(cmd, "/tmp/tailremote") == NULL);
    CHECK(strstr(cmd, "sha256sum") == NULL);
    CHECK(strstr(cmd, "rm -rf /") == NULL);
    CHECK(strstr(cmd, "sudo pacman -U \"$f\"") != NULL);

    /* Single quote in pkg URL is rejected and falls back to canonical GitHub URL */
    CHECK(!tr_update_is_safe_url("https://github.com/LewisOrton/tailremote/releases/download/v2.2.0/a'b.pkg.tar.zst"));
    CHECK(tr_update_format_command_for_platform(
        "2.2.0",
        "https://github.com/LewisOrton/tailremote/releases/download/v2.2.0/a'b.pkg.tar.zst",
        NULL,
        "linux-arch-x86_64",
        cmd, sizeof(cmd)));
    CHECK(strstr(cmd, "a'b") == NULL);
    CHECK(strstr(cmd, "'https://github.com/LewisOrton/tailremote/releases/download/v2.2.0/tailremote-2.2.0-1-x86_64.pkg.tar.zst'") != NULL);

    /* Untrusted / shell-injection pkg URL falls back to canonical GitHub URL */
    CHECK(tr_update_format_command_for_platform(
        "2.2.0",
        "https://evil.example.com/pkg;rm -rf /",
        NULL,
        "linux-arch-x86_64",
        cmd, sizeof(cmd)));
    CHECK(strstr(cmd, "evil.example.com") == NULL);
    CHECK(strstr(cmd, "'https://github.com/LewisOrton/tailremote/releases/download/v2.2.0/tailremote-2.2.0-1-x86_64.pkg.tar.zst'") != NULL);

    /* Debian/Ubuntu amd64: private mktemp -d + trusted URL + sha256sum + apt-get install */
    CHECK(tr_update_format_command_for_platform(
        "2.4.0",
        "https://dl.tailremote.com/releases/v2.4.0/tailremote_2.4.0_amd64.deb",
        good_sha,
        "linux-deb-amd64",
        cmd, sizeof(cmd)));
    CHECK(strstr(cmd, "d=$(mktemp -d)") != NULL);
    CHECK(strstr(cmd, "trap 'rm -rf \"$d\"' EXIT") != NULL);
    CHECK(strstr(cmd, "/tmp/tailremote") == NULL);
    CHECK(strstr(cmd, "f=\"$d/tailremote-2.4.0-amd64.deb\"") != NULL);
    CHECK(strstr(cmd, "'https://dl.tailremote.com/releases/v2.4.0/tailremote_2.4.0_amd64.deb'") != NULL);
    CHECK(strstr(cmd, "sha256sum -c -") != NULL);
    CHECK(strstr(cmd, "sudo apt-get install -y \"$f\"") != NULL);
    CHECK(strstr(cmd, "systemctl --user daemon-reload") != NULL);
    CHECK(strstr(cmd, "systemctl --user reenable tailremote-host.service") != NULL);
    CHECK(strstr(cmd, "systemctl --user restart tailremote-host.service") != NULL);

    /* Debian/Ubuntu arm64: untrusted URL falls back to canonical GitHub arm64 .deb URL */
    CHECK(tr_update_format_command_for_platform(
        "2.4.0",
        "https://evil.example.com/bad.deb",
        NULL,
        "linux-deb-arm64",
        cmd, sizeof(cmd)));
    CHECK(strstr(cmd, "evil.example.com") == NULL);
    CHECK(strstr(cmd, "d=$(mktemp -d)") != NULL);
    CHECK(strstr(cmd, "/tmp/tailremote") == NULL);
    CHECK(strstr(cmd, "f=\"$d/tailremote-2.4.0-arm64.deb\"") != NULL);
    CHECK(strstr(cmd, "'https://github.com/LewisOrton/tailremote/releases/download/v2.4.0/tailremote_2.4.0_arm64.deb'") != NULL);
    CHECK(strstr(cmd, "sudo apt-get install -y \"$f\"") != NULL);

    /* Default platform key is valid and formats a command */
    const char *plat = tr_update_platform_key();
    CHECK(strcmp(plat, "linux-arch-x86_64") == 0 ||
          strcmp(plat, "linux-deb-amd64") == 0 ||
          strcmp(plat, "linux-deb-arm64") == 0);
    CHECK(tr_update_format_command("2.4.0", NULL, NULL, cmd, sizeof(cmd)));
    CHECK(strstr(cmd, "systemctl --user restart tailremote-host.service") != NULL);

    /* Invalid version fails */
    CHECK(!tr_update_format_command("2.2.0;id", NULL, NULL, cmd, sizeof(cmd)));
    CHECK(!tr_update_format_command("", NULL, NULL, cmd, sizeof(cmd)));
}

typedef struct {
    atomic_bool *stop_flag;
    bool result;
} cancel_ctx_t;

static void *fetch_worker(void *arg) {
    cancel_ctx_t *ctx = (cancel_ctx_t *)arg;
    tr_update_info_t info;
    ctx->result = tr_update_fetch("2.1.0", ctx->stop_flag, &info);
    return NULL;
}

static void test_fetch_cancellation(void) {
    /* Pre-cancelled stop flag returns immediately */
    atomic_bool pre_stop = true;
    tr_update_info_t info;
    CHECK(!tr_update_fetch("2.1.0", &pre_stop, &info));

    /* Mid-flight cancellation against a stalled local TCP listener */
    int srv = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(srv >= 0);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    CHECK(bind(srv, (struct sockaddr *)&addr, sizeof(addr)) == 0);
    CHECK(listen(srv, 4) == 0);
    socklen_t alen = sizeof(addr);
    CHECK(getsockname(srv, (struct sockaddr *)&addr, &alen) == 0);

    char url[128];
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/latest.json", (unsigned)ntohs(addr.sin_port));
    CHECK(setenv("TAILREMOTE_UPDATE_URL", url, 1) == 0);

    atomic_bool stop = false;
    cancel_ctx_t ctx = { .stop_flag = &stop, .result = true };
    int64_t t0 = now_ms();
    pthread_t th;
    CHECK(pthread_create(&th, NULL, fetch_worker, &ctx) == 0);

    struct timespec sleep_ts = { 0, 120 * 1000 * 1000 };
    nanosleep(&sleep_ts, NULL);
    atomic_store(&stop, true);
    CHECK(pthread_join(th, NULL) == 0);
    int64_t elapsed = now_ms() - t0;

    unsetenv("TAILREMOTE_UPDATE_URL");
    close(srv);

    CHECK(ctx.result == false);
    CHECK(elapsed < 2000);
}

static void write_exec_script(const char *path, const char *body) {
    FILE *f = fopen(path, "w");
    CHECK(f != NULL);
    CHECK(fputs(body, f) >= 0);
    CHECK(fclose(f) == 0);
    CHECK(chmod(path, 0755) == 0);
}

typedef struct {
    int srv_fd;
    atomic_bool allow_manifest;
    atomic_bool stop;
} manifest_srv_ctx_t;

static void *manifest_server_thread(void *arg) {
    manifest_srv_ctx_t *ctx = (manifest_srv_ctx_t *)arg;
    static const char kBody[] =
        "{\"version\":\"9.9.9\",\"notes\":\"Web update test\",\"platforms\":{"
        "\"linux-arch-x86_64\":{\"version\":\"9.9.9\",\"urls\":[\"https://dl.tailremote.com/releases/v9.9.9/tailremote-9.9.9-1-x86_64.pkg.tar.zst\"],\"sha256\":\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\"},"
        "\"linux-deb-amd64\":{\"version\":\"9.9.9\",\"urls\":[\"https://dl.tailremote.com/releases/v9.9.9/tailremote_9.9.9_amd64.deb\"],\"sha256\":\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\"},"
        "\"linux-deb-arm64\":{\"version\":\"9.9.9\",\"urls\":[\"https://dl.tailremote.com/releases/v9.9.9/tailremote_9.9.9_arm64.deb\"],\"sha256\":\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\"}}}";
    while (!atomic_load(&ctx->stop)) {
        struct pollfd pfd = { .fd = ctx->srv_fd, .events = POLLIN, .revents = 0 };
        if (poll(&pfd, 1, 50) <= 0) continue;
        int cfd = accept(ctx->srv_fd, NULL, NULL);
        if (cfd < 0) continue;
        char req_buf[1024];
        (void)recv(cfd, req_buf, sizeof(req_buf), 0);
        while (!atomic_load(&ctx->allow_manifest) && !atomic_load(&ctx->stop)) nap_ms(20);
        if (!atomic_load(&ctx->stop)) {
            char resp[2048];
            int rn = snprintf(resp, sizeof(resp),
                              "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
                              "Content-Length: %zu\r\nConnection: close\r\n\r\n%s",
                              sizeof(kBody) - 1, kBody);
            if (rn > 0) (void)send(cfd, resp, (size_t)rn, 0);
        }
        close(cfd);
    }
    return NULL;
}

static uint16_t bind_ephemeral_port(int *out_fd) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(fd >= 0);
    struct sockaddr_in addr = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    CHECK(bind(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0);
    CHECK(listen(fd, 8) == 0);
    socklen_t alen = sizeof(addr);
    CHECK(getsockname(fd, (struct sockaddr *)&addr, &alen) == 0);
    uint16_t port = ntohs(addr.sin_port);
    if (out_fd) *out_fd = fd;
    else close(fd);
    return port;
}

static int http_req(uint16_t port, const char *method, const char *path,
                    const char *origin, const char *cookie, const char *body,
                    char *resp_buf, size_t resp_cap, const char **json_out) {
    if (json_out) *json_out = NULL;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct timeval tv = { .tv_sec = 2, .tv_usec = 0 };
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    struct sockaddr_in addr = {
        .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK), .sin_port = htons(port)
    };
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) { close(fd); return -1; }
    char req[1024];
    int n = snprintf(req, sizeof(req),
                     "%s %s HTTP/1.1\r\nHost: 127.0.0.1:%u\r\n%s%s%s%s%s%s%s%zu\r\n"
                     "Connection: close\r\n\r\n%s",
                     method, path, (unsigned)port,
                     origin ? "Origin: " : "", origin ? origin : "", origin ? "\r\n" : "",
                     cookie ? "Cookie: tr_auth=" : "", cookie ? cookie : "", cookie ? "\r\n" : "",
                     body ? "Content-Type: application/json\r\nContent-Length: " : "Content-Length: ",
                     body ? strlen(body) : (size_t)0, body ? body : "");
    CHECK(n > 0 && (size_t)n < sizeof(req));
    CHECK(send(fd, req, (size_t)n, 0) == (ssize_t)n);
    size_t total = 0;
    while (total + 1 < resp_cap) {
        ssize_t r = recv(fd, resp_buf + total, resp_cap - 1 - total, 0);
        if (r <= 0) break;
        total += (size_t)r;
    }
    close(fd);
    resp_buf[total] = '\0';
    int status = -1;
    (void)sscanf(resp_buf, "HTTP/%*d.%*d %d", &status);
    char *sep = strstr(resp_buf, "\r\n\r\n");
    if (sep && json_out) *json_out = sep + 4;
    return status;
}

static struct {
    pid_t host_pid;
    manifest_srv_ctx_t mctx;
    pthread_t mth;
    bool mth_started;
    char tmpdir[256];
} g_http_cleanup = { .host_pid = 0, .mctx = { .srv_fd = -1 } };

static void cleanup_http_contract(void) {
    if (g_http_cleanup.host_pid > 0) {
        kill(g_http_cleanup.host_pid, SIGTERM);
        (void)waitpid(g_http_cleanup.host_pid, NULL, 0);
        g_http_cleanup.host_pid = 0;
    }
    if (g_http_cleanup.mth_started) {
        atomic_store(&g_http_cleanup.mctx.stop, true);
        (void)pthread_join(g_http_cleanup.mth, NULL);
        g_http_cleanup.mth_started = false;
    }
    if (g_http_cleanup.mctx.srv_fd >= 0) {
        close(g_http_cleanup.mctx.srv_fd);
        g_http_cleanup.mctx.srv_fd = -1;
    }
    if (g_http_cleanup.tmpdir[0]) {
        static const char *const kFiles[] = {
            "launched", "fail_term", "settings.json",
            "bin/omarchy-launch-floating-terminal-with-presentation", "bin/curl",
            "web/index.html"
        };
        char p[384];
        for (size_t i = 0; i < sizeof(kFiles) / sizeof(kFiles[0]); ++i) {
            snprintf(p, sizeof(p), "%s/%s", g_http_cleanup.tmpdir, kFiles[i]);
            (void)unlink(p);
        }
        snprintf(p, sizeof(p), "%s/bin", g_http_cleanup.tmpdir);
        (void)rmdir(p);
        snprintf(p, sizeof(p), "%s/web", g_http_cleanup.tmpdir);
        (void)rmdir(p);
        (void)rmdir(g_http_cleanup.tmpdir);
        g_http_cleanup.tmpdir[0] = '\0';
    }
}

static void test_http_update_contract(const char *host_bin) {
    char tmpdir[] = "/tmp/tr-update-http-XXXXXX";
    CHECK(mkdtemp(tmpdir) != NULL);
    snprintf(g_http_cleanup.tmpdir, sizeof(g_http_cleanup.tmpdir), "%s", tmpdir);
    atexit(cleanup_http_contract);

    char bin_dir[256], web_dir[256], idx_path[300], settings_path[300];
    char curl_link[300], term_path[320], fail_path[300], marker_path[300];
    snprintf(bin_dir, sizeof(bin_dir), "%s/bin", tmpdir);
    snprintf(web_dir, sizeof(web_dir), "%s/web", tmpdir);
    snprintf(idx_path, sizeof(idx_path), "%s/index.html", web_dir);
    snprintf(settings_path, sizeof(settings_path), "%s/settings.json", tmpdir);
    snprintf(curl_link, sizeof(curl_link), "%s/curl", bin_dir);
    snprintf(term_path, sizeof(term_path), "%s/omarchy-launch-floating-terminal-with-presentation", bin_dir);
    snprintf(fail_path, sizeof(fail_path), "%s/fail_term", tmpdir);
    snprintf(marker_path, sizeof(marker_path), "%s/launched", tmpdir);

    CHECK(mkdir(bin_dir, 0755) == 0);
    CHECK(mkdir(web_dir, 0755) == 0);
    write_exec_script(idx_path, "<!doctype html><script></script>");
    const char *curl_real = access("/usr/bin/curl", X_OK) == 0 ? "/usr/bin/curl" : "/bin/curl";
    CHECK(symlink(curl_real, curl_link) == 0);

    char term_script[768];
    snprintf(term_script, sizeof(term_script),
             "#!/bin/sh\nif [ -f '%s' ]; then exit 1; fi\necho x >> '%s'\nexit 0\n",
             fail_path, marker_path);
    write_exec_script(term_path, term_script);
    write_exec_script(fail_path, "1");

    uint16_t manifest_port = bind_ephemeral_port(&g_http_cleanup.mctx.srv_fd);
    uint16_t host_port = bind_ephemeral_port(NULL);

    atomic_store(&g_http_cleanup.mctx.allow_manifest, false);
    atomic_store(&g_http_cleanup.mctx.stop, false);
    CHECK(pthread_create(&g_http_cleanup.mth, NULL, manifest_server_thread, &g_http_cleanup.mctx) == 0);
    g_http_cleanup.mth_started = true;

    char port_str[16], upd_url[128], origin[64];
    snprintf(port_str, sizeof(port_str), "%u", (unsigned)host_port);
    snprintf(upd_url, sizeof(upd_url), "http://127.0.0.1:%u/latest.json", (unsigned)manifest_port);
    snprintf(origin, sizeof(origin), "http://127.0.0.1:%u", (unsigned)host_port);

    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }
        setenv("TAILREMOTE_UPDATE_URL", upd_url, 1);
        setenv("TAILREMOTE_SETTINGS_PATH", settings_path, 1);
        setenv("PATH", bin_dir, 1);
        setenv("XDG_RUNTIME_DIR", tmpdir, 1);
        unsetenv("WAYLAND_DISPLAY");
        unsetenv("HYPRLAND_INSTANCE_SIGNATURE");
        /* Exercise the standalone host updater. The NX entry point selects
         * RDev mode by argv[0] and uses a different update protocol. */
        unsetenv("RDEV_SERVER");
        char *const argv[] = {
            "local-host", "up", "--direct",
            "--port", port_str, "--token", "TEST12",
            "--no-serve", "--web-dir", web_dir, NULL
        };
        execv(host_bin, argv);
        _exit(127);
    }
    g_http_cleanup.host_pid = pid;

    char resp[8192];
    const char *body = NULL;
    int st = -1;
    for (int i = 0; i < 100; ++i) {
        st = http_req(host_port, "GET", "/api/status", NULL, NULL, NULL, resp, sizeof(resp), &body);
        if (st == 401) break;
        nap_ms(50);
    }
    CHECK(st == 401);

    /* Auth and Origin guards on POST /api/update/install */
    CHECK(http_req(host_port, "POST", "/api/update/install", "http://evil.example", NULL, NULL,
                   resp, sizeof(resp), &body) == 403);
    CHECK(http_req(host_port, "POST", "/api/update/install", origin, NULL, NULL,
                   resp, sizeof(resp), &body) == 401);
    CHECK(http_req(host_port, "POST", "/api/auth", origin, NULL, "{\"token\":\"TEST12\"}",
                   resp, sizeof(resp), &body) == 200);

    /* Idle /api/status omits "available" and /api/update/install returns 409 */
    CHECK(http_req(host_port, "GET", "/api/status", NULL, "TEST12", NULL,
                   resp, sizeof(resp), &body) == 200);
    tr_jv_t *root = tr_json_parse(body, strlen(body));
    CHECK(root != NULL);
    const tr_jv_t *upd = tr_jv_get(root, "update");
    CHECK(upd != NULL);
    CHECK(strcmp(tr_jv_str(tr_jv_get(upd, "state"), ""), "idle") == 0);
    CHECK(tr_jv_get(upd, "available") == NULL);
    tr_json_free(root);

    CHECK(http_req(host_port, "POST", "/api/update/install", origin, "TEST12", NULL,
                   resp, sizeof(resp), &body) == 409);

    /* Release manifest and wait for update availability */
    atomic_store(&g_http_cleanup.mctx.allow_manifest, true);
    bool got_avail = false;
    for (int i = 0; i < 80; ++i) {
        st = http_req(host_port, "GET", "/api/status", NULL, "TEST12", NULL,
                      resp, sizeof(resp), &body);
        if (st == 200 && body) {
            root = tr_json_parse(body, strlen(body));
            upd = tr_jv_get(root, "update");
            if (upd && strcmp(tr_jv_str(tr_jv_get(upd, "state"), ""), "available") == 0) {
                CHECK(strcmp(tr_jv_str(tr_jv_get(upd, "available"), ""), "9.9.9") == 0);
                CHECK(strcmp(tr_jv_str(tr_jv_get(upd, "latest"), ""), "9.9.9") == 0);
                CHECK(strcmp(tr_jv_str(tr_jv_get(upd, "notes"), ""), "Web update test") == 0);
                got_avail = true;
                tr_json_free(root);
                break;
            }
            tr_json_free(root);
        }
        nap_ms(50);
    }
    CHECK(got_avail);

    /* Wrong Origin is rejected even when authenticated */
    CHECK(http_req(host_port, "POST", "/api/update/install", "http://evil.example", "TEST12", NULL,
                   resp, sizeof(resp), &body) == 403);

    /* Terminal launch failure returns 500 with plain-English error */
    CHECK(http_req(host_port, "POST", "/api/update/install", origin, "TEST12", NULL,
                   resp, sizeof(resp), &body) == 500);
    root = tr_json_parse(body, strlen(body));
    CHECK(root != NULL);
    CHECK(tr_jv_str(tr_jv_get(root, "error"), "")[0] != '\0');
    tr_json_free(root);

    /* Terminal launch success returns 200 with non-blocking state "available" */
    CHECK(unlink(fail_path) == 0);
    CHECK(http_req(host_port, "POST", "/api/update/install", origin, "TEST12", NULL,
                   resp, sizeof(resp), &body) == 200);
    root = tr_json_parse(body, strlen(body));
    CHECK(root != NULL);
    CHECK(tr_jv_bool(tr_jv_get(root, "ok"), false) == true);
    CHECK(tr_jv_bool(tr_jv_get(root, "launched"), false) == true);
    upd = tr_jv_get(root, "update");
    CHECK(upd != NULL);
    CHECK(strcmp(tr_jv_str(tr_jv_get(upd, "available"), ""), "9.9.9") == 0);
    CHECK(strcmp(tr_jv_str(tr_jv_get(upd, "latest"), ""), "9.9.9") == 0);
    CHECK(strcmp(tr_jv_str(tr_jv_get(upd, "state"), ""), "available") == 0);
    tr_json_free(root);

    struct stat mst;
    bool launched = false;
    for (int i = 0; i < 100; ++i) {
        if (stat(marker_path, &mst) == 0 && mst.st_size >= 2) {
            launched = true;
            break;
        }
        nap_ms(10);
    }
    CHECK(launched);
    off_t first_size = mst.st_size;

    /* Repeated POST within cooldown returns 200 with launched:false and does not re-spawn */
    CHECK(http_req(host_port, "POST", "/api/update/install", origin, "TEST12", NULL,
                   resp, sizeof(resp), &body) == 200);
    root = tr_json_parse(body, strlen(body));
    CHECK(root != NULL);
    CHECK(tr_jv_bool(tr_jv_get(root, "ok"), false) == true);
    CHECK(tr_jv_bool(tr_jv_get(root, "launched"), true) == false);
    tr_json_free(root);
    CHECK(stat(marker_path, &mst) == 0 && mst.st_size == first_size);

    kill(pid, SIGTERM);
    int wstatus = 0;
    CHECK(waitpid(pid, &wstatus, 0) == pid);
    g_http_cleanup.host_pid = 0;
    CHECK(WIFEXITED(wstatus) && WEXITSTATUS(wstatus) == 0);

    cleanup_http_contract();
}

static void test_terminal_launch_fallthrough(void) {
    char tmpdir[] = "/tmp/tr-update-term-XXXXXX";
    CHECK(mkdtemp(tmpdir) != NULL);

    char xdg_path[256];
    char ghostty_path[256];
    char foot_path[256];
    char marker_path[256];
    snprintf(xdg_path, sizeof(xdg_path), "%s/xdg-terminal-exec", tmpdir);
    snprintf(ghostty_path, sizeof(ghostty_path), "%s/ghostty", tmpdir);
    snprintf(foot_path, sizeof(foot_path), "%s/foot", tmpdir);
    snprintf(marker_path, sizeof(marker_path), "%s/launched", tmpdir);

    write_exec_script(xdg_path, "#!/bin/sh\nexit 1\n");
    write_exec_script(ghostty_path, "#!/bin/sh\nexit 1\n");

    const char *orig_path = getenv("PATH");
    char *saved_path = orig_path ? strdup(orig_path) : NULL;
    CHECK(setenv("PATH", tmpdir, 1) == 0);

    CHECK(!tr_update_launch_terminal("2.2.0", NULL, NULL));

    char foot_script[384];
    snprintf(foot_script, sizeof(foot_script), "#!/bin/sh\n: > '%s'\nexit 0\n", marker_path);
    write_exec_script(foot_path, foot_script);
    CHECK(tr_update_launch_terminal("2.2.0", NULL, NULL));
    bool launched = false;
    for (int i = 0; i < 100; ++i) {
        if (access(marker_path, F_OK) == 0) {
            launched = true;
            break;
        }
        nap_ms(10);
    }
    CHECK(launched);

    if (saved_path) {
        CHECK(setenv("PATH", saved_path, 1) == 0);
        free(saved_path);
    } else {
        unsetenv("PATH");
    }
    (void)unlink(marker_path);
    (void)unlink(foot_path);
    (void)unlink(ghostty_path);
    (void)unlink(xdg_path);
    (void)rmdir(tmpdir);
}

int main(int argc, char **argv) {
    test_semver_comparisons();
    test_manifest_parsing();
    test_command_formatting();
    test_terminal_launch_fallthrough();
    test_fetch_cancellation();
    if (argc > 1 && argv[1][0]) {
        test_http_update_contract(argv[1]);
    }
    printf("[test_update_check] PASS (%d checks)\n", g_checks);
    return 0;
}
