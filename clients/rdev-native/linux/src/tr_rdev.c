#include "tr_rdev.h"
#include "nx.h"
#ifdef TAILREMOTE_HAS_X11
#include "x11/tr_x11.h"
#endif

#include <arpa/inet.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <gnu/libc-version.h>
#include <limits.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <sys/sysinfo.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#ifndef TAILREMOTE_VERSION
#define TAILREMOTE_VERSION "dev"
#endif

#define RD_FRAME_OPEN  ((uint8_t)1)
#define RD_FRAME_DATA  ((uint8_t)2)
#define RD_FRAME_CLOSE ((uint8_t)3)
#define RD_STREAM_QUEUE_LIMIT (8u * 1024u * 1024u)
#define RD_HEADER_LIMIT (128u * 1024u)
#define RD_TUNNEL_CHUNK (64u * 1024u)
#define RD_WS_TEXT (1u << 0)
#define RD_WS_BINARY (1u << 1)
#define RD_WS_CONT (1u << 2)
#define RD_WS_CLOSE (1u << 3)
#define RD_WS_PING (1u << 4)
#define RD_WS_PONG (1u << 6)
#define RD_CURLOPT_URL 10002
#define RD_CURLOPT_NOSIGNAL 99
#define RD_CURLOPT_TIMEOUT_MS 155
#define RD_CURLOPT_CONNECTTIMEOUT_MS 156
#define RD_CURLOPT_CONNECT_ONLY 141
#define RD_CURLOPT_WRITEDATA 10001
#define RD_CURLOPT_FOLLOWLOCATION 52
#define RD_CURLOPT_USERAGENT 10018
#define RD_CURLOPT_WRITEFUNCTION 20011
#define RD_CURLINFO_ACTIVESOCKET 0x50002c
#define RD_CURLINFO_RESPONSE_CODE 0x200002
#define RD_CURLE_OK 0
#define RD_CURLE_AGAIN 81

typedef struct {
    int age;
    int flags;
    int64_t offset;
    int64_t bytesleft;
    size_t len;
} rd_ws_frame_t;

typedef struct {
    void *handle;
    int (*global_init)(long flags);
    void *(*easy_init)(void);
    int (*easy_setopt)(void *curl, int option, ...);
    int (*easy_perform)(void *curl);
    int (*easy_getinfo)(void *curl, int info, ...);
    void (*easy_cleanup)(void *curl);
    int (*ws_send)(void *curl, const void *buf, size_t len, size_t *sent,
                   int64_t fragsize, unsigned int flags);
    int (*ws_recv)(void *curl, void *buf, size_t len, size_t *recv,
                   const rd_ws_frame_t **meta);
} rd_curl_t;

static pthread_once_t g_curl_once = PTHREAD_ONCE_INIT;
static rd_curl_t g_curl;
static bool g_curl_ready = false;

static bool rd_load_sym(void *handle, void *dst, const char *name) {
    void *sym = dlsym(handle, name);
    if (!sym) return false;
    memcpy(dst, &sym, sizeof(sym));
    return true;
}

static void rd_curl_load(void) {
    void *handle = dlopen("libcurl.so.4", RTLD_LAZY | RTLD_LOCAL);
    if (!handle) handle = dlopen("libcurl.so", RTLD_LAZY | RTLD_LOCAL);
    if (!handle) handle = dlopen("libcurl.4.dylib", RTLD_LAZY | RTLD_LOCAL);
    if (!handle) handle = dlopen("libcurl.dylib", RTLD_LAZY | RTLD_LOCAL);
    if (!handle) handle = dlopen("/usr/lib/libcurl.4.dylib", RTLD_LAZY | RTLD_LOCAL);
    if (!handle) handle = dlopen("/usr/lib/libcurl.dylib", RTLD_LAZY | RTLD_LOCAL);
    if (!handle) return;
    rd_curl_t api;
    memset(&api, 0, sizeof(api));
    bool ok = rd_load_sym(handle, &api.global_init, "curl_global_init") &&
              rd_load_sym(handle, &api.easy_init, "curl_easy_init") &&
              rd_load_sym(handle, &api.easy_setopt, "curl_easy_setopt") &&
              rd_load_sym(handle, &api.easy_perform, "curl_easy_perform") &&
              rd_load_sym(handle, &api.easy_getinfo, "curl_easy_getinfo") &&
              rd_load_sym(handle, &api.easy_cleanup, "curl_easy_cleanup") &&
              rd_load_sym(handle, &api.ws_send, "curl_ws_send") &&
              rd_load_sym(handle, &api.ws_recv, "curl_ws_recv");
    if (!ok) {
        dlclose(handle);
        return;
    }
    (void)api.global_init(3L);
    api.handle = handle;
    g_curl = api;
    g_curl_ready = true;
}

static const rd_curl_t *rd_curl(void) {
    (void)pthread_once(&g_curl_once, rd_curl_load);
    return g_curl_ready ? &g_curl : NULL;
}

typedef struct {
    char *data;
    size_t len;
    size_t cap;
    size_t max;
} rd_http_buf_t;

static size_t rd_http_write_cb(char *ptr, size_t size, size_t nmemb, void *user) {
    rd_http_buf_t *b = (rd_http_buf_t *)user;
    size_t n = size * nmemb;
    if (n == 0) return 0;
    if (b->len + n > b->max) return 0;
    if (b->len + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap : 16384;
        while (cap < b->len + n + 1) cap *= 2;
        char *p = (char *)realloc(b->data, cap);
        if (!p) return 0;
        b->data = p;
        b->cap = cap;
    }
    memcpy(b->data + b->len, ptr, n);
    b->len += n;
    b->data[b->len] = '\0';
    return n;
}

static bool rd_http_get(const char *url, rd_http_buf_t *out, long *status) {
    const rd_curl_t *curl = rd_curl();
    if (!curl || !url || !out) return false;
    memset(out, 0, sizeof(*out));
    out->max = 256ULL * 1024 * 1024;
    void *easy = curl->easy_init();
    if (!easy) return false;
    bool ok = curl->easy_setopt(easy, RD_CURLOPT_URL, url) == RD_CURLE_OK &&
              curl->easy_setopt(easy, RD_CURLOPT_NOSIGNAL, 1L) == RD_CURLE_OK &&
              curl->easy_setopt(easy, RD_CURLOPT_CONNECTTIMEOUT_MS, 10000L) == RD_CURLE_OK &&
              curl->easy_setopt(easy, RD_CURLOPT_TIMEOUT_MS, 180000L) == RD_CURLE_OK &&
              curl->easy_setopt(easy, RD_CURLOPT_FOLLOWLOCATION, 1L) == RD_CURLE_OK &&
              curl->easy_setopt(easy, RD_CURLOPT_USERAGENT, "rdev-native-updater") == RD_CURLE_OK &&
              curl->easy_setopt(easy, RD_CURLOPT_WRITEFUNCTION, rd_http_write_cb) == RD_CURLE_OK &&
              curl->easy_setopt(easy, RD_CURLOPT_WRITEDATA, out) == RD_CURLE_OK;
    if (ok) ok = curl->easy_perform(easy) == RD_CURLE_OK;
    long code = 0;
    if (ok) (void)curl->easy_getinfo(easy, RD_CURLINFO_RESPONSE_CODE, &code);
    curl->easy_cleanup(easy);
    if (status) *status = code;
    if (!ok || code < 200 || code >= 300) {
        free(out->data);
        memset(out, 0, sizeof(*out));
        return false;
    }
    return true;
}

typedef struct {
    void *easy;
    uint64_t quic;
    _Atomic uint64_t io;
    int fd;
    pthread_mutex_t write_mu;
    pthread_mutex_t io_mu;
} rd_ws_t;

typedef struct {
    unsigned char *data;
    size_t len;
    size_t cap;
} rd_buf_t;

static int64_t rd_now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (int64_t)ts.tv_sec * 1000 + (int64_t)(ts.tv_nsec / 1000000);
}

static void rd_sleep_interrupt(const _Atomic bool *stop, int ms) {
    while (ms > 0 && !atomic_load(stop)) {
        int step = ms > 100 ? 100 : ms;
        struct timespec ts = { .tv_sec = step / 1000, .tv_nsec = (long)(step % 1000) * 1000000L };
        nanosleep(&ts, NULL);
        ms -= step;
    }
}

static bool rd_buf_append(rd_buf_t *b, const void *data, size_t len) {
    if (len == 0) return true;
    if (b->len + len > b->cap) {
        size_t cap = b->cap ? b->cap : 4096;
        while (cap < b->len + len) {
            if (cap > SIZE_MAX / 2) return false;
            cap *= 2;
        }
        unsigned char *next = (unsigned char *)realloc(b->data, cap);
        if (!next) return false;
        b->data = next;
        b->cap = cap;
    }
    memcpy(b->data + b->len, data, len);
    b->len += len;
    return true;
}

static bool rd_buf_printf(rd_buf_t *b, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    char *text = NULL;
    int n = vasprintf(&text, fmt, args);
    va_end(args);
    if (n < 0 || !text) return false;
    bool ok = rd_buf_append(b, text, (size_t)n);
    free(text);
    return ok;
}

static bool rd_wait_fd(int fd, short events, int64_t deadline) {
    for (;;) {
        int remaining = (int)(deadline - rd_now_ms());
        if (remaining <= 0) return false;
        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = events;
        pfd.revents = 0;
        int rc = poll(&pfd, 1, remaining);
        if (rc > 0) return (pfd.revents & (events | POLLERR | POLLHUP)) != 0;
        if (rc == 0) return false;
        if (errno != EINTR) return false;
    }
}

static rd_ws_t *rd_ws_connect(const char *url) {
    const rd_curl_t *curl = rd_curl();
    if (!curl || !url || !url[0]) {
        if (getenv("RDEV_NX_DEBUG")) fprintf(stderr, "rdev-client-nx: libcurl unavailable\n");
        return NULL;
    }
    void *easy = curl->easy_init();
    if (!easy) return NULL;
    bool ok = curl->easy_setopt(easy, RD_CURLOPT_URL, url) == RD_CURLE_OK &&
              curl->easy_setopt(easy, RD_CURLOPT_CONNECT_ONLY, 2L) == RD_CURLE_OK &&
              curl->easy_setopt(easy, RD_CURLOPT_NOSIGNAL, 1L) == RD_CURLE_OK &&
              curl->easy_setopt(easy, RD_CURLOPT_CONNECTTIMEOUT_MS, 5000L) == RD_CURLE_OK &&
              curl->easy_setopt(easy, RD_CURLOPT_TIMEOUT_MS, 15000L) == RD_CURLE_OK &&
              curl->easy_setopt(easy, 84, 2L) == RD_CURLE_OK;
    if (!ok) {
        curl->easy_cleanup(easy);
        return NULL;
    }
    int rc = curl->easy_perform(easy);
    if (rc != RD_CURLE_OK) {
        if (getenv("RDEV_NX_DEBUG")) fprintf(stderr, "rdev-client-nx: websocket handshake failed rc=%d\n", rc);
        curl->easy_cleanup(easy);
        return NULL;
    }
    int fd = -1;
    if (curl->easy_getinfo(easy, RD_CURLINFO_ACTIVESOCKET, &fd) != RD_CURLE_OK || fd < 0) {
        curl->easy_cleanup(easy);
        return NULL;
    }
    rd_ws_t *ws = (rd_ws_t *)calloc(1, sizeof(*ws));
    if (!ws) {
        curl->easy_cleanup(easy);
        return NULL;
    }
    ws->easy = easy;
    ws->fd = fd;
    pthread_mutex_init(&ws->write_mu, NULL);
    pthread_mutex_init(&ws->io_mu, NULL);
    return ws;
}

static void rd_ws_close(rd_ws_t *ws) {
    if (!ws) return;
    const rd_curl_t *curl = rd_curl();
    if (ws->quic) nx_quic_close(ws->quic);
    if (curl && ws->easy) curl->easy_cleanup(ws->easy);
    pthread_mutex_destroy(&ws->write_mu);
    pthread_mutex_destroy(&ws->io_mu);
    free(ws);
}

static bool rd_ws_write(rd_ws_t *ws, const void *data, size_t len, unsigned int flags) {
    const rd_curl_t *curl = rd_curl();
    if (ws && ws->quic) return nx_quic_write(ws->quic, data, len) == 0;
    if (!curl || !ws) return false;
    uint64_t io = atomic_load(&ws->io);
    if (io && (flags == RD_WS_TEXT || flags == RD_WS_BINARY)) {
        int sent = nx_io_write(io, data, len, flags == RD_WS_BINARY);
        if (sent) return sent > 0;
    }
    const unsigned char *p = (const unsigned char *)data;
    size_t offset = 0;
    int64_t deadline = rd_now_ms() + 15000;
    bool ok = false;
    pthread_mutex_lock(&ws->write_mu);
    if (len == 0) {
        for (;;) {
            size_t sent = 0;
            pthread_mutex_lock(&ws->io_mu);
            int rc = curl->ws_send(ws->easy, "", 0, &sent, 0, flags);
            pthread_mutex_unlock(&ws->io_mu);
            if (rc == RD_CURLE_OK) {
                ok = true;
                break;
            }
            if (rc != RD_CURLE_AGAIN) break;
            if (!rd_wait_fd(ws->fd, POLLOUT, deadline)) break;
        }
    } else {
        while (offset < len) {
            size_t sent = 0;
            pthread_mutex_lock(&ws->io_mu);
            int rc = curl->ws_send(ws->easy, p + offset, len - offset, &sent, 0, flags);
            pthread_mutex_unlock(&ws->io_mu);
            if (rc == RD_CURLE_OK) {
                if (sent == 0) {
                    if (!rd_wait_fd(ws->fd, POLLOUT, deadline)) break;
                    continue;
                }
                offset += sent;
                continue;
            }
            if (rc != RD_CURLE_AGAIN) break;
            if (!rd_wait_fd(ws->fd, POLLOUT, deadline)) break;
        }
        ok = offset == len;
    }
    pthread_mutex_unlock(&ws->write_mu);
    return ok;
}

/* Returns 1 for a complete text/binary message, 0 for timeout, -1 for close/error. */
static int rd_ws_read(rd_ws_t *ws, int timeout_ms, unsigned char **out, size_t *out_len) {
    const rd_curl_t *curl = rd_curl();
    *out = NULL;
    *out_len = 0;
    if (ws && ws->quic) {
        void *data = NULL;
        int size = nx_quic_read(ws->quic, &data);
        if (size <= 0) return size;
        *out = data;
        *out_len = (size_t)size;
        return 1;
    }
    if (!curl || !ws) return -1;
    rd_buf_t message;
    memset(&message, 0, sizeof(message));
    int64_t deadline = rd_now_ms() + timeout_ms;
    for (;;) {
        unsigned char chunk[16384];
        size_t got = 0;
        const rd_ws_frame_t *meta = NULL;
        pthread_mutex_lock(&ws->io_mu);
        int rc = curl->ws_recv(ws->easy, chunk, sizeof(chunk), &got, &meta);
        pthread_mutex_unlock(&ws->io_mu);
        if (rc == RD_CURLE_AGAIN) {
            if (!rd_wait_fd(ws->fd, POLLIN, deadline)) {
                free(message.data);
                return 0;
            }
            continue;
        }
        if (rc != RD_CURLE_OK) {
            free(message.data);
            return -1;
        }
        int flags = meta ? meta->flags : 0;
        if (flags & RD_WS_CLOSE) {
            free(message.data);
            return -1;
        }
        if (flags & (RD_WS_PING | RD_WS_PONG)) continue;
        if (got > 0 && (flags & (RD_WS_TEXT | RD_WS_BINARY))) {
            if (!rd_buf_append(&message, chunk, got)) {
                free(message.data);
                return -1;
            }
        }
        if (flags & (RD_WS_TEXT | RD_WS_BINARY)) {
            bool continuation = (flags & RD_WS_CONT) != 0;
            int64_t left = meta ? meta->bytesleft : 0;
            if (left == 0 && !continuation) {
                if (!rd_buf_append(&message, "", 1)) {
                    free(message.data);
                    return -1;
                }
                *out = message.data;
                *out_len = message.len - 1;
                return 1;
            }
        }
    }
}

static bool rd_random_hex(size_t bytes, char *out) {
    unsigned char buf[64];
    if (bytes > sizeof(buf)) return false;
    if (nx_random_bytes(buf, bytes) != 1) return false;
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < bytes; ++i) {
        out[i * 2] = hex[buf[i] >> 4];
        out[i * 2 + 1] = hex[buf[i] & 15];
    }
    out[bytes * 2] = '\0';
    return true;
}

static bool rd_mkdir_p(const char *path, mode_t mode) {
    char tmp[PATH_MAX];
    if (!path || !path[0] || strlen(path) >= sizeof(tmp)) return false;
    snprintf(tmp, sizeof(tmp), "%s", path);
    size_t len = strlen(tmp);
    while (len > 1 && tmp[len - 1] == '/') tmp[--len] = '\0';
    for (char *p = tmp + 1; *p; ++p) {
        if (*p != '/') continue;
        *p = '\0';
        if (mkdir(tmp, mode) != 0 && errno != EEXIST) return false;
        *p = '/';
    }
    if (mkdir(tmp, mode) != 0 && errno != EEXIST) return false;
    return true;
}

static bool rd_json_string(const char *json, const char *key, char *out, size_t cap) {
    char pattern[128];
    int n = snprintf(pattern, sizeof(pattern), "\"%s\"", key);
    if (n <= 0 || (size_t)n >= sizeof(pattern)) return false;
    const char *p = strstr(json, pattern);
    if (!p) return false;
    p += (size_t)n;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != ':') return false;
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != '"') return false;
    p++;
    size_t len = 0;
    while (*p && *p != '"') {
        if (*p == '\\' && p[1]) {
            p++;
            char c = *p;
            if (c == 'n') c = '\n';
            else if (c == 'r') c = '\r';
            else if (c == 't') c = '\t';
            else if (c == 'b') c = '\b';
            else if (c == 'f') c = '\f';
            else if (c == 'u') {
                unsigned code = 0;
                for (int i = 0; i < 4 && p[1]; ++i) {
                    char h = *++p;
                    code <<= 4;
                    if (h >= '0' && h <= '9') code |= (unsigned)(h - '0');
                    else if (h >= 'a' && h <= 'f') code |= (unsigned)(h - 'a' + 10);
                    else if (h >= 'A' && h <= 'F') code |= (unsigned)(h - 'A' + 10);
                }
                if (len + 1 >= cap) return false;
                out[len++] = code < 128 ? (char)code : '?';
                p++;
                continue;
            }
            if (len + 1 >= cap) return false;
            out[len++] = c;
            p++;
            continue;
        }
        if (len + 1 >= cap) return false;
        out[len++] = *p++;
    }
    if (*p != '"') return false;
    out[len] = '\0';
    return true;
}

