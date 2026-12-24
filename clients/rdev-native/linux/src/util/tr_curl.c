#include "util/tr_curl.h"

#include <dlfcn.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static pthread_once_t g_curl_once = PTHREAD_ONCE_INIT;
static tr_curl_api_t g_curl_api;
static void *g_curl_handle = NULL;
static bool g_curl_loaded = false;

static int64_t curl_now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
}

static bool load_curl_sym(void *h, void *dst, const char *name) {
    void *sym = dlsym(h, name);
    if (!sym) return false;
    memcpy(dst, &sym, sizeof(sym));
    return true;
}

static void curl_init_once(void) {
    void *h = dlopen("libcurl.so.4", RTLD_LAZY | RTLD_LOCAL);
    if (!h) h = dlopen("libcurl.so", RTLD_LAZY | RTLD_LOCAL);
    if (!h) return;

    tr_curl_api_t api;
    memset(&api, 0, sizeof(api));
    bool ok = load_curl_sym(h, &api.global_init, "curl_global_init") &&
              load_curl_sym(h, &api.easy_init, "curl_easy_init") &&
              load_curl_sym(h, &api.easy_setopt, "curl_easy_setopt") &&
              load_curl_sym(h, &api.easy_perform, "curl_easy_perform") &&
              load_curl_sym(h, &api.easy_getinfo, "curl_easy_getinfo") &&
              load_curl_sym(h, &api.easy_cleanup, "curl_easy_cleanup") &&
              load_curl_sym(h, &api.slist_append, "curl_slist_append") &&
              load_curl_sym(h, &api.slist_free_all, "curl_slist_free_all") &&
              load_curl_sym(h, &api.multi_init, "curl_multi_init") &&
              load_curl_sym(h, &api.multi_add_handle, "curl_multi_add_handle") &&
              load_curl_sym(h, &api.multi_remove_handle, "curl_multi_remove_handle") &&
              load_curl_sym(h, &api.multi_perform, "curl_multi_perform") &&
              load_curl_sym(h, &api.multi_poll, "curl_multi_poll") &&
              load_curl_sym(h, &api.multi_info_read, "curl_multi_info_read") &&
              load_curl_sym(h, &api.multi_cleanup, "curl_multi_cleanup") &&
              load_curl_sym(h, &api.multi_setopt, "curl_multi_setopt");
    if (!ok) {
        dlclose(h);
        return;
    }

    (void)api.global_init(TR_CURL_GLOBAL_DEFAULT);
    g_curl_handle = h;
    g_curl_api = api;
    g_curl_loaded = true;
}

const tr_curl_api_t *tr_curl_get(void) {
    (void)pthread_once(&g_curl_once, curl_init_once);
    return g_curl_loaded ? &g_curl_api : NULL;
}

size_t tr_curl_write_buf_cb(char *ptr, size_t size, size_t nmemb, void *userdata) {
    tr_curl_buf_t *b = (tr_curl_buf_t *)userdata;
    size_t total = size * nmemb;
    if (!b || !b->buf || b->cap == 0 || total == 0) return total;
    size_t avail = (b->len < b->cap - 1) ? (b->cap - 1 - b->len) : 0;
    size_t copy = total < avail ? total : avail;
    if (copy > 0) {
        memcpy(b->buf + b->len, ptr, copy);
        b->len += copy;
        b->buf[b->len] = '\0';
    }
    return total;
}

typedef struct {
    tr_curl_probe_item_t *item;
    tr_curl_buf_t buf;
    void *easy;
    int64_t start_ms;
} probe_slot_t;

static bool probe_start_slot(const tr_curl_api_t *curl, void *multi, probe_slot_t *slot,
                             long to_ms, long cto_ms) {
    if (!slot->item || !slot->item->url || !slot->item->url[0]) return false;
    void *easy = curl->easy_init();
    if (!easy) return false;

    slot->easy = easy;
    slot->start_ms = curl_now_ms();
    (void)curl->easy_setopt(easy, TR_CURLOPT_URL, slot->item->url);
    (void)curl->easy_setopt(easy, TR_CURLOPT_WRITEFUNCTION, tr_curl_write_buf_cb);
    (void)curl->easy_setopt(easy, TR_CURLOPT_WRITEDATA, &slot->buf);
    (void)curl->easy_setopt(easy, TR_CURLOPT_PRIVATE, slot);
    (void)curl->easy_setopt(easy, TR_CURLOPT_FOLLOWLOCATION, 0L);
    (void)curl->easy_setopt(easy, TR_CURLOPT_NOSIGNAL, 1L);
    (void)curl->easy_setopt(easy, TR_CURLOPT_PROXY, "");
    (void)curl->easy_setopt(easy, TR_CURLOPT_CONNECTTIMEOUT_MS, cto_ms);
    (void)curl->easy_setopt(easy, TR_CURLOPT_TIMEOUT_MS, to_ms);

    if (curl->multi_add_handle(multi, easy) != 0) {
        curl->easy_cleanup(easy);
        slot->easy = NULL;
        return false;
    }
    return true;
}

