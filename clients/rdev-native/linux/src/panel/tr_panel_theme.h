#pragma once

#include "tr_omarchy.h"

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    TR_DESKTOP_OTHER = 0,
    TR_DESKTOP_OMARCHY_HYPR,
    TR_DESKTOP_KDE,
    TR_DESKTOP_GNOME,
} tr_desktop_env_t;

typedef struct {
    bool has_color_scheme;
    uint32_t color_scheme; /* 0 = no preference, 1 = prefer dark, 2 = prefer light */
    bool has_accent;
    double accent_r;
    double accent_g;
    double accent_b;
} tr_portal_appearance_t;

tr_desktop_env_t tr_panel_detect_desktop_env(const char *xdg_current_desktop,
                                             const char *hyprland_sig);
bool tr_panel_is_omarchy_session(void);
void tr_panel_theme_from_portal(tr_desktop_env_t desktop,
                                const tr_portal_appearance_t *portal,
                                tr_omarchy_theme_t *out);
bool tr_panel_query_portal_appearance(tr_portal_appearance_t *out);
void tr_panel_load_theme(const char *explicit_theme_path, tr_omarchy_theme_t *out);
