#include "tr_drop_target_internal.h"
#include "util/tr_hypr.h"

enum {
    TR_HYPR_TIMEOUT_MS = 1000,
    TR_HYPR_MAX_JSON   = 2 * 1024 * 1024, /* 2 MiB */
};

static tr_jv_t *run_hyprctl_json(const char *subcmd) {
    return tr_hypr_ctl_json(subcmd, TR_HYPR_TIMEOUT_MS, TR_HYPR_MAX_JSON);
}

/* ---------- Monitor & Client Parsing ---------- */
static bool eq_case_insensitive(const char *a, const char *b) {
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) {
            return false;
        }
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

static const char *file_manager_display_name(const char *cls) {
    if (!cls || !cls[0]) return NULL;
    static const struct {
        const char *cls;
        const char *label;
    } k_fms[] = {
        { "folio",              "Folio" },
        { "org.gnome.Nautilus", "Files" },
        { "nautilus",           "Files" },
        { "dolphin",            "Dolphin" },
        { "org.kde.dolphin",    "Dolphin" },
        { "thunar",             "Thunar" },
        { "pcmanfm",            "PCManFM" },
        { "pcmanfm-qt",         "PCManFM" },
        { "nemo",               "Nemo" },
    };
    for (size_t i = 0; i < sizeof(k_fms) / sizeof(k_fms[0]); ++i) {
        if (eq_case_insensitive(cls, k_fms[i].cls)) {
            return k_fms[i].label;
        }
    }
    return NULL;
}

static bool is_terminal_app(const char *cls) {
    if (!cls || !cls[0]) return false;
    static const char *const k_terms[] = {
        "foot",
        "footclient",
        "ghostty",
        "com.mitchellh.ghostty",
        "alacritty",
        "kitty",
        "wezterm",
        "org.wezfurlong.wezterm",
    };
    for (size_t i = 0; i < sizeof(k_terms) / sizeof(k_terms[0]); ++i) {
        if (eq_case_insensitive(cls, k_terms[i])) {
            return true;
        }
    }
    return false;
}

static bool validate_dir_under_home(const char *raw_path, const char *home_real,
                                    char *resolved_out, size_t cap) {
    if (!raw_path || !raw_path[0] || !home_real || !home_real[0]) {
        return false;
    }
    char real_buf[PATH_MAX];
    if (!realpath(raw_path, real_buf)) {
        return false;
    }
    struct stat st;
    if (stat(real_buf, &st) != 0 || !S_ISDIR(st.st_mode)) {
        return false;
    }
    const size_t hlen = strlen(home_real);
    if (strncmp(real_buf, home_real, hlen) != 0) {
        return false;
    }
    if (real_buf[hlen] != '\0' && real_buf[hlen] != '/') {
        return false;
    }
    if (strlen(real_buf) >= cap) {
        return false;
    }
    snprintf(resolved_out, cap, "%s", real_buf);
    return true;
}

static bool read_proc_cwd(int pid, const char *home_real, char *out, size_t cap) {
    if (pid <= 0) return false;
    char link_path[64];
    char target[PATH_MAX];
    snprintf(link_path, sizeof(link_path), "/proc/%d/cwd", pid);
    ssize_t n = readlink(link_path, target, sizeof(target) - 1);
    if (n <= 0) {
        return false;
    }
    target[n] = '\0';
    return validate_dir_under_home(target, home_real, out, cap);
}

static bool find_child_shell_cwd(int pid, int depth, const char *home_real,
                                 char *out, size_t cap) {
    if (pid <= 0 || depth > 2) {
        return false;
    }

    char task_dir_path[64];
    snprintf(task_dir_path, sizeof(task_dir_path), "/proc/%d/task", pid);
    DIR *dir = opendir(task_dir_path);
    if (!dir) {
        return false;
    }

    bool found = false;
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        if (ent->d_name[0] < '0' || ent->d_name[0] > '9') {
            continue;
        }
        char children_path[128];
        snprintf(children_path, sizeof(children_path), "/proc/%d/task/%.32s/children",
                 pid, ent->d_name);
        FILE *f = fopen(children_path, "r");
        if (!f) continue;

        int child_pid = 0;
        while (fscanf(f, "%d", &child_pid) == 1) {
            if (child_pid <= 0 || child_pid == pid) continue;
            /* Prefer deeper child (e.g. shell -> foreground child) if valid */
            if (depth < 2 && find_child_shell_cwd(child_pid, depth + 1, home_real, out, cap)) {
                found = true;
                break;
            }
            if (read_proc_cwd(child_pid, home_real, out, cap)) {
                found = true;
                break;
            }
        }
        fclose(f);
        if (found) break;
    }

    closedir(dir);
    return found;
}

