#include "tr_panel_internal.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdalign.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <unistd.h>

#ifdef TAILREMOTE_HAS_SDBUS
#include <systemd/sd-bus.h>
#endif

static bool str_contains_ci(const char *haystack, const char *needle) {
    if (!haystack || !needle || !needle[0]) return false;
    size_t nlen = strlen(needle);
    for (const char *p = haystack; *p; ++p) {
        size_t i = 0;
        while (i < nlen && p[i] &&
               tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) {
            ++i;
        }
        if (i == nlen) return true;
    }
    return false;
}

tr_desktop_env_t tr_panel_detect_desktop_env(const char *xdg_current_desktop,
                                             const char *hyprland_sig) {
    if (xdg_current_desktop && xdg_current_desktop[0]) {
        if (str_contains_ci(xdg_current_desktop, "kde") ||
            str_contains_ci(xdg_current_desktop, "plasma")) {
            return TR_DESKTOP_KDE;
        }
        if (str_contains_ci(xdg_current_desktop, "gnome") ||
            str_contains_ci(xdg_current_desktop, "ubuntu") ||
            str_contains_ci(xdg_current_desktop, "unity") ||
            str_contains_ci(xdg_current_desktop, "cinnamon") ||
            str_contains_ci(xdg_current_desktop, "pantheon")) {
            return TR_DESKTOP_GNOME;
        }
        if (str_contains_ci(xdg_current_desktop, "hyprland") ||
            str_contains_ci(xdg_current_desktop, "omarchy")) {
            return TR_DESKTOP_OMARCHY_HYPR;
        }
    }
    if (hyprland_sig && hyprland_sig[0]) {
        return TR_DESKTOP_OMARCHY_HYPR;
    }
    return TR_DESKTOP_OTHER;
}

bool tr_panel_is_omarchy_session(void) {
    return tr_panel_detect_desktop_env(getenv("XDG_CURRENT_DESKTOP"),
                                       getenv("HYPRLAND_INSTANCE_SIGNATURE")) ==
           TR_DESKTOP_OMARCHY_HYPR;
}

static double srgb_lin(double c) {
    return (c <= 0.04045) ? (c / 12.92) : pow((c + 0.055) / 1.055, 2.4);
}

static double rel_lum(double r, double g, double b) {
    return 0.2126 * srgb_lin(r) + 0.7152 * srgb_lin(g) + 0.0722 * srgb_lin(b);
}

static bool portal_accent_valid(double r, double g, double b,
                                double bg_r, double bg_g, double bg_b) {
    if (!isfinite(r) || !isfinite(g) || !isfinite(b)) return false;
    if (r < 0.0 || r > 1.0 || g < 0.0 || g > 1.0 || b < 0.0 || b > 1.0) return false;
    double la = rel_lum(r, g, b);
    double lb = rel_lum(bg_r, bg_g, bg_b);
    double hi = (la > lb) ? la : lb;
    double lo = (la > lb) ? lb : la;
    return ((hi + 0.05) / (lo + 0.05)) >= 2.8;
}

static void format_rgb_hex(double r, double g, double b, char out[16]) {
    long ri = lround(r * 255.0);
    long gi = lround(g * 255.0);
    long bi = lround(b * 255.0);
    if (ri < 0) ri = 0;
    if (ri > 255) ri = 255;
    if (gi < 0) gi = 0;
    if (gi > 255) gi = 255;
    if (bi < 0) bi = 0;
    if (bi > 255) bi = 255;
    snprintf(out, 16, "#%02lX%02lX%02lX", ri, gi, bi);
}

void tr_panel_theme_from_portal(tr_desktop_env_t desktop,
                                const tr_portal_appearance_t *portal,
                                tr_omarchy_theme_t *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));

    bool want_light = false;
    if (portal && portal->has_color_scheme) {
        if (portal->color_scheme == 2u) {
            want_light = true;
        } else if (portal->color_scheme == 1u) {
            want_light = false;
        } else if (portal->color_scheme == 0u) {
            want_light = (desktop == TR_DESKTOP_KDE || desktop == TR_DESKTOP_GNOME);
        }
    }

    double bg_r = want_light ? (0xF5 / 255.0) : (0x12 / 255.0);
    double bg_g = want_light ? (0xF6 / 255.0) : (0x13 / 255.0);
    double bg_b = want_light ? (0xF8 / 255.0) : (0x16 / 255.0);
    bool use_accent = portal && portal->has_accent &&
                      portal_accent_valid(portal->accent_r, portal->accent_g, portal->accent_b,
                                          bg_r, bg_g, bg_b);

    if (want_light) {
        out->detected = true;
        snprintf(out->theme_name, sizeof(out->theme_name), "%s", "TailRemote Light");
        snprintf(out->bg, sizeof(out->bg), "%s", "#F5F6F8");
        snprintf(out->fg, sizeof(out->fg), "%s", "#111827");
        snprintf(out->accent, sizeof(out->accent), "%s", "#1D6CE0");
        snprintf(out->color1, sizeof(out->color1), "%s", "#DC2626");
        snprintf(out->color2, sizeof(out->color2), "%s", "#16A34A");
        snprintf(out->color3, sizeof(out->color3), "%s", "#D97706");
        if (use_accent) {
            format_rgb_hex(portal->accent_r, portal->accent_g, portal->accent_b, out->accent);
        }
    } else if (use_accent) {
        out->detected = true;
        snprintf(out->theme_name, sizeof(out->theme_name), "%s", "TailRemote Dark");
        snprintf(out->bg, sizeof(out->bg), "%s", "#121316");
        snprintf(out->fg, sizeof(out->fg), "%s", "#F4F5F7");
        format_rgb_hex(portal->accent_r, portal->accent_g, portal->accent_b, out->accent);
        snprintf(out->color1, sizeof(out->color1), "%s", "#EF4444");
        snprintf(out->color2, sizeof(out->color2), "%s", "#22C55E");
        snprintf(out->color3, sizeof(out->color3), "%s", "#F59E0B");
    }
}

