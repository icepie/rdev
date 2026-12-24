#pragma once

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    TR_CURL_GLOBAL_DEFAULT            = 3,
    TR_CURLOPT_POST                   = 47,
    TR_CURLOPT_FOLLOWLOCATION         = 52,
    TR_CURLOPT_POSTFIELDSIZE          = 60,
    TR_CURLOPT_NOSIGNAL               = 99,
    TR_CURLOPT_TIMEOUT_MS             = 155,
    TR_CURLOPT_CONNECTTIMEOUT_MS      = 156,
    TR_CURLOPT_WRITEDATA              = 10001,
    TR_CURLOPT_URL                    = 10002,
    TR_CURLOPT_PROXY                  = 10004,
    TR_CURLOPT_POSTFIELDS             = 10015,
    TR_CURLOPT_HTTPHEADER             = 10023,
    TR_CURLOPT_PRIVATE                = 10103,
    TR_CURLOPT_WRITEFUNCTION          = 20011,
    TR_CURLINFO_PRIVATE               = 1048597,
    TR_CURLINFO_RESPONSE_CODE         = 2097154,
    TR_CURLINFO_NAMELOOKUP_TIME       = 3145732,
    TR_CURLINFO_CONNECT_TIME          = 3145733,
    TR_CURLMOPT_MAX_TOTAL_CONNECTIONS = 13,
    TR_CURLMSG_DONE                   = 1,
};

typedef struct {
    int msg;
    void *easy_handle;
    union {
        void *whatever;
        int result;
    } data;
} tr_curl_msg_t;

typedef struct {
    int (*global_init)(long flags);
    void *(*easy_init)(void);
    int (*easy_setopt)(void *curl, int option, ...);
    int (*easy_perform)(void *curl);
    int (*easy_getinfo)(void *curl, int info, ...);
    void (*easy_cleanup)(void *curl);
    void *(*slist_append)(void *list, const char *str);
    void (*slist_free_all)(void *list);
    void *(*multi_init)(void);
    int (*multi_add_handle)(void *multi, void *easy);
    int (*multi_remove_handle)(void *multi, void *easy);
    int (*multi_perform)(void *multi, int *running_handles);
    int (*multi_poll)(void *multi, void *extra_fds, unsigned int extra_nfds,
                      int timeout_ms, int *numfds);
    tr_curl_msg_t *(*multi_info_read)(void *multi, int *msgs_in_queue);
    int (*multi_cleanup)(void *multi);
    int (*multi_setopt)(void *multi, int option, ...);
} tr_curl_api_t;

typedef struct {
    char *buf;
    size_t cap;
    size_t len;
} tr_curl_buf_t;

typedef struct {
    const char *url;
    char body[8192];
    size_t body_len;
    long http_code;
    int latency_ms;
    bool ok;
} tr_curl_probe_item_t;

typedef struct {
    size_t max_concurrent;
    int timeout_ms;
    int connect_timeout_ms;
    int64_t deadline_ms;
    const atomic_bool *stop_flag;
    bool measure_latency;
} tr_curl_probe_opts_t;

/* Thread-safe one-time loader for libcurl; returns NULL if unavailable. */
const tr_curl_api_t *tr_curl_get(void);

/* Bounded response-body write callback for tr_curl_buf_t userdata. */
size_t tr_curl_write_buf_cb(char *ptr, size_t size, size_t nmemb, void *userdata);

/* Run concurrent HTTPS GET probes via curl_multi. */
bool tr_curl_probe_urls(tr_curl_probe_item_t *items, size_t count,
                        const tr_curl_probe_opts_t *opts);

#ifdef __cplusplus
}
#endif