static bool rd_json_int64(const char *json, const char *key, int64_t *out) {
    char pattern[128];
    int n = snprintf(pattern, sizeof(pattern), "\"%s\"", key);
    if (n <= 0 || (size_t)n >= sizeof(pattern)) return false;
    const char *p = strstr(json, pattern);
    if (!p) return false;
    p += (size_t)n;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != ':') return false;
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    errno = 0;
    char *end = NULL;
    long long value = strtoll(p, &end, 10);
    if (end == p || errno != 0) return false;
    *out = (int64_t)value;
    return true;
}

static bool rd_json_bool(const char *json, const char *key, bool *out) {
    char pattern[128];
    int n = snprintf(pattern, sizeof(pattern), "\"%s\"", key);
    if (n <= 0 || (size_t)n >= sizeof(pattern)) return false;
    const char *p = strstr(json, pattern);
    if (!p) return false;
    p += (size_t)n;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != ':') return false;
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (strncmp(p, "true", 4) == 0) {
        *out = true;
        return true;
    }
    if (strncmp(p, "false", 5) == 0) {
        *out = false;
        return true;
    }
    return false;
}

static char *rd_json_escape(const char *value) {
    const char *src = value ? value : "";
    rd_buf_t out;
    memset(&out, 0, sizeof(out));
    for (const unsigned char *p = (const unsigned char *)src; *p; ++p) {
        char esc[8];
        const char *add = NULL;
        size_t add_len = 0;
        if (*p == '"') add = "\\\"";
        else if (*p == '\\') add = "\\\\";
        else if (*p == '\n') add = "\\n";
        else if (*p == '\r') add = "\\r";
        else if (*p == '\t') add = "\\t";
        else if (*p < 0x20) {
            snprintf(esc, sizeof(esc), "\\u%04x", (unsigned)*p);
            add = esc;
        }
        if (add) {
            add_len = strlen(add);
            if (!rd_buf_append(&out, add, add_len)) {
                free(out.data);
                return NULL;
            }
        } else if (!rd_buf_append(&out, p, 1)) {
            free(out.data);
            return NULL;
        }
    }
    if (!rd_buf_append(&out, "", 1)) {
        free(out.data);
        return NULL;
    }
    return (char *)out.data;
}

/* Pick the best HTTP/WS endpoint from a comma-separated server list
 * (e.g. "tcp://host:8481,kcp://host:8482,wss://host"). Prefer wss/https,
 * then ws/http, and only treat a bare host without scheme as ws://. Never
 * prepend ws:// onto tcp://, kcp://, or udp:// endpoints. */
static char *rd_select_ws_base(const char *server) {
    if (!server || !server[0]) return NULL;
    const char *best_start = NULL;
    size_t best_len = 0;
    int best_prio = 0;
    const char *p = server;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == ',') p++;
        if (!*p) break;
        const char *comma = strchr(p, ',');
        const char *end = comma ? comma : p + strlen(p);
        while (end > p && (end[-1] == ' ' || end[-1] == '\t')) end--;
        size_t len = (size_t)(end - p);
        if (len > 0) {
            int prio = 0;
            if ((len > 6 && strncasecmp(p, "wss://", 6) == 0) ||
                (len > 8 && strncasecmp(p, "https://", 8) == 0)) {
                prio = 3;
            } else if ((len > 5 && strncasecmp(p, "ws://", 5) == 0) ||
                       (len > 7 && strncasecmp(p, "http://", 7) == 0)) {
                prio = 2;
            } else if ((len > 6 && strncasecmp(p, "tcp://", 6) == 0) ||
                       (len > 6 && strncasecmp(p, "kcp://", 6) == 0) ||
                       (len > 6 && strncasecmp(p, "udp://", 6) == 0)) {
                prio = 0;
            } else if (!strstr(p, "://") || (comma && strstr(p, "://") > comma)) {
                prio = 1;
            }
            if (prio > best_prio) {
                best_prio = prio;
                best_start = p;
                best_len = len;
            }
        }
        p = comma ? comma + 1 : end;
    }
    if (!best_start || best_len == 0) return NULL;
    while (best_len > 0 && best_start[best_len - 1] == '/') best_len--;
    char *base = (char *)malloc(best_len + 1);
    if (!base) return NULL;
    memcpy(base, best_start, best_len);
    base[best_len] = '\0';
    return base;
}

static char *rd_ws_url(const char *server, const char *path, const char *query) {
    char *base = rd_select_ws_base(server);
    if (!base) return NULL;
    char *url = NULL;
    if (strncasecmp(base, "http://", 7) == 0) {
        if (asprintf(&url, "ws://%s%s%s%s", base + 7, path, query ? "?" : "", query ? query : "") < 0) url = NULL;
    } else if (strncasecmp(base, "https://", 8) == 0) {
        if (asprintf(&url, "wss://%s%s%s%s", base + 8, path, query ? "?" : "", query ? query : "") < 0) url = NULL;
    } else if (strncasecmp(base, "ws://", 5) == 0 || strncasecmp(base, "wss://", 6) == 0) {
        if (asprintf(&url, "%s%s%s%s", base, path, query ? "?" : "", query ? query : "") < 0) url = NULL;
    } else {
        if (asprintf(&url, "ws://%s%s%s%s", base, path, query ? "?" : "", query ? query : "") < 0) url = NULL;
    }
    if (url) {
        size_t ulen = strlen(url);
        while (ulen > 0 && url[ulen - 1] == '/') url[--ulen] = '\0';
    }
    free(base);
    return url;
}

typedef struct rd_tunnel rd_tunnel_t;
typedef struct rd_chunk {
    unsigned char *data;
    size_t len;
    struct rd_chunk *next;
} rd_chunk_t;
typedef struct rd_stream {
    rd_tunnel_t *tunnel;
    uint64_t id;
    pthread_t thread;
    pthread_t reader;
    pthread_mutex_t mu;
    pthread_cond_t cv;
    rd_chunk_t *head;
    rd_chunk_t *tail;
    size_t queued;
    bool closed;
    int fd;
    struct rd_stream *next;
} rd_stream_t;
struct rd_tunnel {
    rd_ws_t *ws;
    uint16_t local_port;
    char local_key[65];
    pthread_mutex_t mu;
    pthread_cond_t done_cv;
    int active;
    rd_stream_t *streams;
};

static void rd_tunnel_send_frame(rd_tunnel_t *tunnel, uint8_t type, uint64_t id,
                                 const void *body, size_t len) {
    if (!tunnel || !tunnel->ws) return;
    unsigned char *frame = (unsigned char *)malloc(9 + len);
    if (!frame) return;
    frame[0] = type;
    for (int i = 0; i < 8; ++i) {
        frame[1 + i] = (unsigned char)(id >> (56 - i * 8));
    }
    if (len > 0) memcpy(frame + 9, body, len);
    (void)rd_ws_write(tunnel->ws, frame, 9 + len, RD_WS_BINARY);
    free(frame);
}

static rd_stream_t *rd_stream_find_locked(rd_tunnel_t *tunnel, uint64_t id) {
    for (rd_stream_t *s = tunnel->streams; s; s = s->next) {
        if (s->id == id) return s;
    }
    return NULL;
}

static void rd_stream_mark_closed(rd_stream_t *s) {
    pthread_mutex_lock(&s->mu);
    s->closed = true;
    if (s->fd >= 0) shutdown(s->fd, SHUT_RDWR);
    pthread_cond_broadcast(&s->cv);
    pthread_mutex_unlock(&s->mu);
}

static rd_chunk_t *rd_stream_pop(rd_stream_t *s) {
    pthread_mutex_lock(&s->mu);
    while (!s->head && !s->closed) pthread_cond_wait(&s->cv, &s->mu);
    if (s->closed || !s->head) {
        pthread_mutex_unlock(&s->mu);
        return NULL;
    }
    rd_chunk_t *chunk = s->head;
    s->head = chunk->next;
    if (!s->head) s->tail = NULL;
    s->queued -= chunk->len;
    pthread_mutex_unlock(&s->mu);
    return chunk;
}

static bool rd_header_name(const unsigned char *line, size_t len, const char *name) {
    size_t n = strlen(name);
    return len > n && strncasecmp((const char *)line, name, n) == 0 && line[n] == ':';
}

static bool rd_rewrite_request(const unsigned char *raw, size_t header_len,
                               uint16_t port, const char *local_key,
                               rd_buf_t *out) {
    memset(out, 0, sizeof(*out));
    size_t pos = 0;
    while (pos < header_len) {
        const unsigned char *eol = (const unsigned char *)memmem(raw + pos, header_len - pos, "\r\n", 2);
        if (!eol) return false;
        size_t line_len = (size_t)(eol - (raw + pos));
        const unsigned char *line = raw + pos;
        if (pos == 0) {
            if (!rd_buf_append(out, line, line_len) || !rd_buf_append(out, "\r\n", 2)) return false;
        } else if (line_len > 0) {
            bool skip = rd_header_name(line, line_len, "Host") ||
                        rd_header_name(line, line_len, "Origin") ||
                        rd_header_name(line, line_len, "X-Forwarded-For") ||
                        rd_header_name(line, line_len, "X-TailRemote-Local") ||
                        rd_header_name(line, line_len, "X-RDev-Tunnel") ||
                        rd_header_name(line, line_len, "X-RDev-Token") ||
                        rd_header_name(line, line_len, "Authorization") ||
                        rd_header_name(line, line_len, "Cookie");
            if (!skip && (!rd_buf_append(out, line, line_len) || !rd_buf_append(out, "\r\n", 2))) {
                return false;
            }
        }
        pos += line_len + 2;
        if (pos >= header_len) break;
    }
    char extra[128];
    int n = snprintf(extra, sizeof(extra), "Host: 127.0.0.1:%u\r\n", (unsigned)port);
    if (n <= 0 || (size_t)n >= sizeof(extra) || !rd_buf_append(out, extra, (size_t)n)) return false;
    /* TailRemote rejects state-changing requests whose Origin is not its own
     * loopback origin. The original Origin may be the RDev browser origin. */
    bool has_origin = false;
    pos = 0;
    while (pos < header_len) {
        const unsigned char *eol = (const unsigned char *)memmem(raw + pos, header_len - pos, "\r\n", 2);
        if (!eol) break;
        size_t line_len = (size_t)(eol - (raw + pos));
        if (pos > 0 && rd_header_name(raw + pos, line_len, "Origin")) has_origin = true;
        pos += line_len + 2;
    }
    if (has_origin) {
        n = snprintf(extra, sizeof(extra), "Origin: http://127.0.0.1:%u\r\n", (unsigned)port);
        if (n <= 0 || (size_t)n >= sizeof(extra) || !rd_buf_append(out, extra, (size_t)n)) return false;
    }
    if (local_key && local_key[0]) {
        n = snprintf(extra, sizeof(extra), "X-TailRemote-Local: %s\r\n", local_key);
        if (n <= 0 || (size_t)n >= sizeof(extra) || !rd_buf_append(out, extra, (size_t)n)) return false;
    }
    static const char rdev_tunnel_header[] = "X-RDev-Tunnel: 1\r\n";
    if (!rd_buf_append(out, rdev_tunnel_header, sizeof(rdev_tunnel_header) - 1)) return false;
    return rd_buf_append(out, "\r\n", 2);
}

static void *rd_stream_reader_thread(void *arg) {
    rd_stream_t *s = (rd_stream_t *)arg;
    rd_tunnel_t *tunnel = s->tunnel;
    unsigned char *buf = (unsigned char *)malloc(32768);
    if (!buf) return NULL;
    for (;;) {
        int fd;
        pthread_mutex_lock(&s->mu);
        fd = s->fd;
        pthread_mutex_unlock(&s->mu);
        if (fd < 0) break;
        ssize_t n = recv(fd, buf, 32768, 0);
        if (n > 0) {
            size_t off = 0;
            while (off < (size_t)n) {
                size_t chunk = (size_t)n - off;
                if (chunk > RD_TUNNEL_CHUNK) chunk = RD_TUNNEL_CHUNK;
                rd_tunnel_send_frame(tunnel, RD_FRAME_DATA, s->id, buf + off, chunk);
                off += chunk;
            }
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        break;
    }
    free(buf);
    rd_stream_mark_closed(s);
    rd_tunnel_send_frame(tunnel, RD_FRAME_CLOSE, s->id, NULL, 0);
    return NULL;
}

static void *rd_stream_thread(void *arg) {
    rd_stream_t *s = (rd_stream_t *)arg;
    rd_tunnel_t *tunnel = s->tunnel;
    rd_buf_t raw;
    memset(&raw, 0, sizeof(raw));
    size_t header_end = 0;
    unsigned char *leftover = NULL;
    size_t leftover_len = 0;
    bool have_header = false;
    for (;;) {
        rd_chunk_t *chunk = rd_stream_pop(s);
        if (!chunk) break;
        if (!rd_buf_append(&raw, chunk->data, chunk->len)) {
            free(chunk->data);
            free(chunk);
            break;
        }
        void *found = memmem(raw.data, raw.len, "\r\n\r\n", 4);
        if (found) {
            header_end = (size_t)((unsigned char *)found - raw.data) + 4;
            leftover_len = raw.len - header_end;
            if (leftover_len > 0) {
                leftover = (unsigned char *)malloc(leftover_len);
                if (!leftover) break;
                memcpy(leftover, raw.data + header_end, leftover_len);
            }
            have_header = true;
            free(chunk->data);
            free(chunk);
            break;
        }
        free(chunk->data);
        free(chunk);
        if (raw.len > RD_HEADER_LIMIT) break;
    }
    rd_buf_t request;
    memset(&request, 0, sizeof(request));
    if (!have_header || !rd_rewrite_request(raw.data, header_end, tunnel->local_port,
                                             tunnel->local_key, &request)) {
        free(raw.data);
        free(leftover);
        free(request.data);
        goto cleanup;
    }
    {
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0) {
            free(raw.data);
            free(leftover);
            free(request.data);
            goto cleanup;
        }
        struct sockaddr_in addr;
        memset(&addr, 0, sizeof(addr));
        addr.sin_family = AF_INET;
        addr.sin_port = htons(tunnel->local_port);
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        struct timeval tv = { .tv_sec = 5, .tv_usec = 0 };
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
            close(fd);
            free(raw.data);
            free(leftover);
            free(request.data);
            goto cleanup;
        }
        pthread_mutex_lock(&s->mu);
        if (s->closed) {
            pthread_mutex_unlock(&s->mu);
            close(fd);
            free(raw.data);
            free(leftover);
            free(request.data);
            goto cleanup;
        }
        s->fd = fd;
        pthread_mutex_unlock(&s->mu);

        bool written = true;
        size_t off = 0;
        while (off < request.len) {
            ssize_t n = send(fd, request.data + off, request.len - off, MSG_NOSIGNAL);
            if (n > 0) {
                off += (size_t)n;
                continue;
            }
            if (n < 0 && errno == EINTR) continue;
            written = false;
            break;
        }
        off = 0;
        while (written && off < leftover_len) {
            ssize_t n = send(fd, leftover + off, leftover_len - off, MSG_NOSIGNAL);
            if (n > 0) {
                off += (size_t)n;
                continue;
            }
            if (n < 0 && errno == EINTR) continue;
            written = false;
            break;
        }
        free(raw.data);
        free(leftover);
        free(request.data);
        raw.data = NULL;
        leftover = NULL;
        request.data = NULL;
        if (!written) {
            close(fd);
            goto cleanup;
        }
        if (pthread_create(&s->reader, NULL, rd_stream_reader_thread, s) != 0) {
            close(fd);
            goto cleanup;
        }
        for (;;) {
            rd_chunk_t *chunk = rd_stream_pop(s);
            if (!chunk) break;
            size_t remain = chunk->len;
            unsigned char *p = chunk->data;
            bool failed = false;
            while (remain > 0) {
                ssize_t n = send(fd, p, remain, MSG_NOSIGNAL);
                if (n > 0) {
                    p += n;
                    remain -= (size_t)n;
                    continue;
                }
                if (n < 0 && errno == EINTR) continue;
                failed = true;
                break;
            }
            free(chunk->data);
            free(chunk);
            if (failed) {
                rd_stream_mark_closed(s);
                break;
            }
        }
        rd_stream_mark_closed(s);
        pthread_join(s->reader, NULL);
        rd_tunnel_send_frame(tunnel, RD_FRAME_CLOSE, s->id, NULL, 0);
        close(fd);
    }
cleanup:
    free(raw.data);
    free(leftover);
    free(request.data);
    pthread_mutex_lock(&tunnel->mu);
    rd_stream_t **pp = &tunnel->streams;
    while (*pp && *pp != s) pp = &(*pp)->next;
    if (*pp == s) *pp = s->next;
    tunnel->active--;
    pthread_cond_broadcast(&tunnel->done_cv);
    pthread_mutex_unlock(&tunnel->mu);
    while (s->head) {
        rd_chunk_t *next = s->head->next;
        free(s->head->data);
        free(s->head);
        s->head = next;
    }
    pthread_mutex_destroy(&s->mu);
    pthread_cond_destroy(&s->cv);
    free(s);
    return NULL;
}

