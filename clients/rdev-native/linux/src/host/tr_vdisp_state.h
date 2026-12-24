#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    char name[64];
    bool dynamic;
    uint64_t idle_since_ms;
    uint64_t lease_until_ms;
} tr_vdisp_state_t;

static inline void tr_vdisp_clear(tr_vdisp_state_t *st) {
    if (!st) return;
    st->name[0] = '\0';
    st->dynamic = false;
    st->idle_since_ms = 0;
    st->lease_until_ms = 0;
}

static inline void tr_vdisp_clear_if_matches(tr_vdisp_state_t *st, const char *id) {
    if (!st || !st->name[0] || !id) return;
    if (strcmp(st->name, id) == 0 ||
        strcmp(id, "virtual") == 0 ||
        strcmp(id, "TAILREMOTE") == 0 ||
        strcmp(id, "VIRTUAL-1") == 0) {
        tr_vdisp_clear(st);
    }
}

static inline void tr_vdisp_record_startup(tr_vdisp_state_t *st, const char *name) {
    if (!st) return;
    if (!name || !name[0]) {
        tr_vdisp_clear(st);
        return;
    }
    snprintf(st->name, sizeof(st->name), "%s", name);
    st->dynamic = false;
    st->idle_since_ms = 0;
    st->lease_until_ms = 0;
}

static inline void tr_vdisp_record_api(tr_vdisp_state_t *st, const char *out_name,
                                       bool created, bool has_session_on_display,
                                       uint64_t now_ms, uint64_t lease_ms) {
    if (!st || !out_name || !out_name[0]) return;
    bool matches = st->name[0] != '\0' && strcmp(st->name, out_name) == 0;
    bool is_startup_persistent = matches && !st->dynamic;
    if (created && !is_startup_persistent) {
        snprintf(st->name, sizeof(st->name), "%s", out_name);
        st->dynamic = true;
        st->idle_since_ms = 0;
        st->lease_until_ms = has_session_on_display ? 0 : (now_ms + lease_ms);
    } else if (st->dynamic && matches) {
        st->idle_since_ms = 0;
        if (!has_session_on_display) {
            st->lease_until_ms = now_ms + lease_ms;
        }
    }
}

static inline void tr_vdisp_on_session_attached(tr_vdisp_state_t *st, const char *display_id) {
    if (!st) return;
    st->idle_since_ms = 0;
    if (st->name[0] && display_id && strcmp(st->name, display_id) == 0) {
        st->lease_until_ms = 0;
    }
}

static inline bool tr_vdisp_update_idle(tr_vdisp_state_t *st, bool any_active, uint64_t now_ms) {
    if (!st) return false;
    if (any_active) {
        st->idle_since_ms = 0;
        return false;
    }
    if (st->dynamic && st->name[0] != '\0') {
        if (st->lease_until_ms > now_ms) {
            st->idle_since_ms = 0;
            return true;
        }
        if (st->idle_since_ms == 0) {
            st->idle_since_ms = now_ms;
            return true;
        }
    } else {
        st->idle_since_ms = 0;
        st->lease_until_ms = 0;
    }
    return false;
}

static inline bool tr_vdisp_poll_cleanup(tr_vdisp_state_t *st, bool any_active,
                                         uint64_t now_ms, uint64_t idle_cleanup_ms,
                                         char *remove_name_out, size_t cap) {
    if (remove_name_out && cap > 0) remove_name_out[0] = '\0';
    if (!st || tr_vdisp_update_idle(st, any_active, now_ms)) return false;
    if (st->idle_since_ms > 0 && now_ms >= st->idle_since_ms &&
        (now_ms - st->idle_since_ms) >= idle_cleanup_ms) {
        if (remove_name_out && cap > 0) {
            snprintf(remove_name_out, cap, "%s", st->name);
        }
        tr_vdisp_clear(st);
        return true;
    }
    return false;
}

static inline bool tr_vdisp_idle_pending(const tr_vdisp_state_t *st) {
    return st && st->dynamic && st->name[0] != '\0' &&
           (st->idle_since_ms > 0 || st->lease_until_ms > 0);
}
