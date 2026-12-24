#include "tailhttp_internal.h"
#include "tr_json.h"
#include "transfer_pacer.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#ifdef __linux__
#include <sys/sendfile.h>
#endif
#include <time.h>
#include <unistd.h>

typedef struct {
    pthread_mutex_t mu;
    _Atomic uint64_t cap_bps;
    int active_sessions;
    tr_pacer_clock_t clock;
} tailhttp_pacer_t;

static tailhttp_pacer_t g_pacer = {
    .mu = PTHREAD_MUTEX_INITIALIZER,
};

static uint64_t pacer_monotonic_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

uint64_t tailhttp_pacer_current_cap_bps(void) {
    return atomic_load_explicit(&g_pacer.cap_bps, memory_order_acquire);
}

void tailhttp_pacer_session_started(void) {
    pthread_mutex_lock(&g_pacer.mu);
    g_pacer.active_sessions++;
    pthread_mutex_unlock(&g_pacer.mu);
}

void tailhttp_pacer_session_ended(void) {
    pthread_mutex_lock(&g_pacer.mu);
    if (g_pacer.active_sessions > 0) {
        g_pacer.active_sessions--;
    }
    if (g_pacer.active_sessions == 0) {
        atomic_store_explicit(&g_pacer.cap_bps, 0, memory_order_release);
        g_pacer.clock = (tr_pacer_clock_t){0};
    }
    pthread_mutex_unlock(&g_pacer.mu);
}

void tailhttp_pacer_note_congestion(void) {
    uint64_t now = pacer_monotonic_ns();
    pthread_mutex_lock(&g_pacer.mu);
    if (g_pacer.active_sessions <= 0) {
        pthread_mutex_unlock(&g_pacer.mu);
        return;
    }
    const uint64_t cap = atomic_load_explicit(&g_pacer.cap_bps, memory_order_relaxed);
    const uint64_t next = tr_pacer_congest(&g_pacer.clock, cap, now);
    if (next != cap) atomic_store_explicit(&g_pacer.cap_bps, next, memory_order_release);
    pthread_mutex_unlock(&g_pacer.mu);
}

static uint64_t pacer_reserve_deadline_ns(size_t bytes) {
    if (bytes == 0 || atomic_load_explicit(&g_pacer.cap_bps, memory_order_acquire) == 0) {
        return 0;
    }
    uint64_t now = pacer_monotonic_ns();
    pthread_mutex_lock(&g_pacer.mu);
    const uint64_t cap = atomic_load_explicit(&g_pacer.cap_bps, memory_order_relaxed);
    uint64_t next = cap;
    const uint64_t deadline = tr_pacer_reserve(&g_pacer.clock, &next, now, bytes);
    if (next != cap) atomic_store_explicit(&g_pacer.cap_bps, next, memory_order_release);
    pthread_mutex_unlock(&g_pacer.mu);
    return deadline;
}

void tailhttp_pacer_pace(tailhttp_conn_t *conn, size_t bytes, bool check_rdhup) {
    uint64_t target = pacer_reserve_deadline_ns(bytes);
    if (target == 0) return;
    tailhttp_server_t *srv = conn ? conn->srv : NULL;
    int fd = conn ? conn->fd : -1;
    uint64_t slice_ns = (srv || fd >= 0) ? TR_PACER_ABORT_SLICE_NS : TR_PACER_MAX_WAIT_NS;
    for (;;) {
        if (srv && !atomic_load_explicit(&srv->running, memory_order_relaxed)) {
            return;
        }
        uint64_t now = pacer_monotonic_ns();
        if (now >= target || atomic_load_explicit(&g_pacer.cap_bps, memory_order_acquire) == 0) {
            return;
        }
        uint64_t rem = target - now;
        uint64_t wait_ns = rem < slice_ns ? rem : slice_ns;
        if (wait_ns < TR_PACER_MIN_WAIT_NS) {
            return;
        }
        if (fd >= 0) {
            int timeout_ms = (int)(wait_ns / 1000000ULL);
            if (timeout_ms < 1) timeout_ms = 1;
            struct pollfd pfd;
            pfd.fd = fd;
            pfd.events = 0;
#ifdef POLLRDHUP
            if (check_rdhup) pfd.events = POLLRDHUP;
#else
            (void)check_rdhup;
#endif
            pfd.revents = 0;
            int prc = poll(&pfd, 1, timeout_ms);
            if (prc > 0) {
                short disc_mask = POLLHUP | POLLERR | POLLNVAL;
#ifdef POLLRDHUP
                if (check_rdhup) disc_mask |= POLLRDHUP;
#endif
                if (pfd.revents & disc_mask) {
                    return;
                }
            }
        } else {
            struct timespec ts;
            ts.tv_sec = (time_t)(wait_ns / 1000000000ULL);
            ts.tv_nsec = (long)(wait_ns % 1000000000ULL);
            nanosleep(&ts, NULL);
        }
    }
}