static void rd_tunnel_start_stream(rd_tunnel_t *tunnel, uint64_t id) {
    rd_stream_t *s = (rd_stream_t *)calloc(1, sizeof(*s));
    if (!s) return;
    s->tunnel = tunnel;
    s->id = id;
    s->fd = -1;
    pthread_mutex_init(&s->mu, NULL);
    pthread_cond_init(&s->cv, NULL);
    pthread_mutex_lock(&tunnel->mu);
    if (rd_stream_find_locked(tunnel, id)) {
        pthread_mutex_unlock(&tunnel->mu);
        pthread_mutex_destroy(&s->mu);
        pthread_cond_destroy(&s->cv);
        free(s);
        return;
    }
    s->next = tunnel->streams;
    tunnel->streams = s;
    tunnel->active++;
    pthread_mutex_unlock(&tunnel->mu);
    if (pthread_create(&s->thread, NULL, rd_stream_thread, s) != 0) {
        pthread_mutex_lock(&tunnel->mu);
        rd_stream_t **pp = &tunnel->streams;
        while (*pp && *pp != s) pp = &(*pp)->next;
        if (*pp == s) *pp = s->next;
        tunnel->active--;
        pthread_cond_broadcast(&tunnel->done_cv);
        pthread_mutex_unlock(&tunnel->mu);
        pthread_mutex_destroy(&s->mu);
        pthread_cond_destroy(&s->cv);
        free(s);
        return;
    }
    pthread_detach(s->thread);
}

static void rd_tunnel_enqueue(rd_tunnel_t *tunnel, uint64_t id, const unsigned char *data, size_t len) {
    if (len == 0) return;
    bool overflow = false;
    pthread_mutex_lock(&tunnel->mu);
    rd_stream_t *s = rd_stream_find_locked(tunnel, id);
    if (s) {
        pthread_mutex_lock(&s->mu);
        if (!s->closed && s->queued + len <= RD_STREAM_QUEUE_LIMIT) {
            rd_chunk_t *chunk = (rd_chunk_t *)calloc(1, sizeof(*chunk));
            if (chunk && (chunk->data = (unsigned char *)malloc(len)) != NULL) {
                memcpy(chunk->data, data, len);
                chunk->len = len;
                if (s->tail) s->tail->next = chunk;
                else s->head = chunk;
                s->tail = chunk;
                s->queued += len;
                pthread_cond_signal(&s->cv);
            } else {
                free(chunk);
                overflow = true;
            }
        } else {
            overflow = true;
        }
        if (overflow) {
            s->closed = true;
            if (s->fd >= 0) shutdown(s->fd, SHUT_RDWR);
            pthread_cond_broadcast(&s->cv);
        }
        pthread_mutex_unlock(&s->mu);
    }
    pthread_mutex_unlock(&tunnel->mu);
    if (overflow) rd_tunnel_send_frame(tunnel, RD_FRAME_CLOSE, id, NULL, 0);
}

static void rd_tunnel_close_stream(rd_tunnel_t *tunnel, uint64_t id) {
    pthread_mutex_lock(&tunnel->mu);
    rd_stream_t *s = rd_stream_find_locked(tunnel, id);
    if (s) rd_stream_mark_closed(s);
    pthread_mutex_unlock(&tunnel->mu);
}

static void rd_tunnel_shutdown(rd_tunnel_t *tunnel) {
    pthread_mutex_lock(&tunnel->mu);
    for (rd_stream_t *s = tunnel->streams; s; s = s->next) rd_stream_mark_closed(s);
    while (tunnel->active > 0) pthread_cond_wait(&tunnel->done_cv, &tunnel->mu);
    pthread_mutex_unlock(&tunnel->mu);
}

static void rd_tunnel_session(rd_ws_t *ws, uint16_t local_port, const char *local_key,
                              const _Atomic bool *stop) {
    rd_tunnel_t tunnel;
    memset(&tunnel, 0, sizeof(tunnel));
    tunnel.ws = ws;
    tunnel.local_port = local_port;
    if (local_key) snprintf(tunnel.local_key, sizeof(tunnel.local_key), "%s", local_key);
    pthread_mutex_init(&tunnel.mu, NULL);
    pthread_cond_init(&tunnel.done_cv, NULL);
    while (!atomic_load(stop)) {
        unsigned char *msg = NULL;
        size_t len = 0;
        int rc = rd_ws_read(ws, 500, &msg, &len);
        if (rc < 0) break;
        if (rc == 0) continue;
        if (len >= 9) {
            uint8_t type = msg[0];
            uint64_t id = 0;
            for (int i = 0; i < 8; ++i) id = (id << 8) | msg[1 + i];
            if (type == RD_FRAME_OPEN) {
                char open_id[64];
                if (rd_json_string((const char *)msg + 9, "streamId", open_id, sizeof(open_id))) {
                    uint64_t parsed = (uint64_t)strtoull(open_id, NULL, 10);
                    if (parsed != 0) id = parsed;
                }
                if (id != 0) rd_tunnel_start_stream(&tunnel, id);
            } else if (type == RD_FRAME_DATA) {
                rd_tunnel_enqueue(&tunnel, id, msg + 9, len - 9);
            } else if (type == RD_FRAME_CLOSE) {
                rd_tunnel_close_stream(&tunnel, id);
            }
        }
        free(msg);
    }
    rd_tunnel_shutdown(&tunnel);
    pthread_cond_destroy(&tunnel.done_cv);
    pthread_mutex_destroy(&tunnel.mu);
}

typedef struct {
    char *server;
    char client_id[128];
    char identity[65];
    char proof[65];
    char fingerprint[65];
    char local_key[65];
    uint16_t local_port;
    int reconnect_min_ms;
    int reconnect_max_ms;
    _Atomic bool *stop;
} rd_tunnel_args_t;

static void *rd_tunnel_thread(void *arg) {
    rd_tunnel_args_t *args = (rd_tunnel_args_t *)arg;
    char *query = NULL;
    if (asprintf(&query, "device=%s&deviceIdentity=%s&reconnectProof=%s",
                 args->client_id, args->identity, args->proof) < 0) query = NULL;
    char *url = rd_ws_url(args->server, "/native-desktop-tunnel", query);
    free(query);
    if (!url) {
        free(args->server);
        free(args);
        return NULL;
    }
    int backoff = args->reconnect_min_ms > 0 ? args->reconnect_min_ms : 1000;
    int max_backoff = args->reconnect_max_ms >= backoff ? args->reconnect_max_ms : 30000;
    while (!atomic_load(args->stop)) {
        rd_ws_t *ws = NULL;
        if (args->fingerprint[0]) {
            uint64_t quic = nx_quic_open(args->server, args->fingerprint, args->client_id,
                                         args->identity, args->proof);
            if (quic) {
                ws = calloc(1, sizeof(*ws));
                if (ws) {
                    ws->quic = quic;
                    pthread_mutex_init(&ws->write_mu, NULL);
                    pthread_mutex_init(&ws->io_mu, NULL);
                } else {
                    nx_quic_close(quic);
                }
            }
        }
        if (!ws) ws = rd_ws_connect(url);
        if (!ws) {
            rd_sleep_interrupt(args->stop, backoff);
            backoff = backoff < max_backoff ? backoff * 2 : max_backoff;
            continue;
        }
        rd_tunnel_session(ws, args->local_port, args->local_key, args->stop);
        rd_ws_close(ws);
        backoff = args->reconnect_min_ms > 0 ? args->reconnect_min_ms : 1000;
        if (!atomic_load(args->stop)) rd_sleep_interrupt(args->stop, backoff);
    }
    free(url);
    free(args->server);
    free(args);
    return NULL;
}

typedef struct rd_terminal rd_terminal_t;
typedef struct rd_upload rd_upload_t;
typedef struct rd_forward {
    char id[160];
    int fd;
    bool started;
    bool closed;
    pthread_t thread;
    bool thread_started;
    struct rd_forward *next;
} rd_forward_t;
typedef struct rd_listener {
    char id[160];
    int fd;
    bool closed;
    pthread_t thread;
    bool thread_started;
    struct rd_listener *next;
} rd_listener_t;
typedef struct rd_download {
    pthread_t thread;
    struct rd_download *next;
} rd_download_t;
typedef struct {
    int interval_ms;
    bool detail;
    int64_t next_ms;
    uint64_t shared_collector;
} rd_telemetry_t;

struct tr_rdev {
    char *server;
    char *client_id;
    char *password;
    char *display_name;
    char identity[65];
    char proof[65];
    char instance_id[33];
    uint16_t local_port;
    char local_key[65];
    int reconnect_min_ms;
    int reconnect_max_ms;
    _Atomic bool stop;
    pthread_t thread;
    pthread_mutex_t state_mu;
    pthread_cond_t state_cv;
    rd_ws_t *active_ws;
    rd_terminal_t *terminals;
    rd_upload_t *uploads;
    rd_telemetry_t telemetry;
    rd_forward_t *forwards;
    rd_listener_t *listeners;
    rd_download_t *downloads;
};

static void rd_send_text_json(rd_ws_t *ws, const char *json) {
    if (ws && json) (void)rd_ws_write(ws, json, strlen(json), RD_WS_TEXT);
    if (json && getenv("RDEV_NX_DEBUG")) fprintf(stderr, "rdev-client-nx tx: %s\n", json);
}

static void rd_send_binary(rd_ws_t *ws, uint8_t type, const char *id,
                           const void *data, size_t len) {
    if (!ws || !id) return;
    size_t idlen = strlen(id);
    if (idlen > 255) return;
    unsigned char *frame = (unsigned char *)malloc(2 + idlen + len);
    if (!frame) return;
    frame[0] = type;
    frame[1] = (unsigned char)idlen;
    memcpy(frame + 2, id, idlen);
    if (len > 0) memcpy(frame + 2 + idlen, data, len);
    (void)rd_ws_write(ws, frame, 2 + idlen + len, RD_WS_BINARY);
    free(frame);
}

static bool rd_send_binary_offset(rd_ws_t *ws, uint8_t type, const char *id,
                                  int64_t offset, const void *data, size_t len) {
    if (!ws || !id) return false;
    size_t idlen = strlen(id);
    if (idlen > 255) return false;
    unsigned char *frame = (unsigned char *)malloc(10 + idlen + len);
    if (!frame) return false;
    frame[0] = type;
    frame[1] = (unsigned char)idlen;
    memcpy(frame + 2, id, idlen);
    uint64_t uoff = (uint64_t)offset;
    for (int i = 0; i < 8; ++i) frame[2 + idlen + i] = (unsigned char)(uoff >> (56 - i * 8));
    if (len > 0) memcpy(frame + 10 + idlen, data, len);
    bool sent = rd_ws_write(ws, frame, 10 + idlen + len, RD_WS_BINARY);
    free(frame);
    return sent;
}

static void rd_send_telemetry(rd_ws_t *ws, char *message) {
    if (message) (void)rd_ws_write(ws, message, strlen(message), RD_WS_TEXT);
    nx_telemetry_free(message);
}

static void rd_telemetry_subscribe(tr_rdev_t *rdev, const char *json) {
    int64_t interval = 0;
    bool detail = false;
    (void)rd_json_int64(json, "metricsIntervalMs", &interval);
    (void)rd_json_bool(json, "metricsDetail", &detail);
    if (interval <= 0) interval = 15000;
    if (interval < 1000) interval = 1000;
    if (interval > 60000) interval = 60000;
    pthread_mutex_lock(&rdev->state_mu);
    rdev->telemetry.interval_ms = (int)interval;
    rdev->telemetry.detail = detail;
    rdev->telemetry.next_ms = rd_now_ms();
    pthread_mutex_unlock(&rdev->state_mu);
}

static void rd_telemetry_inspect(tr_rdev_t *rdev, rd_ws_t *ws, const char *json) {
    char action[64] = {0}, request_id[160] = {0};
    int64_t pid = 0;
    (void)rd_json_string(json, "inspectAction", action, sizeof(action));
    (void)rd_json_string(json, "requestId", request_id, sizeof(request_id));
    (void)rd_json_int64(json, "inspectPid", &pid);
    if (strcmp(action, "profile") == 0)
        rd_send_telemetry(ws, nx_telemetry_profile(rdev->telemetry.shared_collector));
    rd_send_telemetry(ws, nx_telemetry_inspect(rdev->telemetry.shared_collector, action,
                                             pid > 0 && pid <= INT32_MAX ? (int32_t)pid : 0, request_id));
}

struct rd_terminal {
    tr_rdev_t *rdev;
    rd_ws_t *ws;
    char id[160];
    pid_t pid;
    int master;
    int in_fd;
    int out_fd;
    int err_fd;
    bool is_pty;
    _Atomic bool closing;
    struct rd_terminal *next;
};

static bool rd_spawn_pty(const char *command, const char *cwd, const char *term,
                         int rows, int cols, pid_t *pid_out, int *master_out) {
    int master = posix_openpt(O_RDWR | O_NOCTTY);
    if (master < 0) return false;
    if (grantpt(master) != 0 || unlockpt(master) != 0) {
        close(master);
        return false;
    }
    char slave_name[128];
    if (ptsname_r(master, slave_name, sizeof(slave_name)) != 0) {
        close(master);
        return false;
    }
    struct winsize ws;
    memset(&ws, 0, sizeof(ws));
    ws.ws_row = (unsigned short)(rows > 0 ? rows : 24);
    ws.ws_col = (unsigned short)(cols > 0 ? cols : 80);
    (void)ioctl(master, TIOCSWINSZ, &ws);
    pid_t pid = fork();
    if (pid < 0) {
        close(master);
        return false;
    }
    if (pid == 0) {
        (void)setsid();
        int slave = open(slave_name, O_RDWR);
        if (slave < 0) _exit(127);
        (void)ioctl(slave, TIOCSCTTY, 0);
        (void)dup2(slave, STDIN_FILENO);
        (void)dup2(slave, STDOUT_FILENO);
        (void)dup2(slave, STDERR_FILENO);
        if (slave > STDERR_FILENO) close(slave);
        close(master);
        if (cwd && cwd[0] && chdir(cwd) != 0) _exit(127);
        const char *term_name = term && term[0] ? term : "xterm-256color";
        (void)setenv("TERM", term_name, 1);
        (void)setenv("COLORTERM", "truecolor", 1);
        (void)setenv("TERM_PROGRAM", "RDev", 1);
        (void)setenv("RDEV_IMAGE_PROTOCOLS", "sixel,iterm2,kitty", 1);
        const char *shell = getenv("SHELL");
        if (!shell || !shell[0]) shell = "/bin/sh";
        if (command && command[0]) {
            execl(shell, shell, "-c", command, (char *)NULL);
        } else {
            execl(shell, shell, (char *)NULL);
        }
        _exit(127);
    }
    int flags = fcntl(master, F_GETFL, 0);
    if (flags >= 0) (void)fcntl(master, F_SETFL, flags | O_NONBLOCK);
    *pid_out = pid;
    *master_out = master;
    return true;
}

static const char *rd_find_sftp_server(void) {
    const char *env = getenv("RDEV_SFTP_SERVER");
    if (env && env[0] && access(env, X_OK) == 0) return env;
    static const char *candidates[] = {
        "/usr/lib/openssh/sftp-server",
        "/usr/libexec/openssh/sftp-server",
        "/usr/lib/ssh/sftp-server",
        "/usr/libexec/sftp-server",
        "/usr/local/libexec/sftp-server",
        "/usr/lib/sftp-server",
    };
    for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); ++i) {
        if (access(candidates[i], X_OK) == 0) return candidates[i];
    }
    return NULL;
}

static bool rd_spawn_exec(const char *command, const char *cwd, const char *subsystem, pid_t *pid_out,
                          int *in_w_out, int *out_r_out, int *err_r_out) {
    int in_pipe[2], out_pipe[2], err_pipe[2];
    if (pipe(in_pipe) != 0 || pipe(out_pipe) != 0 || pipe(err_pipe) != 0) return false;
    pid_t pid = fork();
    if (pid < 0) return false;
    if (pid == 0) {
        (void)dup2(in_pipe[0], STDIN_FILENO);
        (void)dup2(out_pipe[1], STDOUT_FILENO);
        (void)dup2(err_pipe[1], STDERR_FILENO);
        close(in_pipe[0]); close(in_pipe[1]);
        close(out_pipe[0]); close(out_pipe[1]);
        close(err_pipe[0]); close(err_pipe[1]);
        if (cwd && cwd[0] && chdir(cwd) != 0) _exit(127);
        if (subsystem && strcmp(subsystem, "sftp") == 0) {
            const char *server = rd_find_sftp_server();
            if (!server) _exit(127);
            execl(server, server, (char *)NULL);
            _exit(127);
        }
        const char *shell = getenv("SHELL");
        if (!shell || !shell[0]) shell = "/bin/sh";
        execl(shell, shell, "-c", command && command[0] ? command : "", (char *)NULL);
        _exit(127);
    }
    close(in_pipe[0]);
    close(out_pipe[1]);
    close(err_pipe[1]);
    *pid_out = pid;
    *in_w_out = in_pipe[1];
    *out_r_out = out_pipe[0];
    *err_r_out = err_pipe[0];
    return true;
}

static rd_terminal_t *rd_terminal_find_locked(tr_rdev_t *rdev, const char *id) {
    for (rd_terminal_t *t = rdev->terminals; t; t = t->next) {
        if (strcmp(t->id, id) == 0) return t;
    }
    return NULL;
}

