#include "tailhttp_request_internal.h"

static int64_t monotonic_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
}

ssize_t tailhttp_recv_interruptible(tailhttp_conn_t *conn, void *buf, size_t len, int timeout_ms) {
    if (conn->srv && !atomic_load_explicit(&conn->srv->running, memory_order_relaxed)) {
        return -1;
    }
    for (;;) {
        ssize_t n = recv(conn->fd, buf, len, MSG_DONTWAIT);
        if (n >= 0) return n;
        if (errno == EINTR) continue;
        if (errno != EAGAIN && errno != EWOULDBLOCK) return -1;
        break;
    }

    int64_t deadline_ms = monotonic_ms() + timeout_ms;
    for (;;) {
        if (conn->srv && !atomic_load_explicit(&conn->srv->running, memory_order_relaxed)) {
            return -1;
        }
        int64_t rem_ms = deadline_ms - monotonic_ms();
        if (rem_ms <= 0) return -1;
        int slice = rem_ms > TAILHTTP_POLL_SLICE_MS ? TAILHTTP_POLL_SLICE_MS : (int)rem_ms;
        struct pollfd pfd;
        pfd.fd = conn->fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        int rc = poll(&pfd, 1, slice);
        if (rc < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (rc == 0) continue;
        if (pfd.revents & (POLLERR | POLLNVAL)) return -1;
        if (pfd.revents & (POLLIN | POLLHUP)) {
            for (;;) {
                ssize_t n = recv(conn->fd, buf, len, MSG_DONTWAIT);
                if (n >= 0) return n;
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                return -1;
            }
        }
    }
}

static ssize_t recv_more(tailhttp_conn_t *conn, uint8_t *dst, size_t max_len) {
    if (conn->rx_pos < conn->rx_len) {
        size_t avail = conn->rx_len - conn->rx_pos;
        size_t take = avail < max_len ? avail : max_len;
        memcpy(dst, conn->rx_buf + conn->rx_pos, take);
        conn->rx_pos += take;
        return (ssize_t)take;
    }
    return tailhttp_recv_interruptible(conn, dst, max_len, TAILHTTP_RECV_TIMEOUT_MS);
}

typedef enum {
    LINE_OK = 0,
    LINE_EOF = 1,
    LINE_TOO_LONG = 2,
    LINE_INVALID = 3,
} line_status_t;

static line_status_t conn_fill_line(tailhttp_conn_t *conn, char *line, size_t cap) {
    size_t out = 0;
    for (;;) {
        while (conn->rx_pos < conn->rx_len) {
            uint8_t b = conn->rx_buf[conn->rx_pos++];
            if (b == '\0') return LINE_INVALID;
            if (b == '\n') {
                if (out > 0 && line[out - 1] == '\r') out--;
                line[out] = '\0';
                return LINE_OK;
            }
            if (out + 1 >= cap) return LINE_TOO_LONG;
            line[out++] = (char)b;
        }
        conn->rx_pos = 0;
        conn->rx_len = 0;
        ssize_t n = tailhttp_recv_interruptible(conn, conn->rx_buf, conn->rx_cap, TAILHTTP_RECV_TIMEOUT_MS);
        if (n <= 0) {
            return LINE_EOF;
        }
        conn->rx_len = (size_t)n;
    }
}

static bool is_tchar(unsigned char c) {
    if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) {
        return true;
    }
    switch (c) {
    case '!': case '#': case '$': case '%': case '&': case '\'': case '*':
    case '+': case '-': case '.': case '^': case '_': case '`': case '|': case '~':
        return true;
    default:
        return false;
    }
}

static bool is_bad_ctl(unsigned char c) {
    return (c < 0x20 && c != '\t') || c == 0x7f;
}

static int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool tailhttp_percent_decode(const char *src, char *dst, size_t dst_cap) {
    if (!src || !dst || dst_cap == 0) return false;
    size_t out = 0;
    for (size_t i = 0; src[i] != '\0'; ++i) {
        char c = src[i];
        if (c == '%' && src[i + 1] && src[i + 2]) {
            int hi = hex_digit(src[i + 1]);
            int lo = hex_digit(src[i + 2]);
            if (hi >= 0 && lo >= 0) {
                char decoded = (char)((hi << 4) | lo);
                if (decoded == '\0') return false;
                if (out + 1 >= dst_cap) return false;
                dst[out++] = decoded;
                i += 2;
                continue;
            }
        }
        if (out + 1 >= dst_cap) return false;
        dst[out++] = c;
    }
    dst[out] = '\0';
    return true;
}

