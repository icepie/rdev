#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "tr_capture_pipewire.h"
#include "tr_portal_internal.h"
#include "tr_proc.h"
#include "tr_settings.h"

#include <ctype.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define TR_PORTAL_VIRTUAL_ID "VIRTUAL-1"

static bool is_valid_token_str(const char *s, size_t len) {
    if (!s || len == 0 || len >= TR_PORTAL_TOKEN_MAX) {
        return false;
    }
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x21u || c > 0x7eu) {
            return false;
        }
    }
    return true;
}

bool tr_portal_token_load_at(const char *path, char *out, size_t cap) {
    if (!out || cap == 0) {
        return false;
    }
    out[0] = '\0';
    if (!path || !path[0]) {
        return false;
    }

    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) {
        return false;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != geteuid()) {
        close(fd);
        return false;
    }

    char buf[TR_PORTAL_TOKEN_MAX];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) {
        return false;
    }
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' ')) {
        n--;
    }
    buf[n] = '\0';
    if (!is_valid_token_str(buf, (size_t)n) || (size_t)n + 1 > cap) {
        return false;
    }
    memcpy(out, buf, (size_t)n + 1);
    return true;
}

bool tr_portal_token_save_at(const char *path, const char *token) {
    if (!path || !path[0] || !token) {
        return false;
    }
    size_t len = strlen(token);
    if (!is_valid_token_str(token, len)) {
        return false;
    }
    int lock_fd = tr_settings_lock_acquire(path);
    if (lock_fd < 0) {
        return false;
    }
    bool ok = tr_settings_write_atomic_0600(path, token, len);
    tr_settings_lock_release(lock_fd);
    return ok;
}

void tr_portal_token_clear_at(const char *path) {
    if (!path || !path[0]) {
        return;
    }
    int lock_fd = tr_settings_lock_acquire(path);
    (void)unlink(path);
    if (lock_fd >= 0) {
        tr_settings_lock_release(lock_fd);
    }
}

bool tr_portal_virtual_token_path(char *out, size_t cap) {
    if (!out || cap == 0) {
        return false;
    }
    const char *override = getenv("TAILREMOTE_PORTAL_VIRTUAL_TOKEN_PATH");
    if (override && override[0]) {
        int n = snprintf(out, cap, "%s", override);
        return n > 0 && (size_t)n < cap;
    }
    char dir[PATH_MAX];
    if (!tr_settings_config_dir(dir, sizeof(dir))) {
        return false;
    }
    int n = snprintf(out, cap, "%s/portal_virtual_restore_token", dir);
    return n > 0 && (size_t)n < cap;
}

bool tr_portal_virtual_token_load(char *out, size_t cap) {
    char path[PATH_MAX];
    if (!tr_portal_virtual_token_path(path, sizeof(path))) {
        if (out && cap > 0) out[0] = '\0';
        return false;
    }
    return tr_portal_token_load_at(path, out, cap);
}

bool tr_portal_virtual_token_save(const char *token) {
    char path[PATH_MAX];
    if (!tr_portal_virtual_token_path(path, sizeof(path))) {
        return false;
    }
    return tr_portal_token_save_at(path, token);
}

void tr_portal_virtual_token_clear(void) {
    char path[PATH_MAX];
    if (!tr_portal_virtual_token_path(path, sizeof(path))) {
        return;
    }
    tr_portal_token_clear_at(path);
}