static void *rd_terminal_thread(void *arg) {
    rd_terminal_t *t = (rd_terminal_t *)arg;
    unsigned char buf[16384];
    if (t->is_pty) {
        for (;;) {
            if (atomic_load(&t->closing)) break;
            struct pollfd pfd = { .fd = t->master, .events = POLLIN, .revents = 0 };
            int rc = poll(&pfd, 1, 500);
            if (rc < 0) { if (errno == EINTR) continue; break; }
            if (rc == 0) continue;
            if (!(pfd.revents & (POLLIN | POLLHUP | POLLERR))) continue;
            ssize_t n = read(t->master, buf, sizeof(buf));
            if (n > 0) { rd_send_binary(t->ws, 0x01, t->id, buf, (size_t)n); continue; }
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) continue;
            break;
        }
    } else {
        int out_fd = t->out_fd, err_fd = t->err_fd;
        while (!atomic_load(&t->closing) && (out_fd >= 0 || err_fd >= 0)) {
            struct pollfd pfds[2];
            int nfds = 0;
            if (out_fd >= 0) { pfds[nfds].fd = out_fd; pfds[nfds].events = POLLIN; pfds[nfds].revents = 0; nfds++; }
            if (err_fd >= 0) { pfds[nfds].fd = err_fd; pfds[nfds].events = POLLIN; pfds[nfds].revents = 0; nfds++; }
            int rc = poll(pfds, (nfds_t)nfds, 500);
            if (rc < 0) { if (errno == EINTR) continue; break; }
            if (rc == 0) continue;
            for (int i = 0; i < nfds; ++i) {
                if (!(pfds[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
                ssize_t n = read(pfds[i].fd, buf, sizeof(buf));
                if (n > 0) {
                    rd_send_binary(t->ws, pfds[i].fd == err_fd ? 0x02 : 0x01, t->id, buf, (size_t)n);
                    continue;
                }
                if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) continue;
                if (pfds[i].fd == out_fd) { close(out_fd); out_fd = -1; }
                else { close(err_fd); err_fd = -1; }
            }
        }
        t->out_fd = out_fd;
        t->err_fd = err_fd;
    }
    if (atomic_load(&t->closing)) {
        (void)kill(-t->pid, SIGKILL);
        (void)kill(t->pid, SIGKILL);
    }
    int status = 0;
    bool reaped = false;
    for (int i = 0; i < 40; ++i) {
        pid_t r = waitpid(t->pid, &status, WNOHANG);
        if (r == t->pid) {
            reaped = true;
            break;
        }
        if (r < 0) {
            if (errno == ECHILD) reaped = true;
            break;
        }
        struct timespec ts = { .tv_sec = 0, .tv_nsec = 50000000L };
        nanosleep(&ts, NULL);
    }
    if (!reaped) {
        (void)kill(-t->pid, SIGKILL);
        (void)kill(t->pid, SIGKILL);
        if (waitpid(t->pid, &status, 0) == t->pid) reaped = true;
    }
    int exit_code = 0;
    if (reaped) {
        if (WIFEXITED(status)) exit_code = WEXITSTATUS(status);
        else if (WIFSIGNALED(status)) exit_code = 128 + WTERMSIG(status);
    }
    char *id = rd_json_escape(t->id);
    char *msg = NULL;
    if (id && asprintf(&msg, "{\"type\":\"exit_code\",\"sessionId\":\"%s\",\"exitCode\":%d}",
                       id, exit_code) >= 0) {
        rd_send_text_json(t->ws, msg);
    }
    free(msg);
    msg = NULL;
    if (id && asprintf(&msg, "{\"type\":\"close\",\"sessionId\":\"%s\"}", id) >= 0) {
        rd_send_text_json(t->ws, msg);
    }
    free(msg);
    free(id);
    tr_rdev_t *rdev = t->rdev;
    pthread_mutex_lock(&rdev->state_mu);
    rd_terminal_t **pp = &rdev->terminals;
    while (*pp && *pp != t) pp = &(*pp)->next;
    if (*pp == t) *pp = t->next;
    pthread_cond_broadcast(&rdev->state_cv);
    pthread_mutex_unlock(&rdev->state_mu);
    if (t->is_pty) {
        close(t->master);
    } else {
        if (t->in_fd >= 0) close(t->in_fd);
        if (t->out_fd >= 0) close(t->out_fd);
        if (t->err_fd >= 0) close(t->err_fd);
    }
    free(t);
    return NULL;
}

static void rd_terminal_start(tr_rdev_t *rdev, rd_ws_t *ws, const char *json) {
    char session_id[160] = {0};
    char command[4096] = {0};
    char cwd[PATH_MAX] = {0};
    char term[64] = {0};
    char subsystem[32] = {0};
    if (!rd_json_string(json, "sessionId", session_id, sizeof(session_id)) || !session_id[0]) return;
    (void)rd_json_string(json, "command", command, sizeof(command));
    (void)rd_json_string(json, "cwd", cwd, sizeof(cwd));
    (void)rd_json_string(json, "term", term, sizeof(term));
    (void)rd_json_string(json, "subsystem", subsystem, sizeof(subsystem));
    int64_t rows = 24, cols = 80;
    bool pty = false;
    (void)rd_json_int64(json, "rows", &rows);
    (void)rd_json_int64(json, "cols", &cols);
    (void)rd_json_bool(json, "pty", &pty);
    if (rows <= 0 || rows > 10000) rows = 24;
    if (cols <= 0 || cols > 10000) cols = 80;

    rd_terminal_t *t = (rd_terminal_t *)calloc(1, sizeof(*t));
    if (!t) return;
    t->rdev = rdev;
    t->ws = ws;
    t->master = -1;
    t->in_fd = -1;
    t->out_fd = -1;
    t->err_fd = -1;
    t->is_pty = pty;
    snprintf(t->id, sizeof(t->id), "%s", session_id);
    atomic_init(&t->closing, false);
    bool started = false;
    if (pty) {
        started = rd_spawn_pty(command, cwd, term, (int)rows, (int)cols, &t->pid, &t->master);
        if (started) {
            t->in_fd = t->master;
            t->out_fd = t->master;
        }
    } else {
        started = rd_spawn_exec(command, cwd, subsystem, &t->pid, &t->in_fd, &t->out_fd, &t->err_fd);
    }
    if (!started) {
        char *id = rd_json_escape(session_id);
        char *msg = NULL;
        if (id && asprintf(&msg, "{\"type\":\"close\",\"sessionId\":\"%s\",\"error\":\"session start failed\"}", id) >= 0) {
            rd_send_text_json(ws, msg);
        }
        free(msg);
        free(id);
        free(t);
        return;
    }
    pthread_mutex_lock(&rdev->state_mu);
    t->next = rdev->terminals;
    rdev->terminals = t;
    pthread_mutex_unlock(&rdev->state_mu);
    pthread_t thread;
    if (pthread_create(&thread, NULL, rd_terminal_thread, t) == 0) {
        pthread_detach(thread);
    } else {
        atomic_store(&t->closing, true);
        (void)kill(-t->pid, SIGKILL);
        (void)kill(t->pid, SIGKILL);
        (void)waitpid(t->pid, NULL, 0);
        pthread_mutex_lock(&rdev->state_mu);
        rd_terminal_t **pp = &rdev->terminals;
        while (*pp && *pp != t) pp = &(*pp)->next;
        if (*pp == t) *pp = t->next;
        pthread_mutex_unlock(&rdev->state_mu);
        if (t->master >= 0) close(t->master);
        if (t->in_fd >= 0 && t->in_fd != t->master) close(t->in_fd);
        if (t->out_fd >= 0 && t->out_fd != t->master) close(t->out_fd);
        if (t->err_fd >= 0) close(t->err_fd);
        free(t);
    }
}

static void rd_terminal_input(tr_rdev_t *rdev, const char *id,
                              const unsigned char *data, size_t len) {
    if (!id || !data || len == 0) return;
    pthread_mutex_lock(&rdev->state_mu);
    rd_terminal_t *t = rd_terminal_find_locked(rdev, id);
    if (t && !atomic_load(&t->closing) && t->in_fd >= 0) {
        size_t off = 0;
        int waits = 0;
        while (off < len && waits < 50) {
            ssize_t n = write(t->in_fd, data + off, len - off);
            if (n > 0) {
                off += (size_t)n;
                waits = 0;
                continue;
            }
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                usleep(1000);
                waits++;
                continue;
            }
            break;
        }
    }
    pthread_mutex_unlock(&rdev->state_mu);
}

static void rd_terminal_resize(tr_rdev_t *rdev, const char *id, int rows, int cols) {
    if (rows <= 0 || cols <= 0) return;
    pthread_mutex_lock(&rdev->state_mu);
    rd_terminal_t *t = rd_terminal_find_locked(rdev, id);
    if (t && t->is_pty && t->master >= 0 && !atomic_load(&t->closing)) {
        struct winsize ws;
        memset(&ws, 0, sizeof(ws));
        ws.ws_row = (unsigned short)rows;
        ws.ws_col = (unsigned short)cols;
        (void)ioctl(t->master, TIOCSWINSZ, &ws);
    }
    pthread_mutex_unlock(&rdev->state_mu);
}

static void rd_terminal_close(tr_rdev_t *rdev, const char *id) {
    if (!id) return;
    pthread_mutex_lock(&rdev->state_mu);
    rd_terminal_t *t = rd_terminal_find_locked(rdev, id);
    if (t) {
        atomic_store(&t->closing, true);
        (void)kill(-t->pid, SIGHUP);
        (void)kill(t->pid, SIGHUP);
    }
    pthread_mutex_unlock(&rdev->state_mu);
}

static void rd_terminal_stdin_close(tr_rdev_t *rdev, const char *id) {
    if (!id) return;
    pthread_mutex_lock(&rdev->state_mu);
    rd_terminal_t *t = rd_terminal_find_locked(rdev, id);
    if (t && !t->is_pty && t->in_fd >= 0) {
        close(t->in_fd);
        t->in_fd = -1;
    }
    pthread_mutex_unlock(&rdev->state_mu);
}

struct rd_upload {
    char *id;
    char *path;
    char *part_path;
    int fd;
    int64_t offset;
    int64_t size;
    char sha256[65];
    struct rd_upload *next;
};

typedef struct {
    char *name;
    char *path;
    bool is_dir;
    int64_t size;
    char mod[32];
} rd_list_entry_t;

static int rd_list_entry_cmp(const void *a, const void *b) {
    const rd_list_entry_t *left = (const rd_list_entry_t *)a;
    const rd_list_entry_t *right = (const rd_list_entry_t *)b;
    if (left->is_dir != right->is_dir) return left->is_dir ? -1 : 1;
    int c = strcasecmp(left->name, right->name);
    if (c != 0) return c;
    return strcmp(left->name, right->name);
}

static void rd_format_modtime(time_t t, char out[32]) {
    struct tm tm;
    if (!gmtime_r(&t, &tm)) {
        snprintf(out, 32, "1970-01-01T00:00:00Z");
        return;
    }
    (void)strftime(out, 32, "%Y-%m-%dT%H:%M:%SZ", &tm);
}

static const char *rd_home_path(void) {
    const char *home = getenv("HOME");
    return home && home[0] ? home : ".";
}

static void rd_join_path(char *out, size_t cap, const char *dir, const char *name) {
    if (!dir || !dir[0]) dir = rd_home_path();
    if (!name || !name[0]) {
        snprintf(out, cap, "%s", dir);
        return;
    }
    if (name[0] == '/') {
        snprintf(out, cap, "%s", name);
        return;
    }
    size_t len = strlen(dir);
    while (len > 1 && dir[len - 1] == '/') len--;
    if (len == 1 && dir[0] == '/') snprintf(out, cap, "/%s", name);
    else snprintf(out, cap, "%.*s/%s", (int)len, dir, name);
}

static void rd_parent_path(const char *path, char *out, size_t cap) {
    if (!path || !path[0]) {
        snprintf(out, cap, ".");
        return;
    }
    size_t len = strlen(path);
    while (len > 1 && path[len - 1] == '/') len--;
    const char *slash = NULL;
    for (size_t i = len; i > 0; --i) {
        if (path[i - 1] == '/') {
            slash = path + i - 1;
            break;
        }
    }
    if (!slash) {
        snprintf(out, cap, ".");
    } else if (slash == path) {
        snprintf(out, cap, "/");
    } else {
        size_t n = (size_t)(slash - path);
        if (n >= cap) n = cap - 1;
        memcpy(out, path, n);
        out[n] = '\0';
    }
}

static const char *rd_base_name(const char *path) {
    if (!path) return "";
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

static bool rd_sha256_fd(int fd, int64_t limit, char out[65]) {
    if (lseek(fd, 0, SEEK_SET) < 0) return false;
    uint64_t h = nx_sha256_open();
    if (!h) return false;
    bool ok = true;
    unsigned char buf[65536];
    int64_t total = 0;
    while (ok) {
        size_t want = sizeof(buf);
        if (limit >= 0 && total >= limit) break;
        if (limit >= 0 && (int64_t)want > limit - total) want = (size_t)(limit - total);
        ssize_t n = read(fd, buf, want);
        if (n > 0) {
            total += n;
            nx_sha256_update(h, buf, (size_t)n);
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) ok = false;
        break;
    }
    unsigned char digest[32];
    if (!ok) {
        nx_sha256_final(h, NULL);
        return false;
    }
    if (nx_sha256_final(h, digest) != 1) return false;
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < 32; ++i) {
        out[i * 2] = hex[digest[i] >> 4];
        out[i * 2 + 1] = hex[digest[i] & 15];
    }
    out[64] = '\0';
    return true;
}

static bool rd_valid_sha256(const char *value) {
    if (!value || strlen(value) != 64) return false;
    for (size_t i = 0; i < 64; ++i) {
        char c = value[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) return false;
    }
    return true;
}

static void rd_send_transfer_error(rd_ws_t *ws, const char *task_id,
                                   const char *path, const char *error) {
    char *tid = rd_json_escape(task_id);
    char *p = rd_json_escape(path ? path : "");
    char *e = rd_json_escape(error ? error : "transfer error");
    if (tid && p && e) {
        char *msg = NULL;
        if (asprintf(&msg,
                     "{\"type\":\"file_transfer_error\",\"taskId\":\"%s\",\"path\":\"%s\",\"error\":\"%s\"}",
                     tid, p, e) >= 0) {
            rd_send_text_json(ws, msg);
        }
        free(msg);
    }
    free(tid);
    free(p);
    free(e);
}

static rd_upload_t *rd_upload_find_locked(tr_rdev_t *rdev, const char *id) {
    for (rd_upload_t *u = rdev->uploads; u; u = u->next) {
        if (strcmp(u->id, id) == 0) return u;
    }
    return NULL;
}

static rd_upload_t *rd_upload_take_locked(tr_rdev_t *rdev, const char *id) {
    rd_upload_t **pp = &rdev->uploads;
    while (*pp) {
        if (strcmp((*pp)->id, id) == 0) {
            rd_upload_t *u = *pp;
            *pp = u->next;
            u->next = NULL;
            return u;
        }
        pp = &(*pp)->next;
    }
    return NULL;
}

static void rd_upload_free(rd_upload_t *u) {
    if (!u) return;
    if (u->fd >= 0) close(u->fd);
    free(u->id);
    free(u->path);
    free(u->part_path);
    free(u);
}

static void rd_file_list(rd_ws_t *ws, const char *json) {
    char request_id[160] = {0};
    char path[PATH_MAX] = {0};
    (void)rd_json_string(json, "requestId", request_id, sizeof(request_id));
    if (!rd_json_string(json, "path", path, sizeof(path)) || !path[0]) {
        snprintf(path, sizeof(path), "%s", rd_home_path());
    }
    int64_t offset = 0, limit = 200;
    (void)rd_json_int64(json, "offset", &offset);
    (void)rd_json_int64(json, "size", &limit);
    if (offset < 0) offset = 0;
    if (limit <= 0) limit = 200;
    if (limit > 2000) limit = 2000;

    char *rid = rd_json_escape(request_id);
    char *epath = rd_json_escape(path);
    DIR *dir = opendir(path);
    if (!dir) {
        char *err = rd_json_escape(strerror(errno));
        if (rid && epath && err) {
            char *msg = NULL;
            if (asprintf(&msg,
                         "{\"type\":\"file_list_result\",\"requestId\":\"%s\",\"path\":\"%s\",\"error\":\"%s\"}",
                         rid, epath, err) >= 0) {
                rd_send_text_json(ws, msg);
            }
            free(msg);
        }
        free(rid);
        free(epath);
        free(err);
        return;
    }
    rd_list_entry_t *entries = NULL;
    size_t count = 0, cap = 0;
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
        char full[PATH_MAX];
        rd_join_path(full, sizeof(full), path, ent->d_name);
        struct stat st;
        if (lstat(full, &st) != 0) continue;
        if (count == cap) {
            size_t next_cap = cap ? cap * 2 : 64;
            rd_list_entry_t *next = (rd_list_entry_t *)realloc(entries, next_cap * sizeof(*next));
            if (!next) break;
            entries = next;
            cap = next_cap;
        }
        entries[count].name = strdup(ent->d_name);
        entries[count].path = strdup(full);
        entries[count].is_dir = S_ISDIR(st.st_mode);
        entries[count].size = (int64_t)st.st_size;
        rd_format_modtime(st.st_mtime, entries[count].mod);
        if (!entries[count].name || !entries[count].path) {
            free(entries[count].name);
            free(entries[count].path);
            continue;
        }
        count++;
    }
    closedir(dir);
    qsort(entries, count, sizeof(*entries), rd_list_entry_cmp);
    size_t start = (size_t)(offset > (int64_t)count ? (int64_t)count : offset);
    size_t end = start + (size_t)limit;
    if (end > count) end = count;
    char parent[PATH_MAX], home[PATH_MAX];
    rd_parent_path(path, parent, sizeof(parent));
    snprintf(home, sizeof(home), "%s", rd_home_path());
    char *eparent = rd_json_escape(parent);
    char *ehome = rd_json_escape(home);
    rd_buf_t out;
    memset(&out, 0, sizeof(out));
    bool ok = rid && epath && eparent && ehome &&
              rd_buf_printf(&out,
                            "{\"type\":\"file_list_result\",\"requestId\":\"%s\",\"path\":\"%s\","
                            "\"parentPath\":\"%s\",\"homePath\":\"%s\",\"offset\":%lld,"
                            "\"size\":%lld,\"fileMode\":%zu,\"truncated\":%s,\"entries\":[",
                            rid, epath, eparent, ehome, (long long)offset, (long long)limit,
                            count, end < count ? "true" : "false");
    for (size_t i = start; ok && i < end; ++i) {
        char *en = rd_json_escape(entries[i].name);
        char *ep = rd_json_escape(entries[i].path);
        if (!en || !ep) {
            ok = false;
        } else {
            ok = rd_buf_printf(&out,
                               "%s{\"name\":\"%s\",\"path\":\"%s\",\"isDir\":%s,"
                               "\"size\":%lld,\"modTime\":\"%s\"}",
                               i == start ? "" : ",", en, ep,
                               entries[i].is_dir ? "true" : "false",
                               (long long)entries[i].size, entries[i].mod);
        }
        free(en);
        free(ep);
    }
    if (ok) ok = rd_buf_append(&out, "]}", 2);
    if (ok) rd_send_text_json(ws, (const char *)out.data);
    free(out.data);
    for (size_t i = 0; i < count; ++i) {
        free(entries[i].name);
        free(entries[i].path);
    }
    free(entries);
    free(rid);
    free(epath);
    free(eparent);
    free(ehome);
}