const char *tailhttp_header(const tailhttp_req_t *req, const char *name) {
    if (!req || !name) return NULL;
    for (size_t i = 0; i < req->header_count; ++i) {
        if (strcasecmp(req->headers[i].name, name) == 0) {
            return req->headers[i].value;
        }
    }
    return NULL;
}

bool tailhttp_query_param(const tailhttp_req_t *req, const char *key, char *out, size_t out_cap) {
    if (!req || !key || !out || out_cap == 0) return false;
    size_t klen = strlen(key);
    const char *p = req->query;
    while (*p) {
        const char *amp = strchr(p, '&');
        size_t seg_len = amp ? (size_t)(amp - p) : strlen(p);
        const char *eq = memchr(p, '=', seg_len);
        if (eq) {
            size_t nlen = (size_t)(eq - p);
            if (nlen == klen && memcmp(p, key, klen) == 0) {
                size_t vlen = seg_len - nlen - 1;
                char tmp[1024];
                if (vlen >= sizeof(tmp)) return false;
                for (size_t i = 0; i < vlen; ++i) {
                    tmp[i] = (eq[1 + i] == '+') ? ' ' : eq[1 + i];
                }
                tmp[vlen] = '\0';
                return tailhttp_percent_decode(tmp, out, out_cap);
            }
        }
        if (!amp) break;
        p = amp + 1;
    }
    return false;
}

bool tailhttp_cookie(const tailhttp_req_t *req, const char *name, char *out, size_t out_cap) {
    const char *hdr = tailhttp_header(req, "Cookie");
    if (!hdr || !name || !out || out_cap == 0) return false;
    size_t nlen = strlen(name);
    const char *p = hdr;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == ';') p++;
        if (!*p) break;
        const char *semi = strchr(p, ';');
        size_t seg_len = semi ? (size_t)(semi - p) : strlen(p);
        const char *eq = memchr(p, '=', seg_len);
        if (eq) {
            size_t klen = (size_t)(eq - p);
            while (klen > 0 && (p[klen - 1] == ' ' || p[klen - 1] == '\t')) klen--;
            if (klen == nlen && memcmp(p, name, nlen) == 0) {
                const char *v = eq + 1;
                size_t vlen = seg_len - (size_t)(v - p);
                while (vlen > 0 && (*v == ' ' || *v == '\t')) { v++; vlen--; }
                while (vlen > 0 && (v[vlen - 1] == ' ' || v[vlen - 1] == '\t')) vlen--;
                if (vlen + 1 > out_cap) return false;
                memcpy(out, v, vlen);
                out[vlen] = '\0';
                return true;
            }
        }
        if (!semi) break;
        p = semi + 1;
    }
    return false;
}

bool tailhttp_const_time_eq(const char *a, const char *b) {
    if (!a || !b) return false;
    size_t la = strlen(a);
    size_t lb = strlen(b);
    size_t maxl = la > lb ? la : lb;
    volatile uint8_t diff = (uint8_t)(la ^ lb);
    for (size_t i = 0; i < maxl; ++i) {
        uint8_t ca = i < la ? (uint8_t)a[i] : 0;
        uint8_t cb = i < lb ? (uint8_t)b[i] : 0;
        diff |= (uint8_t)(ca ^ cb);
    }
    return diff == 0 && la > 0;
}

bool tailhttp_origin_matches(const char *origin_hdr, const char *expected_origin) {
    if (!origin_hdr || !origin_hdr[0]) return true;
    if (!expected_origin || !expected_origin[0]) return false;
    return strcasecmp(origin_hdr, expected_origin) == 0;
}