static bool desktop_contains_ci(const char *haystack, const char *needle) {
    if (!haystack || !needle || !needle[0]) {
        return false;
    }
    size_t nlen = strlen(needle);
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

bool tr_portal_parse_version(const char *str, int *major_out, int *minor_out) {
    if (!str || !major_out || !minor_out) {
        return false;
    }
    const char *p = str;
    while (*p) {
        if (isdigit((unsigned char)*p)) {
            char *end1 = NULL;
            long maj = strtol(p, &end1, 10);
            if (end1 && *end1 == '.' && isdigit((unsigned char)end1[1])) {
                char *end2 = NULL;
                long min = strtol(end1 + 1, &end2, 10);
                if (maj >= 0 && maj <= 1000 && min >= 0 && min <= 1000) {
                    *major_out = (int)maj;
                    *minor_out = (int)min;
                    return true;
                }
            }
            p = end1 ? end1 : (p + 1);
        } else {
            ++p;
        }
    }
    return false;
}

tr_portal_vdisp_caps_t tr_portal_eval_vdisp_caps(const char *xdg_current_desktop,
                                                 uint32_t available_source_types,
                                                 int kwin_major,
                                                 int kwin_minor) {
    tr_portal_vdisp_caps_t caps = {false, false};
    if ((available_source_types & TR_PORTAL_SRC_VIRTUAL) == 0u) {
        return caps;
    }
    if (desktop_contains_ci(xdg_current_desktop, "KDE") ||
        desktop_contains_ci(xdg_current_desktop, "PLASMA")) {
        if (kwin_major > 6 || (kwin_major == 6 && kwin_minor >= 8)) {
            caps.virtual_displays = true;
            caps.display_modes = true;
        } else if (kwin_major == 6 && kwin_minor >= 5) {
            caps.virtual_displays = true;
            caps.display_modes = false;
        }
        return caps;
    }
    if (desktop_contains_ci(xdg_current_desktop, "GNOME")) {
        caps.virtual_displays = true;
        caps.display_modes = true;
        return caps;
    }
    return caps;
}

static pthread_mutex_t g_kwin_ver_mu = PTHREAD_MUTEX_INITIALIZER;
static bool g_kwin_ver_probed = false;
static int g_kwin_major = 0;
static int g_kwin_minor = 0;

static void probe_kwin_version(int *major_out, int *minor_out) {
    pthread_mutex_lock(&g_kwin_ver_mu);
    if (!g_kwin_ver_probed) {
        const char *argv[] = {"kwin_wayland", "--version", NULL};
        char *buf = NULL;
        size_t len = 0;
        int ec = -1;
        if (tr_proc_capture(argv, 1500, 4096, true, &buf, &len, &ec) == 0 && buf) {
            (void)tr_portal_parse_version(buf, &g_kwin_major, &g_kwin_minor);
        }
        free(buf);
        g_kwin_ver_probed = true;
    }
    *major_out = g_kwin_major;
    *minor_out = g_kwin_minor;
    pthread_mutex_unlock(&g_kwin_ver_mu);
}

static uint32_t query_portal_available_source_types(void) {
#ifndef TAILREMOTE_HAS_SDBUS
    return 0u;
#else
    sd_bus *bus = NULL;
    if (sd_bus_open_user(&bus) < 0 || !bus) {
        return 0u;
    }
    uint32_t avail = 0u;
    sd_bus_error err = SD_BUS_ERROR_NULL;
    int r = sd_bus_get_property_trivial(bus, TR_PORTAL_DEST, TR_PORTAL_PATH,
                                        TR_PORTAL_IFACE_SC, "AvailableSourceTypes",
                                        &err, 'u', &avail);
    sd_bus_error_free(&err);
    sd_bus_unref(bus);
    return r >= 0 ? avail : 0u;
#endif
}

tr_portal_vdisp_caps_t tr_portal_detect_vdisp_caps(void) {
    const char *desktop = getenv("XDG_CURRENT_DESKTOP");
    uint32_t avail = query_portal_available_source_types();
    int kwin_maj = 0;
    int kwin_min = 0;
    if (desktop_contains_ci(desktop, "KDE") || desktop_contains_ci(desktop, "PLASMA")) {
        probe_kwin_version(&kwin_maj, &kwin_min);
    }
    tr_portal_vdisp_caps_t caps = tr_portal_eval_vdisp_caps(desktop, avail, kwin_maj, kwin_min);
#ifndef TAILREMOTE_HAS_LIBEI
    caps.virtual_displays = false;
    caps.display_modes = false;
#endif
    return caps;
}

#define TR_PORTAL_VDISP_MAX_SLOTS 16

typedef struct {
    tr_capture_pw_t *pw;
    uint64_t gen;
} portal_vdisp_pw_slot_t;

typedef struct {
    tr_portal_session_t *session;
    uint64_t gen;
    portal_vdisp_pw_slot_t slots[TR_PORTAL_VDISP_MAX_SLOTS];
    int32_t width;
    int32_t height;
    int32_t fps;
    float scale;
} portal_vdisp_mgr_t;

static pthread_mutex_t g_vdisp_mu = PTHREAD_MUTEX_INITIALIZER;
static portal_vdisp_mgr_t g_portal_vdisp = {0};

static size_t drain_slots_locked(tr_capture_pw_t *out[TR_PORTAL_VDISP_MAX_SLOTS]) {
    size_t n = 0;
    for (int i = 0; i < TR_PORTAL_VDISP_MAX_SLOTS; ++i) {
        if (g_portal_vdisp.slots[i].pw) {
            out[n++] = g_portal_vdisp.slots[i].pw;
            g_portal_vdisp.slots[i].pw = NULL;
            g_portal_vdisp.slots[i].gen = 0;
        }
    }
    return n;
}

static void unref_pw_list(tr_capture_pw_t *const *list, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        tr_capture_pw_unref(list[i]);
    }
}

