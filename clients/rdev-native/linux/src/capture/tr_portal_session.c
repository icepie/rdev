#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "tr_portal_internal.h"
#include "tr_settings.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

enum {
    TR_PORTAL_DEV_KEYBOARD    = 1u,
    TR_PORTAL_DEV_POINTER     = 2u,
    TR_PORTAL_CURSOR_HIDDEN   = 1u,
    TR_PORTAL_CURSOR_EMBEDDED = 2u,
    TR_PORTAL_CURSOR_METADATA = 4u,
    TR_PORTAL_PERSIST_REVOKE  = 2u,
    TR_PORTAL_STEP_TIMEOUT_MS = 10000,
    TR_PORTAL_START_TIMEOUT_MS = 60000,
};

bool tr_portal_token_path(char *out, size_t cap) {
    if (!out || cap == 0) {
        return false;
    }
    const char *override = getenv("TAILREMOTE_PORTAL_TOKEN_PATH");
    if (override && override[0]) {
        int n = snprintf(out, cap, "%s", override);
        return n > 0 && (size_t)n < cap;
    }
    char dir[PATH_MAX];
    if (!tr_settings_config_dir(dir, sizeof(dir))) {
        return false;
    }
    int n = snprintf(out, cap, "%s/portal_restore_token", dir);
    return n > 0 && (size_t)n < cap;
}

bool tr_portal_token_load(char *out, size_t cap) {
    char path[PATH_MAX];
    if (!tr_portal_token_path(path, sizeof(path))) {
        if (out && cap > 0) out[0] = '\0';
        return false;
    }
    return tr_portal_token_load_at(path, out, cap);
}

bool tr_portal_token_save(const char *token) {
    char path[PATH_MAX];
    if (!tr_portal_token_path(path, sizeof(path))) {
        return false;
    }
    return tr_portal_token_save_at(path, token);
}

void tr_portal_token_clear(void) {
    char path[PATH_MAX];
    if (!tr_portal_token_path(path, sizeof(path))) {
        return;
    }
    tr_portal_token_clear_at(path);
}

#ifdef TAILREMOTE_HAS_SDBUS

static atomic_uint_fast64_t g_req_seq = 1;

static int64_t mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)ts.tv_nsec / 1000000LL;
}

static bool build_request_path(sd_bus *bus, const char *token, char *out, size_t cap) {
    const char *unique = NULL;
    if (sd_bus_get_unique_name(bus, &unique) < 0 || !unique || !unique[0]) {
        return false;
    }
    const char *src = (unique[0] == ':') ? unique + 1 : unique;
    char sender[128];
    size_t j = 0;
    for (size_t i = 0; src[i] && j + 1 < sizeof(sender); ++i) {
        sender[j++] = (src[i] == '.') ? '_' : src[i];
    }
    sender[j] = '\0';
    int n = snprintf(out, cap, "/org/freedesktop/portal/desktop/request/%s/%s", sender, token);
    return n > 0 && (size_t)n < cap;
}

static void sd_bus_read_variant_str(sd_bus_message *m, char *out, size_t cap) {
    const char *val = NULL;
    if (sd_bus_message_enter_container(m, 'v', "s") > 0) {
        if (sd_bus_message_read(m, "s", &val) > 0 && val) {
            snprintf(out, cap, "%s", val);
        }
        sd_bus_message_exit_container(m);
    } else {
        sd_bus_message_skip(m, "v");
    }
}

static bool portal_new_request(sd_bus *bus, const char *prefix, const char *iface,
                               const char *method, char *req_tok, size_t req_tok_cap,
                               char *req_path, size_t req_path_cap,
                               sd_bus_message **out_msg, uint64_t *seq_out) {
    uint64_t seq = (uint64_t)atomic_fetch_add(&g_req_seq, 1);
    if (seq_out) *seq_out = seq;
    snprintf(req_tok, req_tok_cap, "%s_%ld_%llu", prefix, (long)getpid(), (unsigned long long)seq);
    if (!build_request_path(bus, req_tok, req_path, req_path_cap)) {
        return false;
    }
    return sd_bus_message_new_method_call(bus, out_msg, TR_PORTAL_DEST, TR_PORTAL_PATH,
                                          iface, method) >= 0;
}