int tailhttp_stream_body(tailhttp_conn_t *conn, tailhttp_body_chunk_cb cb, void *userdata) {
    if (!conn || !cb) return -1;
    uint8_t buf[65536];

    if (conn->chunked) {
        char line[128];
        for (;;) {
            if (conn_fill_line(conn, line, sizeof(line)) != LINE_OK) {
                conn->keep_alive = false;
                return -1;
            }
            char *semi = strchr(line, ';');
            if (semi) *semi = '\0';
            size_t llen = strlen(line);
            while (llen > 0 && (line[llen - 1] == ' ' || line[llen - 1] == '\t')) {
                line[--llen] = '\0';
            }
            if (llen == 0 || !isxdigit((unsigned char)line[0])) {
                conn->keep_alive = false;
                return -1;
            }
            errno = 0;
            char *ep = NULL;
            unsigned long long chunk_size = strtoull(line, &ep, 16);
            if (errno == ERANGE || !ep || ep == line || *ep != '\0') {
                conn->keep_alive = false;
                return -1;
            }
            if (chunk_size == 0) {
                for (;;) {
                    line_status_t ls = conn_fill_line(conn, line, sizeof(line));
                    if (ls != LINE_OK) {
                        conn->keep_alive = false;
                        return -1;
                    }
                    if (line[0] == '\0') {
                        conn->body_complete = true;
                        return 0;
                    }
                }
            }
            unsigned long long rem = chunk_size;
            while (rem > 0) {
                size_t want = rem > sizeof(buf) ? sizeof(buf) : (size_t)rem;
                ssize_t n = recv_more(conn, buf, want);
                if (n <= 0) {
                    conn->keep_alive = false;
                    return -1;
                }
                if (!cb(buf, (size_t)n, userdata)) {
                    conn->keep_alive = false;
                    return -1;
                }
                rem -= (unsigned long long)n;
            }
            if (conn_fill_line(conn, line, sizeof(line)) != LINE_OK || line[0] != '\0') {
                conn->keep_alive = false;
                return -1;
            }
        }
    }

    if (conn->content_length <= 0) {
        conn->body_complete = true;
        return 0;
    }

    int64_t rem = conn->content_length;
    while (rem > 0) {
        size_t want = (uint64_t)rem > sizeof(buf) ? sizeof(buf) : (size_t)rem;
        ssize_t n = recv_more(conn, buf, want);
        if (n <= 0) {
            conn->keep_alive = false;
            return -1;
        }
        if (!cb(buf, (size_t)n, userdata)) {
            conn->keep_alive = false;
            return -1;
        }
        rem -= (int64_t)n;
    }
    conn->body_complete = true;
    return 0;
}

void tailhttp_free_req(tailhttp_req_t *req) {
    for (size_t i = 0; i < req->header_count; ++i) {
        free(req->headers[i].name);
        free(req->headers[i].value);
    }
    free(req->body);
    memset(req, 0, sizeof(*req));
}

static bool connection_has_token(const tailhttp_req_t *req, const char *token) {
    size_t tlen = strlen(token);
    for (size_t i = 0; i < req->header_count; ++i) {
        if (strcasecmp(req->headers[i].name, "Connection") != 0) continue;
        const char *p = req->headers[i].value;
        while (*p) {
            while (*p == ' ' || *p == '\t' || *p == ',') p++;
            if (!*p) break;
            const char *start = p;
            while (*p && *p != ',') p++;
            const char *end = p;
            while (end > start && (end[-1] == ' ' || end[-1] == '\t')) end--;
            if ((size_t)(end - start) == tlen && strncasecmp(start, token, tlen) == 0) {
                return true;
            }
        }
    }
    return false;
}