static void evict_closed_session_locked(tr_portal_session_t **stale_ps_out,
                                        tr_capture_pw_t *stale_pws[TR_PORTAL_VDISP_MAX_SLOTS],
                                        size_t *stale_n_out) {
    *stale_ps_out = NULL;
    *stale_n_out = 0;
    if (g_portal_vdisp.session && !tr_portal_session_is_open(g_portal_vdisp.session)) {
        *stale_ps_out = g_portal_vdisp.session;
        g_portal_vdisp.session = NULL;
        g_portal_vdisp.gen++;
        *stale_n_out = drain_slots_locked(stale_pws);
    }
}

static void release_evicted(tr_portal_session_t *stale_ps,
                            tr_capture_pw_t *const *stale_pws,
                            size_t stale_n) {
    if (stale_ps) {
        tr_portal_session_unref(stale_ps);
    }
    unref_pw_list(stale_pws, stale_n);
}

bool tr_portal_virtual_is_id(const char *id) {
    return id && (strcmp(id, TR_PORTAL_VIRTUAL_ID) == 0 || strcmp(id, "virtual") == 0);
}

bool tr_portal_virtual_matches_output(const char *id) {
    pthread_mutex_lock(&g_vdisp_mu);
    tr_portal_session_t *ps = g_portal_vdisp.session;
    bool matches = id && ps && tr_portal_session_is_open(ps) &&
                   ps->mapping_id[0] && strcmp(id, ps->mapping_id) == 0;
    pthread_mutex_unlock(&g_vdisp_mu);
    return matches;
}