typedef struct {
    bool done;
    uint32_t response;
    char session_handle[256];
    char restore_token[TR_PORTAL_TOKEN_MAX];
    char mapping_id[128];
    bool has_pos;
    int32_t pos_x;
    int32_t pos_y;
    uint32_t stream_node_id;
    uint32_t stream_w;
    uint32_t stream_h;
    bool has_stream;
} portal_resp_t;

static void parse_streams_array(sd_bus_message *m, portal_resp_t *resp) {
    if (sd_bus_message_enter_container(m, 'a', "(ua{sv})") <= 0) {
        return;
    }
    while (sd_bus_message_enter_container(m, 'r', "ua{sv}") > 0) {
        uint32_t node_id = 0;
        if (sd_bus_message_read(m, "u", &node_id) < 0) {
            sd_bus_message_exit_container(m);
            break;
        }
        int32_t w = 0;
        int32_t h = 0;
        int32_t px = 0;
        int32_t py = 0;
        bool has_pos = false;
        char mapping_id[128] = {0};
        if (sd_bus_message_enter_container(m, 'a', "{sv}") > 0) {
            while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
                const char *k = NULL;
                if (sd_bus_message_read(m, "s", &k) > 0 && k) {
                    if (strcmp(k, "size") == 0) {
                        if (sd_bus_message_enter_container(m, 'v', "(ii)") > 0) {
                            (void)sd_bus_message_read(m, "(ii)", &w, &h);
                            sd_bus_message_exit_container(m);
                        } else {
                            sd_bus_message_skip(m, "v");
                        }
                    } else if (strcmp(k, "position") == 0) {
                        if (sd_bus_message_enter_container(m, 'v', "(ii)") > 0) {
                            if (sd_bus_message_read(m, "(ii)", &px, &py) >= 0) {
                                has_pos = true;
                            }
                            sd_bus_message_exit_container(m);
                        } else {
                            sd_bus_message_skip(m, "v");
                        }
                    } else if (strcmp(k, "mapping_id") == 0) {
                        sd_bus_read_variant_str(m, mapping_id, sizeof(mapping_id));
                    } else {
                        sd_bus_message_skip(m, "v");
                    }
                } else {
                    sd_bus_message_skip(m, "v");
                }
                sd_bus_message_exit_container(m);
            }
            sd_bus_message_exit_container(m);
        }
        if (!resp->has_stream && node_id != 0) {
            resp->has_stream = true;
            resp->stream_node_id = node_id;
            resp->stream_w = (w > 0) ? (uint32_t)w : 0u;
            resp->stream_h = (h > 0) ? (uint32_t)h : 0u;
            resp->has_pos = has_pos;
            resp->pos_x = px;
            resp->pos_y = py;
            snprintf(resp->mapping_id, sizeof(resp->mapping_id), "%s", mapping_id);
        }
        sd_bus_message_exit_container(m);
    }
    sd_bus_message_exit_container(m);
}

static int on_portal_response(sd_bus_message *m, void *userdata, sd_bus_error *ret_err) {
    (void)ret_err;
    portal_resp_t *resp = (portal_resp_t *)userdata;
    uint32_t code = 2;
    if (sd_bus_message_read(m, "u", &code) < 0) {
        resp->response = 2;
        resp->done = true;
        return 0;
    }
    resp->response = code;

    if (sd_bus_message_enter_container(m, 'a', "{sv}") > 0) {
        while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
            const char *key = NULL;
            if (sd_bus_message_read(m, "s", &key) <= 0 || !key) {
                sd_bus_message_skip(m, "v");
                sd_bus_message_exit_container(m);
                continue;
            }
            if (strcmp(key, "session_handle") == 0) {
                sd_bus_read_variant_str(m, resp->session_handle, sizeof(resp->session_handle));
            } else if (strcmp(key, "restore_token") == 0) {
                sd_bus_read_variant_str(m, resp->restore_token, sizeof(resp->restore_token));
            } else if (strcmp(key, "streams") == 0) {
                if (sd_bus_message_enter_container(m, 'v', "a(ua{sv})") > 0) {
                    parse_streams_array(m, resp);
                    sd_bus_message_exit_container(m);
                } else {
                    sd_bus_message_skip(m, "v");
                }
            } else {
                sd_bus_message_skip(m, "v");
            }
            sd_bus_message_exit_container(m);
        }
        sd_bus_message_exit_container(m);
    }

    resp->done = true;
    return 0;
}

