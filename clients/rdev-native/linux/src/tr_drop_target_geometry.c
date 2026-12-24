#include "tr_drop_target_internal.h"

static void parse_int_pair(const tr_jv_t *arr, int *a_out, int *b_out) {
    if (tr_jv_is_arr(arr) && tr_jv_len(arr) >= 2) {
        *a_out = (int)tr_jv_i64(tr_jv_at(arr, 0), 0);
        *b_out = (int)tr_jv_i64(tr_jv_at(arr, 1), 0);
    }
}

static int parse_object_id(const tr_jv_t *obj) {
    return tr_jv_is_obj(obj) ? (int)tr_jv_i64(tr_jv_get(obj, "id"), 0) : 0;
}

static bool parse_monitor_obj(const tr_jv_t *obj, hypr_monitor_t *m) {
    if (!tr_jv_is_obj(obj)) {
        return false;
    }
    memset(m, 0, sizeof(*m));
    m->id = (int)tr_jv_i64(tr_jv_get(obj, "id"), 0);
    snprintf(m->name, sizeof(m->name), "%s", tr_jv_str(tr_jv_get(obj, "name"), ""));
    m->x = (int)tr_jv_i64(tr_jv_get(obj, "x"), 0);
    m->y = (int)tr_jv_i64(tr_jv_get(obj, "y"), 0);
    m->width = (int)tr_jv_i64(tr_jv_get(obj, "width"), 0);
    m->height = (int)tr_jv_i64(tr_jv_get(obj, "height"), 0);
    m->scale = tr_jv_num(tr_jv_get(obj, "scale"), 1.0);
    m->transform = (int)tr_jv_i64(tr_jv_get(obj, "transform"), 0);
    m->focused = tr_jv_bool(tr_jv_get(obj, "focused"), false);
    m->active_workspace_id = parse_object_id(tr_jv_get(obj, "activeWorkspace"));
    m->special_workspace_id = parse_object_id(tr_jv_get(obj, "specialWorkspace"));
    return true;
}

bool tr_hypr_select_monitor(const tr_jv_t *monitors_arr, const char *display_id, hypr_monitor_t *out) {
    if (!tr_jv_is_arr(monitors_arr)) {
        return false;
    }

    bool have_first = false;
    hypr_monitor_t first;
    bool have_focused = false;
    hypr_monitor_t focused;

    size_t n = tr_jv_len(monitors_arr);
    for (size_t i = 0; i < n; ++i) {
        hypr_monitor_t m;
        if (!parse_monitor_obj(tr_jv_at(monitors_arr, i), &m)) {
            continue;
        }
        if (!have_first) {
            first = m;
            have_first = true;
        }
        if (m.focused && !have_focused) {
            focused = m;
            have_focused = true;
        }
        if (display_id && display_id[0] != '\0') {
            char id_str[32];
            snprintf(id_str, sizeof(id_str), "%d", m.id);
            if (strcmp(m.name, display_id) == 0 || strcmp(id_str, display_id) == 0) {
                *out = m;
                return true;
            }
        }
    }

    if (have_focused) {
        *out = focused;
        return true;
    }
    if (have_first) {
        *out = first;
        return true;
    }
    return false;
}

void tr_hypr_monitor_logical_size(const hypr_monitor_t *mon, double *out_w, double *out_h) {
    const double scale = (mon->scale > 0.05) ? mon->scale : 1.0;
    const bool rotated = (mon->transform & 1) != 0;
    *out_w = (double)(rotated ? mon->height : mon->width) / scale;
    *out_h = (double)(rotated ? mon->width : mon->height) / scale;
}