int tr_portal_virtual_ensure(int width, int height, int fps, float scale,
                             char *out_name, size_t out_cap, bool *out_created) {
    if (out_created) *out_created = false;
    if (width <= 0) width = 1920;
    if (height <= 0) height = 1080;
    if (fps <= 0) fps = 60;
    if (scale <= 0.0f) scale = 1.0f;

    tr_portal_vdisp_caps_t caps = tr_portal_detect_vdisp_caps();
    if (!caps.virtual_displays) {
        return -1;
    }

    tr_portal_session_t *stale_ps = NULL;
    tr_capture_pw_t *stale_pws[TR_PORTAL_VDISP_MAX_SLOTS];
    size_t stale_n = 0;

    pthread_mutex_lock(&g_vdisp_mu);
    evict_closed_session_locked(&stale_ps, stale_pws, &stale_n);

    if (!g_portal_vdisp.session) {
        pthread_mutex_unlock(&g_vdisp_mu);
        release_evicted(stale_ps, stale_pws, stale_n);

        tr_portal_session_t *ps = tr_portal_session_open_virtual(false);
        if (!ps) {
            return -1;
        }
        uint32_t sw = 0, sh = 0;
        tr_portal_session_stream_size(ps, &sw, &sh);
        int32_t eff_w = caps.display_modes ? width : (sw > 0 ? (int32_t)sw : 1920);
        int32_t eff_h = caps.display_modes ? height : (sh > 0 ? (int32_t)sh : 1080);
        tr_portal_session_set_logical_size(ps, (uint32_t)eff_w, (uint32_t)eff_h);

        stale_ps = NULL;
        stale_n = 0;
        pthread_mutex_lock(&g_vdisp_mu);
        if (g_portal_vdisp.session && tr_portal_session_is_open(g_portal_vdisp.session)) {
            pthread_mutex_unlock(&g_vdisp_mu);
            tr_portal_session_close(ps);
            tr_portal_session_unref(ps);
            if (out_name && out_cap > 0) {
                snprintf(out_name, out_cap, "%s", TR_PORTAL_VIRTUAL_ID);
            }
            return 0;
        }
        evict_closed_session_locked(&stale_ps, stale_pws, &stale_n);
        if (stale_n == 0) {
            stale_n = drain_slots_locked(stale_pws);
        }
        g_portal_vdisp.session = ps;
        g_portal_vdisp.gen++;
        g_portal_vdisp.width = eff_w;
        g_portal_vdisp.height = eff_h;
        g_portal_vdisp.fps = fps;
        g_portal_vdisp.scale = scale;
        pthread_mutex_unlock(&g_vdisp_mu);
        release_evicted(stale_ps, stale_pws, stale_n);

        if (out_name && out_cap > 0) {
            snprintf(out_name, out_cap, "%s", TR_PORTAL_VIRTUAL_ID);
        }
        if (out_created) *out_created = true;
        return 0;
    }

    if (!caps.display_modes) {
        pthread_mutex_unlock(&g_vdisp_mu);
        release_evicted(stale_ps, stale_pws, stale_n);
        if (out_name && out_cap > 0) {
            snprintf(out_name, out_cap, "%s", TR_PORTAL_VIRTUAL_ID);
        }
        return 0;
    }

    uint64_t target_gen = g_portal_vdisp.gen;
    tr_capture_pw_t *snap[TR_PORTAL_VDISP_MAX_SLOTS];
    size_t snap_n = 0;
    for (int i = 0; i < TR_PORTAL_VDISP_MAX_SLOTS; ++i) {
        if (g_portal_vdisp.slots[i].pw && g_portal_vdisp.slots[i].gen == target_gen) {
            snap[snap_n++] = tr_capture_pw_ref(g_portal_vdisp.slots[i].pw);
        }
    }
    pthread_mutex_unlock(&g_vdisp_mu);
    release_evicted(stale_ps, stale_pws, stale_n);

    bool all_ok = true;
    for (size_t i = 0; i < snap_n; ++i) {
        if (!tr_capture_pw_set_size(snap[i], (uint32_t)width, (uint32_t)height, fps, 3000)) {
            all_ok = false;
        }
    }
    unref_pw_list(snap, snap_n);
    if (!all_ok) {
        return -1;
    }

    pthread_mutex_lock(&g_vdisp_mu);
    bool committed = (g_portal_vdisp.session != NULL && g_portal_vdisp.gen == target_gen);
    if (committed) {
        g_portal_vdisp.width = width;
        g_portal_vdisp.height = height;
        g_portal_vdisp.fps = fps;
        g_portal_vdisp.scale = scale;
        tr_portal_session_set_logical_size(g_portal_vdisp.session, (uint32_t)width, (uint32_t)height);
    }
    pthread_mutex_unlock(&g_vdisp_mu);

    if (!committed) {
        return -1;
    }
    if (out_name && out_cap > 0) {
        snprintf(out_name, out_cap, "%s", TR_PORTAL_VIRTUAL_ID);
    }
    return 0;
}

int tr_portal_virtual_remove(const char *id) {
    if (id && id[0] && !tr_portal_virtual_is_id(id)) {
        return -1;
    }
    tr_capture_pw_t *old_pws[TR_PORTAL_VDISP_MAX_SLOTS];
    pthread_mutex_lock(&g_vdisp_mu);
    tr_portal_session_t *ps = g_portal_vdisp.session;
    g_portal_vdisp.session = NULL;
    g_portal_vdisp.gen++;
    size_t old_n = drain_slots_locked(old_pws);
    g_portal_vdisp.width = 0;
    g_portal_vdisp.height = 0;
    g_portal_vdisp.fps = 0;
    g_portal_vdisp.scale = 1.0f;
    pthread_mutex_unlock(&g_vdisp_mu);

    unref_pw_list(old_pws, old_n);
    if (!ps) {
        return -1;
    }
    tr_portal_session_close(ps);
    tr_portal_session_unref(ps);
    return 0;
}