static bool wait_for_portal_response(sd_bus *bus, portal_resp_t *resp, int timeout_ms) {
    int64_t deadline = mono_ms() + timeout_ms;
    while (!resp->done) {
        int r = sd_bus_process(bus, NULL);
        if (r < 0) {
            return false;
        }
        if (r > 0) {
            continue;
        }
        int64_t rem = deadline - mono_ms();
        if (rem <= 0) {
            return false;
        }
        r = sd_bus_wait(bus, (uint64_t)rem * 1000ULL);
        if (r < 0 && r != -EINTR) {
            return false;
        }
    }
    return resp->response == 0;
}

static bool portal_call_and_wait(sd_bus *bus, sd_bus_message *call,
                                 const char *req_path, portal_resp_t *resp, int timeout_ms) {
    memset(resp, 0, sizeof(*resp));
    sd_bus_slot *slot = NULL;
    int r = sd_bus_match_signal(bus, &slot, TR_PORTAL_DEST, req_path,
                                TR_PORTAL_IFACE_REQ, "Response",
                                on_portal_response, resp);
    if (r < 0) {
        return false;
    }

    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = NULL;
    r = sd_bus_call(bus, call, (uint64_t)TR_PORTAL_STEP_TIMEOUT_MS * 1000ULL, &err, &reply);
    if (r < 0) {
        fprintf(stderr, "[portal] %s failed: %s\n",
                sd_bus_message_get_member(call), err.message ? err.message : strerror(-r));
    }
    sd_bus_error_free(&err);
    if (r < 0) {
        sd_bus_slot_unref(slot);
        return false;
    }

    const char *actual_path = NULL;
    if (reply && sd_bus_message_read(reply, "o", &actual_path) > 0 &&
        actual_path && strcmp(actual_path, req_path) != 0) {
        sd_bus_slot_unref(slot);
        slot = NULL;
        r = sd_bus_match_signal(bus, &slot, TR_PORTAL_DEST, actual_path,
                                TR_PORTAL_IFACE_REQ, "Response",
                                on_portal_response, resp);
        if (r < 0) {
            sd_bus_message_unref(reply);
            return false;
        }
    }
    sd_bus_message_unref(reply);

    bool ok = wait_for_portal_response(bus, resp, timeout_ms);
    sd_bus_slot_unref(slot);
    if (!ok) {
        fprintf(stderr, "[portal] %s response: %s (%u)\n",
                sd_bus_message_get_member(call), resp->done ? "rejected" : "timeout", resp->response);
    }
    return ok;
}

static bool portal_step_create_session(sd_bus *bus, char *handle_out, size_t handle_cap) {
    char req_tok[64];
    char sess_tok[64];
    char req_path[256];
    uint64_t seq = 0;
    sd_bus_message *m = NULL;
    if (!portal_new_request(bus, "tr_req", TR_PORTAL_IFACE_RD, "CreateSession",
                            req_tok, sizeof(req_tok), req_path, sizeof(req_path), &m, &seq)) {
        return false;
    }
    snprintf(sess_tok, sizeof(sess_tok), "tr_sess_%ld_%llu", (long)getpid(), (unsigned long long)seq);
    int r = sd_bus_message_append(m, "a{sv}", 2,
                                  "handle_token", "s", req_tok,
                                  "session_handle_token", "s", sess_tok);
    if (r < 0) {
        sd_bus_message_unref(m);
        return false;
    }

    portal_resp_t resp;
    bool ok = portal_call_and_wait(bus, m, req_path, &resp, TR_PORTAL_STEP_TIMEOUT_MS);
    sd_bus_message_unref(m);
    if (!ok || resp.session_handle[0] == '\0') {
        return false;
    }
    snprintf(handle_out, handle_cap, "%s", resp.session_handle);
    return true;
}