static void rd_send_file_result(rd_ws_t *ws, const char *type, const char *request_id,
                                const char *path, bool success, const char *error) {
    char *rid = rd_json_escape(request_id ? request_id : "");
    char *p = rd_json_escape(path ? path : "");
    char *e = rd_json_escape(error ? error : "");
    if (rid && p && e) {
        char *msg = NULL;
        if (success) {
            if (asprintf(&msg,
                         "{\"type\":\"%s\",\"requestId\":\"%s\",\"path\":\"%s\",\"success\":true}",
                         type, rid, p) >= 0) {
                rd_send_text_json(ws, msg);
            }
        } else {
            if (asprintf(&msg,
                         "{\"type\":\"%s\",\"requestId\":\"%s\",\"path\":\"%s\","
                         "\"success\":false,\"error\":\"%s\"}",
                         type, rid, p, e) >= 0) {
                rd_send_text_json(ws, msg);
            }
        }
        free(msg);
    }
    free(rid);
    free(p);
    free(e);
}

static bool rd_remove_tree(const char *path) {
    struct stat st;
    if (lstat(path, &st) != 0) return false;
    if (!S_ISDIR(st.st_mode)) return unlink(path) == 0;
    DIR *dir = opendir(path);
    if (!dir) return false;
    bool ok = true;
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
        char child[PATH_MAX];
        rd_join_path(child, sizeof(child), path, ent->d_name);
        if (!rd_remove_tree(child)) ok = false;
    }
    closedir(dir);
    if (ok && rmdir(path) != 0) ok = false;
    return ok;
}

static void rd_file_mutation(rd_ws_t *ws, const char *json, const char *type) {
    char request_id[160] = {0};
    char path[PATH_MAX] = {0};
    (void)rd_json_string(json, "requestId", request_id, sizeof(request_id));
    (void)rd_json_string(json, "path", path, sizeof(path));
    if (strcmp(type, "file_create") == 0 || strcmp(type, "file_mkdir") == 0) {
        char parent[PATH_MAX] = {0}, name[512] = {0};
        if (!path[0]) {
            (void)rd_json_string(json, "parentPath", parent, sizeof(parent));
            (void)rd_json_string(json, "name", name, sizeof(name));
            rd_join_path(path, sizeof(path), parent, name);
        }
    }
    const char *result_type = "file_create_result";
    if (strcmp(type, "file_mkdir") == 0) result_type = "file_mkdir_result";
    else if (strcmp(type, "file_delete") == 0) result_type = "file_delete_result";
    else if (strcmp(type, "file_rename") == 0 || strcmp(type, "file_rename_directory") == 0) {
        result_type = "file_rename_result";
    }
    if (!path[0]) {
        rd_send_file_result(ws, result_type, request_id, "", false, "path is required");
        return;
    }
    bool success = false;
    const char *error = "";
    if (strcmp(type, "file_create") == 0) {
        int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0644);
        if (fd >= 0) {
            success = close(fd) == 0;
            if (!success) error = strerror(errno);
        } else {
            error = strerror(errno);
        }
    } else if (strcmp(type, "file_mkdir") == 0) {
        success = rd_mkdir_p(path, 0755);
        if (!success) error = strerror(errno);
    } else if (strcmp(type, "file_delete") == 0) {
        bool recursive = false;
        (void)rd_json_bool(json, "success", &recursive);
        if (strcmp(path, "/") == 0) {
            error = "cannot delete a filesystem root";
        } else if (recursive) {
            success = rd_remove_tree(path);
            if (!success) error = strerror(errno);
        } else {
            success = remove(path) == 0;
            if (!success) error = strerror(errno);
        }
    } else {
        char from[PATH_MAX] = {0}, to[PATH_MAX] = {0};
        (void)rd_json_string(json, "data", from, sizeof(from));
        (void)rd_json_string(json, "filePath", to, sizeof(to));
        if (!from[0] || !to[0]) {
            error = "source and destination are required";
        } else if (strcmp(from, "/") == 0 || strcmp(to, "/") == 0) {
            error = "cannot rename a filesystem root";
        } else {
            struct stat st;
            if (lstat(to, &st) == 0) {
                error = "destination already exists";
            } else if (errno != ENOENT) {
                error = strerror(errno);
            } else if (rename(from, to) == 0) {
                success = true;
            } else {
                error = strerror(errno);
                if (strcmp(type, "file_rename_directory") == 0) {
                    /* Same rename path; result type stays file_rename_result. */
                }
            }
        }
    }
    rd_send_file_result(ws, result_type, request_id, path, success, error);
}

static void rd_mkdir_parent(const char *path) {
    char dir[PATH_MAX];
    snprintf(dir, sizeof(dir), "%s", path);
    char *slash = strrchr(dir, '/');
    if (!slash) return;
    if (slash == dir) {
        dir[1] = '\0';
    } else {
        *slash = '\0';
    }
    if (dir[0]) (void)rd_mkdir_p(dir, 0755);
}

static void rd_file_upload_start(tr_rdev_t *rdev, rd_ws_t *ws, const char *json) {
    char task_id[160] = {0};
    char path[PATH_MAX] = {0};
    char parent[PATH_MAX] = {0};
    char name[512] = {0};
    char sha[65] = {0};
    (void)rd_json_string(json, "taskId", task_id, sizeof(task_id));
    (void)rd_json_string(json, "path", path, sizeof(path));
    (void)rd_json_string(json, "parentPath", parent, sizeof(parent));
    (void)rd_json_string(json, "name", name, sizeof(name));
    (void)rd_json_string(json, "sha256", sha, sizeof(sha));
    int64_t size = 0;
    bool restart = false;
    (void)rd_json_int64(json, "size", &size);
    (void)rd_json_bool(json, "restart", &restart);
    if (!task_id[0]) return;
    if (!path[0]) rd_join_path(path, sizeof(path), parent, name);
    if (!path[0] || size < 0 || !rd_valid_sha256(sha)) {
        rd_send_transfer_error(ws, task_id, path, "invalid upload request");
        return;
    }
    rd_mkdir_parent(path);
    char *part_path = NULL;
    if (asprintf(&part_path, "%s.rdevpart", path) < 0) part_path = NULL;
    if (!part_path) {
        rd_send_transfer_error(ws, task_id, path, "out of memory");
        return;
    }
    int fd = open(part_path, O_RDWR | O_CREAT, 0644);
    if (fd < 0) {
        rd_send_transfer_error(ws, task_id, path, strerror(errno));
        free(part_path);
        return;
    }
    if (restart && ftruncate(fd, 0) < 0) {
        rd_send_transfer_error(ws, task_id, path, strerror(errno));
        close(fd);
        free(part_path);
        return;
    }
    struct stat st;
    int64_t offset = 0;
    if (fstat(fd, &st) == 0) {
        offset = (int64_t)st.st_size;
        if (offset > size) {
            if (ftruncate(fd, 0) < 0) {
                rd_send_transfer_error(ws, task_id, path, strerror(errno));
                close(fd);
                free(part_path);
                return;
            }
            offset = 0;
        }
    }
    if (lseek(fd, offset, SEEK_SET) < 0) {
        rd_send_transfer_error(ws, task_id, path, strerror(errno));
        close(fd);
        free(part_path);
        return;
    }
    char prefix[65] = {0};
    if (!rd_sha256_fd(fd, offset, prefix)) {
        rd_send_transfer_error(ws, task_id, path, "cannot hash upload prefix");
        close(fd);
        free(part_path);
        return;
    }
    (void)lseek(fd, offset, SEEK_SET);
    rd_upload_t *up = (rd_upload_t *)calloc(1, sizeof(*up));
    if (!up) {
        rd_send_transfer_error(ws, task_id, path, "out of memory");
        close(fd);
        free(part_path);
        return;
    }
    up->id = strdup(task_id);
    up->path = strdup(path);
    up->part_path = part_path;
    up->fd = fd;
    up->offset = offset;
    up->size = size;
    snprintf(up->sha256, sizeof(up->sha256), "%s", sha);
    pthread_mutex_lock(&rdev->state_mu);
    rd_upload_t *old = rd_upload_take_locked(rdev, task_id);
    up->next = rdev->uploads;
    rdev->uploads = up;
    pthread_mutex_unlock(&rdev->state_mu);
    rd_upload_free(old);
    char *etid = rd_json_escape(task_id);
    char *epath = rd_json_escape(path);
    if (etid && epath) {
        char *msg = NULL;
        if (asprintf(&msg,
                     "{\"type\":\"file_upload_ready\",\"taskId\":\"%s\",\"path\":\"%s\","
                     "\"offset\":%lld,\"size\":%lld,\"sha256\":\"%s\",\"prefixSha256\":\"%s\"}",
                     etid, epath, (long long)offset, (long long)size,
                     up->sha256, prefix) >= 0) {
            rd_send_text_json(ws, msg);
        }
        free(msg);
    }
    free(etid);
    free(epath);
}

static void rd_file_upload_chunk(tr_rdev_t *rdev, rd_ws_t *ws, const char *task_id,
                                 int64_t offset, const unsigned char *data, size_t len) {
    if (!task_id) return;
    pthread_mutex_lock(&rdev->state_mu);
    rd_upload_t *up = rd_upload_find_locked(rdev, task_id);
    char *path_copy = strdup(up ? up->path : "");
    bool failed = false;
    const char *reason = "upload not found";
    int64_t next = 0;
    if (up) {
        reason = "unexpected upload offset";
        if (offset == up->offset && offset >= 0 && (int64_t)len <= up->size - up->offset) {
            size_t done = 0;
            bool write_ok = true;
            while (done < len) {
                ssize_t n = pwrite(up->fd, data + done, len - done, (off_t)(offset + (int64_t)done));
                if (n > 0) {
                    done += (size_t)n;
                    continue;
                }
                if (n < 0 && errno == EINTR) continue;
                write_ok = false;
                reason = strerror(errno);
                break;
            }
            if (write_ok) {
                up->offset += (int64_t)len;
                next = up->offset;
            } else {
                failed = true;
            }
        } else {
            failed = true;
        }
        if (failed) {
            rd_upload_t *removed = rd_upload_take_locked(rdev, task_id);
            if (removed) {
                close(removed->fd);
                removed->fd = -1;
                rd_upload_free(removed);
            }
        }
    } else {
        failed = true;
    }
    pthread_mutex_unlock(&rdev->state_mu);
    if (failed) {
        rd_send_transfer_error(ws, task_id, path_copy ? path_copy : "", reason);
        free(path_copy);
        return;
    }
    free(path_copy);
    rd_send_binary_offset(ws, 0x21, task_id, next, NULL, 0);
}

static void rd_file_upload_end(tr_rdev_t *rdev, rd_ws_t *ws, const char *json) {
    char task_id[160] = {0};
    (void)rd_json_string(json, "taskId", task_id, sizeof(task_id));
    if (!task_id[0]) return;
    pthread_mutex_lock(&rdev->state_mu);
    rd_upload_t *up = rd_upload_take_locked(rdev, task_id);
    pthread_mutex_unlock(&rdev->state_mu);
    if (!up) {
        char path[PATH_MAX] = {0};
        (void)rd_json_string(json, "path", path, sizeof(path));
        rd_send_transfer_error(ws, task_id, path, "upload not found");
        return;
    }
    const char *error = NULL;
    char actual[65] = {0};
    struct stat st;
    if (up->offset != up->size || fstat(up->fd, &st) != 0 || (int64_t)st.st_size != up->size) {
        error = "upload size mismatch";
    } else if (!rd_sha256_fd(up->fd, up->size, actual)) {
        error = "cannot hash uploaded file";
    } else if (strcasecmp(actual, up->sha256) != 0) {
        error = "upload SHA-256 mismatch; destination unchanged";
    } else if (fsync(up->fd) != 0) {
        error = strerror(errno);
    }
    if (!error) {
        if (close(up->fd) != 0) {
            error = strerror(errno);
            up->fd = -1;
        } else {
            up->fd = -1;
        }
    }
    if (!error && rename(up->part_path, up->path) != 0) error = strerror(errno);
    if (error) {
        if (up->fd >= 0) close(up->fd);
        rd_send_transfer_error(ws, up->id, up->path, error);
        rd_upload_free(up);
        return;
    }
    char *etid = rd_json_escape(up->id);
    char *epath = rd_json_escape(up->path);
    if (etid && epath) {
        char *msg = NULL;
        if (asprintf(&msg,
                     "{\"type\":\"file_transfer_end\",\"taskId\":\"%s\",\"path\":\"%s\","
                     "\"size\":%lld,\"sha256\":\"%s\",\"success\":true}",
                     etid, epath, (long long)up->size, actual) >= 0) {
            rd_send_text_json(ws, msg);
        }
        free(msg);
    }
    free(etid);
    free(epath);
    rd_upload_free(up);
}

static void rd_file_upload_cancel(tr_rdev_t *rdev, const char *task_id) {
    if (!task_id) return;
    pthread_mutex_lock(&rdev->state_mu);
    rd_upload_t *up = rd_upload_take_locked(rdev, task_id);
    pthread_mutex_unlock(&rdev->state_mu);
    rd_upload_free(up);
}

static void rd_file_download_sync(tr_rdev_t *rdev, rd_ws_t *ws, const char *json) {
    (void)rdev;
    char task_id[160] = {0};
    char path[PATH_MAX] = {0};
    char expected_sha[65] = {0};
    (void)rd_json_string(json, "taskId", task_id, sizeof(task_id));
    (void)rd_json_string(json, "path", path, sizeof(path));
    (void)rd_json_string(json, "sha256", expected_sha, sizeof(expected_sha));
    int64_t offset = 0, length = 0;
    (void)rd_json_int64(json, "offset", &offset);
    (void)rd_json_int64(json, "length", &length);
    if (!task_id[0] || !path[0]) return;
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        rd_send_transfer_error(ws, task_id, path, strerror(errno));
        return;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        rd_send_transfer_error(ws, task_id, path, "cannot download non-regular file");
        close(fd);
        return;
    }
    if (offset < 0 || offset > (int64_t)st.st_size) offset = 0;
    if (length < 0) length = 0;
    int64_t available = (int64_t)st.st_size - offset;
    int64_t read_len = length > 0 && length < available ? length : available;
    char digest[65] = {0};
    if (!rd_sha256_fd(fd, -1, digest)) {
        rd_send_transfer_error(ws, task_id, path, "cannot hash download source");
        close(fd);
        return;
    }
    if (expected_sha[0] && rd_valid_sha256(expected_sha) && strcasecmp(digest, expected_sha) != 0) {
        rd_send_transfer_error(ws, task_id, path, "download source SHA-256 changed; restart required");
        close(fd);
        return;
    }
    if (lseek(fd, offset, SEEK_SET) < 0) {
        rd_send_transfer_error(ws, task_id, path, strerror(errno));
        close(fd);
        return;
    }
    char mod[32];
    rd_format_modtime(st.st_mtime, mod);
    char *etid = rd_json_escape(task_id);
    char *epath = rd_json_escape(path);
    char *ename = rd_json_escape(rd_base_name(path));
    if (etid && epath && ename) {
        char *msg = NULL;
        if (asprintf(&msg,
                     "{\"type\":\"file_download_start\",\"taskId\":\"%s\",\"path\":\"%s\","
                     "\"name\":\"%s\",\"size\":%lld,\"sha256\":\"%s\",\"offset\":%lld,"
                     "\"length\":%lld,\"modTime\":\"%s\"}",
                     etid, epath, ename, (long long)st.st_size, digest,
                     (long long)offset, (long long)read_len, mod) >= 0) {
            rd_send_text_json(ws, msg);
        }
        free(msg);
    }
    free(etid);
    free(epath);
    free(ename);

    size_t chunk_size = 512 * 1024;
    unsigned char *buf = (unsigned char *)malloc(chunk_size);
    int64_t sent = 0;
    bool ok = buf != NULL;
    while (ok && sent < read_len) {
        size_t want = chunk_size;
        if ((int64_t)want > read_len - sent) want = (size_t)(read_len - sent);
        ssize_t n = read(fd, buf, want);
        if (n > 0) {
            if (!rd_send_binary_offset(ws, 0x22, task_id, offset + sent, buf, (size_t)n)) {
                free(buf);
                close(fd);
                return;
            }
            sent += n;
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        ok = false;
    }
    free(buf);
    close(fd);
    if (!ok || sent != read_len) {
        rd_send_transfer_error(ws, task_id, path, "file changed during download");
        return;
    }
    rd_send_binary_offset(ws, 0x23, task_id, offset + sent, NULL, 0);
    etid = rd_json_escape(task_id);
    epath = rd_json_escape(path);
    if (etid && epath) {
        char *msg = NULL;
        if (asprintf(&msg,
                     "{\"type\":\"file_transfer_end\",\"taskId\":\"%s\",\"path\":\"%s\","
                     "\"size\":%lld,\"sha256\":\"%s\",\"offset\":%lld,\"success\":true}",
                     etid, epath, (long long)st.st_size, digest,
                     (long long)(offset + sent)) >= 0) {
            rd_send_text_json(ws, msg);
        }
        free(msg);
    }
    free(etid);
    free(epath);
}

typedef struct {
    tr_rdev_t *rdev;
    rd_ws_t *ws;
    char *json;
} rd_download_arg_t;

static void *rd_download_worker(void *arg) {
    rd_download_arg_t *a = (rd_download_arg_t *)arg;
    rd_file_download_sync(a->rdev, a->ws, a->json);
    free(a->json);
    free(a);
    return NULL;
}

static void rd_file_download(tr_rdev_t *rdev, rd_ws_t *ws, const char *json) {
    rd_download_arg_t *arg = (rd_download_arg_t *)calloc(1, sizeof(*arg));
    rd_download_t *job = (rd_download_t *)calloc(1, sizeof(*job));
    if (!arg || !job) { free(arg); free(job); return; }
    arg->rdev = rdev;
    arg->ws = ws;
    arg->json = strdup(json ? json : "{}");
    if (!arg->json || pthread_create(&job->thread, NULL, rd_download_worker, arg) != 0) {
        free(arg->json); free(arg); free(job); return;
    }
    pthread_mutex_lock(&rdev->state_mu);
    job->next = rdev->downloads;
    rdev->downloads = job;
    pthread_mutex_unlock(&rdev->state_mu);
}

