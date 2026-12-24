#include "tr_input_hypr.h"
#include "tr_json.h"
#include "util/tr_hypr.h"

#include <ctype.h>
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

enum {
    TR_HYPR_QUERY_TIMEOUT_MS = 100,
    TR_HYPR_MAX_QUERY_BYTES  = 512 * 1024,
    TR_HYPR_MAX_DRAIN_BYTES  = 16 * 1024,
};

static uint64_t now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

static bool contains_ci(const char *haystack, const char *needle) {
    if (!haystack || !needle || !needle[0]) {
        return false;
    }
    const size_t nlen = strlen(needle);
    for (const char *p = haystack; *p; ++p) {
        size_t i = 0;
        while (i < nlen && p[i] &&
               tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) {
            ++i;
        }
        if (i == nlen) {
            return true;
        }
    }
    return false;
}

static bool is_virtual_kbd_name(const char *name) {
    return !name || !name[0] || contains_ci(name, "virtual");
}

bool tr_input_hypr_validate_sig(const char *sig) {
    return tr_hypr_validate_sig(sig);
}

static bool resolve_hypr_dir(tr_input_hypr_t *h) {
    if (h->probed_dir) {
        return h->hypr_dir[0] != '\0';
    }
    h->probed_dir = true;
    return tr_hypr_resolve_dir(h->hypr_dir, sizeof(h->hypr_dir), true);
}

void tr_input_hypr_init(tr_input_hypr_t *h) {
    if (!h) {
        return;
    }
    memset(h, 0, sizeof(*h));
    h->event_fd = -1;
}

void tr_input_hypr_close(tr_input_hypr_t *h) {
    if (!h) {
        return;
    }
    if (h->event_fd >= 0) {
        close(h->event_fd);
        h->event_fd = -1;
    }
    h->line_len = 0;
    h->line_discard = false;
}

bool tr_input_hypr_parse_devices_json(const char *json, size_t len,
                                      uint32_t *out_group,
                                      char *out_kbd_name, size_t kbd_name_cap) {
    if (!json || len == 0 || !out_group) {
        return false;
    }
    tr_jv_t *root = tr_json_parse(json, len);
    if (!root) {
        return false;
    }

    const tr_jv_t *kbds = tr_jv_get(root, "keyboards");
    bool found_phys_main = false;
    bool found_phys = false;
    uint32_t best_group = 0u;
    const char *best_name = "";

    if (tr_jv_is_arr(kbds)) {
        const size_t n = tr_jv_len(kbds);
        for (size_t i = 0; i < n; ++i) {
            const tr_jv_t *k = tr_jv_at(kbds, i);
            if (!tr_jv_is_obj(k)) {
                continue;
            }
            const int64_t idx = tr_jv_i64(tr_jv_get(k, "active_layout_index"), -1);
            if (idx < 0 || idx > 255) {
                continue;
            }
            const char *name = tr_jv_str(tr_jv_get(k, "name"), "");
            if (is_virtual_kbd_name(name)) {
                continue;
            }
            const bool is_main = tr_jv_bool(tr_jv_get(k, "main"), false);
            if (is_main) {
                best_group = (uint32_t)idx;
                best_name = name;
                found_phys_main = true;
                break;
            }
            if (!found_phys) {
                best_group = (uint32_t)idx;
                best_name = name;
                found_phys = true;
            }
        }
    }

    const bool ok = found_phys_main || found_phys;
    if (ok) {
        *out_group = best_group;
        if (out_kbd_name && kbd_name_cap > 0) {
            snprintf(out_kbd_name, kbd_name_cap, "%s", best_name);
        }
    }
    tr_json_free(root);
    return ok;
}

bool tr_input_hypr_parse_event_line(const char *line, const char *main_kbd_name) {
    static const char k_prefix[] = "activelayout>>";
    const size_t plen = sizeof(k_prefix) - 1u;
    if (!line || strncmp(line, k_prefix, plen) != 0) {
        return false;
    }
    const char *kbd = line + plen;
    const char *comma = strchr(kbd, ',');
    if (!comma || comma == kbd) {
        return false;
    }
    const size_t klen = (size_t)(comma - kbd);
    if (main_kbd_name && main_kbd_name[0]) {
        return strlen(main_kbd_name) == klen && memcmp(kbd, main_kbd_name, klen) == 0;
    }
    char name_buf[128];
    if (klen >= sizeof(name_buf)) {
        return false;
    }
    memcpy(name_buf, kbd, klen);
    name_buf[klen] = '\0';
    return !is_virtual_kbd_name(name_buf);
}