static bool portal_step_select_devices(sd_bus *bus, const char *session_handle,
                                       const char *restore_token) {
    char req_tok[64];
    char req_path[256];
    sd_bus_message *m = NULL;
    if (!portal_new_request(bus, "tr_dev", TR_PORTAL_IFACE_RD, "SelectDevices",
                            req_tok, sizeof(req_tok), req_path, sizeof(req_path), &m, NULL)) {
        return false;
    }
    int r = 0;
    if (restore_token && restore_token[0]) {
        r = sd_bus_message_append(m, "oa{sv}", session_handle, 4,
                                  "handle_token", "s", req_tok,
                                  "types", "u", (uint32_t)(TR_PORTAL_DEV_KEYBOARD | TR_PORTAL_DEV_POINTER),
                                  "persist_mode", "u", (uint32_t)TR_PORTAL_PERSIST_REVOKE,
                                  "restore_token", "s", restore_token);
    } else {
        r = sd_bus_message_append(m, "oa{sv}", session_handle, 3,
                                  "handle_token", "s", req_tok,
                                  "types", "u", (uint32_t)(TR_PORTAL_DEV_KEYBOARD | TR_PORTAL_DEV_POINTER),
                                  "persist_mode", "u", (uint32_t)TR_PORTAL_PERSIST_REVOKE);
    }
    if (r < 0) {
        sd_bus_message_unref(m);
        return false;
    }

    portal_resp_t resp;
    bool ok = portal_call_and_wait(bus, m, req_path, &resp, TR_PORTAL_STEP_TIMEOUT_MS);
    sd_bus_message_unref(m);
    return ok;
}

static bool portal_step_select_sources_mode(sd_bus *bus, const char *session_handle,
                                            uint32_t source_types, uint32_t cursor_mode) {
    char req_tok[64];
    char req_path[256];
    sd_bus_message *m = NULL;
    if (!portal_new_request(bus, "tr_src", TR_PORTAL_IFACE_SC, "SelectSources",
                            req_tok, sizeof(req_tok), req_path, sizeof(req_path), &m, NULL)) {
        return false;
    }
    int r = sd_bus_message_append(m, "oa{sv}", session_handle, 4,
                                  "handle_token", "s", req_tok,
                                  "types", "u", source_types,
                                  "multiple", "b", 0,
                                  "cursor_mode", "u", cursor_mode);
    if (r < 0) {
        sd_bus_message_unref(m);
        return false;
    }

    portal_resp_t resp;
    bool ok = portal_call_and_wait(bus, m, req_path, &resp, TR_PORTAL_STEP_TIMEOUT_MS);
    sd_bus_message_unref(m);
    return ok;
}

static bool portal_step_select_sources(sd_bus *bus, const char *session_handle,
                                       uint32_t source_types, bool show_cursor) {
    if (portal_step_select_sources_mode(bus, session_handle, source_types, TR_PORTAL_CURSOR_METADATA)) {
        return true;
    }
    uint32_t fallback = show_cursor ? TR_PORTAL_CURSOR_EMBEDDED : TR_PORTAL_CURSOR_HIDDEN;
    return portal_step_select_sources_mode(bus, session_handle, source_types, fallback);
}

static bool portal_step_start(sd_bus *bus, const char *session_handle, portal_resp_t *resp_out) {
    char req_tok[64];
    char req_path[256];
    sd_bus_message *m = NULL;
    if (!portal_new_request(bus, "tr_start", TR_PORTAL_IFACE_RD, "Start",
                            req_tok, sizeof(req_tok), req_path, sizeof(req_path), &m, NULL)) {
        return false;
    }
    int r = sd_bus_message_append(m, "osa{sv}", session_handle, "", 1,
                                  "handle_token", "s", req_tok);
    if (r < 0) {
        sd_bus_message_unref(m);
        return false;
    }

    bool ok = portal_call_and_wait(bus, m, req_path, resp_out, TR_PORTAL_START_TIMEOUT_MS);
    sd_bus_message_unref(m);
    return ok && resp_out->has_stream;
}