static rd_forward_t *rd_forward_find_locked(tr_rdev_t *rdev, const char *id) {
    for (rd_forward_t *f = rdev->forwards; f; f = f->next) {
        if (!f->closed && strcmp(f->id, id) == 0) return f;
    }
    return NULL;
}

static rd_listener_t *rd_listener_find_locked(tr_rdev_t *rdev, const char *id) {
    for (rd_listener_t *l = rdev->listeners; l; l = l->next) {
        if (!l->closed && strcmp(l->id, id) == 0) return l;
    }
    return NULL;
}

typedef struct {
    tr_rdev_t *rdev;
    rd_ws_t *ws;
    rd_forward_t *fwd;
    int fd;
} rd_forward_reader_arg_t;

static void *rd_forward_reader_thread(void *arg) {
    rd_forward_reader_arg_t *a = (rd_forward_reader_arg_t *)arg;
    char buf[32768];
    for (;;) {
        ssize_t n = read(a->fd, buf, sizeof(buf));
        if (n > 0) {
            rd_send_binary(a->ws, 0x03, a->fwd->id, buf, (size_t)n);
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        break;
    }
    char *eid = rd_json_escape(a->fwd->id);
    char *msg = NULL;
    if (eid && asprintf(&msg, "{\"type\":\"tcp_close\",\"forwardId\":\"%s\"}", eid) >= 0) {
        rd_send_text_json(a->ws, msg);
    }
    free(msg);
    free(eid);
    close(a->fd);
    pthread_mutex_lock(&a->rdev->state_mu);
    a->fwd->closed = true;
    a->fwd->fd = -1;
    pthread_mutex_unlock(&a->rdev->state_mu);
    free(a);
    return NULL;
}

static void rd_forward_begin_reader(tr_rdev_t *rdev, rd_ws_t *ws, rd_forward_t *f) {
    pthread_mutex_lock(&rdev->state_mu);
    if (f->started || f->closed || f->fd < 0) {
        pthread_mutex_unlock(&rdev->state_mu);
        return;
    }
    f->started = true;
    rd_forward_reader_arg_t *arg = (rd_forward_reader_arg_t *)calloc(1, sizeof(*arg));
    if (arg) {
        arg->rdev = rdev;
        arg->ws = ws;
        arg->fwd = f;
        arg->fd = f->fd;
        if (pthread_create(&f->thread, NULL, rd_forward_reader_thread, arg) == 0) {
            f->thread_started = true;
        } else {
            f->started = false;
            free(arg);
        }
    }
    pthread_mutex_unlock(&rdev->state_mu);
}

static int rd_tcp_dial(const char *host, int port) {
    char port_s[16];
    snprintf(port_s, sizeof(port_s), "%d", port);
    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo *res = NULL;
    if (getaddrinfo(host, port_s, &hints, &res) != 0) return -1;
    int fd = -1;
    for (struct addrinfo *p = res; p; p = p->ai_next) {
        fd = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (fd < 0) continue;
        int flags = fcntl(fd, F_GETFL, 0);
        if (flags >= 0) (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
        int rc = connect(fd, p->ai_addr, p->ai_addrlen);
        if (rc < 0 && errno == EINPROGRESS) {
            struct pollfd pfd = { .fd = fd, .events = POLLOUT, .revents = 0 };
            int pr = poll(&pfd, 1, 5000);
            if (pr > 0) {
                int err = 0;
                socklen_t len = sizeof(err);
                if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) == 0 && err == 0) rc = 0;
            }
        }
        if (rc == 0) {
            if (flags >= 0) (void)fcntl(fd, F_SETFL, flags);
            break;
        }
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    return fd;
}

typedef struct {
    tr_rdev_t *rdev;
    rd_ws_t *ws;
    rd_listener_t *listener;
} rd_listener_arg_t;

static void *rd_listener_thread(void *arg) {
    rd_listener_arg_t *a = (rd_listener_arg_t *)arg;
    for (;;) {
        struct sockaddr_storage ss;
        socklen_t len = sizeof(ss);
        int fd = accept(a->listener->fd, (struct sockaddr *)&ss, &len);
        if (fd < 0) {
            if (errno == EINTR) continue;
            break;
        }
        char source[128] = "0.0.0.0:0";
        char ip[INET6_ADDRSTRLEN] = {0};
        int port = 0;
        if (ss.ss_family == AF_INET) {
            struct sockaddr_in *s4 = (struct sockaddr_in *)&ss;
            inet_ntop(AF_INET, &s4->sin_addr, ip, sizeof(ip));
            port = ntohs(s4->sin_port);
        } else if (ss.ss_family == AF_INET6) {
            struct sockaddr_in6 *s6 = (struct sockaddr_in6 *)&ss;
            inet_ntop(AF_INET6, &s6->sin6_addr, ip, sizeof(ip));
            port = ntohs(s6->sin6_port);
        }
        if (ip[0]) snprintf(source, sizeof(source), "%s:%d", ip, port);
        static _Atomic uint64_t seq = 0;
        char id[96];
        snprintf(id, sizeof(id), "cf-%lld-%llu", (long long)time(NULL), (unsigned long long)atomic_fetch_add(&seq, 1));
        rd_forward_t *f = (rd_forward_t *)calloc(1, sizeof(*f));
        if (!f) { close(fd); continue; }
        snprintf(f->id, sizeof(f->id), "%s", id);
        f->fd = fd;
        pthread_mutex_lock(&a->rdev->state_mu);
        f->next = a->rdev->forwards;
        a->rdev->forwards = f;
        pthread_mutex_unlock(&a->rdev->state_mu);
        char *eid = rd_json_escape(id);
        char *el = rd_json_escape(a->listener->id);
        char *es = rd_json_escape(source);
        char *msg = NULL;
        if (eid && el && es && asprintf(&msg,
                                        "{\"type\":\"tcp_accept\",\"listenId\":\"%s\",\"forwardId\":\"%s\",\"sourceAddr\":\"%s\"}",
                                        el, eid, es) >= 0) {
            rd_send_text_json(a->ws, msg);
        }
        free(msg); free(eid); free(el); free(es);
    }
    return NULL;
}

static void rd_forward_send_fail(rd_ws_t *ws, const char *id, const char *error) {
    char *eid = rd_json_escape(id);
    char *ee = rd_json_escape(error);
    char *msg = NULL;
    if (eid && ee && asprintf(&msg, "{\"type\":\"tcp_fail\",\"forwardId\":\"%s\",\"error\":\"%s\"}", eid, ee) >= 0) {
        rd_send_text_json(ws, msg);
    }
    free(msg); free(eid); free(ee);
}

static void rd_handle_tcp_connect(tr_rdev_t *rdev, rd_ws_t *ws, const char *json) {
    char id[160] = {0}, host[256] = {0};
    int64_t port = 0;
    if (!rd_json_string(json, "forwardId", id, sizeof(id)) || !rd_json_string(json, "host", host, sizeof(host)) ||
        !rd_json_int64(json, "port", &port) || port <= 0 || port > 65535) return;
    pthread_mutex_lock(&rdev->state_mu);
    bool dup = rd_forward_find_locked(rdev, id) != NULL;
    pthread_mutex_unlock(&rdev->state_mu);
    if (dup) { rd_forward_send_fail(ws, id, "duplicate forward"); return; }
    int fd = rd_tcp_dial(host, (int)port);
    if (fd < 0) { rd_forward_send_fail(ws, id, "tcp connect failed"); return; }
    rd_forward_t *f = (rd_forward_t *)calloc(1, sizeof(*f));
    if (!f) { close(fd); rd_forward_send_fail(ws, id, "out of memory"); return; }
    snprintf(f->id, sizeof(f->id), "%s", id);
    f->fd = fd;
    pthread_mutex_lock(&rdev->state_mu);
    f->next = rdev->forwards;
    rdev->forwards = f;
    pthread_mutex_unlock(&rdev->state_mu);
    char *eid = rd_json_escape(id);
    char *msg = NULL;
    if (eid && asprintf(&msg, "{\"type\":\"tcp_open\",\"forwardId\":\"%s\"}", eid) >= 0) {
        rd_send_text_json(ws, msg);
    }
    free(msg); free(eid);
    rd_forward_begin_reader(rdev, ws, f);
}

static void rd_handle_tcp_listen(tr_rdev_t *rdev, rd_ws_t *ws, const char *json) {
    char id[160] = {0}, host[256] = {0};
    int64_t port = 0;
    if (!rd_json_string(json, "listenId", id, sizeof(id))) return;
    (void)rd_json_string(json, "host", host, sizeof(host));
    (void)rd_json_int64(json, "port", &port);
    char port_s[16];
    snprintf(port_s, sizeof(port_s), "%d", (int)(port > 0 ? port : 0));
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE;
    const char *bind_host = host[0] ? host : NULL;
    if (strcmp(host, "localhost") == 0) {
        hints.ai_family = AF_INET;
        bind_host = "127.0.0.1";
    }
    if (getaddrinfo(bind_host, port_s, &hints, &res) != 0) {
        char *eid = rd_json_escape(id);
        char *msg = NULL;
        if (eid && asprintf(&msg, "{\"type\":\"tcp_listen_ok\",\"listenId\":\"%s\",\"error\":\"bind failed\"}", eid) >= 0) rd_send_text_json(ws, msg);
        free(msg); free(eid);
        return;
    }
    int fd = -1;
    for (struct addrinfo *p = res; p; p = p->ai_next) {
        fd = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (fd < 0) continue;
        int yes = 1;
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
        if (bind(fd, p->ai_addr, p->ai_addrlen) == 0 && listen(fd, 16) == 0) break;
        close(fd);
        fd = -1;
    }
    if (fd < 0) {
        freeaddrinfo(res);
        char *eid = rd_json_escape(id);
        char *msg = NULL;
        if (eid && asprintf(&msg, "{\"type\":\"tcp_listen_ok\",\"listenId\":\"%s\",\"error\":\"bind failed\"}", eid) >= 0) rd_send_text_json(ws, msg);
        free(msg); free(eid);
        return;
    }
    uint16_t bound_port = 0;
    struct sockaddr_storage ss;
    socklen_t slen = sizeof(ss);
    if (getsockname(fd, (struct sockaddr *)&ss, &slen) == 0) {
        if (ss.ss_family == AF_INET) bound_port = ntohs(((struct sockaddr_in *)&ss)->sin_port);
        else if (ss.ss_family == AF_INET6) bound_port = ntohs(((struct sockaddr_in6 *)&ss)->sin6_port);
    }
    freeaddrinfo(res);
    rd_listener_t *l = (rd_listener_t *)calloc(1, sizeof(*l));
    if (!l) { close(fd); return; }
    snprintf(l->id, sizeof(l->id), "%s", id);
    l->fd = fd;
    pthread_mutex_lock(&rdev->state_mu);
    l->next = rdev->listeners;
    rdev->listeners = l;
    pthread_mutex_unlock(&rdev->state_mu);
    char *eid = rd_json_escape(id);
    char *msg = NULL;
    if (eid && asprintf(&msg, "{\"type\":\"tcp_listen_ok\",\"listenId\":\"%s\",\"port\":%u}", eid, (unsigned)bound_port) >= 0) {
        rd_send_text_json(ws, msg);
    }
    free(msg); free(eid);
    rd_listener_arg_t *arg = (rd_listener_arg_t *)calloc(1, sizeof(*arg));
    if (arg) {
        arg->rdev = rdev; arg->ws = ws; arg->listener = l;
        pthread_mutex_lock(&rdev->state_mu);
        if (pthread_create(&l->thread, NULL, rd_listener_thread, arg) == 0) l->thread_started = true;
        else close(fd);
        pthread_mutex_unlock(&rdev->state_mu);
    }
}

static void rd_handle_tcp_close(tr_rdev_t *rdev, const char *json) {
    char listen_id[160] = {0}, forward_id[160] = {0};
    if (rd_json_string(json, "listenId", listen_id, sizeof(listen_id)) && listen_id[0]) {
        pthread_mutex_lock(&rdev->state_mu);
        rd_listener_t *l = rd_listener_find_locked(rdev, listen_id);
        if (l) { l->closed = true; shutdown(l->fd, SHUT_RDWR); close(l->fd); l->fd = -1; }
        pthread_mutex_unlock(&rdev->state_mu);
        return;
    }
    if (rd_json_string(json, "forwardId", forward_id, sizeof(forward_id)) && forward_id[0]) {
        pthread_mutex_lock(&rdev->state_mu);
        rd_forward_t *f = rd_forward_find_locked(rdev, forward_id);
        if (f) { f->closed = true; if (f->fd >= 0) shutdown(f->fd, SHUT_RDWR); }
        pthread_mutex_unlock(&rdev->state_mu);
    }
}

static void rd_handle_tcp_open(tr_rdev_t *rdev, rd_ws_t *ws, const char *json) {
    char id[160] = {0};
    if (!rd_json_string(json, "forwardId", id, sizeof(id))) return;
    pthread_mutex_lock(&rdev->state_mu);
    rd_forward_t *f = rd_forward_find_locked(rdev, id);
    pthread_mutex_unlock(&rdev->state_mu);
    if (f) rd_forward_begin_reader(rdev, ws, f);
}

static void rd_handle_tcp_data(tr_rdev_t *rdev, const char *id, const unsigned char *data, size_t len) {
    pthread_mutex_lock(&rdev->state_mu);
    rd_forward_t *f = rd_forward_find_locked(rdev, id);
    int fd = f ? f->fd : -1;
    size_t off = 0;
    while (fd >= 0 && off < len) {
        ssize_t n = write(fd, data + off, len - off);
        if (n > 0) { off += (size_t)n; continue; }
        if (n < 0 && errno == EINTR) continue;
        break;
    }
    pthread_mutex_unlock(&rdev->state_mu);
}

static void rd_runtime_shutdown(tr_rdev_t *rdev) {
    pthread_mutex_lock(&rdev->state_mu);
    for (rd_terminal_t *t = rdev->terminals; t; t = t->next) {
        atomic_store(&t->closing, true);
        (void)kill(-t->pid, SIGKILL);
        (void)kill(t->pid, SIGKILL);
    }
    while (rdev->terminals) pthread_cond_wait(&rdev->state_cv, &rdev->state_mu);
    rd_upload_t *up = rdev->uploads;
    rdev->uploads = NULL;
    pthread_mutex_unlock(&rdev->state_mu);
    while (up) {
        rd_upload_t *next = up->next;
        rd_upload_free(up);
        up = next;
    }
    pthread_mutex_lock(&rdev->state_mu);
    for (rd_forward_t *f = rdev->forwards; f; f = f->next) {
        f->closed = true;
        if (f->fd >= 0) {
            (void)shutdown(f->fd, SHUT_RDWR);
            if (!f->thread_started) { close(f->fd); f->fd = -1; }
        }
    }
    for (rd_listener_t *l = rdev->listeners; l; l = l->next) {
        l->closed = true;
        if (l->fd >= 0) { (void)shutdown(l->fd, SHUT_RDWR); close(l->fd); l->fd = -1; }
    }
    pthread_mutex_unlock(&rdev->state_mu);
    rd_forward_t *f = rdev->forwards;
    rdev->forwards = NULL;
    while (f) {
        rd_forward_t *next = f->next;
        if (f->thread_started) pthread_join(f->thread, NULL);
        if (f->fd >= 0) close(f->fd);
        free(f);
        f = next;
    }
    rd_listener_t *l = rdev->listeners;
    rdev->listeners = NULL;
    while (l) {
        rd_listener_t *next = l->next;
        if (l->thread_started) pthread_join(l->thread, NULL);
        free(l);
        l = next;
    }
    rd_download_t *dl = rdev->downloads;
    rdev->downloads = NULL;
    while (dl) {
        rd_download_t *next = dl->next;
        pthread_join(dl->thread, NULL);
        free(dl);
        dl = next;
    }
    pthread_mutex_lock(&rdev->state_mu);
    rdev->active_ws = NULL;
    pthread_mutex_unlock(&rdev->state_mu);
}

static int rd_b64_val(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static int rd_b64_decode(const char *in, unsigned char *out, size_t out_cap) {
    int val = 0, bits = -8;
    size_t n = 0;
    for (const char *p = in; *p; ++p) {
        if (*p == '=' || *p == '\n' || *p == '\r' || *p == ' ' || *p == '\t') continue;
        int v = rd_b64_val(*p);
        if (v < 0) return -1;
        val = (val << 6) | v;
        bits += 6;
        if (bits >= 0) {
            if (n >= out_cap) return -1;
            out[n++] = (unsigned char)((val >> bits) & 0xFF);
            bits -= 8;
        }
    }
    return (int)n;
}

static void rd_version_parts(const char *v, int out[3]) {
    out[0] = out[1] = out[2] = 0;
    if (!v) return;
    while (*v && (*v < '0' || *v > '9')) v++;
    sscanf(v, "%d.%d.%d", &out[0], &out[1], &out[2]);
}

static bool rd_version_newer(const char *latest, const char *current) {
    int a[3], b[3];
    rd_version_parts(latest, a);
    rd_version_parts(current, b);
    for (int i = 0; i < 3; ++i) {
        if (a[i] != b[i]) return a[i] > b[i];
    }
    return false;
}

static bool rd_verify_update_signature(const unsigned char *data, size_t len,
                                       const char *sig_b64) {
    const char *pub_b64 = getenv("RDEV_UPDATE_PUBLIC_KEY");
    if (!pub_b64 || !pub_b64[0]) pub_b64 = "Pa4+y7+NfEePgrARhyqEUxQleTgClgUpelbvcoi77Qk=";
    unsigned char pub[32], sig[64];
    if (rd_b64_decode(pub_b64, pub, sizeof(pub)) != 32) return false;
    if (rd_b64_decode(sig_b64, sig, sizeof(sig)) != 64) return false;
    return nx_ed25519_verify(pub, sizeof(pub), data, len, sig, sizeof(sig)) == 1;
}

static char *rd_update_base_url(tr_rdev_t *rdev, const char *override) {
    const char *raw = override && override[0] ? override : (rdev ? rdev->server : NULL);
    char *src = rd_select_ws_base(raw);
    if (!src) return NULL;
    const char *rest = NULL;
    const char *scheme = NULL;
    if (strncasecmp(src, "wss://", 6) == 0) { rest = src + 6; scheme = "https://"; }
    else if (strncasecmp(src, "ws://", 5) == 0) { rest = src + 5; scheme = "http://"; }
    else if (strncasecmp(src, "https://", 8) == 0) { rest = src + 8; scheme = "https://"; }
    else if (strncasecmp(src, "http://", 7) == 0) { rest = src + 7; scheme = "http://"; }
    else { free(src); return NULL; }
    size_t n = strcspn(rest, "/?");
    char *out = NULL;
    if (n > 0 && asprintf(&out, "%s%.*s", scheme, (int)n, rest) < 0) out = NULL;
    free(src);
    return out;
}

static bool rd_preflight_binary(const char *bin_path, char *err_out, size_t err_cap) {
    if (err_out && err_cap > 0) err_out[0] = '\0';
    int pfd[2];
    if (pipe(pfd) != 0) return false;
    pid_t pid = fork();
    if (pid == 0) {
        close(pfd[0]);
        dup2(pfd[1], STDOUT_FILENO);
        dup2(pfd[1], STDERR_FILENO);
        close(pfd[1]);
        execl(bin_path, bin_path, "--version", (char *)NULL);
        _exit(127);
    }
    close(pfd[1]);
    if (pid < 0) {
        close(pfd[0]);
        return false;
    }
    char out_buf[512];
    size_t out_len = 0;
    out_buf[0] = '\0';
    int flags = fcntl(pfd[0], F_GETFL, 0);
    if (flags >= 0) fcntl(pfd[0], F_SETFL, flags | O_NONBLOCK);

    int status = 0;
    bool exited = false;
    int64_t deadline = rd_now_ms() + 10000;
    while (rd_now_ms() < deadline) {
        ssize_t n = read(pfd[0], out_buf + out_len, sizeof(out_buf) - 1 - out_len);
        if (n > 0) {
            out_len += (size_t)n;
            out_buf[out_len] = '\0';
        }
        pid_t w = waitpid(pid, &status, WNOHANG);
        if (w == pid) {
            exited = true;
            break;
        }
        struct timespec ts = { .tv_sec = 0, .tv_nsec = 50000000L };
        nanosleep(&ts, NULL);
    }
    if (!exited) {
        kill(pid, SIGKILL);
        waitpid(pid, &status, 0);
        close(pfd[0]);
        if (err_out && err_cap > 0) snprintf(err_out, err_cap, "pre-flight check timed out");
        return false;
    }
    for (;;) {
        if (out_len >= sizeof(out_buf) - 1) break;
        ssize_t n = read(pfd[0], out_buf + out_len, sizeof(out_buf) - 1 - out_len);
        if (n <= 0) break;
        out_len += (size_t)n;
        out_buf[out_len] = '\0';
    }
    close(pfd[0]);
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0) return true;
    while (out_len > 0 && (out_buf[out_len - 1] == '\n' || out_buf[out_len - 1] == '\r')) {
        out_buf[--out_len] = '\0';
    }
    if (err_out && err_cap > 0) {
        if (out_len > 0) snprintf(err_out, err_cap, "pre-flight failed: %.240s", out_buf);
        else snprintf(err_out, err_cap, "pre-flight failed (exit %d)", WIFEXITED(status) ? WEXITSTATUS(status) : -1);
    }
    return false;
}

static bool rd_resolve_install_exe(char *out, size_t cap) {
    char exe[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n > 0) {
        exe[n] = '\0';
        const char *del = strstr(exe, " (deleted)");
        if (!del) {
            snprintf(out, cap, "%s", exe);
            return true;
        }
    }
    const char *home = getenv("HOME");
    if (home && home[0]) {
        char dir[PATH_MAX];
        snprintf(dir, sizeof(dir), "%s/.local/share/rdev/bin", home);
        char mk1[PATH_MAX], mk2[PATH_MAX], mk3[PATH_MAX];
        snprintf(mk1, sizeof(mk1), "%s/.local", home);
        snprintf(mk2, sizeof(mk2), "%s/.local/share", home);
        snprintf(mk3, sizeof(mk3), "%s/.local/share/rdev", home);
        mkdir(mk1, 0755); mkdir(mk2, 0755); mkdir(mk3, 0755); mkdir(dir, 0755);
        snprintf(out, cap, "%s/rdev-client", dir);
        return true;
    }
    return false;
}

static bool rd_replace_self(const unsigned char *data, size_t len, char *installed_out, size_t installed_cap) {
    char exe[PATH_MAX];
    if (!rd_resolve_install_exe(exe, sizeof(exe))) return false;
    char tmp[PATH_MAX + 32];
    snprintf(tmp, sizeof(tmp), "%s.rdev-new", exe);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0755);
    if (fd < 0) return false;
    size_t off = 0;
    bool ok = true;
    while (off < len) {
        ssize_t w = write(fd, data + off, len - off);
        if (w > 0) { off += (size_t)w; continue; }
        if (w < 0 && errno == EINTR) continue;
        ok = false;
        break;
    }
    if (ok) ok = fsync(fd) == 0;
    close(fd);
    if (!ok || chmod(tmp, 0755) != 0) { unlink(tmp); return false; }
    if (rename(tmp, exe) != 0) { unlink(tmp); return false; }
    if (installed_out && installed_cap > 0) snprintf(installed_out, installed_cap, "%s", exe);
    return true;
}

