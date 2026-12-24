#include "tr_panel_browser.h"

#include <ctype.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static bool is_dir_path(const char *path) {
    struct stat st;
    return path && path[0] != '\0' && stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

bool tr_panel_flatpak_app_installed(const char *app_id) {
    if (!app_id || app_id[0] == '\0') return false;
    char path[512];
    int n = snprintf(path, sizeof(path), "/var/lib/flatpak/app/%s", app_id);
    if (n > 0 && (size_t)n < sizeof(path) && is_dir_path(path)) {
        return true;
    }
    const char *xdg_data = getenv("XDG_DATA_HOME");
    if (xdg_data && xdg_data[0] != '\0') {
        n = snprintf(path, sizeof(path), "%s/flatpak/app/%s", xdg_data, app_id);
        if (n > 0 && (size_t)n < sizeof(path) && is_dir_path(path)) {
            return true;
        }
    }
    const char *home = getenv("HOME");
    if (home && home[0] != '\0') {
        n = snprintf(path, sizeof(path), "%s/.local/share/flatpak/app/%s", home, app_id);
        if (n > 0 && (size_t)n < sizeof(path) && is_dir_path(path)) {
            return true;
        }
    }
    return false;
}

static bool normalize_desktop_id(const char *raw, char *out, size_t out_cap) {
    if (!raw || !out || out_cap < 2) return false;
    while (*raw && isspace((unsigned char)*raw)) ++raw;
    size_t len = strlen(raw);
    while (len > 0 && isspace((unsigned char)raw[len - 1])) --len;
    if (len == 0 || len >= out_cap) return false;
    for (size_t i = 0; i < len; ++i) {
        out[i] = (char)tolower((unsigned char)raw[i]);
    }
    out[len] = '\0';
    static const char kSuffix[] = ".desktop";
    const size_t suffix_len = sizeof(kSuffix) - 1;
    if (len > suffix_len && strcmp(out + len - suffix_len, kSuffix) == 0) {
        out[len - suffix_len] = '\0';
    }
    return out[0] != '\0';
}

static const char *match_flatpak_app_id(const char *norm_id) {
    static const struct {
        const char *lower_id;
        const char *canonical_id;
    } kFlatpakApps[] = {
        { "com.google.chrome", "com.google.Chrome" },
        { "com.google.chromedev", "com.google.ChromeDev" },
        { "com.microsoft.edge", "com.microsoft.Edge" },
        { "com.microsoft.edgedev", "com.microsoft.EdgeDev" },
        { "com.brave.browser", "com.brave.Browser" },
        { "org.chromium.chromium", "org.chromium.Chromium" },
        { "io.github.ungoogled_software.ungoogled_chromium", "io.github.ungoogled_software.ungoogled_chromium" },
        { "net.imput.helium", "net.imput.helium" },
        { "com.vivaldi.vivaldi", "com.vivaldi.Vivaldi" },
    };
    for (size_t i = 0; i < sizeof(kFlatpakApps) / sizeof(kFlatpakApps[0]); ++i) {
        if (strcmp(norm_id, kFlatpakApps[i].lower_id) == 0) {
            return kFlatpakApps[i].canonical_id;
        }
    }
    return NULL;
}

static const char *pick_first_available(const char *const *candidates,
                                        tr_panel_find_bin_fn find_in_path,
                                        void *ctx) {
    for (size_t i = 0; candidates[i] != NULL; ++i) {
        if (find_in_path(candidates[i], ctx)) {
            return candidates[i];
        }
    }
    return NULL;
}