#ifdef TAILREMOTE_HAS_SDBUS
static bool sdbus_unwrap_variants(sd_bus_message *reply, char *out_type, const char **out_contents) {
    char type = 0;
    const char *contents = NULL;
    for (int depth = 0; depth < 3; ++depth) {
        if (sd_bus_message_peek_type(reply, &type, &contents) <= 0) {
            return false;
        }
        if (type != SD_BUS_TYPE_VARIANT) {
            if (out_type) *out_type = type;
            if (out_contents) *out_contents = contents;
            return true;
        }
        if (sd_bus_message_enter_container(reply, SD_BUS_TYPE_VARIANT, contents) < 0) {
            return false;
        }
    }
    return false;
}
#endif

bool tr_panel_query_portal_appearance(tr_portal_appearance_t *out) {
    if (!out) return false;
    memset(out, 0, sizeof(*out));
#ifdef TAILREMOTE_HAS_SDBUS
    sd_bus *bus = NULL;
    if (sd_bus_open_user(&bus) < 0 || !bus) {
        return false;
    }
    (void)sd_bus_set_method_call_timeout(bus, 500000ULL);

    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = NULL;
    if (sd_bus_call_method(bus,
                           "org.freedesktop.portal.Desktop",
                           "/org/freedesktop/portal/desktop",
                           "org.freedesktop.portal.Settings",
                           "Read",
                           &err,
                           &reply,
                           "ss",
                           "org.freedesktop.appearance",
                           "color-scheme") >= 0 && reply) {
        char type = 0;
        const char *contents = NULL;
        uint32_t scheme = 0;
        if (sdbus_unwrap_variants(reply, &type, &contents) &&
            type == SD_BUS_TYPE_UINT32 &&
            sd_bus_message_read_basic(reply, SD_BUS_TYPE_UINT32, &scheme) > 0) {
            out->has_color_scheme = true;
            out->color_scheme = scheme;
        }
    }
    sd_bus_error_free(&err);
    if (reply) {
        sd_bus_message_unref(reply);
        reply = NULL;
    }

    if (sd_bus_call_method(bus,
                           "org.freedesktop.portal.Desktop",
                           "/org/freedesktop/portal/desktop",
                           "org.freedesktop.portal.Settings",
                           "Read",
                           &err,
                           &reply,
                           "ss",
                           "org.freedesktop.appearance",
                           "accent-color") >= 0 && reply) {
        char type = 0;
        const char *contents = NULL;
        double r = 0.0, g = 0.0, b = 0.0;
        if (sdbus_unwrap_variants(reply, &type, &contents) &&
            type == SD_BUS_TYPE_STRUCT &&
            contents && strcmp(contents, "ddd") == 0 &&
            sd_bus_message_read(reply, "(ddd)", &r, &g, &b) > 0) {
            out->has_accent = true;
            out->accent_r = r;
            out->accent_g = g;
            out->accent_b = b;
        }
    }
    sd_bus_error_free(&err);
    if (reply) {
        sd_bus_message_unref(reply);
    }
    sd_bus_unref(bus);
    return out->has_color_scheme || out->has_accent;
#else
    return false;
#endif
}

void tr_panel_load_theme(const char *explicit_theme_path, tr_omarchy_theme_t *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));

    if (explicit_theme_path && explicit_theme_path[0]) {
        (void)tr_omarchy_read_theme_file(explicit_theme_path, NULL, out);
        return;
    }

    tr_desktop_env_t desktop = tr_panel_detect_desktop_env(
        getenv("XDG_CURRENT_DESKTOP"), getenv("HYPRLAND_INSTANCE_SIGNATURE"));

    if (desktop == TR_DESKTOP_OMARCHY_HYPR && tr_omarchy_read_theme(out)) {
        return;
    }

    tr_portal_appearance_t portal;
    if (tr_panel_query_portal_appearance(&portal)) {
        tr_panel_theme_from_portal(desktop, &portal, out);
    }
}

