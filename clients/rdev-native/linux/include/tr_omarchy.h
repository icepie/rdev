#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool detected;
    char theme_name[64];
    char bg[16];
    char fg[16];
    char accent[16];
    char surface[16];
    char color1[16]; /* red / destructive */
    char color2[16]; /* green / emerald */
    char color3[16]; /* yellow / warning */
    char color4[16]; /* blue */
    char color8[16]; /* muted / bright black */
} tr_omarchy_theme_t;

/* Resolve the Omarchy base directory containing omarchy/current/theme/colors.toml
 * or omarchy/current ($XDG_STATE_HOME / ~/.local/state first, then $XDG_CONFIG_HOME / ~/.config). */
bool tr_omarchy_resolve_base(char *out, size_t cap);

/* Read Omarchy current theme colors.toml if present. */
bool tr_omarchy_read_theme(tr_omarchy_theme_t *out);

/* Read an explicit Omarchy colors.toml file (e.g. for preview rendering or testing). */
bool tr_omarchy_read_theme_file(const char *toml_path, const char *theme_name,
                                tr_omarchy_theme_t *out);

/* Emit a lightweight desktop notification (mako / notify-send) when available. */
int tr_omarchy_notify(const char *title, const char *body);

/* Detect installed AI CLI + terminal launcher via PATH scan (no subprocess). */
bool tr_omarchy_detect_ai_cli(char *out_name, size_t cap);

/* Spawn wl-copy --type text/plain;charset=utf-8 with UTF-8 stdin and return its child PID (>0),
 * or -1 if wl-copy is unavailable or spawn fails. Caller reaps the returned PID asynchronously. */
pid_t tr_omarchy_copy_text_spawn(const char *text);

/* Copy UTF-8 text via wl-copy and wait (with bounded timeout) for exit status 0. */
bool tr_omarchy_copy_text(const char *text);

/* Non-blocking variant for UI threads: spawns wl-copy (returning its PID via *out_copy_pid)
 * and launches the interactive AI CLI in terminal without blocking (returning any intermediate
 * helper PID to reap via *out_helper_pid).
 * Returns >0 if terminal+CLI spawn succeeded, 0 if clipboard copy spawned, -1 if both failed. */
int tr_omarchy_launch_ai_fix_async(const char *prompt, char *out_cli, size_t cli_cap,
                                   pid_t *out_copy_pid, pid_t *out_helper_pid);

typedef struct {
    pid_t pid;
    int pipe_fd;
} tr_sleep_inhibit_t;

void tr_sleep_inhibit_init(tr_sleep_inhibit_t *inh);
void tr_sleep_inhibit_set(tr_sleep_inhibit_t *inh, bool active);

#ifdef __cplusplus
}
#endif