static bool parse_client_obj(const tr_jv_t *obj, hypr_client_t *c) {
    if (!tr_jv_is_obj(obj)) {
        return false;
    }
    memset(c, 0, sizeof(*c));
    snprintf(c->address, sizeof(c->address), "%s", tr_jv_str(tr_jv_get(obj, "address"), ""));
    c->monitor_id = (int)tr_jv_i64(tr_jv_get(obj, "monitor"), -1);
    parse_int_pair(tr_jv_get(obj, "at"), &c->x, &c->y);
    parse_int_pair(tr_jv_get(obj, "size"), &c->w, &c->h);
    c->workspace_id = parse_object_id(tr_jv_get(obj, "workspace"));
    c->mapped = tr_jv_bool(tr_jv_get(obj, "mapped"), false);
    c->hidden = tr_jv_bool(tr_jv_get(obj, "hidden"), false);
    c->floating = tr_jv_bool(tr_jv_get(obj, "floating"), false);
    c->pinned = tr_jv_bool(tr_jv_get(obj, "pinned"), false);

    const tr_jv_t *fs = tr_jv_get(obj, "fullscreen");
    if (tr_jv_is_num(fs)) {
        c->fullscreen = (int)tr_jv_i64(fs, 0);
    } else if (tr_jv_is_bool(fs)) {
        c->fullscreen = tr_jv_bool(fs, false) ? 1 : 0;
    }

    c->focus_history_id = (int)tr_jv_i64(tr_jv_get(obj, "focusHistoryID"), INT_MAX);
    c->pid = (int)tr_jv_i64(tr_jv_get(obj, "pid"), 0);
    snprintf(c->cls, sizeof(c->cls), "%s", tr_jv_str(tr_jv_get(obj, "class"), ""));
    snprintf(c->title, sizeof(c->title), "%s", tr_jv_str(tr_jv_get(obj, "title"), ""));
    return true;
}

void tr_hypr_collect_visible_workspaces(const tr_jv_t *monitors_arr, hypr_visible_ws_t *out) {
    memset(out, 0, sizeof(*out));
    if (!tr_jv_is_arr(monitors_arr)) {
        return;
    }
    size_t n = tr_jv_len(monitors_arr);
    for (size_t i = 0; i < n; ++i) {
        hypr_monitor_t m;
        if (!parse_monitor_obj(tr_jv_at(monitors_arr, i), &m)) {
            continue;
        }
        if (m.active_workspace_id != 0 && out->ws_n < 32) {
            out->ws_ids[out->ws_n++] = m.active_workspace_id;
        }
        if (m.special_workspace_id != 0 && out->sp_n < 32) {
            out->sp_ids[out->sp_n++] = m.special_workspace_id;
        }
    }
}

static bool ws_in_list(int ws_id, const int *list, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        if (list[i] == ws_id) return true;
    }
    return false;
}

bool tr_hypr_client_visible_on_monitor(const hypr_client_t *c, const hypr_monitor_t *mon,
                                       const hypr_visible_ws_t *vis) {
    if (!c->mapped || c->hidden || c->w <= 0 || c->h <= 0) {
        return false;
    }
    if (c->pinned) {
        return true;
    }
    if (c->floating && vis) {
        if (ws_in_list(c->workspace_id, vis->sp_ids, vis->sp_n) ||
            ws_in_list(c->workspace_id, vis->ws_ids, vis->ws_n)) {
            return true;
        }
    }
    if (mon->special_workspace_id != 0 && c->workspace_id == mon->special_workspace_id) {
        return true;
    }
    return c->workspace_id == mon->active_workspace_id;
}

static int client_z_rank(const hypr_client_t *c, const hypr_monitor_t *mon,
                         const hypr_visible_ws_t *vis) {
    if (c->pinned) return 6;
    if ((mon->special_workspace_id != 0 && c->workspace_id == mon->special_workspace_id) ||
        (c->floating && vis && ws_in_list(c->workspace_id, vis->sp_ids, vis->sp_n))) {
        if (c->fullscreen != 0) return 5;
        return c->floating ? 4 : 3;
    }
    if (c->fullscreen != 0) return 2;
    return c->floating ? 1 : 0;
}

