#pragma once

#include "tailhttp_internal.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define TAILHTTP_MAX_HEADER_BYTES  (64 * 1024)
#define TAILHTTP_MAX_BODY_BYTES    (4 * 1024 * 1024)
#define TAILHTTP_MAX_CONNS         64
#define TAILHTTP_KEEPALIVE_IDLE_MS 15000
#define TAILHTTP_INITIAL_IDLE_MS   30000
#define TAILHTTP_RECV_TIMEOUT_MS   30000
#define TAILHTTP_POLL_SLICE_MS     100

typedef enum {
    PARSE_OK = 0,
    PARSE_EOF = 1,
    PARSE_BAD_REQUEST = 2,
    PARSE_HEADER_TOO_LARGE = 3,
} parse_status_t;


ssize_t tailhttp_recv_interruptible(tailhttp_conn_t *conn, void *buf, size_t len, int timeout_ms);
void tailhttp_free_req(tailhttp_req_t *req);
parse_status_t tailhttp_parse_request_head(tailhttp_conn_t *conn, tailhttp_req_t *req);