bool tr_input_hypr_query_active_group(tr_input_hypr_t *h, uint32_t *out_group) {
    if (!h || !out_group || !resolve_hypr_dir(h)) {
        return false;
    }

    char path[300];
    int pn = snprintf(path, sizeof(path), "%s/.socket.sock", h->hypr_dir);
    if (pn <= 0 || (size_t)pn >= sizeof(path)) {
        return false;
    }

    int fd = tr_hypr_connect_socket(path, true);
    if (fd < 0) {
        return false;
    }

    const uint64_t deadline = now_ms() + TR_HYPR_QUERY_TIMEOUT_MS;
    static const char k_cmd[] = "j/devices";
    size_t sent = 0;
    while (sent < sizeof(k_cmd) - 1u) {
        uint64_t now = now_ms();
        if (now >= deadline) {
            close(fd);
            return false;
        }
        struct pollfd pfd = { .fd = fd, .events = POLLOUT, .revents = 0 };
        int pr = poll(&pfd, 1, (int)(deadline - now));
        if (pr <= 0) {
            close(fd);
            return false;
        }
        ssize_t n = write(fd, k_cmd + sent, (sizeof(k_cmd) - 1u) - sent);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
                continue;
            }
            close(fd);
            return false;
        }
        sent += (size_t)n;
    }

    size_t cap = 8192;
    size_t len = 0;
    char *buf = (char *)malloc(cap);
    if (!buf) {
        close(fd);
        return false;
    }

    bool ok_read = false;
    for (;;) {
        uint64_t now = now_ms();
        if (now >= deadline) {
            break;
        }
        struct pollfd pfd = { .fd = fd, .events = POLLIN, .revents = 0 };
        int pr = poll(&pfd, 1, (int)(deadline - now));
        if (pr <= 0) {
            break;
        }
        if (len + 4096u > cap) {
            if (cap >= TR_HYPR_MAX_QUERY_BYTES) {
                break;
            }
            size_t next_cap = cap * 2u;
            if (next_cap > TR_HYPR_MAX_QUERY_BYTES) {
                next_cap = TR_HYPR_MAX_QUERY_BYTES;
            }
            char *nb = (char *)realloc(buf, next_cap);
            if (!nb) {
                break;
            }
            buf = nb;
            cap = next_cap;
        }
        ssize_t n = read(fd, buf + len, cap - len);
        if (n > 0) {
            len += (size_t)n;
        } else if (n == 0) {
            ok_read = true;
            break;
        } else if (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK) {
            break;
        }
    }
    close(fd);

    bool parsed = false;
    if (ok_read && len > 0) {
        parsed = tr_input_hypr_parse_devices_json(
            buf, len, out_group, h->main_kbd_name, sizeof(h->main_kbd_name));
    }
    free(buf);
    return parsed;
}

void tr_input_hypr_open_events(tr_input_hypr_t *h) {
    if (!h || h->event_fd >= 0 || !resolve_hypr_dir(h)) {
        return;
    }
    char path[300];
    int pn = snprintf(path, sizeof(path), "%s/.socket2.sock", h->hypr_dir);
    if (pn <= 0 || (size_t)pn >= sizeof(path)) {
        return;
    }
    h->event_fd = tr_hypr_connect_socket(path, true);
    h->line_len = 0;
    h->line_discard = false;
}

bool tr_input_hypr_poll_events(tr_input_hypr_t *h) {
    if (!h || h->event_fd < 0) {
        return false;
    }

    bool layout_changed = false;
    size_t drained = 0;
    char chunk[1024];

    while (drained < TR_HYPR_MAX_DRAIN_BYTES) {
        size_t want = sizeof(chunk);
        if (TR_HYPR_MAX_DRAIN_BYTES - drained < want) {
            want = TR_HYPR_MAX_DRAIN_BYTES - drained;
        }
        ssize_t n = read(h->event_fd, chunk, want);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break;
            }
            tr_input_hypr_close(h);
            break;
        }
        if (n == 0) {
            tr_input_hypr_close(h);
            break;
        }
        drained += (size_t)n;

        for (ssize_t i = 0; i < n; ++i) {
            char c = chunk[i];
            if (c == '\n') {
                if (!h->line_discard) {
                    while (h->line_len > 0 && h->line_buf[h->line_len - 1u] == '\r') {
                        h->line_len--;
                    }
                    h->line_buf[h->line_len] = '\0';
                    if (tr_input_hypr_parse_event_line(h->line_buf, h->main_kbd_name)) {
                        layout_changed = true;
                    }
                }
                h->line_len = 0;
                h->line_discard = false;
            } else if (!h->line_discard) {
                if (h->line_len + 1u < sizeof(h->line_buf)) {
                    h->line_buf[h->line_len++] = c;
                } else {
                    h->line_discard = true;
                }
            }
        }
    }

    return layout_changed;
}