static void extract_folder_label(const char *path, const char *home_real,
                                 char *label_out, size_t cap) {
    if (home_real && strcmp(path, home_real) == 0) {
        snprintf(label_out, cap, "%s", "Home");
        return;
    }
    const char *slash = strrchr(path, '/');
    if (slash && slash[1] != '\0') {
        snprintf(label_out, cap, "%s", slash + 1);
    } else {
        snprintf(label_out, cap, "%s", path);
    }
}

int tr_drop_target_probe(double norm_x, double norm_y, const char *display_id,
                         tr_drop_target_t *out) {
    if (!out) {
        return -1;
    }
    memset(out, 0, sizeof(*out));
    out->kind = TR_DROP_KIND_DEFAULT;

    if (!isfinite(norm_x)) norm_x = 0.0;
    if (!isfinite(norm_y)) norm_y = 0.0;
    if (norm_x < 0.0) norm_x = 0.0;
    if (norm_x > 1.0) norm_x = 1.0;
    if (norm_y < 0.0) norm_y = 0.0;
    if (norm_y > 1.0) norm_y = 1.0;

    tr_jv_t *monitors_arr = run_hyprctl_json("monitors");
    if (!monitors_arr) {
        return -1;
    }

    hypr_monitor_t mon = {0};
    hypr_visible_ws_t vis;
    tr_hypr_collect_visible_workspaces(monitors_arr, &vis);
    const bool have_mon = tr_hypr_select_monitor(monitors_arr, display_id, &mon);
    tr_json_free(monitors_arr);
    if (!have_mon) {
        return 0;
    }

    tr_jv_t *clients_arr = run_hyprctl_json("clients");
    if (!clients_arr) {
        return -1;
    }

    double logical_w = 0.0, logical_h = 0.0;
    tr_hypr_monitor_logical_size(&mon, &logical_w, &logical_h);
    const double px = (double)mon.x + norm_x * logical_w;
    const double py = (double)mon.y + norm_y * logical_h;

    hypr_client_t hit;
    const bool matched = tr_hypr_hit_test_clients(clients_arr, &mon, &vis, px, py, &hit);
    const bool ambiguous = matched && tr_hypr_has_ambiguous_occluder(clients_arr, &mon, &vis, &hit, px, py);
    tr_json_free(clients_arr);

    if (!matched) {
        return 0;
    }

    const char *app_name = hit.cls[0] ? hit.cls : hit.title;
    snprintf(out->app_name, sizeof(out->app_name), "%s", app_name);

    const char *fm_label = file_manager_display_name(hit.cls);
    if (fm_label) {
        out->kind = TR_DROP_KIND_APP;
        snprintf(out->label, sizeof(out->label), "%s", fm_label);
        if (hit.address[0] != '\0' && hit.w > 0 && hit.h > 0) {
            int rel_x = (int)floor(px) - hit.x;
            int rel_y = (int)floor(py) - hit.y;
            if (rel_x < 0) rel_x = 0;
            if (rel_x >= hit.w) rel_x = hit.w - 1;
            if (rel_y < 0) rel_y = 0;
            if (rel_y >= hit.h) rel_y = hit.h - 1;
            out->track_window = true;
            snprintf(out->window_id, sizeof(out->window_id), "%s", hit.address);
            out->rel_x = rel_x;
            out->rel_y = rel_y;
            out->win_w = hit.w;
            out->win_h = hit.h;
        }
        return 0;
    }

    if (!ambiguous && is_terminal_app(hit.cls) && hit.pid > 0) {
        const char *home_env = getenv("HOME");
        char home_real[PATH_MAX];
        if (home_env && realpath(home_env, home_real) != NULL) {
            char dir_path[sizeof(out->path)];
            bool resolved = find_child_shell_cwd(hit.pid, 0, home_real, dir_path, sizeof(dir_path)) ||
                            read_proc_cwd(hit.pid, home_real, dir_path, sizeof(dir_path));
            if (resolved) {
                out->kind = TR_DROP_KIND_FOLDER;
                snprintf(out->path, sizeof(out->path), "%s", dir_path);
                extract_folder_label(dir_path, home_real, out->label, sizeof(out->label));
                return 0;
            }
        }
    }

    out->kind = TR_DROP_KIND_APP;
    snprintf(out->label, sizeof(out->label), "%s", hit.title[0] ? hit.title : app_name);
    return 0;
}