static void rd_close_extra_fds(void) {
    DIR *d = opendir("/proc/self/fd");
    if (d) {
        int dir_fd = dirfd(d);
        struct dirent *ent;
        while ((ent = readdir(d)) != NULL) {
            if (ent->d_name[0] < '0' || ent->d_name[0] > '9') continue;
            int fd = atoi(ent->d_name);
            if (fd >= 3 && fd != dir_fd) close(fd);
        }
        closedir(d);
        return;
    }
    long max_fd = sysconf(_SC_OPEN_MAX);
    if (max_fd <= 0 || max_fd > 4096) max_fd = 1024;
    for (int fd = 3; fd < (int)max_fd; ++fd) close(fd);
}

static void rd_restart_self(tr_rdev_t *rdev, const char *installed_exe, bool flavor_switch) {
    char exe[PATH_MAX];
    if (installed_exe && installed_exe[0]) {
        snprintf(exe, sizeof(exe), "%s", installed_exe);
    } else {
        ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
        if (n <= 0) _exit(127);
        exe[n] = '\0';
    }
    if (flavor_switch && rdev && rdev->server && rdev->server[0]) {
        char *argv[16];
        int argc = 0;
        argv[argc++] = exe;
        argv[argc++] = (char *)"--server";
        argv[argc++] = rdev->server;
        if (rdev->client_id && rdev->client_id[0]) {
            argv[argc++] = (char *)"--id";
            argv[argc++] = rdev->client_id;
        }
        if (rdev->password && rdev->password[0]) {
            argv[argc++] = (char *)"--password";
            argv[argc++] = rdev->password;
        }
        if (rdev->display_name && rdev->display_name[0]) {
            argv[argc++] = (char *)"--display-name";
            argv[argc++] = rdev->display_name;
        }
        argv[argc] = NULL;
        rd_close_extra_fds();
        execv(exe, argv);
        _exit(127);
    }
    char buf[16384];
    FILE *fp = fopen("/proc/self/cmdline", "rb");
    size_t len = fp ? fread(buf, 1, sizeof(buf) - 1, fp) : 0;
    if (fp) fclose(fp);
    char *argv[128];
    int argc = 0;
    if (len > 0) {
        buf[len] = '\0';
        size_t pos = 0;
        while (pos < len && argc < 127) {
            argv[argc++] = buf + pos;
            pos += strlen(buf + pos) + 1;
        }
    }
    if (argc == 0) argv[argc++] = exe;
    argv[0] = exe;
    argv[argc] = NULL;
    rd_close_extra_fds();
    execv(exe, argv);
    _exit(127);
}

static void rd_send_update_result(rd_ws_t *ws, const char *request_id, const char *status,
                                  const char *target, const char *message, const char *flavor) {
    char *er = rd_json_escape(request_id ? request_id : "");
    char *es = rd_json_escape(status ? status : "error");
    char *et = rd_json_escape(target ? target : "");
    char *em = rd_json_escape(message ? message : "");
    char *ef = rd_json_escape(flavor ? flavor : "");
    char *msg = NULL;
    int n = -1;
    if (er && es && et && em && ef) {
        if (ef[0]) {
            n = asprintf(&msg,
                    "{\"type\":\"client_update_result\",\"requestId\":\"%s\","
                    "\"clientUpdateResult\":{\"status\":\"%s\",\"currentVersion\":\"%s\","
                    "\"targetVersion\":\"%s\",\"targetFlavor\":\"%s\",\"message\":\"%s\"}}",
                    er, es, TAILREMOTE_VERSION, et, ef, em);
        } else {
            n = asprintf(&msg,
                    "{\"type\":\"client_update_result\",\"requestId\":\"%s\","
                    "\"clientUpdateResult\":{\"status\":\"%s\",\"currentVersion\":\"%s\","
                    "\"targetVersion\":\"%s\",\"message\":\"%s\"}}",
                    er, es, TAILREMOTE_VERSION, et, em);
        }
    }
    if (n >= 0 && msg) rd_send_text_json(ws, msg);
    free(msg); free(er); free(es); free(et); free(em); free(ef);
}

static const char *rd_linux_rs_suffix(const char *arch) {
    const char *ver = gnu_get_libc_version();
    int maj = 0, min = 0;
    if (!ver || sscanf(ver, "%d.%d", &maj, &min) != 2) return "-debian11";
    if (maj < 2 || (maj == 2 && min < 28)) return strcmp(arch, "amd64") == 0 ? "-centos7" : "-centos8";
    if (maj == 2 && min < 31) return "-centos8";
    if (maj == 2 && min < 36) return "-debian11";
    if (maj == 2 && min < 41) return "-debian12";
    return "";
}

static bool rd_extract_rust_tar_and_replace(const char *asset, const unsigned char *data, size_t len,
                                            char *installed_out, size_t installed_cap,
                                            char *err_out, size_t err_cap) {
    char tmpl[] = "/tmp/rdev-switch-XXXXXX";
    char *dir = mkdtemp(tmpl);
    if (!dir) {
        if (err_out && err_cap > 0) snprintf(err_out, err_cap, "mkdtemp failed");
        return false;
    }
    char archive_path[PATH_MAX];
    snprintf(archive_path, sizeof(archive_path), "%s/pkg.tar.gz", dir);
    int fd = open(archive_path, O_CREAT | O_WRONLY | O_TRUNC, 0600);
    if (fd < 0) return false;
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, data + off, len - off);
        if (w <= 0) { close(fd); unlink(archive_path); rmdir(dir); return false; }
        off += (size_t)w;
    }
    close(fd);
    pid_t pid = fork();
    if (pid == 0) {
        execlp("tar", "tar", "-xzf", archive_path, "-C", dir, (char *)NULL);
        _exit(127);
    }
    int status = 0;
    if (pid < 0 || waitpid(pid, &status, 0) < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        unlink(archive_path);
        if (err_out && err_cap > 0) snprintf(err_out, err_cap, "tar extraction failed");
        return false;
    }
    char pkg_name[128];
    snprintf(pkg_name, sizeof(pkg_name), "%s", asset);
    char *dot = strstr(pkg_name, ".tar.gz");
    if (dot) *dot = '\0';
    char bin_path[PATH_MAX];
    snprintf(bin_path, sizeof(bin_path), "%s/%s/rdev-client-rs", dir, pkg_name);
    chmod(bin_path, 0755);
    if (!rd_preflight_binary(bin_path, err_out, err_cap)) {
        unlink(bin_path);
        unlink(archive_path);
        return false;
    }
    FILE *fp = fopen(bin_path, "rb");
    if (!fp) return false;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return false; }
    long sz = ftell(fp);
    if (sz <= 0 || sz > 256L * 1024L * 1024L) { fclose(fp); return false; }
    rewind(fp);
    unsigned char *bin = (unsigned char *)malloc((size_t)sz);
    if (!bin) { fclose(fp); return false; }
    bool ok = fread(bin, 1, (size_t)sz, fp) == (size_t)sz;
    fclose(fp);
    if (ok) ok = rd_replace_self(bin, (size_t)sz, installed_out, installed_cap);
    free(bin);
    unlink(bin_path);
    unlink(archive_path);
    return ok;
}

static bool rd_preflight_raw_binary(const unsigned char *data, size_t len, char *err_out, size_t err_cap) {
    char tmpl[] = "/tmp/rdev-preflight-XXXXXX";
    int fd = mkstemp(tmpl);
    if (fd < 0) return true;
    size_t off = 0;
    bool ok = true;
    while (off < len) {
        ssize_t w = write(fd, data + off, len - off);
        if (w <= 0) { ok = false; break; }
        off += (size_t)w;
    }
    close(fd);
    if (ok && chmod(tmpl, 0755) == 0) {
        ok = rd_preflight_binary(tmpl, err_out, err_cap);
    }
    unlink(tmpl);
    return ok;
}

static void rd_handle_client_update(tr_rdev_t *rdev, rd_ws_t *ws, const char *json) {
    char request_id[160] = {0}, target[160] = {0}, raw_flavor[64] = {0}, server_url[1024] = {0};
    (void)rd_json_string(json, "requestId", request_id, sizeof(request_id));
    (void)rd_json_string(json, "updateTarget", target, sizeof(target));
    (void)rd_json_string(json, "updateFlavor", raw_flavor, sizeof(raw_flavor));
    (void)rd_json_string(json, "updateServerUrl", server_url, sizeof(server_url));
    char *base = rd_update_base_url(rdev, server_url);
    if (!base) { rd_send_update_result(ws, request_id, "error", target, "missing update server URL", raw_flavor); return; }
#if defined(__x86_64__)
    const char *arch = "amd64";
#elif defined(__aarch64__)
    const char *arch = "arm64";
#else
    const char *arch = "unknown";
#endif
    const char *flavor = "nx";
    if (!raw_flavor[0] || strcasecmp(raw_flavor, "nx") == 0 ||
        strcasecmp(raw_flavor, "native") == 0 || strcasecmp(raw_flavor, "tailremote") == 0) {
        flavor = "nx";
    } else if (strcasecmp(raw_flavor, "go") == 0 || strcasecmp(raw_flavor, "client") == 0) {
        flavor = "go";
    } else if (strcasecmp(raw_flavor, "rust") == 0 || strcasecmp(raw_flavor, "rs") == 0) {
        flavor = "rust";
    } else {
        rd_send_update_result(ws, request_id, "unsupported", target, "unsupported client flavor", raw_flavor);
        free(base);
        return;
    }
    bool flavor_switch = strcmp(flavor, "nx") != 0;
    bool is_archive = false;
    char candidates[3][128];
    int candidate_count = 0;
    if (strcmp(flavor, "go") == 0) {
        snprintf(candidates[candidate_count++], 128, "rdev-client-linux-%s", arch);
    } else if (strcmp(flavor, "rust") == 0) {
        is_archive = true;
        const char *primary = rd_linux_rs_suffix(arch);
        snprintf(candidates[candidate_count++], 128, "rdev-client-rs-linux-%s%s.tar.gz", arch, primary);
        if (strcmp(primary, "-debian12") != 0 && strcmp(primary, "-debian11") != 0 &&
            strcmp(primary, "-centos8") != 0 && strcmp(primary, "-centos7") != 0) {
            snprintf(candidates[candidate_count++], 128, "rdev-client-rs-linux-%s-debian12.tar.gz", arch);
        }
        snprintf(candidates[candidate_count++], 128, "rdev-client-rs-linux-%s-headless.tar.gz", arch);
    } else {
        snprintf(candidates[candidate_count++], 128, "rdev-native-linux-%s", arch);
    }

    char installed_exe[PATH_MAX] = {0};
    char tag[160] = {0};
    char last_err[256] = "update failed";
    char preflight_err[256] = {0};
    bool applied = false;
    const char *used_asset = candidates[0];

    for (int ci = 0; ci < candidate_count; ++ci) {
        const char *asset = candidates[ci];
        used_asset = asset;
        snprintf(tag, sizeof(tag), "%s", target);
        if (!tag[0] || strcmp(tag, "latest") == 0) {
            char url[2048];
            snprintf(url, sizeof(url), "%s/api/release/latest?asset=%s", base, asset);
            rd_http_buf_t body;
            long status = 0;
            if (!rd_http_get(url, &body, &status)) {
                snprintf(last_err, sizeof(last_err), "release lookup failed: HTTP %ld", status);
                continue;
            }
            if (!rd_json_string(body.data, "tag", tag, sizeof(tag))) {
                snprintf(last_err, sizeof(last_err), "release lookup returned empty tag");
                free(body.data);
                continue;
            }
            free(body.data);
        }
        if (!flavor_switch && !rd_version_newer(tag, TAILREMOTE_VERSION)) {
            rd_send_update_result(ws, request_id, "up_to_date", tag, "already on latest version", flavor);
            free(base);
            return;
        }
        char asset_url[2048], sig_url[2048];
        snprintf(asset_url, sizeof(asset_url), "%s/download-release-proxy?asset=%s&tag=%s", base, asset, tag);
        snprintf(sig_url, sizeof(sig_url), "%s/download-release-proxy?asset=%s.sig&tag=%s", base, asset, tag);
        rd_http_buf_t data, sig;
        long status = 0;
        if (!rd_http_get(asset_url, &data, &status) || data.len == 0) {
            snprintf(last_err, sizeof(last_err), "download %s failed: HTTP %ld", asset, status);
            continue;
        }
        if (!rd_http_get(sig_url, &sig, &status) || sig.len == 0) {
            snprintf(last_err, sizeof(last_err), "signature download failed");
            free(data.data);
            continue;
        }
        if (!rd_verify_update_signature((const unsigned char *)data.data, data.len, sig.data)) {
            rd_send_update_result(ws, request_id, "error", tag, "signature verification failed", flavor);
            free(data.data); free(sig.data); free(base); return;
        }
        char pf_msg[256] = {0};
        bool replaced = false;
        if (is_archive) {
            replaced = rd_extract_rust_tar_and_replace(asset, (const unsigned char *)data.data, data.len,
                                                       installed_exe, sizeof(installed_exe),
                                                       pf_msg, sizeof(pf_msg));
        } else {
            if (rd_preflight_raw_binary((const unsigned char *)data.data, data.len, pf_msg, sizeof(pf_msg))) {
                replaced = rd_replace_self((const unsigned char *)data.data, data.len,
                                           installed_exe, sizeof(installed_exe));
                if (!replaced) snprintf(pf_msg, sizeof(pf_msg), "failed to replace executable");
            }
        }
        free(data.data);
        free(sig.data);
        if (replaced) {
            applied = true;
            break;
        }
        if (pf_msg[0]) {
            snprintf(preflight_err, sizeof(preflight_err), "%s: %s", asset, pf_msg);
            snprintf(last_err, sizeof(last_err), "%s", preflight_err);
        } else {
            snprintf(last_err, sizeof(last_err), "failed to install %s", asset);
        }
    }

    if (!applied) {
        rd_send_update_result(ws, request_id, "error", tag,
                              preflight_err[0] ? preflight_err : last_err, flavor);
        free(base);
        return;
    }
    char ok_msg[256];
    if (flavor_switch) {
        if (strstr(used_asset, "-headless")) {
            snprintf(ok_msg, sizeof(ok_msg), "switched client to %s headless (%s), restarting", flavor, tag);
        } else {
            snprintf(ok_msg, sizeof(ok_msg), "switched client to %s (%s), restarting", flavor, tag);
        }
    } else {
        snprintf(ok_msg, sizeof(ok_msg), "update applied, restarting client");
    }
    rd_send_update_result(ws, request_id, "updating", tag, ok_msg, flavor);
    free(base);
    usleep(500000);
    rd_restart_self(rdev, installed_exe, flavor_switch);
}