static const char *status_text(int status) {
    switch (status) {
    case 100: return "Continue";
    case 103: return "Early Hints";
    case 200: return "OK";
    case 201: return "Created";
    case 204: return "No Content";
    case 302: return "Found";
    case 304: return "Not Modified";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 409: return "Conflict";
    case 411: return "Length Required";
    case 412: return "Precondition Failed";
    case 413: return "Payload Too Large";
    case 422: return "Unprocessable Entity";
    case 429: return "Too Many Requests";
    case 431: return "Request Header Fields Too Large";
    case 500: return "Internal Server Error";
    case 503: return "Service Unavailable";
    default:  return "OK";
    }
}

static ssize_t send_all(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    size_t left = len;
    int flags = 0;
#ifdef MSG_NOSIGNAL
    flags = MSG_NOSIGNAL;
#endif
    while (left > 0) {
        ssize_t n = send(fd, p, left, flags);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        p += (size_t)n;
        left -= (size_t)n;
    }
    return (ssize_t)len;
}

const char *tailhttp_mime_for_path(const char *path) {
    if (!path) return "application/octet-stream";
    const char *dot = strrchr(path, '.');
    if (!dot) return "application/octet-stream";
    if (strcasecmp(dot, ".html") == 0 || strcasecmp(dot, ".htm") == 0) return "text/html; charset=utf-8";
    if (strcasecmp(dot, ".js") == 0 || strcasecmp(dot, ".mjs") == 0) return "application/javascript; charset=utf-8";
    if (strcasecmp(dot, ".css") == 0) return "text/css; charset=utf-8";
    if (strcasecmp(dot, ".svg") == 0) return "image/svg+xml";
    if (strcasecmp(dot, ".png") == 0) return "image/png";
    if (strcasecmp(dot, ".ico") == 0) return "image/x-icon";
    if (strcasecmp(dot, ".json") == 0) return "application/json; charset=utf-8";
    if (strcasecmp(dot, ".webmanifest") == 0) return "application/manifest+json; charset=utf-8";
    if (strcasecmp(dot, ".woff2") == 0) return "font/woff2";
    return "application/octet-stream";
}

static bool conn_can_keep_alive(tailhttp_conn_t *conn, int status) {
    if (!conn || !conn->keep_alive || !conn->body_complete || status >= 400) {
        return false;
    }
    if (conn->srv && !atomic_load_explicit(&conn->srv->running, memory_order_relaxed)) {
        return false;
    }
    return true;
}

int tailhttp_send_bytes(tailhttp_conn_t *conn, int status, const char *content_type,
                       const void *data, size_t len, const char *extra_headers) {
    if (!conn || conn->response_sent || conn->send_failed) return -1;
    if (status >= 100 && status < 200) {
        char hdr[4096];
        int n = snprintf(
            hdr, sizeof(hdr),
            "HTTP/1.1 %d %s\r\n"
            "%s"
            "\r\n",
            status, status_text(status),
            extra_headers ? extra_headers : "");
        if (n <= 0 || (size_t)n >= sizeof(hdr) || send_all(conn->fd, hdr, (size_t)n) < 0) {
            conn->send_failed = true;
            conn->keep_alive = false;
            return -1;
        }
        return 0;
    }
    bool keep = conn_can_keep_alive(conn, status);
    if (!keep) conn->keep_alive = false;
    conn->response_sent = true;
    bool no_body_status = (status == 204 || status == 304);
    bool omit_cl = (status == 204);
    bool suppress_body = conn->is_head || no_body_status;
    char cl_hdr[64] = "";
    if (!omit_cl) {
        snprintf(cl_hdr, sizeof(cl_hdr), "Content-Length: %zu\r\n", len);
    }
    char hdr[4096];
    int n = snprintf(
        hdr, sizeof(hdr),
        "HTTP/1.1 %d %s\r\n"
        "Content-Type: %s\r\n"
        "%s"
        "X-Content-Type-Options: nosniff\r\n"
        "Connection: %s\r\n"
        "%s"
        "\r\n",
        status, status_text(status),
        content_type ? content_type : "application/octet-stream",
        cl_hdr,
        keep ? "keep-alive" : "close",
        extra_headers ? extra_headers : "");
    if (n <= 0 || (size_t)n >= sizeof(hdr)) {
        conn->send_failed = true;
        conn->keep_alive = false;
        return -1;
    }
    if (!suppress_body && data && len > 0 && (size_t)n + len <= sizeof(hdr)) {
        memcpy(hdr + n, data, len);
        if (send_all(conn->fd, hdr, (size_t)n + len) < 0) {
            conn->send_failed = true;
            conn->keep_alive = false;
            return -1;
        }
        return 0;
    }
    if (send_all(conn->fd, hdr, (size_t)n) < 0) {
        conn->send_failed = true;
        conn->keep_alive = false;
        return -1;
    }
    if (!suppress_body && data && len > 0) {
        if (send_all(conn->fd, data, len) < 0) {
            conn->send_failed = true;
            conn->keep_alive = false;
            return -1;
        }
    }
    return 0;
}