parse_status_t tailhttp_parse_request_head(tailhttp_conn_t *conn, tailhttp_req_t *req) {
    memset(req, 0, sizeof(*req));
    req->content_length = -1;
    snprintf(req->peer_ip, sizeof(req->peer_ip), "%s", conn->peer_ip);
    req->peer_port = conn->peer_port;

    char line[4096];
    line_status_t rls = conn_fill_line(conn, line, sizeof(line));
    if (rls == LINE_EOF) return PARSE_EOF;
    if (rls == LINE_TOO_LONG) return PARSE_HEADER_TOO_LARGE;
    if (rls == LINE_INVALID) return PARSE_BAD_REQUEST;

    char *sp1 = strchr(line, ' ');
    if (!sp1 || sp1 == line) return PARSE_BAD_REQUEST;
    *sp1++ = '\0';
    char *sp2 = strchr(sp1, ' ');
    if (!sp2 || sp2 == sp1) return PARSE_BAD_REQUEST;
    *sp2++ = '\0';

    bool is_http11 = (strcmp(sp2, "HTTP/1.1") == 0);
    if (!is_http11 && strcmp(sp2, "HTTP/1.0") != 0) {
        return PARSE_BAD_REQUEST;
    }

    size_t mlen = strlen(line);
    if (mlen == 0 || mlen >= sizeof(req->method)) return PARSE_BAD_REQUEST;
    for (size_t i = 0; i < mlen; ++i) {
        if (line[i] < 'A' || line[i] > 'Z') return PARSE_BAD_REQUEST;
    }
    if (sp1[0] != '/' || strlen(sp1) >= sizeof(req->raw_target)) return PARSE_BAD_REQUEST;
    for (const char *p = sp1; *p; ++p) {
        unsigned char uc = (unsigned char)*p;
        if (uc < 0x20 || uc == 0x7f) return PARSE_BAD_REQUEST;
    }

    snprintf(req->method, sizeof(req->method), "%s", line);
    snprintf(req->raw_target, sizeof(req->raw_target), "%s", sp1);

    char *q = strchr(sp1, '?');
    if (q) {
        *q++ = '\0';
        if (strlen(q) >= sizeof(req->query)) return PARSE_BAD_REQUEST;
        snprintf(req->query, sizeof(req->query), "%s", q);
    }
    if (!tailhttp_percent_decode(sp1, req->path, sizeof(req->path))) {
        return PARSE_BAD_REQUEST;
    }

    size_t total_hdr = 0;
    for (;;) {
        line_status_t ls = conn_fill_line(conn, line, sizeof(line));
        if (ls == LINE_EOF) {
            tailhttp_free_req(req);
            return PARSE_EOF;
        }
        if (ls == LINE_TOO_LONG) {
            tailhttp_free_req(req);
            return PARSE_HEADER_TOO_LARGE;
        }
        if (ls == LINE_INVALID) {
            tailhttp_free_req(req);
            return PARSE_BAD_REQUEST;
        }
        if (line[0] == '\0') break;
        total_hdr += strlen(line) + 2;
        if (total_hdr > TAILHTTP_MAX_HEADER_BYTES) {
            tailhttp_free_req(req);
            return PARSE_HEADER_TOO_LARGE;
        }
        char *colon = strchr(line, ':');
        if (!colon || colon == line) {
            tailhttp_free_req(req);
            return PARSE_BAD_REQUEST;
        }
        *colon++ = '\0';
        for (const char *p = line; *p; ++p) {
            if (!is_tchar((unsigned char)*p)) {
                tailhttp_free_req(req);
                return PARSE_BAD_REQUEST;
            }
        }
        while (*colon == ' ' || *colon == '\t') colon++;
        size_t vlen = strlen(colon);
        while (vlen > 0 && (colon[vlen - 1] == ' ' || colon[vlen - 1] == '\t')) {
            colon[--vlen] = '\0';
        }
        for (size_t i = 0; i < vlen; ++i) {
            if (is_bad_ctl((unsigned char)colon[i])) {
                tailhttp_free_req(req);
                return PARSE_BAD_REQUEST;
            }
        }
        if (req->header_count >= TAILHTTP_MAX_HEADERS) {
            tailhttp_free_req(req);
            return PARSE_HEADER_TOO_LARGE;
        }
        char *hname = strdup(line);
        char *hval = strdup(colon);
        if (!hname || !hval) {
            free(hname);
            free(hval);
            tailhttp_free_req(req);
            return PARSE_BAD_REQUEST;
        }
        req->headers[req->header_count].name = hname;
        req->headers[req->header_count].value = hval;
        req->header_count++;
    }

    bool seen_cl = false;
    bool seen_te = false;
    for (size_t i = 0; i < req->header_count; ++i) {
        if (strcasecmp(req->headers[i].name, "Content-Length") == 0) {
            const char *cl = req->headers[i].value;
            if (!cl[0]) {
                tailhttp_free_req(req);
                return PARSE_BAD_REQUEST;
            }
            for (const char *p = cl; *p; ++p) {
                if (*p < '0' || *p > '9') {
                    tailhttp_free_req(req);
                    return PARSE_BAD_REQUEST;
                }
            }
            errno = 0;
            char *ep = NULL;
            long long v = strtoll(cl, &ep, 10);
            if (errno == ERANGE || !ep || ep == cl || *ep != '\0' || v < 0) {
                tailhttp_free_req(req);
                return PARSE_BAD_REQUEST;
            }
            if (seen_cl && req->content_length != (int64_t)v) {
                tailhttp_free_req(req);
                return PARSE_BAD_REQUEST;
            }
            req->content_length = (int64_t)v;
            seen_cl = true;
        } else if (strcasecmp(req->headers[i].name, "Transfer-Encoding") == 0) {
            const char *te = req->headers[i].value;
            if (seen_te || strcasecmp(te, "chunked") != 0) {
                tailhttp_free_req(req);
                return PARSE_BAD_REQUEST;
            }
            req->chunked = true;
            seen_te = true;
        }
    }
    if (req->chunked && seen_cl) {
        tailhttp_free_req(req);
        return PARSE_BAD_REQUEST;
    }

    bool wants_close = connection_has_token(req, "close");
    bool wants_keep = connection_has_token(req, "keep-alive");
    conn->keep_alive = wants_close ? false : (is_http11 ? true : wants_keep);
    conn->content_length = req->content_length;
    conn->chunked = req->chunked;
    conn->body_complete = (!req->chunked && req->content_length <= 0);
    conn->is_head = (strcmp(req->method, "HEAD") == 0);
    return PARSE_OK;
}

