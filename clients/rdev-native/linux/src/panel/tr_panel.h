#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint16_t host_port;             /* Local host HTTP port (default: 7442, fallback 7443) */
    const char *theme_path;         /* Optional explicit Omarchy colors.toml path */
    const char *render_preview_path;/* Output PNG path when running headless preview */
    int preview_scale;              /* HiDPI scale for preview PNG (default: 2) */
    uint64_t fuzz_seed;             /* Deterministic PRNG seed for UI fuzz mode */
    int fuzz_steps;                 /* Number of UI fuzz actions (0 = interactive) */
    bool preview_update_sheet;      /* Open the in-panel update notes sheet on launch */
} tr_panel_config_t;

/*
 * Open the native Wayland TailRemote Hub window with live Omarchy theme sync.
 * Returns 0 on clean close, non-zero on error (e.g., no Wayland display or missing libcairo).
 */
int tr_panel_run(const tr_panel_config_t *cfg);

/*
 * Render a crisp HiDPI PNG screenshot of the Hub UI without needing a Wayland compositor.
 * Uses cfg->render_preview_path and optional cfg->theme_path (Omarchy colors.toml).
 * Returns 0 on success, non-zero on failure.
 */
int tr_panel_render_preview(const tr_panel_config_t *cfg);

#ifdef __cplusplus
}
#endif