int tailhttp_send_json(tailhttp_conn_t *conn, int status, const char *json, size_t len,
                      const char *extra_headers) {
    if (!conn || conn->response_sent || conn->send_failed) return -1;
    char combined[2048];
    snprintf(combined, sizeof(combined),
             "Cache-Control: no-store\r\n%s",
             extra_headers ? extra_headers : "");
    return tailhttp_send_bytes(conn, status, "application/json; charset=utf-8",
                              json ? json : "{}", json ? len : 2, combined);
}

int tailhttp_send_error(tailhttp_conn_t *conn, int status, const char *message,
                       const char *code, bool auth_required) {
    if (!conn || conn->response_sent || conn->send_failed) return -1;
    tr_jb_t jb;
    tr_jb_init(&jb, 192);
    tr_jb_obj_begin(&jb);
    tr_jb_kv_str(&jb, "error", message ? message : "Error");
    if (code && code[0]) tr_jb_kv_str(&jb, "code", code);
    if (auth_required) tr_jb_kv_bool(&jb, "authRequired", true);
    tr_jb_obj_end(&jb);
    size_t len = 0;
    char *json = tr_jb_take(&jb, &len);
    int rc = tailhttp_send_json(conn, status, json ? json : "{\"error\":\"Error\"}",
                               json ? len : 17, NULL);
    free(json);
    return rc;
}

static int send_file_fallback(tailhttp_conn_t *conn, int fd, off_t offset,
                              uint64_t remaining, bool pace_transfer) {
    uint8_t buf[65536];
    while (remaining > 0) {
        if (conn->srv && !atomic_load_explicit(&conn->srv->running, memory_order_relaxed)) {
            conn->send_failed = true;
            conn->keep_alive = false;
            return -1;
        }
        size_t want = remaining > sizeof(buf) ? sizeof(buf) : (size_t)remaining;
        ssize_t r = pread(fd, buf, want, offset);
        if (r < 0) {
            if (errno == EINTR) continue;
            conn->send_failed = true;
            conn->keep_alive = false;
            return -1;
        }
        if (r == 0) {
            conn->send_failed = true;
            conn->keep_alive = false;
            return -1;
        }
        if (pace_transfer) {
            tailhttp_pacer_pace(conn, (size_t)r, false);
            if (conn->srv && !atomic_load_explicit(&conn->srv->running, memory_order_relaxed)) {
                conn->send_failed = true;
                conn->keep_alive = false;
                return -1;
            }
        }
        if (send_all(conn->fd, buf, (size_t)r) < 0) {
            conn->send_failed = true;
            conn->keep_alive = false;
            return -1;
        }
        offset += r;
        remaining -= (uint64_t)r;
    }
    return 0;
}