static int portal_step_open_pw_remote(sd_bus *bus, const char *session_handle) {
    sd_bus_message *m = NULL;
    if (sd_bus_message_new_method_call(bus, &m, TR_PORTAL_DEST, TR_PORTAL_PATH,
                                       TR_PORTAL_IFACE_SC, "OpenPipeWireRemote") < 0) {
        return -1;
    }
    if (sd_bus_message_append(m, "oa{sv}", session_handle, 0) < 0) {
        sd_bus_message_unref(m);
        return -1;
    }
    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = NULL;
    int r = sd_bus_call(bus, m, (uint64_t)TR_PORTAL_STEP_TIMEOUT_MS * 1000ULL, &err, &reply);
    sd_bus_message_unref(m);
    sd_bus_error_free(&err);
    if (r < 0 || !reply) {
        return -1;
    }
    int raw_fd = -1;
    int dup_fd = -1;
    if (sd_bus_message_read(reply, "h", &raw_fd) >= 0 && raw_fd >= 0) {
        dup_fd = fcntl(raw_fd, F_DUPFD_CLOEXEC, 0);
    }
    sd_bus_message_unref(reply);
    return dup_fd;
}

static int on_portal_session_closed(sd_bus_message *m, void *userdata, sd_bus_error *ret_err) {
    (void)m;
    (void)ret_err;
    tr_portal_session_t *ps = (tr_portal_session_t *)userdata;
    if (!ps) {
        return 0;
    }
    atomic_store(&ps->open, false);
    ps->revoked = true;
    if (ps->pw_fd >= 0) {
        close(ps->pw_fd);
        ps->pw_fd = -1;
    }
    return 0;
}

#endif /* TAILREMOTE_HAS_SDBUS */

static uint64_t pack_stream_size(uint32_t w, uint32_t h) {
    return ((uint64_t)w << 32) | (uint64_t)h;
}

