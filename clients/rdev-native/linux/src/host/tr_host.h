#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint16_t port;              /* HTTP listen port (0 = ephemeral, default 7442) */
    uint16_t https_port;        /* Tailscale serve HTTPS port (default 7443) */
    const char *web_dir;        /* Path to static web/ assets */
    bool headless;              /* Ensure a headless Hyprland output if no display exists */
    bool direct_mode;           /* Listen on 0.0.0.0 with session token auth instead of Tailscale Serve */
    const char *direct_token;   /* Optional pre-set Direct Network token (auto-generated if NULL) */
    bool no_serve;              /* Skip running `tailscale serve` automatically */
    bool allow_local_offer;     /* Allow /api/offer from 127.0.0.1 (for local testing) */
    bool rdev_mode;             /* Host is only exposed through the RDev adapter */
} tr_host_config_t;

typedef struct tr_host tr_host_t;

tr_host_t *tr_host_create(const tr_host_config_t *cfg);
int tr_host_start(tr_host_t *host);
void tr_host_stop(tr_host_t *host);
void tr_host_destroy(tr_host_t *host);

uint16_t tr_host_http_port(const tr_host_t *host);
const char *tr_host_url(const tr_host_t *host);
const char *tr_host_direct_token(const tr_host_t *host);
const char *tr_host_local_key(const tr_host_t *host);

#ifdef __cplusplus
}
#endif
