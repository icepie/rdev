#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "tr_portal_internal.h"
#ifdef TAILREMOTE_HAS_X11
#include "x11/tr_x11.h"
#endif
#include "xdg-output-unstable-v1-client-protocol.h"

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <unistd.h>
#include <wayland-client.h>

enum {
    TR_PORTAL_MAX_OUTPUTS = 16,
    TR_PORTAL_POLL_MS     = 500,
};

typedef struct {
    bool has_wlr_screencopy;
} wl_probe_state_t;

static void probe_registry_global(void *data, struct wl_registry *reg,
                                  uint32_t name, const char *iface, uint32_t version) {
    (void)reg;
    (void)name;
    (void)version;
    wl_probe_state_t *st = (wl_probe_state_t *)data;
    if (strcmp(iface, "zwlr_screencopy_manager_v1") == 0) {
        st->has_wlr_screencopy = true;
    }
}

static void probe_registry_remove(void *data, struct wl_registry *reg, uint32_t name) {
    (void)data;
    (void)reg;
    (void)name;
}

static const struct wl_registry_listener k_probe_registry_listener = {
    .global        = probe_registry_global,
    .global_remove = probe_registry_remove,
};

tr_capture_backend_t tr_capture_select_backend(bool has_wlr_screencopy, bool has_wayland) {
    if (!has_wayland) {
        return TR_CAPTURE_BACKEND_NONE;
    }
    return has_wlr_screencopy ? TR_CAPTURE_BACKEND_WLR : TR_CAPTURE_BACKEND_PORTAL;
}

tr_capture_backend_t tr_capture_detect_backend(void) {
#ifdef TAILREMOTE_HAS_X11
    if (tr_x11_active()) return TR_CAPTURE_BACKEND_X11;
#endif
    struct wl_display *dpy = wl_display_connect(NULL);
    if (!dpy) {
        return TR_CAPTURE_BACKEND_NONE;
    }
    wl_probe_state_t st;
    memset(&st, 0, sizeof(st));
    struct wl_registry *reg = wl_display_get_registry(dpy);
    if (reg) {
        wl_registry_add_listener(reg, &k_probe_registry_listener, &st);
        wl_display_roundtrip(dpy);
        wl_registry_destroy(reg);
    }
    wl_display_disconnect(dpy);
    return tr_capture_select_backend(st.has_wlr_screencopy, true);
}

int tr_portal_match_output(const tr_portal_output_info_t *outputs,
                           int count,
                           const char *mapping_id,
                           bool has_pos,
                           int32_t pos_x,
                           int32_t pos_y) {
    if (!outputs || count <= 0) {
        return -1;
    }
    if (mapping_id && mapping_id[0]) {
        for (int i = 0; i < count; ++i) {
            if ((outputs[i].name && strcmp(outputs[i].name, mapping_id) == 0) ||
                (outputs[i].xdg_name && strcmp(outputs[i].xdg_name, mapping_id) == 0)) {
                return i;
            }
        }
    }
    if (has_pos) {
        for (int i = 0; i < count; ++i) {
            if (outputs[i].has_logical_pos &&
                outputs[i].logical_x == pos_x &&
                outputs[i].logical_y == pos_y) {
                return i;
            }
        }
    }
    if (count == 1) {
        return 0;
    }
    return -1;
}

typedef struct wl_mon wl_mon_t;

typedef struct {
    wl_mon_t              *mon;
    bool                   used;
    struct wl_output      *output;
    struct zxdg_output_v1 *xdg_output;
    uint32_t               global_name;
    uint32_t               version;
    char                   name[64];
    char                   xdg_name[64];
    bool                   has_logical_pos;
    int32_t                logical_x;
    int32_t                logical_y;
    bool                   has_logical_size;
    int32_t                logical_w;
    int32_t                logical_h;
} wl_mon_entry_t;

struct wl_mon {
    tr_portal_session_t           *ps;
    struct wl_display             *dpy;
    struct wl_registry            *reg;
    struct zxdg_output_manager_v1 *xdg_mgr;
    wl_mon_entry_t                 entries[TR_PORTAL_MAX_OUTPUTS];
    uint32_t                       matched_global_name;
};