static tr_portal_session_t *portal_session_open_impl(bool show_cursor, bool virtual_display) {
#ifndef TAILREMOTE_HAS_SDBUS
    (void)show_cursor;
    (void)virtual_display;
    return NULL;
#else
    sd_bus *bus = NULL;
    if (sd_bus_open_user(&bus) < 0 || !bus) {
        return NULL;
    }

    char saved_token[TR_PORTAL_TOKEN_MAX];
    bool has_token = virtual_display
        ? tr_portal_virtual_token_load(saved_token, sizeof(saved_token))
        : tr_portal_token_load(saved_token, sizeof(saved_token));
    uint32_t source_types = virtual_display ? TR_PORTAL_SRC_VIRTUAL : TR_PORTAL_SRC_MONITOR;
    char session_handle[256] = {0};
    portal_resp_t start_resp;
    memset(&start_resp, 0, sizeof(start_resp));

    bool ok = false;
    for (int attempt = 0; attempt < 2; ++attempt) {
        const char *tok = (attempt == 0 && has_token) ? saved_token : NULL;
        session_handle[0] = '\0';

        if (!portal_step_create_session(bus, session_handle, sizeof(session_handle))) {
            break;
        }
        if (portal_step_select_devices(bus, session_handle, tok) &&
            portal_step_select_sources(bus, session_handle, source_types, show_cursor) &&
            portal_step_start(bus, session_handle, &start_resp)) {
            ok = true;
            break;
        }
        (void)sd_bus_call_method(bus, TR_PORTAL_DEST, session_handle,
                                 TR_PORTAL_IFACE_SESS, "Close", NULL, NULL, "");
        if (!tok) {
            break;
        }
        if (virtual_display) {
            tr_portal_virtual_token_clear();
        } else {
            tr_portal_token_clear();
        }
        has_token = false;
    }

    if (!ok) {
        sd_bus_unref(bus);
        return NULL;
    }

    if (start_resp.restore_token[0]) {
        if (virtual_display) {
            (void)tr_portal_virtual_token_save(start_resp.restore_token);
        } else {
            (void)tr_portal_token_save(start_resp.restore_token);
        }
    }

    int pw_fd = -1;
    if (!virtual_display) {
        pw_fd = portal_step_open_pw_remote(bus, session_handle);
        if (pw_fd < 0) {
            (void)sd_bus_call_method(bus, TR_PORTAL_DEST, session_handle,
                                     TR_PORTAL_IFACE_SESS, "Close", NULL, NULL, "");
            sd_bus_unref(bus);
            return NULL;
        }
    }

    tr_portal_session_t *ps = (tr_portal_session_t *)calloc(1, sizeof(*ps));
    if (!ps) {
        if (pw_fd >= 0) {
            close(pw_fd);
        }
        (void)sd_bus_call_method(bus, TR_PORTAL_DEST, session_handle,
                                 TR_PORTAL_IFACE_SESS, "Close", NULL, NULL, "");
        sd_bus_unref(bus);
        return NULL;
    }
    ps->base.ops = &tr_portal_sdbus_input_ops;
    atomic_init(&ps->refcount, 1);
    pthread_mutex_init(&ps->mu, NULL);
    pthread_mutex_init(&ps->cb_mu, NULL);
    pthread_mutex_init(&ps->monitor_join_mu, NULL);
    atomic_init(&ps->open, true);
    ps->is_virtual = virtual_display;
    atomic_init(&ps->monitor_stop, false);
    ps->monitor_wake_fd = -1;
    snprintf(ps->session_handle, sizeof(ps->session_handle), "%s", session_handle);
    snprintf(ps->mapping_id, sizeof(ps->mapping_id), "%s", start_resp.mapping_id);
    ps->has_stream_pos = start_resp.has_pos;
    ps->stream_x = start_resp.pos_x;
    ps->stream_y = start_resp.pos_y;
    ps->pw_fd = pw_fd;
    ps->stream_node_id = start_resp.stream_node_id;
    atomic_init(&ps->stream_size_packed,
                pack_stream_size(start_resp.stream_w, start_resp.stream_h));
    ps->bus = bus;

    (void)sd_bus_match_signal(ps->bus, &ps->closed_slot, TR_PORTAL_DEST,
                              ps->session_handle, TR_PORTAL_IFACE_SESS, "Closed",
                              on_portal_session_closed, ps);
    while (sd_bus_process(ps->bus, NULL) > 0) {
    }
    if (!atomic_load(&ps->open)) {
        tr_portal_session_unref(ps);
        return NULL;
    }

    if (virtual_display && !tr_portal_eis_open(ps)) {
        tr_portal_session_unref(ps);
        return NULL;
    }
    tr_portal_monitor_start(ps);
    return ps;
#endif
}

tr_portal_session_t *tr_portal_session_open(bool show_cursor) {
    return portal_session_open_impl(show_cursor, false);
}

tr_portal_session_t *tr_portal_session_open_virtual(bool show_cursor) {
    return portal_session_open_impl(show_cursor, true);
}

tr_portal_session_t *tr_portal_session_ref(tr_portal_session_t *ps) {
    if (!ps) {
        return NULL;
    }
    atomic_fetch_add(&ps->refcount, 1);
    return ps;
}

void tr_portal_session_close(tr_portal_session_t *ps) {
    if (!ps) {
        return;
    }
    pthread_mutex_lock(&ps->mu);
    bool was_open = atomic_exchange(&ps->open, false);
    bool was_revoked = ps->revoked;
    if (was_open && !was_revoked) {
#ifdef TAILREMOTE_HAS_SDBUS
        if (ps->bus && ps->session_handle[0]) {
            (void)sd_bus_call_method(ps->bus, TR_PORTAL_DEST, ps->session_handle,
                                     TR_PORTAL_IFACE_SESS, "Close", NULL, NULL, "");
            (void)sd_bus_flush(ps->bus);
        }
#endif
    }
    if (ps->pw_fd >= 0) {
        close(ps->pw_fd);
        ps->pw_fd = -1;
    }
    pthread_mutex_unlock(&ps->mu);
    tr_portal_monitor_stop(ps);
}