bool tr_portal_virtual_get_display(int32_t *w_out, int32_t *h_out,
                                   int32_t *fps_out, float *scale_out) {
    tr_portal_session_t *stale_ps = NULL;
    tr_capture_pw_t *stale_pws[TR_PORTAL_VDISP_MAX_SLOTS];
    size_t stale_n = 0;
    pthread_mutex_lock(&g_vdisp_mu);
    evict_closed_session_locked(&stale_ps, stale_pws, &stale_n);
    bool active = (g_portal_vdisp.session != NULL);
    if (active) {
        if (w_out) *w_out = g_portal_vdisp.width > 0 ? g_portal_vdisp.width : 1920;
        if (h_out) *h_out = g_portal_vdisp.height > 0 ? g_portal_vdisp.height : 1080;
        if (fps_out) *fps_out = g_portal_vdisp.fps > 0 ? g_portal_vdisp.fps : 60;
        if (scale_out) *scale_out = g_portal_vdisp.scale > 0.1f ? g_portal_vdisp.scale : 1.0f;
    }
    pthread_mutex_unlock(&g_vdisp_mu);
    release_evicted(stale_ps, stale_pws, stale_n);
    return active;
}

tr_portal_session_t *tr_portal_virtual_acquire(uint32_t *req_w_out, uint32_t *req_h_out) {
    tr_portal_session_t *stale_ps = NULL;
    tr_capture_pw_t *stale_pws[TR_PORTAL_VDISP_MAX_SLOTS];
    size_t stale_n = 0;
    pthread_mutex_lock(&g_vdisp_mu);
    evict_closed_session_locked(&stale_ps, stale_pws, &stale_n);
    tr_portal_session_t *ps = g_portal_vdisp.session
        ? tr_portal_session_ref(g_portal_vdisp.session)
        : NULL;
    if (ps) {
        if (req_w_out) *req_w_out = g_portal_vdisp.width > 0 ? (uint32_t)g_portal_vdisp.width : 0u;
        if (req_h_out) *req_h_out = g_portal_vdisp.height > 0 ? (uint32_t)g_portal_vdisp.height : 0u;
    }
    pthread_mutex_unlock(&g_vdisp_mu);
    release_evicted(stale_ps, stale_pws, stale_n);
    return ps;
}

void tr_portal_virtual_update_actual_size(tr_portal_session_t *session, uint32_t w, uint32_t h) {
    if (!session || w == 0u || h == 0u) {
        return;
    }
    pthread_mutex_lock(&g_vdisp_mu);
    if (g_portal_vdisp.session == session) {
        g_portal_vdisp.width = (int32_t)w;
        g_portal_vdisp.height = (int32_t)h;
    }
    pthread_mutex_unlock(&g_vdisp_mu);
}

void tr_portal_virtual_attach_pw(tr_capture_pw_t *pw, tr_portal_session_t *session) {
    if (!pw || !session) return;
    pthread_mutex_lock(&g_vdisp_mu);
    if (g_portal_vdisp.session != session || !tr_portal_session_is_open(session)) {
        pthread_mutex_unlock(&g_vdisp_mu);
        return;
    }
    int free_idx = -1;
    for (int i = 0; i < TR_PORTAL_VDISP_MAX_SLOTS; ++i) {
        if (g_portal_vdisp.slots[i].pw == pw) {
            g_portal_vdisp.slots[i].gen = g_portal_vdisp.gen;
            pthread_mutex_unlock(&g_vdisp_mu);
            return;
        }
        if (free_idx < 0 && g_portal_vdisp.slots[i].pw == NULL) {
            free_idx = i;
        }
    }
    if (free_idx >= 0) {
        g_portal_vdisp.slots[free_idx].pw = tr_capture_pw_ref(pw);
        g_portal_vdisp.slots[free_idx].gen = g_portal_vdisp.gen;
    }
    pthread_mutex_unlock(&g_vdisp_mu);
}

void tr_portal_virtual_detach_pw(tr_capture_pw_t *pw) {
    if (!pw) return;
    tr_capture_pw_t *detached = NULL;
    pthread_mutex_lock(&g_vdisp_mu);
    for (int i = 0; i < TR_PORTAL_VDISP_MAX_SLOTS; ++i) {
        if (g_portal_vdisp.slots[i].pw == pw) {
            detached = g_portal_vdisp.slots[i].pw;
            g_portal_vdisp.slots[i].pw = NULL;
            g_portal_vdisp.slots[i].gen = 0;
            break;
        }
    }
    pthread_mutex_unlock(&g_vdisp_mu);
    if (detached) {
        tr_capture_pw_unref(detached);
    }
}