static void mon_sync_logical_size(wl_mon_t *mon) {
    if (!mon || !mon->ps) {
        return;
    }
    wl_mon_entry_t *matched = NULL;
    if (mon->matched_global_name != 0u) {
        for (int i = 0; i < TR_PORTAL_MAX_OUTPUTS; ++i) {
            if (mon->entries[i].used &&
                mon->entries[i].global_name == mon->matched_global_name) {
                matched = &mon->entries[i];
                break;
            }
        }
        if (!matched) {
            mon->matched_global_name = 0u;
        }
    }

    if (!matched) {
        tr_portal_output_info_t infos[TR_PORTAL_MAX_OUTPUTS];
        int slots[TR_PORTAL_MAX_OUTPUTS];
        int count = 0;
        for (int i = 0; i < TR_PORTAL_MAX_OUTPUTS; ++i) {
            const wl_mon_entry_t *e = &mon->entries[i];
            if (!e->used) {
                continue;
            }
            infos[count].name = e->name;
            infos[count].xdg_name = e->xdg_name;
            infos[count].has_logical_pos = e->has_logical_pos;
            infos[count].logical_x = e->logical_x;
            infos[count].logical_y = e->logical_y;
            infos[count].has_logical_size = e->has_logical_size;
            infos[count].logical_w = e->logical_w;
            infos[count].logical_h = e->logical_h;
            slots[count] = i;
            count++;
        }

        int idx = tr_portal_match_output(infos, count,
                                         mon->ps->mapping_id,
                                         mon->ps->has_stream_pos,
                                         mon->ps->stream_x,
                                         mon->ps->stream_y);
        if (idx >= 0) {
            matched = &mon->entries[slots[idx]];
            mon->matched_global_name = matched->global_name;
        }
    }

    if (matched && matched->has_logical_size &&
        matched->logical_w > 0 && matched->logical_h > 0) {
        tr_portal_session_set_logical_size(mon->ps,
                                           (uint32_t)matched->logical_w,
                                           (uint32_t)matched->logical_h);
    }
}

static void mon_wl_geometry(void *data, struct wl_output *o, int32_t x, int32_t y,
                            int32_t pw, int32_t ph, int32_t subpixel,
                            const char *make, const char *model, int32_t transform) {
    (void)data; (void)o; (void)x; (void)y; (void)pw; (void)ph;
    (void)subpixel; (void)make; (void)model; (void)transform;
}

static void mon_wl_mode(void *data, struct wl_output *o, uint32_t flags,
                        int32_t w, int32_t h, int32_t refresh) {
    (void)data; (void)o; (void)flags; (void)w; (void)h; (void)refresh;
}

static void mon_wl_done(void *data, struct wl_output *o) {
    (void)o;
    wl_mon_entry_t *e = (wl_mon_entry_t *)data;
    if (e && e->used) {
        mon_sync_logical_size(e->mon);
    }
}

static void mon_wl_scale(void *data, struct wl_output *o, int32_t factor) {
    (void)data; (void)o; (void)factor;
}

#ifdef WL_OUTPUT_NAME_SINCE_VERSION
static void mon_wl_name(void *data, struct wl_output *o, const char *name) {
    (void)o;
    wl_mon_entry_t *e = (wl_mon_entry_t *)data;
    if (e && name) {
        snprintf(e->name, sizeof(e->name), "%s", name);
    }
}

static void mon_wl_description(void *data, struct wl_output *o, const char *desc) {
    (void)data; (void)o; (void)desc;
}
#endif

static const struct wl_output_listener k_mon_wl_output_listener = {
    .geometry    = mon_wl_geometry,
    .mode        = mon_wl_mode,
    .done        = mon_wl_done,
    .scale       = mon_wl_scale,
#ifdef WL_OUTPUT_NAME_SINCE_VERSION
    .name        = mon_wl_name,
    .description = mon_wl_description,
#endif
};

static void mon_xdg_logical_position(void *data, struct zxdg_output_v1 *xo,
                                     int32_t x, int32_t y) {
    (void)xo;
    wl_mon_entry_t *e = (wl_mon_entry_t *)data;
    if (!e) return;
    e->logical_x = x;
    e->logical_y = y;
    e->has_logical_pos = true;
}

static void mon_xdg_logical_size(void *data, struct zxdg_output_v1 *xo,
                                 int32_t w, int32_t h) {
    (void)xo;
    wl_mon_entry_t *e = (wl_mon_entry_t *)data;
    if (!e) return;
    e->logical_w = w;
    e->logical_h = h;
    e->has_logical_size = (w > 0 && h > 0);
    if (e->used) {
        mon_sync_logical_size(e->mon);
    }
}

static void mon_xdg_done(void *data, struct zxdg_output_v1 *xo) {
    (void)xo;
    wl_mon_entry_t *e = (wl_mon_entry_t *)data;
    if (e && e->used) {
        mon_sync_logical_size(e->mon);
    }
}

