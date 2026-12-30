#include "tr_input_wayland_internal.h"

static void destroy_output_proxy(tr_input_output_t *e) {
    if (!e) {
        return;
    }
    if (e->xdg_output) {
        zxdg_output_v1_destroy(e->xdg_output);
        e->xdg_output = NULL;
    }
    if (!e->output) {
        return;
    }
    if (e->version >= 3u) {
        wl_output_release(e->output);
    } else {
        wl_output_destroy(e->output);
    }
    e->output = NULL;
    e->version = 0u;
}

static void output_handle_geometry(void *data, struct wl_output *o, int32_t x, int32_t y,
                                   int32_t pw, int32_t ph, int32_t subpixel,
                                   const char *make, const char *model, int32_t transform) {
    (void)data; (void)o; (void)x; (void)y; (void)pw; (void)ph;
    (void)subpixel; (void)make; (void)model; (void)transform;
}

static void output_handle_mode(void *data, struct wl_output *o, uint32_t flags,
                               int32_t w, int32_t h, int32_t refresh) {
    (void)data; (void)o; (void)flags; (void)w; (void)h; (void)refresh;
}

static void output_handle_done(void *data, struct wl_output *o) {
    (void)data; (void)o;
}

static void output_handle_scale(void *data, struct wl_output *o, int32_t factor) {
    (void)data; (void)o; (void)factor;
}

#ifdef WL_OUTPUT_NAME_SINCE_VERSION
static void output_handle_name(void *data, struct wl_output *o, const char *name) {
    (void)o;
    tr_input_output_t *entry = (tr_input_output_t *)data;
    if (!entry || !entry->in_use || !entry->owner || !name) {
        return;
    }
    snprintf(entry->name, sizeof(entry->name), "%s", name);
    entry->owner->outputs_dirty = true;
}

static void output_handle_description(void *data, struct wl_output *o, const char *desc) {
    (void)data; (void)o; (void)desc;
}
#endif

static const struct wl_output_listener k_output_listener = {
    .geometry    = output_handle_geometry,
    .mode        = output_handle_mode,
    .done        = output_handle_done,
    .scale       = output_handle_scale,
#ifdef WL_OUTPUT_NAME_SINCE_VERSION
    .name        = output_handle_name,
    .description = output_handle_description,
#endif
};

static void xdg_output_handle_logical_position(void *data, struct zxdg_output_v1 *xo,
                                               int32_t x, int32_t y) {
    (void)data; (void)xo; (void)x; (void)y;
}

static void xdg_output_handle_logical_size(void *data, struct zxdg_output_v1 *xo,
                                           int32_t w, int32_t h) {
    (void)data; (void)xo; (void)w; (void)h;
}

static void xdg_output_handle_done(void *data, struct zxdg_output_v1 *xo) {
    (void)data; (void)xo;
}

static void xdg_output_handle_name(void *data, struct zxdg_output_v1 *xo, const char *name) {
    (void)xo;
    tr_input_output_t *entry = (tr_input_output_t *)data;
    if (!entry || !entry->in_use || !entry->owner || !name) {
        return;
    }
    snprintf(entry->xdg_name, sizeof(entry->xdg_name), "%s", name);
    entry->owner->outputs_dirty = true;
}

static void xdg_output_handle_description(void *data, struct zxdg_output_v1 *xo,
                                          const char *desc) {
    (void)data; (void)xo; (void)desc;
}

static const struct zxdg_output_v1_listener k_xdg_output_listener = {
    .logical_position = xdg_output_handle_logical_position,
    .logical_size     = xdg_output_handle_logical_size,
    .done             = xdg_output_handle_done,
    .name             = xdg_output_handle_name,
    .description      = xdg_output_handle_description,
};

static void attach_xdg_output_locked(struct tr_input *in, tr_input_output_t *e) {
    if (!in || !in->xdg_output_mgr || !e || !e->in_use || !e->output || e->xdg_output) {
        return;
    }
    e->xdg_output = zxdg_output_manager_v1_get_xdg_output(in->xdg_output_mgr, e->output);
    if (e->xdg_output) {
        zxdg_output_v1_add_listener(e->xdg_output, &k_xdg_output_listener, e);
        in->new_output_added = true;
    }
}

