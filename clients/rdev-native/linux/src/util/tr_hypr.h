#pragma once

#include "tr_json.h"

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Detect whether a Hyprland session or socket is present. */
bool tr_hypr_detect(void);

/* Validate a HYPRLAND_INSTANCE_SIGNATURE directory component. */
bool tr_hypr_validate_sig(const char *sig);

/* Resolve $XDG_RUNTIME_DIR/hypr/<sig> with verified user-owned IPC sockets. */
bool tr_hypr_resolve_dir(char *out_dir, size_t cap, bool require_event_socket);

/* Connect to a Hyprland AF_UNIX socket path with FD_CLOEXEC (and optional O_NONBLOCK). */
int tr_hypr_connect_socket(const char *path, bool nonblock);

/* Run hyprctl argv[] and return 0 only when the process exits cleanly with status 0. */
int tr_hypr_ctl_run(const char *const argv[], int timeout_ms, size_t max_bytes,
                    char **out_buf, size_t *out_len);

/* Run `hyprctl -j <subcmd>` and parse the JSON response. */
tr_jv_t *tr_hypr_ctl_json(const char *subcmd, int timeout_ms, size_t max_bytes);

#ifdef __cplusplus
}
#endif