static void mon_xdg_name(void *data, struct zxdg_output_v1 *xo, const char *name) {
    (void)xo;
    wl_mon_entry_t *e = (wl_mon_entry_t *)data;
    if (e && name) {
        snprintf(e->xdg_name, sizeof(e->xdg_name), "%s", name);
    }
}

static void mon_xdg_description(void *data, struct zxdg_output_v1 *xo, const char *desc) {
    (void)data; (void)xo; (void)desc;
}

static const struct zxdg_output_v1_listener k_mon_xdg_output_listener = {
    .logical_position = mon_xdg_logical_position,
    .logical_size     = mon_xdg_logical_size,
    .done             = mon_xdg_done,
    .name             = mon_xdg_name,
    .description      = mon_xdg_description,
};

static void mon_attach_xdg_output(wl_mon_t *mon, wl_mon_entry_t *e) {
    if (!mon || !mon->xdg_mgr || !e || !e->used || !e->output || e->xdg_output) {
        return;
    }
    e->xdg_output = zxdg_output_manager_v1_get_xdg_output(mon->xdg_mgr, e->output);
    if (e->xdg_output) {
        zxdg_output_v1_add_listener(e->xdg_output, &k_mon_xdg_output_listener, e);
    }
}

static void mon_registry_global(void *data, struct wl_registry *reg,
                                uint32_t name, const char *iface, uint32_t version) {
    wl_mon_t *mon = (wl_mon_t *)data;
    if (strcmp(iface, wl_output_interface.name) == 0) {
        for (int i = 0; i < TR_PORTAL_MAX_OUTPUTS; ++i) {
            if (!mon->entries[i].used) {
#ifdef WL_OUTPUT_NAME_SINCE_VERSION
                uint32_t max_ver = 4u;
#else
                uint32_t max_ver = 3u;
#endif
                uint32_t bind_ver = version < max_ver ? version : max_ver;
                wl_mon_entry_t *e = &mon->entries[i];
                memset(e, 0, sizeof(*e));
                e->mon = mon;
                e->used = true;
                e->global_name = name;
                e->version = bind_ver;
                e->output = (struct wl_output *)
                    wl_registry_bind(reg, name, &wl_output_interface, bind_ver);
                if (e->output) {
                    wl_output_add_listener(e->output, &k_mon_wl_output_listener, e);
                    mon_attach_xdg_output(mon, e);
                } else {
                    e->used = false;
                }
                break;
            }
        }
    } else if (strcmp(iface, zxdg_output_manager_v1_interface.name) == 0 && !mon->xdg_mgr) {
        uint32_t bind_ver = version < 3u ? version : 3u;
        mon->xdg_mgr = (struct zxdg_output_manager_v1 *)
            wl_registry_bind(reg, name, &zxdg_output_manager_v1_interface, bind_ver);
        if (mon->xdg_mgr) {
            for (int i = 0; i < TR_PORTAL_MAX_OUTPUTS; ++i) {
                mon_attach_xdg_output(mon, &mon->entries[i]);
            }
        }
    }
}

static void mon_registry_remove(void *data, struct wl_registry *reg, uint32_t name) {
    (void)reg;
    wl_mon_t *mon = (wl_mon_t *)data;
    for (int i = 0; i < TR_PORTAL_MAX_OUTPUTS; ++i) {
        wl_mon_entry_t *e = &mon->entries[i];
        if (e->used && e->global_name == name) {
            if (e->xdg_output) {
                zxdg_output_v1_destroy(e->xdg_output);
                e->xdg_output = NULL;
            }
            if (e->output) {
                if (e->version >= 3u) {
                    wl_output_release(e->output);
                } else {
                    wl_output_destroy(e->output);
                }
                e->output = NULL;
            }
            e->used = false;
            if (mon->matched_global_name == name) {
                mon->matched_global_name = 0u;
            }
            break;
        }
    }
}

static const struct wl_registry_listener k_mon_registry_listener = {
    .global        = mon_registry_global,
    .global_remove = mon_registry_remove,
};

static void wl_monitor_cleanup(wl_mon_t *mon) {
    if (!mon) {
        return;
    }
    for (int i = 0; i < TR_PORTAL_MAX_OUTPUTS; ++i) {
        wl_mon_entry_t *e = &mon->entries[i];
        if (e->xdg_output) {
            zxdg_output_v1_destroy(e->xdg_output);
            e->xdg_output = NULL;
        }
        if (e->output) {
            if (e->version >= 3u) {
                wl_output_release(e->output);
            } else {
                wl_output_destroy(e->output);
            }
            e->output = NULL;
        }
        e->used = false;
    }
    if (mon->xdg_mgr) {
        zxdg_output_manager_v1_destroy(mon->xdg_mgr);
        mon->xdg_mgr = NULL;
    }
    if (mon->reg) {
        wl_registry_destroy(mon->reg);
        mon->reg = NULL;
    }
    if (mon->dpy) {
        wl_display_disconnect(mon->dpy);
        mon->dpy = NULL;
    }
}