int tr_drop_target_resolve_tracked_window(const char *window_id,
                                          int rel_x, int rel_y,
                                          int orig_w, int orig_h,
                                          double *out_nx, double *out_ny,
                                          char *out_display, size_t out_display_cap) {
    if (!window_id || !window_id[0] || !out_nx || !out_ny ||
        orig_w <= 0 || orig_h <= 0 ||
        rel_x < 0 || rel_x >= orig_w || rel_y < 0 || rel_y >= orig_h) {
        return -1;
    }

    tr_jv_t *monitors_arr = run_hyprctl_json("monitors");
    if (!monitors_arr) {
        return -1;
    }
    tr_jv_t *clients_arr = run_hyprctl_json("clients");
    if (!clients_arr) {
        tr_json_free(monitors_arr);
        return -1;
    }

    int rc = -1;
    hypr_visible_ws_t vis;
    tr_hypr_collect_visible_workspaces(monitors_arr, &vis);
    hypr_client_t target;
    if (tr_hypr_find_client_by_address(clients_arr, window_id, &target)) {
        const int raw_x = target.x + rel_x;
        const int raw_y = target.y + rel_y;
        hypr_monitor_t mon;
        if (tr_hypr_find_monitor_containing_point(monitors_arr, raw_x, raw_y, &mon) &&
            tr_hypr_client_visible_on_monitor(&target, &mon, &vis) &&
            (mon.special_workspace_id == 0 || target.pinned ||
             target.workspace_id == mon.special_workspace_id) &&
            target.w == orig_w && target.h == orig_h) {
            double logical_w = 0.0, logical_h = 0.0;
            tr_hypr_monitor_logical_size(&mon, &logical_w, &logical_h);
            const int mon_lw = (int)llround(logical_w);
            const int mon_lh = (int)llround(logical_h);
            int lx = raw_x - mon.x;
            int ly = raw_y - mon.y;
            if (mon_lw >= 16 && mon_lh >= 16 &&
                lx >= 0 && lx < mon_lw &&
                ly >= 0 && ly < mon_lh) {
                const int dnd_inset = 4;
                if (lx < dnd_inset) lx = dnd_inset;
                if (ly < dnd_inset) ly = dnd_inset;
                if (lx > mon_lw - dnd_inset - 1) lx = mon_lw - dnd_inset - 1;
                if (ly > mon_lh - dnd_inset - 1) ly = mon_lh - dnd_inset - 1;
                const int deliv_x = mon.x + lx;
                const int deliv_y = mon.y + ly;
                if (deliv_x >= target.x && deliv_x < target.x + target.w &&
                    deliv_y >= target.y && deliv_y < target.y + target.h &&
                    !tr_hypr_has_ambiguous_occluder(clients_arr, &mon, &vis, &target,
                                            (double)deliv_x, (double)deliv_y)) {
                    double nx = (double)lx / (double)mon_lw;
                    double ny = (double)ly / (double)mon_lh;
                    if (nx < 0.0) nx = 0.0;
                    if (nx > 1.0) nx = 1.0;
                    if (ny < 0.0) ny = 0.0;
                    if (ny > 1.0) ny = 1.0;
                    *out_nx = nx;
                    *out_ny = ny;
                    if (out_display && out_display_cap > 0) {
                        snprintf(out_display, out_display_cap, "%s", mon.name);
                    }
                    rc = 0;
                }
            }
        }
    }

    tr_json_free(clients_arr);
    tr_json_free(monitors_arr);
    return rc;
}
