#include "tr_host_internal.h"
#include "tr_wayland_dnd.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

void tr_host_handle_drop_target(tr_host_t *host, tailhttp_conn_t *conn, const tailhttp_req_t *req) {
    double nx = 0.0, ny = 0.0;
    char disp[64] = {0};
    bool ok = false;

    if (strcmp(req->method, "GET") == 0) {
        char sx[64] = {0}, sy[64] = {0};
        if (tailhttp_query_param(req, "x", sx, sizeof(sx)) &&
            tailhttp_query_param(req, "y", sy, sizeof(sy))) {
            char *ex = NULL, *ey = NULL;
            nx = strtod(sx, &ex);
            ny = strtod(sy, &ey);
            if (ex && ex != sx && *ex == '\0' && ey && ey != sy && *ey == '\0' &&
                isfinite(nx) && isfinite(ny)) {
                ok = true;
            }
        }
        tailhttp_query_param(req, "display", disp, sizeof(disp));
    } else if (strcmp(req->method, "POST") == 0) {
        tr_jv_t *body = tr_json_parse(req->body ? req->body : "", req->body_len);
        const tr_jv_t *jx = tr_jv_get(body, "x");
        const tr_jv_t *jy = tr_jv_get(body, "y");
        if (tr_jv_is_num(jx) && tr_jv_is_num(jy)) {
            nx = tr_jv_num(jx, 0.0);
            ny = tr_jv_num(jy, 0.0);
            if (isfinite(nx) && isfinite(ny)) ok = true;
        }
        snprintf(disp, sizeof(disp), "%s", tr_jv_str(tr_jv_get(body, "display"), ""));
        tr_json_free(body);
    }

    if (!ok) {
        tailhttp_send_error(conn, 400, "Supply finite x and y coordinates.", NULL, false);
        return;
    }

    tr_drop_target_t probed;
    memset(&probed, 0, sizeof(probed));
    if (tr_drop_target_probe(nx, ny, disp[0] ? disp : NULL, &probed) != 0) {
        probed.kind = TR_DROP_KIND_DEFAULT;
        snprintf(probed.label, sizeof(probed.label), "Downloads");
    }

    const char *kind_str = "downloads";
    if (probed.kind == TR_DROP_KIND_FOLDER && probed.path[0]) {
        if (tr_transfer_register_probed_folder(host->transfer, probed.path)) {
            kind_str = "folder";
        } else {
            probed.path[0] = '\0';
        }
    } else if (probed.kind == TR_DROP_KIND_APP) {
        kind_str = "app";
    }

    tr_jb_t jb;
    tr_jb_init(&jb, 512);
    tr_jb_obj_begin(&jb);
    tr_jb_kv_str(&jb, "kind", kind_str);
    tr_jb_kv_str(&jb, "label", probed.label[0] ? probed.label : "Downloads");
    tr_jb_kv_str(&jb, "pasteShortcut", "Ctrl+V");
    if (strcmp(kind_str, "folder") == 0 && probed.path[0]) {
        tr_jb_kv_str(&jb, "path", probed.path);
    } else if (strcmp(kind_str, "app") == 0 && probed.track_window && probed.window_id[0]) {
        tr_jb_kv_bool(&jb, "trackWindow", true);
        tr_jb_kv_str(&jb, "windowId", probed.window_id);
        tr_jb_kv_int(&jb, "relX", probed.rel_x);
        tr_jb_kv_int(&jb, "relY", probed.rel_y);
        tr_jb_kv_int(&jb, "winW", probed.win_w);
        tr_jb_kv_int(&jb, "winH", probed.win_h);
    }
    tr_jb_obj_end(&jb);
    size_t jlen = 0;
    char *json = tr_jb_take(&jb, &jlen);
    tailhttp_send_json(conn, 200, json, jlen, NULL);
    free(json);
}