bool tr_hypr_find_client_by_address(const tr_jv_t *clients_arr, const char *address, hypr_client_t *out) {
    if (!address || !address[0] || !tr_jv_is_arr(clients_arr)) {
        return false;
    }
    size_t n = tr_jv_len(clients_arr);
    for (size_t i = 0; i < n; ++i) {
        hypr_client_t c;
        if (!parse_client_obj(tr_jv_at(clients_arr, i), &c)) {
            continue;
        }
        if (c.address[0] != '\0' && strcmp(c.address, address) == 0) {
            *out = c;
            return true;
        }
    }
    return false;
}

bool tr_hypr_has_ambiguous_occluder(const tr_jv_t *clients_arr, const hypr_monitor_t *mon,
                                    const hypr_visible_ws_t *vis,
                                    const hypr_client_t *target,
                                    double px, double py) {
    if (!tr_jv_is_arr(clients_arr)) {
        return false;
    }
    const int target_rank = client_z_rank(target, mon, vis);
    size_t n = tr_jv_len(clients_arr);
    for (size_t i = 0; i < n; ++i) {
        hypr_client_t c;
        if (!parse_client_obj(tr_jv_at(clients_arr, i), &c)) {
            continue;
        }
        if (tr_hypr_client_visible_on_monitor(&c, mon, vis) &&
            (c.address[0] == '\0' || strcmp(c.address, target->address) != 0) &&
            px >= (double)c.x && px < (double)(c.x + c.w) &&
            py >= (double)c.y && py < (double)(c.y + c.h)) {
            int other_rank = client_z_rank(&c, mon, vis);
            if (other_rank >= target_rank || (target->fullscreen != 0 && c.floating)) {
                return true;
            }
        }
    }
    return false;
}

bool tr_hypr_find_monitor_containing_point(const tr_jv_t *monitors_arr, int px, int py,
                                           hypr_monitor_t *out) {
    if (!tr_jv_is_arr(monitors_arr)) {
        return false;
    }
    size_t n = tr_jv_len(monitors_arr);
    for (size_t i = 0; i < n; ++i) {
        hypr_monitor_t m;
        if (!parse_monitor_obj(tr_jv_at(monitors_arr, i), &m)) {
            continue;
        }
        double lw = 0.0, lh = 0.0;
        tr_hypr_monitor_logical_size(&m, &lw, &lh);
        const int mon_lw = (int)llround(lw);
        const int mon_lh = (int)llround(lh);
        if (mon_lw > 0 && mon_lh > 0 &&
            px >= m.x && px < m.x + mon_lw &&
            py >= m.y && py < m.y + mon_lh) {
            *out = m;
            return true;
        }
    }
    return false;
}

bool tr_hypr_hit_test_clients(const tr_jv_t *clients_arr, const hypr_monitor_t *mon,
                              const hypr_visible_ws_t *vis,
                              double px, double py,
                              hypr_client_t *best_out) {
    if (!tr_jv_is_arr(clients_arr)) {
        return false;
    }
    bool found = false;
    hypr_client_t best;

    size_t n = tr_jv_len(clients_arr);
    for (size_t i = 0; i < n; ++i) {
        hypr_client_t c;
        if (!parse_client_obj(tr_jv_at(clients_arr, i), &c)) {
            continue;
        }
        if (tr_hypr_client_visible_on_monitor(&c, mon, vis) &&
            px >= (double)c.x && px < (double)(c.x + c.w) &&
            py >= (double)c.y && py < (double)(c.y + c.h)) {
            if (!found) {
                best = c;
                found = true;
            } else {
                int r_new = client_z_rank(&c, mon, vis);
                int r_old = client_z_rank(&best, mon, vis);
                if (r_new > r_old ||
                    (r_new == r_old && c.focus_history_id < best.focus_history_id)) {
                    best = c;
                }
            }
        }
    }

    if (found) {
        *best_out = best;
    }
    return found;
}
