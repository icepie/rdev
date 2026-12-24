#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *server;        /* ws:// or wss:// RDev server URL */
    const char *client_id;     /* optional; defaults to tailremote-<hostname> */
    const char *password;      /* optional device password */
    const char *display_name;  /* optional dashboard display name */
    int reconnect_min_ms;      /* reconnect backoff floor; 0 = 1000 */
    int reconnect_max_ms;      /* reconnect backoff ceiling; 0 = 30000 */
} tr_rdev_config_t;

typedef struct tr_rdev tr_rdev_t;

/* Connect the already-running native host to an RDev server. The host keeps
 * serving its local HTTP/TailRTC endpoint; RDev carries the viewer through a
 * reverse tunnel. Returns NULL when the host cannot start the adapter. */
tr_rdev_t *tr_rdev_start(const tr_rdev_config_t *cfg, uint16_t local_port, const char *local_key);

/* Stop the control/tunnel threads and release resources. */
void tr_rdev_stop(tr_rdev_t *rdev);

#ifdef __cplusplus
}
#endif
