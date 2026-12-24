#include "tailhttp/tailhttp.h"
#include "tr_json.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    const char *web_dir;
    const char *upload_dir;
    tailhttp_server_t *srv;
} host_ctx_t;

typedef struct {
    int fd;
    uint64_t total;
} upload_ctx_t;

static bool upload_chunk_cb(const uint8_t *data, size_t len, void *userdata) {
    upload_ctx_t *u = (upload_ctx_t *)userdata;
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(u->fd, data + off, len - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        off += (size_t)w;
    }
    u->total += len;
    return true;
}

static bool sanitize_name(const char *raw, char *out, size_t cap) {
    if (!raw || !raw[0]) return false;
    const char *slash = strrchr(raw, '/');
    const char *bslash = strrchr(raw, '\\');
    const char *base = raw;
    if (slash && slash + 1 > base) base = slash + 1;
    if (bslash && bslash + 1 > base) base = bslash + 1;
    if (!base[0] || strcmp(base, ".") == 0 || strcmp(base, "..") == 0) return false;
    size_t len = strlen(base);
    if (len >= cap) return false;
    memcpy(out, base, len + 1);
    return true;
}

static bool is_streaming_cb(const tailhttp_req_t *req, void *userdata) {
    (void)userdata;
    return strcmp(req->method, "POST") == 0 && strcmp(req->path, "/api/upload") == 0;
}

static void on_request_cb(tailhttp_conn_t *conn, const tailhttp_req_t *req, void *userdata) {
    host_ctx_t *ctx = (host_ctx_t *)userdata;

    if (strcmp(req->method, "GET") == 0 && strcmp(req->path, "/api/ping") == 0) {
        tr_jb_t jb;
        tr_jb_init(&jb, 128);
        tr_jb_obj_begin(&jb);
        tr_jb_kv_bool(&jb, "ok", true);
        tr_jb_kv_str(&jb, "service", "tailhttp");
        tr_jb_kv_uint(&jb, "port", tailhttp_port(ctx->srv));
        tr_jb_obj_end(&jb);
        size_t len = 0;
        char *json = tr_jb_take(&jb, &len);
        tailhttp_send_json(conn, 200, json, len, NULL);
        free(json);
        return;
    }

    if (strcmp(req->method, "GET") == 0 && strcmp(req->path, "/api/query") == 0) {
        char kval[256] = {0};
        char cval[256] = {0};
        bool has_k = tailhttp_query_param(req, "k", kval, sizeof(kval));
        bool has_c = tailhttp_cookie(req, "c", cval, sizeof(cval));
        tr_jb_t jb;
        tr_jb_init(&jb, 256);
        tr_jb_obj_begin(&jb);
        tr_jb_kv_str(&jb, "k", has_k ? kval : "");
        tr_jb_kv_str(&jb, "c", has_c ? cval : "");
        tr_jb_obj_end(&jb);
        size_t len = 0;
        char *json = tr_jb_take(&jb, &len);
        tailhttp_send_json(conn, 200, json, len, NULL);
        free(json);
        return;
    }

    if (strcmp(req->method, "POST") == 0 && strcmp(req->path, "/api/echo") == 0) {
        char extra[128];
        snprintf(extra, sizeof(extra), "X-Body-Len: %zu\r\n", req->body_len);
        tailhttp_send_bytes(conn, 200, "application/octet-stream",
                            req->body ? req->body : "", req->body_len, extra);
        return;
    }

    if (strcmp(req->method, "POST") == 0 && strcmp(req->path, "/api/upload") == 0) {
        const char *hdr_name = tailhttp_header(req, "X-Filename");
        char name[256];
        if (!sanitize_name(hdr_name ? hdr_name : "upload.bin", name, sizeof(name))) {
            tailhttp_send_error(conn, 400, "Invalid filename", NULL, false);
            return;
        }
        char full[PATH_MAX];
        int n = snprintf(full, sizeof(full), "%s/%s", ctx->upload_dir, name);
        if (n <= 0 || (size_t)n >= sizeof(full)) {
            tailhttp_send_error(conn, 400, "Path too long", NULL, false);
            return;
        }
        int fd = open(full, O_CREAT | O_WRONLY | O_TRUNC, 0600);
        if (fd < 0) {
            tailhttp_send_error(conn, 500, "Failed to open upload file", NULL, false);
            return;
        }
        upload_ctx_t u = { .fd = fd, .total = 0 };
        int rc = tailhttp_stream_body(conn, upload_chunk_cb, &u);
        close(fd);
        if (rc != 0) {
            unlink(full);
            tailhttp_send_error(conn, 400, "Upload stream failed", NULL, false);
            return;
        }
        tr_jb_t jb;
        tr_jb_init(&jb, 256);
        tr_jb_obj_begin(&jb);
        tr_jb_kv_str(&jb, "name", name);
        tr_jb_kv_uint(&jb, "size", u.total);
        tr_jb_obj_end(&jb);
        size_t len = 0;
        char *json = tr_jb_take(&jb, &len);
        tailhttp_send_json(conn, 200, json, len, NULL);
        free(json);
        return;
    }

    if (strcmp(req->path, "/api/unhandled") == 0) {
        return;
    }

    if (strncmp(req->path, "/api/", 5) == 0) {
        tailhttp_send_error(conn, 404, "Not found", NULL, false);
        return;
    }

    if (strcmp(req->method, "GET") == 0) {
        tailhttp_serve_static(conn, ctx->web_dir, req->path);
        return;
    }

    tailhttp_send_error(conn, 405, "Method not allowed", NULL, false);
}

int main(int argc, char **argv) {
    if (argc != 3) {
        fprintf(stderr, "Usage: %s <web_dir> <upload_dir>\n", argv[0]);
        return 2;
    }
    signal(SIGPIPE, SIG_IGN);

    host_ctx_t ctx = {
        .web_dir = argv[1],
        .upload_dir = argv[2],
        .srv = NULL,
    };

    tailhttp_config_t cfg = {
        .bind_addr = "127.0.0.1",
        .port = 0,
        .on_request = on_request_cb,
        .is_streaming = is_streaming_cb,
        .userdata = &ctx,
    };

    ctx.srv = tailhttp_create(&cfg);
    if (!ctx.srv || tailhttp_start(ctx.srv) != 0) {
        fprintf(stderr, "Failed to start tailhttp server\n");
        tailhttp_destroy(ctx.srv);
        return 1;
    }

    printf("%u\n", (unsigned)tailhttp_port(ctx.srv));
    fflush(stdout);

    char line[64];
    while (fgets(line, sizeof(line), stdin)) {
        if (strncmp(line, "stop", 4) == 0) break;
    }

    tailhttp_destroy(ctx.srv);
    return 0;
}