static void rearm_theme_watch(tr_wl_panel_t *p) {
    if (p->inotify_fd < 0 || !p->config_base[0]) return;
    if (p->wd_theme >= 0) {
        inotify_rm_watch(p->inotify_fd, p->wd_theme);
        p->wd_theme = -1;
    }
    char theme_dir[PATH_MAX];
    snprintf(theme_dir, sizeof(theme_dir), "%s/omarchy/current/theme", p->config_base);
    p->wd_theme = inotify_add_watch(
        p->inotify_fd, theme_dir,
        IN_MODIFY | IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE | IN_DELETE_SELF | IN_MOVE_SELF | IN_ATTRIB);
}

static void rearm_omarchy_watch(tr_wl_panel_t *p) {
    if (p->inotify_fd < 0 || !p->config_base[0]) return;
    if (p->wd_omarchy >= 0) {
        inotify_rm_watch(p->inotify_fd, p->wd_omarchy);
        p->wd_omarchy = -1;
    }
    char omarchy_dir[PATH_MAX];
    snprintf(omarchy_dir, sizeof(omarchy_dir), "%s/omarchy", p->config_base);
    p->wd_omarchy = inotify_add_watch(
        p->inotify_fd, omarchy_dir,
        IN_CREATE | IN_MOVED_TO | IN_DELETE | IN_DELETE_SELF | IN_MOVE_SELF);
}

static void rearm_current_watch(tr_wl_panel_t *p) {
    if (p->inotify_fd < 0 || !p->config_base[0]) return;
    if (p->wd_current >= 0) {
        inotify_rm_watch(p->inotify_fd, p->wd_current);
        p->wd_current = -1;
    }
    char current_dir[PATH_MAX];
    snprintf(current_dir, sizeof(current_dir), "%s/omarchy/current", p->config_base);
    p->wd_current = inotify_add_watch(
        p->inotify_fd, current_dir,
        IN_CREATE | IN_MOVED_TO | IN_MODIFY | IN_ATTRIB | IN_DELETE | IN_DELETE_SELF | IN_MOVE_SELF);
}

void tr_panel_theme_watch_init(tr_wl_panel_t *p) {
    p->inotify_fd = -1;
    p->wd_omarchy = -1;
    p->wd_current = -1;
    p->wd_theme = -1;
    if (!tr_panel_is_omarchy_session() || (p->cfg.theme_path && p->cfg.theme_path[0])) {
        return;
    }
    if (!tr_omarchy_resolve_base(p->config_base, sizeof(p->config_base))) {
        return;
    }
    p->inotify_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (p->inotify_fd < 0) return;

    rearm_omarchy_watch(p);
    rearm_current_watch(p);
    rearm_theme_watch(p);
}

void tr_panel_theme_watch_handle(tr_wl_panel_t *p) {
    if (p->inotify_fd < 0) return;
    alignas(struct inotify_event) char buf[4096];
    bool changed = false;
    for (;;) {
        bool batch_changed = false;
        bool omarchy_changed = false;
        bool current_changed = false;
        for (;;) {
            ssize_t n = read(p->inotify_fd, buf, sizeof(buf));
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            for (size_t off = 0; off + sizeof(struct inotify_event) <= (size_t)n;) {
                const struct inotify_event *ev = (const struct inotify_event *)(buf + off);
                size_t event_size = sizeof(*ev) + ev->len;
                if (event_size > (size_t)n - off) break;
                if (ev->mask & (IN_MODIFY | IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE |
                                IN_DELETE | IN_DELETE_SELF | IN_MOVE_SELF | IN_ATTRIB | IN_Q_OVERFLOW)) {
                    batch_changed = true;
                    if ((ev->mask & IN_Q_OVERFLOW) ||
                        (ev->wd == p->wd_omarchy && (ev->mask & (IN_DELETE_SELF | IN_MOVE_SELF)))) {
                        omarchy_changed = true;
                    }
                    if ((ev->mask & IN_Q_OVERFLOW) ||
                        (ev->wd == p->wd_omarchy && (ev->mask & (IN_CREATE | IN_MOVED_TO))) ||
                        (ev->wd == p->wd_current && (ev->mask & (IN_DELETE_SELF | IN_MOVE_SELF)))) {
                        current_changed = true;
                    }
                }
                if (ev->mask & IN_IGNORED) {
                    if (ev->wd == p->wd_omarchy) p->wd_omarchy = -1;
                    if (ev->wd == p->wd_current) p->wd_current = -1;
                    if (ev->wd == p->wd_theme) p->wd_theme = -1;
                }
                off += event_size;
            }
        }
        if (!batch_changed) break;
        changed = true;

        char resolved_base[PATH_MAX];
        if (tr_omarchy_resolve_base(resolved_base, sizeof(resolved_base)) &&
            strcmp(resolved_base, p->config_base) != 0) {
            snprintf(p->config_base, sizeof(p->config_base), "%s", resolved_base);
            omarchy_changed = true;
            current_changed = true;
        }
        if (omarchy_changed || p->wd_omarchy < 0) rearm_omarchy_watch(p);
        if (current_changed || p->wd_current < 0) rearm_current_watch(p);
        rearm_theme_watch(p);
    }
    if (!changed) return;
    tr_omarchy_theme_t next;
    tr_panel_load_theme(p->cfg.theme_path, &next);
    p->theme = next;
    tr_panel_build_palette(&p->theme, &p->pal);
    p->dirty = true;
}