int tailhttp_send_file(tailhttp_conn_t *conn, const char *filepath, const char *content_type,
                      const char *extra_headers) {
    if (!conn || !filepath || conn->response_sent || conn->send_failed) return -1;
    int fd = open(filepath, O_RDONLY);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0) {
        close(fd);
        return -1;
    }

    bool keep = conn_can_keep_alive(conn, 200);
    if (!keep) conn->keep_alive = false;
    conn->response_sent = true;
    char hdr[4096];
    int n = snprintf(
        hdr, sizeof(hdr),
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %llu\r\n"
        "X-Content-Type-Options: nosniff\r\n"
        "Connection: %s\r\n"
        "%s"
        "\r\n",
        content_type ? content_type : "application/octet-stream",
        (unsigned long long)st.st_size,
        keep ? "keep-alive" : "close",
        extra_headers ? extra_headers : "");
    if (n <= 0 || (size_t)n >= sizeof(hdr) || send_all(conn->fd, hdr, (size_t)n) < 0) {
        conn->send_failed = true;
        conn->keep_alive = false;
        close(fd);
        return -1;
    }
    if (conn->is_head) {
        close(fd);
        return 0;
    }

    uint64_t remaining = (uint64_t)st.st_size;
    off_t offset = 0;
    bool pace_transfer = (st.st_size >= (256 * 1024));

#ifdef __linux__
    while (remaining > 0) {
        if (conn->srv && !atomic_load_explicit(&conn->srv->running, memory_order_relaxed)) {
            conn->send_failed = true;
            conn->keep_alive = false;
            close(fd);
            return -1;
        }
        uint64_t cap_bps = pace_transfer ? tailhttp_pacer_current_cap_bps() : 0;
        size_t max_slice = (cap_bps > 0) ? (128u * 1024u) : (4u * 1024u * 1024u);
        size_t slice = remaining > max_slice ? max_slice : (size_t)remaining;
        ssize_t sent = sendfile(conn->fd, fd, &offset, slice);
        if (sent < 0) {
            if (errno == EINTR) continue;
            if (errno == EINVAL || errno == ENOSYS) {
                int rc = send_file_fallback(conn, fd, offset, remaining, pace_transfer);
                close(fd);
                return rc;
            }
            conn->send_failed = true;
            conn->keep_alive = false;
            close(fd);
            return -1;
        }
        if (sent == 0) {
            conn->send_failed = true;
            conn->keep_alive = false;
            close(fd);
            return -1;
        }
        remaining -= (uint64_t)sent;
        if (pace_transfer) {
            tailhttp_pacer_pace(conn, (size_t)sent, false);
            if (remaining > 0 && conn->srv &&
                !atomic_load_explicit(&conn->srv->running, memory_order_relaxed)) {
                conn->send_failed = true;
                conn->keep_alive = false;
                close(fd);
                return -1;
            }
        }
    }
    close(fd);
    return 0;
#else
    int rc = send_file_fallback(conn, fd, offset, remaining, pace_transfer);
    close(fd);
    return rc;
#endif
}

int tailhttp_serve_static(tailhttp_conn_t *conn, const char *web_dir, const char *req_path) {
    if (!conn || !web_dir || !req_path || conn->response_sent || conn->send_failed) return -1;
    if (strstr(req_path, "..") != NULL || strchr(req_path, '\\') != NULL) {
        return tailhttp_send_error(conn, 403, "Forbidden", NULL, false);
    }
    const char *rel = req_path;
    while (*rel == '/') rel++;
    if (*rel == '\0') rel = "index.html";

    char root_real[PATH_MAX];
    if (!realpath(web_dir, root_real)) {
        return tailhttp_send_error(conn, 404, "Not found", NULL, false);
    }
    char full[PATH_MAX];
    int n = snprintf(full, sizeof(full), "%s/%s", root_real, rel);
    if (n <= 0 || (size_t)n >= sizeof(full)) {
        return tailhttp_send_error(conn, 404, "Not found", NULL, false);
    }
    char resolved[PATH_MAX];
    if (!realpath(full, resolved)) {
        return tailhttp_send_error(conn, 404, "Not found", NULL, false);
    }
    size_t root_len = strlen(root_real);
    if (strncmp(resolved, root_real, root_len) != 0 ||
        (resolved[root_len] != '/' && resolved[root_len] != '\0')) {
        return tailhttp_send_error(conn, 403, "Forbidden", NULL, false);
    }

    const char *mime = tailhttp_mime_for_path(resolved);
    const char *extra = "Cache-Control: no-cache\r\n";
    if (tailhttp_send_file(conn, resolved, mime, extra) != 0) {
        if (!conn->response_sent) {
            return tailhttp_send_error(conn, 404, "Not found", NULL, false);
        }
        return -1;
    }
    return 0;
}