void tr_host_handle_clipboard(tr_host_t *host, tailhttp_conn_t *conn, const tailhttp_req_t *req) {
    if (strcmp(req->method, "GET") == 0) {
        char *text = tr_transfer_clipboard_get_text(host->transfer);
        tr_jb_t jb;
        tr_jb_init(&jb, (text ? strlen(text) : 0) + 64);
        tr_jb_obj_begin(&jb);
        tr_jb_kv_str(&jb, "text", text ? text : "");
        tr_jb_obj_end(&jb);
        free(text);
        size_t jlen = 0;
        char *json = tr_jb_take(&jb, &jlen);
        tailhttp_send_json(conn, 200, json, jlen, NULL);
        free(json);
        return;
    }

    tr_jv_t *body = tr_json_parse(req->body ? req->body : "", req->body_len);
    if (!tr_jv_is_obj(body)) {
        tr_json_free(body);
        tailhttp_send_error(conn, 400, "Invalid JSON body", NULL, false);
        return;
    }

    const tr_jv_t *jhtml = tr_jv_get(body, "html");
    const tr_jv_t *jtext = tr_jv_get(body, "text");
    const tr_jv_t *jfiles = tr_jv_get(body, "files");

    if (tr_jv_is_str(jhtml)) {
        const char *h = tr_jv_str(jhtml, "");
        const char *t = tr_jv_str(jtext, "");
        int rc = tr_transfer_clipboard_set_html(host->transfer, h, strlen(h), t, strlen(t));
        tr_json_free(body);
        if (rc != 0) tailhttp_send_error(conn, 400, "Clipboard write failed.", NULL, false);
        else tailhttp_send_json(conn, 200, "{}", 2, NULL);
        return;
    }
    if (tr_jv_is_str(jtext)) {
        const char *t = tr_jv_str(jtext, "");
        int rc = tr_transfer_clipboard_set_text(host->transfer, t, strlen(t));
        tr_json_free(body);
        if (rc != 0) tailhttp_send_error(conn, 400, "Clipboard write failed.", NULL, false);
        else tailhttp_send_json(conn, 200, "{}", 2, NULL);
        return;
    }
    if (tr_jv_is_arr(jfiles)) {
        size_t n = tr_jv_len(jfiles);
        const char **paths = (const char **)calloc(n ? n : 1, sizeof(const char *));
        size_t valid = 0;
        for (size_t i = 0; i < n; ++i) {
            const char *s = tr_jv_str(tr_jv_at(jfiles, i), NULL);
            if (s && s[0]) paths[valid++] = s;
        }
        bool want_paste = tr_jv_bool(tr_jv_get(body, "paste"), false) &&
                          tr_jv_is_num(tr_jv_get(body, "x")) &&
                          tr_jv_is_num(tr_jv_get(body, "y"));
        char err[256] = {0};

        if (want_paste) {
            double nx = tr_jv_num(tr_jv_get(body, "x"), 0.5);
            double ny = tr_jv_num(tr_jv_get(body, "y"), 0.5);
            char disp[64] = {0};
            snprintf(disp, sizeof(disp), "%s", tr_jv_str(tr_jv_get(body, "display"), ""));

            const char *window_id = tr_jv_str(tr_jv_get(body, "windowId"), "");
            bool has_window_track = (window_id[0] != '\0');
            bool interacted = tr_jv_bool(tr_jv_get(body, "interacted"), false);
            int rel_x = (int)tr_jv_i64(tr_jv_get(body, "relX"), -1);
            int rel_y = (int)tr_jv_i64(tr_jv_get(body, "relY"), -1);
            int win_w = (int)tr_jv_i64(tr_jv_get(body, "winW"), 0);
            int win_h = (int)tr_jv_i64(tr_jv_get(body, "winH"), 0);

            char *uris = NULL;
            size_t uri_len = 0;
            if (tr_transfer_build_uri_list(host->transfer, paths, valid,
                                           &uris, &uri_len, err, sizeof(err)) != 0) {
                free(paths);
                tr_json_free(body);
                tailhttp_send_error(conn, 400, err[0] ? err : "No valid files found.", NULL, false);
                return;
            }

            if (has_window_track) {
                (void)interacted;
                double resolved_nx = 0.0;
                double resolved_ny = 0.0;
                char resolved_disp[64] = {0};
                bool resolved = (tr_drop_target_resolve_tracked_window(
                                     window_id, rel_x, rel_y, win_w, win_h,
                                     &resolved_nx, &resolved_ny,
                                     resolved_disp, sizeof(resolved_disp)) == 0);
                if (resolved) {
                    tr_wl_dnd_result_t dnd_rc = tr_wayland_dnd_drop(
                        resolved_nx, resolved_ny,
                        resolved_disp[0] ? resolved_disp : (disp[0] ? disp : NULL),
                        uris, uri_len);
                    if (dnd_rc == TR_WL_DND_OK || dnd_rc == TR_WL_DND_PENDING) {
                        free(uris);
                        free(paths);
                        tr_json_free(body);
                        const char *ok_json = "{\"pasted\":true,\"dropped\":true}";
                        tailhttp_send_json(conn, 200, ok_json, strlen(ok_json), NULL);
                        return;
                    }
                }
                int clip_rc = tr_clipboard_write("text/uri-list", (const uint8_t *)uris, uri_len);
                free(uris);
                free(paths);
                tr_json_free(body);
                if (clip_rc != 0) {
                    tailhttp_send_error(conn, 400, "Clipboard write failed.", NULL, false);
                    return;
                }
                const char *fb_json = "{\"pasted\":false}";
                tailhttp_send_json(conn, 200, fb_json, strlen(fb_json), NULL);
                return;
            } else {
                tr_drop_target_t probed;
                memset(&probed, 0, sizeof(probed));
                bool have_probe = (tr_drop_target_probe(nx, ny, disp[0] ? disp : NULL, &probed) == 0);
                if (have_probe && probed.kind == TR_DROP_KIND_DEFAULT) {
                    int moved = tr_transfer_move_staged_to_downloads(host->transfer, paths, valid);
                    free(uris);
                    free(paths);
                    tr_json_free(body);
                    if (moved != (int)valid) {
                        tailhttp_send_error(conn, 500, "Could not save files to Downloads.", NULL, false);
                        return;
                    }
                    const char *fb_json = "{\"pasted\":false,\"savedToDownloads\":true}";
                    tailhttp_send_json(conn, 200, fb_json, strlen(fb_json), NULL);
                    return;
                }

                tr_wl_dnd_result_t dnd_rc = tr_wayland_dnd_drop(
                    nx, ny, disp[0] ? disp : NULL, uris, uri_len);
                if (dnd_rc == TR_WL_DND_OK || dnd_rc == TR_WL_DND_PENDING) {
                    free(uris);
                    free(paths);
                    tr_json_free(body);
                    const char *ok_json = "{\"pasted\":true,\"dropped\":true}";
                    tailhttp_send_json(conn, 200, ok_json, strlen(ok_json), NULL);
                    return;
                }
            }

            int clip_rc = tr_clipboard_write("text/uri-list", (const uint8_t *)uris, uri_len);
            free(uris);
            free(paths);
            if (clip_rc != 0) {
                tr_json_free(body);
                tailhttp_send_error(conn, 400, "Clipboard write failed.", NULL, false);
                return;
            }
            bool pasted = false;
            if (host->input) {
                tr_input_set_output(host->input, disp[0] ? disp : NULL);
                tr_input_mouse_move(host->input, nx, ny);
                tr_input_key(host->input, "ControlLeft", true, TR_MOD_CTRL);
                tr_input_key(host->input, "KeyV", true, TR_MOD_CTRL);
                tr_input_key(host->input, "KeyV", false, TR_MOD_CTRL);
                tr_input_key(host->input, "ControlLeft", false, 0);
                pasted = true;
            }
            tr_json_free(body);
            tailhttp_send_json(conn, 200, pasted ? "{\"pasted\":true}" : "{\"pasted\":false}",
                              pasted ? 15 : 16, NULL);
            return;
        }

        int rc = tr_transfer_clipboard_set_files(host->transfer, paths, valid, err, sizeof(err));
        free(paths);
        if (rc != 0) {
            tr_json_free(body);
            tailhttp_send_error(conn, 400, err[0] ? err : "Clipboard write failed.", NULL, false);
            return;
        }
        tr_json_free(body);
        tailhttp_send_json(conn, 200, "{}", 2, NULL);
        return;
    }

    tr_json_free(body);
    tailhttp_send_error(conn, 400, "Expected clipboard text, html, or files", NULL, false);
}