void tr_input_bind_output_locked(struct tr_input *in, struct wl_registry *registry,
                                 uint32_t name, uint32_t version) {
    for (size_t i = 0; i < TR_INPUT_MAX_OUTPUTS; ++i) {
        if (!in->outputs[i].in_use) {
#ifdef WL_OUTPUT_NAME_SINCE_VERSION
            uint32_t max_ver = 4u;
#else
            uint32_t max_ver = 3u;
#endif
            uint32_t v = version < max_ver ? version : max_ver;
            tr_input_output_t *e = &in->outputs[i];
            memset(e, 0, sizeof(*e));
            e->in_use = true;
            e->owner = in;
            e->global_name = name;
            e->version = v;
            e->output = (struct wl_output *)wl_registry_bind(
                registry, name, &wl_output_interface, v);
            if (e->output) {
                wl_output_add_listener(e->output, &k_output_listener, e);
                in->new_output_added = true;
                in->outputs_dirty = true;
                attach_xdg_output_locked(in, e);
            } else {
                e->in_use = false;
            }
            break;
        }
    }
}

void tr_input_bind_xdg_output_mgr_locked(struct tr_input *in, struct wl_registry *registry,
                                         uint32_t name, uint32_t version) {
    if (!in || in->xdg_output_mgr) {
        return;
    }
    uint32_t v = version < 3u ? version : 3u;
    in->xdg_output_mgr = (struct zxdg_output_manager_v1 *)wl_registry_bind(
        registry, name, &zxdg_output_manager_v1_interface, v);
    if (in->xdg_output_mgr) {
        for (size_t i = 0; i < TR_INPUT_MAX_OUTPUTS; ++i) {
            attach_xdg_output_locked(in, &in->outputs[i]);
        }
    }
}

void tr_input_remove_output_locked(struct tr_input *in, uint32_t name,
                                   void (*on_bound_removed)(struct tr_input *)) {
    if (!in) {
        return;
    }
    for (size_t i = 0; i < TR_INPUT_MAX_OUTPUTS; ++i) {
        tr_input_output_t *e = &in->outputs[i];
        if (e->in_use && e->global_name == name) {
            if (in->bound_to_output && in->bound_output_global == name && on_bound_removed) {
                on_bound_removed(in);
            }
            destroy_output_proxy(e);
            e->in_use = false;
            e->global_name = 0u;
            e->name[0] = '\0';
            e->xdg_name[0] = '\0';
            in->outputs_dirty = true;
            break;
        }
    }
}

tr_input_output_t *tr_input_find_target_output_locked(struct tr_input *in) {
    if (!in || !in->target_output_name[0]) {
        return NULL;
    }
    for (size_t i = 0; i < TR_INPUT_MAX_OUTPUTS; ++i) {
        tr_input_output_t *e = &in->outputs[i];
        if (!e->in_use || !e->output) {
            continue;
        }
        char synth[64];
        const char *eff = e->name[0] ? e->name : e->xdg_name;
        if (!eff[0]) {
            snprintf(synth, sizeof(synth), "wl_output-%u", e->global_name);
            eff = synth;
        }
        if (strcmp(eff, in->target_output_name) == 0) {
            return e;
        }
    }
    return NULL;
}

void tr_input_destroy_outputs_locked(struct tr_input *in) {
    if (!in) {
        return;
    }
    for (size_t i = 0; i < TR_INPUT_MAX_OUTPUTS; ++i) {
        if (in->outputs[i].in_use) {
            destroy_output_proxy(&in->outputs[i]);
            in->outputs[i].in_use = false;
        }
    }
    if (in->xdg_output_mgr) {
        zxdg_output_manager_v1_destroy(in->xdg_output_mgr);
        in->xdg_output_mgr = NULL;
    }
}