static void wl_monitor_init(wl_mon_t *mon, tr_portal_session_t *ps) {
    memset(mon, 0, sizeof(*mon));
    mon->ps = ps;
    mon->dpy = wl_display_connect(NULL);
    if (!mon->dpy) {
        return;
    }
    mon->reg = wl_display_get_registry(mon->dpy);
    if (!mon->reg) {
        wl_monitor_cleanup(mon);
        return;
    }
    wl_registry_add_listener(mon->reg, &k_mon_registry_listener, mon);
    if (wl_display_flush(mon->dpy) < 0 && errno != EAGAIN) {
        wl_monitor_cleanup(mon);
    }
}

static void *portal_monitor_thread_main(void *arg) {
    tr_portal_session_t *ps = (tr_portal_session_t *)arg;
    wl_mon_t wl;
    memset(&wl, 0, sizeof(wl));
    if (!ps->is_virtual) {
        wl_monitor_init(&wl, ps);
    }

    while (!atomic_load(&ps->monitor_stop) && atomic_load(&ps->open)) {
        int eis_fd = -1;
        int bus_fd = -1;
        short bus_events = 0;
        bool notify_closed = false;

#ifdef TAILREMOTE_HAS_SDBUS
        pthread_mutex_lock(&ps->mu);
        tr_portal_eis_dispatch(ps);
        eis_fd = tr_portal_eis_fd(ps);
        if (ps->bus && atomic_load(&ps->open)) {
            int pr = 0;
            while ((pr = sd_bus_process(ps->bus, NULL)) > 0) {
            }
            if (pr < 0) {
                atomic_store(&ps->open, false);
                ps->revoked = true;
                if (ps->pw_fd >= 0) {
                    close(ps->pw_fd);
                    ps->pw_fd = -1;
                }
                notify_closed = true;
            } else if (!atomic_load(&ps->open)) {
                notify_closed = ps->revoked;
            } else {
                bus_fd = sd_bus_get_fd(ps->bus);
                int ev = sd_bus_get_events(ps->bus);
                bus_events = (ev > 0) ? (short)(ev & (POLLIN | POLLOUT)) : POLLIN;
            }
        }
        pthread_mutex_unlock(&ps->mu);
#endif

        if (notify_closed) {
            tr_portal_session_notify_closed(ps);
            break;
        }
        if (!atomic_load(&ps->open) || atomic_load(&ps->monitor_stop)) {
            break;
        }

        int wl_fd = -1;
        bool wl_prepared = false;
        if (wl.dpy) {
            while (wl_display_prepare_read(wl.dpy) != 0) {
                if (wl_display_dispatch_pending(wl.dpy) < 0) {
                    wl_monitor_cleanup(&wl);
                    break;
                }
            }
            if (wl.dpy) {
                wl_prepared = true;
                if (wl_display_flush(wl.dpy) < 0 && errno != EAGAIN) {
                    wl_display_cancel_read(wl.dpy);
                    wl_prepared = false;
                    wl_monitor_cleanup(&wl);
                } else {
                    wl_fd = wl_display_get_fd(wl.dpy);
                }
            }
        }

        struct pollfd pfds[4];
        nfds_t nfds = 0;
        int idx_wake = -1;
        int idx_wl = -1;

        if (ps->monitor_wake_fd >= 0) {
            idx_wake = (int)nfds;
            pfds[nfds].fd = ps->monitor_wake_fd;
            pfds[nfds].events = POLLIN;
            pfds[nfds].revents = 0;
            nfds++;
        }
        if (eis_fd >= 0) {
            pfds[nfds++] = (struct pollfd){.fd = eis_fd, .events = POLLIN};
        }
        if (bus_fd >= 0) {
            pfds[nfds].fd = bus_fd;
            pfds[nfds].events = bus_events;
            pfds[nfds].revents = 0;
            nfds++;
        }
        if (wl_fd >= 0) {
            idx_wl = (int)nfds;
            pfds[nfds].fd = wl_fd;
            pfds[nfds].events = POLLIN;
            pfds[nfds].revents = 0;
            nfds++;
        }

        int rc = poll(pfds, nfds, TR_PORTAL_POLL_MS);
        if (wl_prepared) {
            if (rc > 0 && idx_wl >= 0 &&
                (pfds[idx_wl].revents & (POLLIN | POLLERR | POLLHUP))) {
                if (wl_display_read_events(wl.dpy) < 0 ||
                    wl_display_dispatch_pending(wl.dpy) < 0) {
                    wl_monitor_cleanup(&wl);
                }
            } else {
                wl_display_cancel_read(wl.dpy);
            }
        }

        if (rc > 0 && idx_wake >= 0 && (pfds[idx_wake].revents & POLLIN)) {
            uint64_t val = 0;
            ssize_t n = read(ps->monitor_wake_fd, &val, sizeof(val));
            (void)n;
            if (atomic_load(&ps->monitor_stop)) {
                break;
            }
        }
    }

    wl_monitor_cleanup(&wl);
    return NULL;
}