void tr_portal_session_unref(tr_portal_session_t *ps) {
    if (!ps) {
        return;
    }
    if (atomic_fetch_sub(&ps->refcount, 1) != 1) {
        return;
    }
    tr_portal_session_close(ps);
    tr_portal_eis_close(ps);
#ifdef TAILREMOTE_HAS_SDBUS
    if (ps->closed_slot) {
        sd_bus_slot_unref(ps->closed_slot);
        ps->closed_slot = NULL;
    }
    if (ps->bus) {
        sd_bus_flush_close_unref(ps->bus);
        ps->bus = NULL;
    }
#endif
    if (ps->monitor_wake_fd >= 0) {
        close(ps->monitor_wake_fd);
        ps->monitor_wake_fd = -1;
    }
    pthread_mutex_destroy(&ps->monitor_join_mu);
    pthread_mutex_destroy(&ps->cb_mu);
    pthread_mutex_destroy(&ps->mu);
    free(ps);
}

int tr_portal_session_dup_pipewire_fd(tr_portal_session_t *ps) {
    if (!ps) {
        return -1;
    }
    pthread_mutex_lock(&ps->mu);
    int dup_fd = -1;
    if (atomic_load(&ps->open) && ps->pw_fd >= 0) {
        dup_fd = fcntl(ps->pw_fd, F_DUPFD_CLOEXEC, 0);
    }
    pthread_mutex_unlock(&ps->mu);
    return dup_fd;
}

int tr_portal_session_open_pw_fd(tr_portal_session_t *ps) {
    if (!ps) {
        return -1;
    }
    pthread_mutex_lock(&ps->mu);
    int fd = -1;
    if (atomic_load(&ps->open)) {
        if (!ps->is_virtual && ps->pw_fd >= 0) {
            fd = ps->pw_fd;
            ps->pw_fd = -1;
        }
#ifdef TAILREMOTE_HAS_SDBUS
        else if (ps->bus && ps->session_handle[0]) {
            fd = portal_step_open_pw_remote(ps->bus, ps->session_handle);
        }
#endif
    }
    pthread_mutex_unlock(&ps->mu);
    return fd;
}

uint32_t tr_portal_session_stream_node_id(const tr_portal_session_t *ps) {
    if (!ps) return 0u;
    return ps->stream_node_id;
}

void tr_portal_session_stream_size(const tr_portal_session_t *ps, uint32_t *w, uint32_t *h) {
    if (!ps) {
        if (w) *w = 0u;
        if (h) *h = 0u;
        return;
    }
    uint64_t packed = atomic_load(&ps->stream_size_packed);
    if (w) *w = (uint32_t)(packed >> 32);
    if (h) *h = (uint32_t)(packed & 0xffffffffu);
}

void tr_portal_session_update_stream_size(tr_portal_session_t *ps, uint32_t w, uint32_t h) {
    if (!ps || w == 0u || h == 0u) {
        return;
    }
    uint64_t expected = 0u;
    atomic_compare_exchange_strong(&ps->stream_size_packed, &expected, pack_stream_size(w, h));
}

void tr_portal_session_set_logical_size(tr_portal_session_t *ps, uint32_t w, uint32_t h) {
    if (!ps || w == 0u || h == 0u) {
        return;
    }
    atomic_store(&ps->stream_size_packed, pack_stream_size(w, h));
}

bool tr_portal_session_is_open(const tr_portal_session_t *ps) {
    if (!ps) return false;
    return atomic_load(&ps->open);
}

bool tr_portal_session_is_virtual(const tr_portal_session_t *ps) {
    if (!ps) return false;
    return ps->is_virtual;
}

const tr_portal_input_ops_t *tr_portal_session_input_ops(const tr_portal_session_t *ps) {
    if (!ps) return NULL;
    return ps->base.ops;
}