static void rd_handle_control_text(tr_rdev_t *rdev, rd_ws_t *ws, const char *json, bool from_io) {
    char type[64] = {0};
    if (!rd_json_string(json, "type", type, sizeof(type)) || !type[0]) return;
    if (strcmp(type, "new_session") == 0) {
        rd_terminal_start(rdev, ws, json);
    } else if (strcmp(type, "resize") == 0) {
        char id[160] = {0};
        int64_t rows = 0, cols = 0;
        if (rd_json_string(json, "sessionId", id, sizeof(id)) &&
            rd_json_int64(json, "rows", &rows) && rd_json_int64(json, "cols", &cols)) {
            rd_terminal_resize(rdev, id, (int)rows, (int)cols);
        }
    } else if (strcmp(type, "close") == 0) {
        char id[160] = {0};
        if (rd_json_string(json, "sessionId", id, sizeof(id))) rd_terminal_close(rdev, id);
    } else if (strcmp(type, "stdin_close") == 0) {
        char id[160] = {0};
        if (rd_json_string(json, "sessionId", id, sizeof(id))) rd_terminal_stdin_close(rdev, id);
    } else if (strcmp(type, "file_list") == 0) {
        rd_file_list(ws, json);
    } else if (strcmp(type, "file_create") == 0 || strcmp(type, "file_delete") == 0 ||
               strcmp(type, "file_mkdir") == 0 || strcmp(type, "file_rename") == 0 ||
               strcmp(type, "file_rename_directory") == 0) {
        rd_file_mutation(ws, json, type);
    } else if (strcmp(type, "file_upload_start") == 0) {
        rd_file_upload_start(rdev, ws, json);
    } else if (strcmp(type, "file_upload_end") == 0) {
        rd_file_upload_end(rdev, ws, json);
    } else if (strcmp(type, "file_download_start") == 0) {
        if (from_io) rd_file_download_sync(rdev, ws, json);
        else rd_file_download(rdev, ws, json);
    } else if (strcmp(type, "file_transfer_cancel") == 0) {
        char task_id[160] = {0};
        if (rd_json_string(json, "taskId", task_id, sizeof(task_id))) {
            rd_file_upload_cancel(rdev, task_id);
        }
    } else if (strcmp(type, "metrics_subscribe") == 0) {
        rd_telemetry_subscribe(rdev, json);
    } else if (strcmp(type, "host_inspect") == 0) {
        rd_telemetry_inspect(rdev, ws, json);
    } else if (strcmp(type, "tcp_connect") == 0) {
        rd_handle_tcp_connect(rdev, ws, json);
    } else if (strcmp(type, "tcp_listen") == 0) {
        rd_handle_tcp_listen(rdev, ws, json);
    } else if (strcmp(type, "tcp_open") == 0) {
        rd_handle_tcp_open(rdev, ws, json);
    } else if (strcmp(type, "tcp_close") == 0) {
        rd_handle_tcp_close(rdev, json);
    } else if (strcmp(type, "client_update") == 0) {
        rd_handle_client_update(rdev, ws, json);
    }
}

static void rd_handle_control_binary(tr_rdev_t *rdev, rd_ws_t *ws,
                                     const unsigned char *raw, size_t len) {
    if (len < 2) return;
    uint8_t type = raw[0];
    size_t idlen = raw[1];
    if (len < 2 + idlen) return;
    char id[160];
    if (idlen >= sizeof(id)) return;
    memcpy(id, raw + 2, idlen);
    id[idlen] = '\0';
    const unsigned char *payload = raw + 2 + idlen;
    size_t payload_len = len - 2 - idlen;
    if (type == 0x01) {
        rd_terminal_input(rdev, id, payload, payload_len);
    } else if (type == 0x20) {
        if (payload_len < 8) return;
        uint64_t off = 0;
        for (int i = 0; i < 8; ++i) off = (off << 8) | payload[i];
        rd_file_upload_chunk(rdev, ws, id, (int64_t)off, payload + 8, payload_len - 8);
    } else if (type == 0x24) {
        rd_file_upload_cancel(rdev, id);
    } else if (type == 0x03) {
        rd_handle_tcp_data(rdev, id, payload, payload_len);
    }
}





typedef struct {
    tr_rdev_t *rdev;
    rd_ws_t *ws;
} rd_io_context_t;

static void rd_receive_io(void *ctx, const void *data, size_t size, int binary) {
    rd_io_context_t *io = ctx;
    if (binary) rd_handle_control_binary(io->rdev, io->ws, data, size);
    else rd_handle_control_text(io->rdev, io->ws, data, true);
}

static void rd_default_client_id(char *out, size_t cap) {
    char host[128] = {0};
    if (gethostname(host, sizeof(host) - 1) != 0) host[0] = '\0';
    size_t w = 0;
    const char *prefix = "tailremote-";
    for (const char *p = prefix; *p && w + 1 < cap; ++p) out[w++] = *p;
    for (const unsigned char *p = (const unsigned char *)host; *p && w + 1 < cap; ++p) {
        char c = (char)*p;
        bool safe = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        if (safe) out[w++] = c;
    }
    if (w == strlen(prefix)) {
        const char *fallback = "linux";
        for (const char *p = fallback; *p && w + 1 < cap; ++p) out[w++] = *p;
    }
    out[w] = '\0';
}

static char *rd_register_json(const tr_rdev_t *rdev) {
    const char *display_server = "wayland";
#ifdef TAILREMOTE_HAS_X11
    if (tr_x11_active()) display_server = "x11";
#endif
    char *cid = rd_json_escape(rdev->client_id);
    char *name = rd_json_escape(rdev->display_name);
    char *pwd = rd_json_escape(rdev->password ? rdev->password : "");
    if (!cid || !name || !pwd) {
        free(cid);
        free(name);
        free(pwd);
        return NULL;
    }
    char *json = NULL;
    int n = asprintf(&json,
                     "{\"type\":\"register\",\"clientId\":\"%s\",\"displayName\":\"%s\","
                     "\"instanceId\":\"%s\",\"deviceIdentity\":\"%s\",\"reconnectProof\":\"%s\","
                     "\"clientVersion\":\"nx/%s\",\"clientOS\":\"linux\",\"password\":\"%s\","
                     "\"nativeDesktop\":{\"supported\":true,\"backend\":\"nx\","
                     "\"version\":\"%s\",\"platform\":\"linux\",\"displayServer\":\"%s\"},"
                     "\"fileOperations\":[\"create\",\"mkdir\",\"delete\",\"rename\",\"rename_directory\"],"
                     "\"nativeIO\":true,\"nativeTelemetry\":true,\"canSelfUpdate\":true,\"canSwitchFlavor\":true}",
                     cid, name, rdev->instance_id, rdev->identity, rdev->proof,
                     TAILREMOTE_VERSION, pwd, TAILREMOTE_VERSION, display_server);
    if (n < 0) json = NULL;
    free(cid);
    free(name);
    free(pwd);
    return json;
}

static void *rd_control_thread(void *arg) {
    tr_rdev_t *rdev = (tr_rdev_t *)arg;
    int min_backoff = rdev->reconnect_min_ms > 0 ? rdev->reconnect_min_ms : 1000;
    int max_backoff = rdev->reconnect_max_ms >= min_backoff ? rdev->reconnect_max_ms : 30000;
    int backoff = min_backoff;
    while (!atomic_load(&rdev->stop)) {
        int64_t started = rd_now_ms();
        char *url = rd_ws_url(rdev->server, "/ws", NULL);
        rd_ws_t *ws = url ? rd_ws_connect(url) : NULL;
        if (!ws && getenv("RDEV_NX_DEBUG")) {
            fprintf(stderr, "rdev-client-nx: control connect failed: %s\n", url ? url : "(no url)");
        }
        free(url);
        if (!ws) {
            rd_sleep_interrupt(&rdev->stop, backoff);
            backoff = backoff < max_backoff ? backoff * 2 : max_backoff;
            continue;
        }
        char *reg = rd_register_json(rdev);
        if (!reg || !rd_ws_write(ws, reg, strlen(reg), RD_WS_TEXT)) {
            free(reg);
            rd_ws_close(ws);
            rd_sleep_interrupt(&rdev->stop, backoff);
            backoff = backoff < max_backoff ? backoff * 2 : max_backoff;
            continue;
        }
        free(reg);

        char client_id[128];
        snprintf(client_id, sizeof(client_id), "%s", rdev->client_id);
        char fingerprint[65] = {0};
        bool native_io = false, native_telemetry = false;
        bool registered = false;
        int64_t deadline = rd_now_ms() + 10000;
        while (!registered && !atomic_load(&rdev->stop) && rd_now_ms() < deadline) {
            unsigned char *msg = NULL;
            size_t len = 0;
            int rc = rd_ws_read(ws, 1000, &msg, &len);
            if (rc < 0) break;
            if (rc == 0) continue;
            char type[64] = {0};
            if (rd_json_string((const char *)msg, "type", type, sizeof(type)) &&
                strcmp(type, "register") == 0) {
                char assigned[128];
                if (rd_json_string((const char *)msg, "clientId", assigned, sizeof(assigned))) {
                    snprintf(client_id, sizeof(client_id), "%s", assigned);
                }
                rd_json_string((const char *)msg, "nativeQuicFingerprint", fingerprint, sizeof(fingerprint));
                rd_json_bool((const char *)msg, "nativeIO", &native_io);
                rd_json_bool((const char *)msg, "nativeTelemetry", &native_telemetry);
                registered = true;
            }
            free(msg);
        }
        if (!registered) {
            rd_ws_close(ws);
            if (!atomic_load(&rdev->stop)) {
                rd_sleep_interrupt(&rdev->stop, backoff);
                backoff = backoff < max_backoff ? backoff * 2 : max_backoff;
            }
            continue;
        }

        rdev->telemetry.interval_ms = 15000;
        rdev->telemetry.detail = false;
        rdev->telemetry.next_ms = rd_now_ms() + 1200;
        rd_send_telemetry(ws, nx_telemetry_profile(rdev->telemetry.shared_collector));
        rd_io_context_t io_ctx = {rdev, ws};
        if (native_io) {
            atomic_store(&ws->io, nx_io_start(rdev->server, fingerprint, client_id,
                                            rdev->identity, rdev->proof, native_telemetry, &io_ctx, rd_receive_io));
        }

        _Atomic bool *tunnel_stop = (_Atomic bool *)calloc(1, sizeof(*tunnel_stop));
        rd_tunnel_args_t *targs = (rd_tunnel_args_t *)calloc(1, sizeof(*targs));
        pthread_t tunnel_thread;
        bool tunnel_started = false;
        if (tunnel_stop && targs) {
            targs->server = strdup(rdev->server);
            snprintf(targs->client_id, sizeof(targs->client_id), "%s", client_id);
            snprintf(targs->identity, sizeof(targs->identity), "%s", rdev->identity);
            snprintf(targs->proof, sizeof(targs->proof), "%s", rdev->proof);
            snprintf(targs->fingerprint, sizeof(targs->fingerprint), "%s", fingerprint);
            snprintf(targs->local_key, sizeof(targs->local_key), "%s", rdev->local_key);
            targs->local_port = rdev->local_port;
            targs->reconnect_min_ms = min_backoff;
            targs->reconnect_max_ms = max_backoff;
            targs->stop = tunnel_stop;
            if (targs->server && pthread_create(&tunnel_thread, NULL, rd_tunnel_thread, targs) == 0) {
                tunnel_started = true;
            } else {
                free(targs->server);
                free(targs);
                targs = NULL;
            }
        }
        if (!tunnel_started) {
            free(tunnel_stop);
            free(targs);
        }

        int64_t last_ping = rd_now_ms();
        while (!atomic_load(&rdev->stop)) {
            int64_t now = rd_now_ms();
            pthread_mutex_lock(&rdev->state_mu);
            bool due = now >= rdev->telemetry.next_ms;
            int interval = rdev->telemetry.interval_ms;
            bool detail = rdev->telemetry.detail;
            if (due) rdev->telemetry.next_ms = now + interval;
            pthread_mutex_unlock(&rdev->state_mu);
            if (due)
                rd_send_telemetry(ws, nx_telemetry_collect(rdev->telemetry.shared_collector, interval, detail));
            if (now - last_ping >= 20000) {
                if (!rd_ws_write(ws, "rdev", 4, RD_WS_PING)) break;
                last_ping = now;
            }
            unsigned char *msg = NULL;
            size_t len = 0;
            int rc = rd_ws_read(ws, 500, &msg, &len);
            if (rc < 0) break;
            if (rc == 1) {
                if (len > 0 && msg[0] == '{') {
                    if (getenv("RDEV_NX_DEBUG")) fprintf(stderr, "rdev-client-nx rx: %s\n", (const char *)msg);
                    rd_handle_control_text(rdev, ws, (const char *)msg, false);
                } else {
                    rd_handle_control_binary(rdev, ws, msg, len);
                }
                free(msg);
            }
        }
        if (tunnel_started) {
            atomic_store(tunnel_stop, true);
            pthread_join(tunnel_thread, NULL);
        }
        free(tunnel_stop);
        nx_io_stop(atomic_load(&ws->io));
        rd_runtime_shutdown(rdev);
        rd_ws_close(ws);
        if (atomic_load(&rdev->stop)) break;
        if (rd_now_ms() - started >= 30000) backoff = min_backoff;
        rd_sleep_interrupt(&rdev->stop, backoff);
        backoff = backoff < max_backoff ? backoff * 2 : max_backoff;
    }
    return NULL;
}

tr_rdev_t *tr_rdev_start(const tr_rdev_config_t *cfg, uint16_t local_port, const char *local_key) {
    if (!cfg || !cfg->server || !cfg->server[0]) return NULL;
    tr_rdev_t *rdev = (tr_rdev_t *)calloc(1, sizeof(*rdev));
    if (!rdev) return NULL;
    rdev->server = strdup(cfg->server);
    rdev->password = cfg->password ? strdup(cfg->password) : NULL;
    rdev->display_name = cfg->display_name && cfg->display_name[0] ? strdup(cfg->display_name) : NULL;
    if (!rdev->server) {
        free(rdev);
        return NULL;
    }
    char legacy[80];
    rd_default_client_id(legacy, sizeof(legacy));
    rdev->client_id = nx_identity(rdev->server, cfg->client_id, legacy, rdev->identity, rdev->proof);
    if (!rdev->client_id) {
        free(rdev->server);
        free(rdev->client_id);
        free(rdev->password);
        free(rdev->display_name);
        free(rdev);
        return NULL;
    }
    if (!rdev->display_name) {
        char host[128] = {0};
        if (gethostname(host, sizeof(host) - 1) != 0) host[0] = '\0';
        rdev->display_name = strdup(host[0] ? host : rdev->client_id);
    }
    if (!rdev->display_name || !rd_random_hex(16, rdev->instance_id)) {
        free(rdev->server);
        free(rdev->client_id);
        free(rdev->password);
        free(rdev->display_name);
        free(rdev);
        return NULL;
    }
    rdev->local_port = local_port;
    rdev->telemetry.interval_ms = 15000;
    rdev->telemetry.shared_collector = nx_telemetry_start();
    rdev->reconnect_min_ms = cfg->reconnect_min_ms > 0 ? cfg->reconnect_min_ms : 1000;
    int reconnect_max = cfg->reconnect_max_ms > 0 ? cfg->reconnect_max_ms : 30000;
    if (reconnect_max < rdev->reconnect_min_ms) reconnect_max = rdev->reconnect_min_ms;
    rdev->reconnect_max_ms = reconnect_max;
    if (local_key) snprintf(rdev->local_key, sizeof(rdev->local_key), "%s", local_key);
    atomic_init(&rdev->stop, false);
    pthread_mutex_init(&rdev->state_mu, NULL);
    pthread_cond_init(&rdev->state_cv, NULL);
    if (pthread_create(&rdev->thread, NULL, rd_control_thread, rdev) != 0) {
        nx_telemetry_stop(rdev->telemetry.shared_collector);
        pthread_cond_destroy(&rdev->state_cv);
        pthread_mutex_destroy(&rdev->state_mu);
        free(rdev->server);
        free(rdev->client_id);
        free(rdev->password);
        free(rdev->display_name);
        free(rdev);
        return NULL;
    }
    return rdev;
}

void tr_rdev_stop(tr_rdev_t *rdev) {
    if (!rdev) return;
    atomic_store(&rdev->stop, true);
    pthread_join(rdev->thread, NULL);
    nx_telemetry_stop(rdev->telemetry.shared_collector);
    pthread_cond_destroy(&rdev->state_cv);
    pthread_mutex_destroy(&rdev->state_mu);
    free(rdev->server);
    free(rdev->client_id);
    free(rdev->password);
    free(rdev->display_name);
    free(rdev);
}