typedef struct {
    int fd;
    tailhttp_conn_t *conn;
    uint64_t bytes;
    bool ok;
} upload_write_ctx_t;

static bool upload_write_chunk(const uint8_t *data, size_t len, void *userdata) {
    upload_write_ctx_t *ctx = (upload_write_ctx_t *)userdata;
    if (ctx->fd < 0) return true;
    tailhttp_pacer_pace(ctx->conn, len, true);
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(ctx->fd, data + off, len - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            ctx->ok = false;
            return false;
        }
        off += (size_t)w;
        ctx->bytes += (uint64_t)w;
    }
    return true;
}

void tr_host_handle_upload(tr_host_t *host, tailhttp_conn_t *conn, const tailhttp_req_t *req) {
    const char *filename = tailhttp_header(req, "X-Filename");
    const char *rel_path = tailhttp_header(req, "X-Relative-Path");
    const char *transfer_id = tailhttp_header(req, "X-Transfer-Id");
    const char *entry_type = tailhttp_header(req, "X-Entry-Type");
    const char *dest_hdr = tailhttp_header(req, "X-Destination");
    const char *dest_path = tailhttp_header(req, "X-Destination-Path");

    bool is_dir = (entry_type && strcasecmp(entry_type, "directory") == 0);
    const char *dest = "downloads";
    if (dest_hdr) {
        if (strcasecmp(dest_hdr, "desktop") == 0) dest = "desktop";
        else if (strcasecmp(dest_hdr, "clipboard") == 0) dest = "clipboard";
        else if (strcasecmp(dest_hdr, "folder") == 0) dest = "folder";
    }

    tr_upload_handle_t uh;
    int status = 500;
    char err[256] = {0};
    if (tr_transfer_begin_upload(host->transfer,
                                 filename ? filename : "file",
                                 dest, rel_path, transfer_id, dest_path, is_dir,
                                 &uh, &status, err, sizeof(err)) != 0) {
        tailhttp_send_error(conn, status, err[0] ? err : "Upload failed", NULL, false);
        return;
    }

    upload_write_ctx_t wctx = { .fd = uh.fd, .conn = conn, .bytes = 0, .ok = true };
    int stream_rc = tailhttp_stream_body(conn, upload_write_chunk, &wctx);
    if (stream_rc != 0 || !wctx.ok) {
        tr_transfer_abort_upload(host->transfer, &uh);
        tailhttp_send_error(conn, 500, "File upload failed", NULL, false);
        return;
    }

    if (tr_transfer_finish_upload(host->transfer, &uh) != 0) {
        tailhttp_send_error(conn, 500, "File upload failed", NULL, false);
        return;
    }

    tr_jb_t jb;
    tr_jb_init(&jb, 512);
    tr_jb_obj_begin(&jb);
    tr_jb_kv_str(&jb, "name", uh.leaf_name);
    tr_jb_kv_str(&jb, "path", uh.rel_path[0] ? uh.rel_path : uh.leaf_name);
    tr_jb_kv_str(&jb, "destination", dest);
    tr_jb_kv_uint(&jb, "size", is_dir ? 0 : wctx.bytes);
    tr_jb_obj_end(&jb);
    size_t jlen = 0;
    char *json = tr_jb_take(&jb, &jlen);
    tailhttp_send_json(conn, 200, json, jlen, NULL);
    free(json);
}