void tr_portal_monitor_start(tr_portal_session_t *ps) {
    if (!ps) {
        return;
    }
    int efd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (efd < 0) {
        return;
    }
    ps->monitor_wake_fd = efd;
    atomic_store(&ps->monitor_stop, false);
    if (pthread_create(&ps->monitor_thread, NULL, portal_monitor_thread_main, ps) == 0) {
        ps->monitor_started = true;
    } else {
        close(ps->monitor_wake_fd);
        ps->monitor_wake_fd = -1;
    }
}

void tr_portal_monitor_wake(tr_portal_session_t *ps) {
    if (!ps || ps->monitor_wake_fd < 0) {
        return;
    }
    uint64_t one = 1;
    ssize_t n = write(ps->monitor_wake_fd, &one, sizeof(one));
    (void)n;
}

void tr_portal_monitor_stop(tr_portal_session_t *ps) {
    if (!ps) {
        return;
    }
    atomic_store(&ps->monitor_stop, true);
    tr_portal_monitor_wake(ps);
    pthread_mutex_lock(&ps->monitor_join_mu);
    if (ps->monitor_started && !ps->monitor_joined) {
        pthread_join(ps->monitor_thread, NULL);
        ps->monitor_joined = true;
    }
    pthread_mutex_unlock(&ps->monitor_join_mu);
}

void tr_portal_session_notify_closed(tr_portal_session_t *ps) {
    if (!ps) {
        return;
    }
    pthread_mutex_lock(&ps->cb_mu);
    if (!ps->closed_notified) {
        ps->closed_notified = true;
        for (int i = 0; i < TR_PORTAL_MAX_CLOSED_CBS; ++i) {
            tr_portal_closed_cb cb = ps->closed_cbs[i].cb;
            void *ud = ps->closed_cbs[i].userdata;
            ps->closed_cbs[i].cb = NULL;
            ps->closed_cbs[i].userdata = NULL;
            if (cb) {
                cb(ud);
            }
        }
    }
    pthread_mutex_unlock(&ps->cb_mu);
}

void tr_portal_session_add_closed_cb(tr_portal_session_t *ps,
                                     tr_portal_closed_cb cb,
                                     void *userdata) {
    if (!ps || !cb) {
        return;
    }
    pthread_mutex_lock(&ps->cb_mu);
    if (!atomic_load(&ps->open)) {
        cb(userdata);
        pthread_mutex_unlock(&ps->cb_mu);
        return;
    }
    int free_idx = -1;
    for (int i = 0; i < TR_PORTAL_MAX_CLOSED_CBS; ++i) {
        if (ps->closed_cbs[i].cb == cb && ps->closed_cbs[i].userdata == userdata) {
            pthread_mutex_unlock(&ps->cb_mu);
            return;
        }
        if (free_idx < 0 && ps->closed_cbs[i].cb == NULL) {
            free_idx = i;
        }
    }
    if (free_idx >= 0) {
        ps->closed_cbs[free_idx].cb = cb;
        ps->closed_cbs[free_idx].userdata = userdata;
    }
    pthread_mutex_unlock(&ps->cb_mu);
}

void tr_portal_session_remove_closed_cb(tr_portal_session_t *ps,
                                        tr_portal_closed_cb cb,
                                        void *userdata) {
    if (!ps || !cb) {
        return;
    }
    pthread_mutex_lock(&ps->cb_mu);
    for (int i = 0; i < TR_PORTAL_MAX_CLOSED_CBS; ++i) {
        if (ps->closed_cbs[i].cb == cb && ps->closed_cbs[i].userdata == userdata) {
            ps->closed_cbs[i].cb = NULL;
            ps->closed_cbs[i].userdata = NULL;
            break;
        }
    }
    pthread_mutex_unlock(&ps->cb_mu);
}