bool tr_curl_probe_urls(tr_curl_probe_item_t *items, size_t count,
                        const tr_curl_probe_opts_t *opts) {
    if (!items || count == 0) return false;

    for (size_t i = 0; i < count; ++i) {
        items[i].body[0] = '\0';
        items[i].body_len = 0;
        items[i].http_code = 0;
        items[i].latency_ms = -1;
        items[i].ok = false;
    }

    const atomic_bool *stop_flag = opts ? opts->stop_flag : NULL;
    int64_t deadline_ms = opts ? opts->deadline_ms : 0;
    if (stop_flag && atomic_load(stop_flag)) return false;
    if (deadline_ms > 0 && curl_now_ms() >= deadline_ms) return false;

    const tr_curl_api_t *curl = tr_curl_get();
    if (!curl) return false;

    void *multi = curl->multi_init();
    if (!multi) return false;

    probe_slot_t *slots = (probe_slot_t *)calloc(count, sizeof(probe_slot_t));
    if (!slots) {
        (void)curl->multi_cleanup(multi);
        return false;
    }
    for (size_t i = 0; i < count; ++i) {
        slots[i].item = &items[i];
        slots[i].buf.buf = items[i].body;
        slots[i].buf.cap = sizeof(items[i].body);
        slots[i].buf.len = 0;
    }

    size_t max_conc = (opts && opts->max_concurrent > 0) ? opts->max_concurrent : 16;
    long base_to_ms = (opts && opts->timeout_ms > 0) ? (long)opts->timeout_ms : 2200L;
    long base_cto_ms = (opts && opts->connect_timeout_ms > 0) ? (long)opts->connect_timeout_ms : 1500L;
    bool measure_latency = opts ? opts->measure_latency : false;

    (void)curl->multi_setopt(multi, TR_CURLMOPT_MAX_TOTAL_CONNECTIONS, (long)max_conc);

    size_t next = 0;
    size_t in_flight = 0;

    while (next < count || in_flight > 0) {
        if (stop_flag && atomic_load(stop_flag)) break;
        if (deadline_ms > 0 && curl_now_ms() >= deadline_ms) break;

        while (next < count && in_flight < max_conc) {
            if (stop_flag && atomic_load(stop_flag)) break;
            long to_ms = base_to_ms;
            if (deadline_ms > 0) {
                int64_t hrem = deadline_ms - curl_now_ms();
                if (hrem <= 0) break;
                if (hrem < to_ms) to_ms = (long)hrem;
            }
            long cto_ms = base_cto_ms < to_ms ? base_cto_ms : to_ms;
            if (probe_start_slot(curl, multi, &slots[next++], to_ms, cto_ms)) {
                in_flight++;
            }
        }
        if (in_flight == 0) break;

        int running = 0;
        (void)curl->multi_perform(multi, &running);

        int msgs = 0;
        tr_curl_msg_t *m = NULL;
        while ((m = curl->multi_info_read(multi, &msgs)) != NULL) {
            if (m->msg != TR_CURLMSG_DONE) continue;
            probe_slot_t *slot = NULL;
            (void)curl->easy_getinfo(m->easy_handle, TR_CURLINFO_PRIVATE, &slot);
            if (slot && slot->item) {
                slot->item->ok = (m->data.result == 0);
                slot->item->body_len = slot->buf.len;
                (void)curl->easy_getinfo(m->easy_handle, TR_CURLINFO_RESPONSE_CODE,
                                         &slot->item->http_code);
                if (measure_latency) {
                    double ns_s = 0.0;
                    double conn_s = 0.0;
                    int64_t rtt_ms = 0;
                    if (curl->easy_getinfo(m->easy_handle, TR_CURLINFO_NAMELOOKUP_TIME, &ns_s) == 0 &&
                        curl->easy_getinfo(m->easy_handle, TR_CURLINFO_CONNECT_TIME, &conn_s) == 0 &&
                        conn_s > ns_s) {
                        rtt_ms = (int64_t)((conn_s - ns_s) * 1000.0 + 0.5);
                    } else {
                        rtt_ms = curl_now_ms() - slot->start_ms;
                    }
                    if (rtt_ms < 1) rtt_ms = 1;
                    slot->item->latency_ms = (int)rtt_ms;
                }
                (void)curl->multi_remove_handle(multi, slot->easy);
                curl->easy_cleanup(slot->easy);
                slot->easy = NULL;
                if (in_flight > 0) in_flight--;
            }
        }

        if (next < count && in_flight < max_conc) {
            continue;
        }

        if (in_flight > 0) {
            int poll_ms = 50;
            if (deadline_ms > 0) {
                int64_t prem = deadline_ms - curl_now_ms();
                if (prem <= 0) break;
                if (prem < poll_ms) poll_ms = (int)prem;
            }
            (void)curl->multi_poll(multi, NULL, 0, poll_ms, NULL);
        }
    }

    for (size_t i = 0; i < count; ++i) {
        if (slots[i].easy) {
            (void)curl->multi_remove_handle(multi, slots[i].easy);
            curl->easy_cleanup(slots[i].easy);
            slots[i].easy = NULL;
        }
    }

    (void)curl->multi_cleanup(multi);
    free(slots);
    return true;
}
