#pragma once

#include <stdbool.h>

typedef enum {
    TR_PANEL_BROWSER_NONE = 0,
    TR_PANEL_BROWSER_NATIVE,
    TR_PANEL_BROWSER_FLATPAK,
} tr_panel_browser_kind_t;

typedef struct {
    tr_panel_browser_kind_t kind;
    const char *target;
} tr_panel_browser_choice_t;

typedef bool (*tr_panel_find_bin_fn)(const char *cmd, void *ctx);
typedef bool (*tr_panel_has_flatpak_fn)(const char *app_id, void *ctx);

bool tr_panel_flatpak_app_installed(const char *app_id);

tr_panel_browser_choice_t tr_panel_select_app_mode_browser(
    const char *default_desktop_id,
    tr_panel_find_bin_fn find_in_path,
    tr_panel_has_flatpak_fn has_flatpak_app,
    void *ctx);