static const char *select_native_for_default_id(const char *id,
                                                tr_panel_find_bin_fn find_in_path,
                                                void *ctx) {
    static const char *const kChromeStable[] = { "google-chrome-stable", "google-chrome", NULL };
    static const char *const kChromeBeta[] = { "google-chrome-beta", "google-chrome-stable", "google-chrome", NULL };
    static const char *const kChromeUnstable[] = { "google-chrome-unstable", "google-chrome-stable", "google-chrome", NULL };
    static const char *const kChromeCanary[] = { "google-chrome-canary", "google-chrome-stable", "google-chrome", NULL };

    static const char *const kEdgeStable[] = { "microsoft-edge-stable", "microsoft-edge", NULL };
    static const char *const kEdgeBeta[] = { "microsoft-edge-beta", "microsoft-edge-stable", "microsoft-edge", NULL };
    static const char *const kEdgeDev[] = { "microsoft-edge-dev", "microsoft-edge-stable", "microsoft-edge", NULL };

    static const char *const kBraveStable[] = { "brave-browser", "brave", "brave-browser-stable", NULL };
    static const char *const kBraveBeta[] = { "brave-browser-beta", "brave-browser", "brave", NULL };
    static const char *const kBraveNightly[] = { "brave-browser-nightly", "brave-browser", "brave", NULL };

    static const char *const kChromium[] = { "chromium", "chromium-browser", NULL };
    static const char *const kHelium[] = { "helium", "helium-browser", NULL };

    static const char *const kVivaldiStable[] = { "vivaldi-stable", "vivaldi", NULL };
    static const char *const kVivaldiSnapshot[] = { "vivaldi-snapshot", "vivaldi-stable", "vivaldi", NULL };

    if (strcmp(id, "google-chrome-beta") == 0)
        return pick_first_available(kChromeBeta, find_in_path, ctx);
    if (strcmp(id, "google-chrome-unstable") == 0 || strcmp(id, "google-chrome-dev") == 0 ||
        strcmp(id, "com.google.chromedev") == 0)
        return pick_first_available(kChromeUnstable, find_in_path, ctx);
    if (strcmp(id, "google-chrome-canary") == 0)
        return pick_first_available(kChromeCanary, find_in_path, ctx);
    if (strcmp(id, "google-chrome") == 0 || strcmp(id, "google-chrome-stable") == 0 ||
        strcmp(id, "com.google.chrome") == 0)
        return pick_first_available(kChromeStable, find_in_path, ctx);

    if (strcmp(id, "microsoft-edge-beta") == 0)
        return pick_first_available(kEdgeBeta, find_in_path, ctx);
    if (strcmp(id, "microsoft-edge-dev") == 0 || strcmp(id, "com.microsoft.edgedev") == 0)
        return pick_first_available(kEdgeDev, find_in_path, ctx);
    if (strcmp(id, "microsoft-edge") == 0 || strcmp(id, "microsoft-edge-stable") == 0 ||
        strcmp(id, "com.microsoft.edge") == 0)
        return pick_first_available(kEdgeStable, find_in_path, ctx);

    if (strcmp(id, "brave-browser-beta") == 0)
        return pick_first_available(kBraveBeta, find_in_path, ctx);
    if (strcmp(id, "brave-browser-nightly") == 0)
        return pick_first_available(kBraveNightly, find_in_path, ctx);
    if (strcmp(id, "brave-browser") == 0 || strcmp(id, "brave-browser-stable") == 0 ||
        strcmp(id, "brave") == 0 || strcmp(id, "com.brave.browser") == 0)
        return pick_first_available(kBraveStable, find_in_path, ctx);

    if (strcmp(id, "chromium") == 0 || strcmp(id, "chromium-browser") == 0 ||
        strcmp(id, "org.chromium.chromium") == 0 || strcmp(id, "ungoogled-chromium") == 0 ||
        strcmp(id, "io.github.ungoogled_software.ungoogled_chromium") == 0)
        return pick_first_available(kChromium, find_in_path, ctx);

    if (strcmp(id, "helium") == 0 || strcmp(id, "helium-browser") == 0 ||
        strcmp(id, "net.imput.helium") == 0)
        return pick_first_available(kHelium, find_in_path, ctx);

    if (strcmp(id, "vivaldi-snapshot") == 0)
        return pick_first_available(kVivaldiSnapshot, find_in_path, ctx);
    if (strcmp(id, "vivaldi") == 0 || strcmp(id, "vivaldi-stable") == 0 ||
        strcmp(id, "com.vivaldi.vivaldi") == 0)
        return pick_first_available(kVivaldiStable, find_in_path, ctx);

    return NULL;
}

tr_panel_browser_choice_t tr_panel_select_app_mode_browser(
    const char *default_desktop_id,
    tr_panel_find_bin_fn find_in_path,
    tr_panel_has_flatpak_fn has_flatpak_app,
    void *ctx) {
    tr_panel_browser_choice_t none = { TR_PANEL_BROWSER_NONE, NULL };
    if (!find_in_path) return none;

    char norm[128];
    if (normalize_desktop_id(default_desktop_id, norm, sizeof(norm))) {
        const char *flatpak_id = match_flatpak_app_id(norm);
        if (flatpak_id && has_flatpak_app && find_in_path("flatpak", ctx) &&
            has_flatpak_app(flatpak_id, ctx)) {
            tr_panel_browser_choice_t choice = { TR_PANEL_BROWSER_FLATPAK, flatpak_id };
            return choice;
        }
        const char *matched = select_native_for_default_id(norm, find_in_path, ctx);
        if (matched) {
            tr_panel_browser_choice_t choice = { TR_PANEL_BROWSER_NATIVE, matched };
            return choice;
        }
    }

    static const char *const kFallbackBrowsers[] = {
        "google-chrome-stable",
        "google-chrome",
        "google-chrome-beta",
        "google-chrome-unstable",
        "microsoft-edge-stable",
        "microsoft-edge",
        "microsoft-edge-beta",
        "microsoft-edge-dev",
        "brave-browser",
        "brave",
        "brave-browser-stable",
        "brave-browser-beta",
        "brave-browser-nightly",
        "chromium",
        "chromium-browser",
        "helium",
        "helium-browser",
        "vivaldi-stable",
        "vivaldi",
        "vivaldi-snapshot",
        NULL
    };
    const char *fallback = pick_first_available(kFallbackBrowsers, find_in_path, ctx);
    if (fallback) {
        tr_panel_browser_choice_t choice = { TR_PANEL_BROWSER_NATIVE, fallback };
        return choice;
    }
    return none;
}
