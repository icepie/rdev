#include "tr_settings.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#ifdef __linux__
#include <sys/random.h>
#endif
#include <sys/stat.h>
#include <unistd.h>

static bool verify_or_repair_parent_dir(const char *path, bool create_missing) {
    char dir[PATH_MAX];
    snprintf(dir, sizeof(dir), "%s", path);
    char *slash = strrchr(dir, '/');
    if (!slash || slash == dir) return true;
    *slash = '\0';

    if (create_missing) {
        for (char *p = dir + 1; *p; ++p) {
            if (*p == '/') {
                *p = '\0';
                (void)mkdir(dir, 0755);
                *p = '/';
            }
        }
        (void)mkdir(dir, 0700);
    }

    struct stat st;
    if (lstat(dir, &st) != 0 || !S_ISDIR(st.st_mode)) {
        return false;
    }
    uid_t uid = geteuid();
    if (st.st_uid == uid) {
        if ((st.st_mode & 0777) != 0700) {
            if (chmod(dir, 0700) != 0) return false;
        }
        return true;
    }
    return st.st_uid == 0 && (st.st_mode & S_ISVTX) != 0;
}

bool tr_settings_config_dir(char *out, size_t cap) {
    if (!out || cap == 0) return false;
    const char *xdg = getenv("XDG_CONFIG_HOME");
    if (xdg && xdg[0]) {
        int n = snprintf(out, cap, "%s/tailremote", xdg);
        return n > 0 && (size_t)n < cap;
    }
    const char *home = getenv("HOME");
    if (!home || !home[0]) return false;
    int n = snprintf(out, cap, "%s/.config/tailremote", home);
    return n > 0 && (size_t)n < cap;
}

bool tr_settings_path(char *out, size_t cap) {
    if (!out || cap == 0) return false;
    const char *override = getenv("TAILREMOTE_SETTINGS_PATH");
    if (override && override[0]) {
        int n = snprintf(out, cap, "%s", override);
        return n > 0 && (size_t)n < cap;
    }
    char dir[PATH_MAX];
    if (!tr_settings_config_dir(dir, sizeof(dir))) return false;
    int n = snprintf(out, cap, "%s/settings.json", dir);
    return n > 0 && (size_t)n < cap;
}

int tr_settings_lock_acquire(const char *path) {
    if (!path || !path[0]) return -1;
    if (!verify_or_repair_parent_dir(path, true)) return -1;

    char lock_path[PATH_MAX];
    int n = snprintf(lock_path, sizeof(lock_path), "%s.lock", path);
    if (n <= 0 || (size_t)n >= sizeof(lock_path)) return -1;

    int fd = open(lock_path, O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != geteuid()) {
        close(fd);
        return -1;
    }
    (void)fchmod(fd, 0600);

    while (flock(fd, LOCK_EX) != 0) {
        if (errno == EINTR) continue;
        close(fd);
        return -1;
    }
    return fd;
}

void tr_settings_lock_release(int lock_fd) {
    if (lock_fd < 0) return;
    (void)flock(lock_fd, LOCK_UN);
    close(lock_fd);
}

bool tr_settings_write_atomic_0600(const char *path, const char *data, size_t len) {
    if (!path || !path[0] || (!data && len > 0)) return false;
    if (!verify_or_repair_parent_dir(path, true)) return false;

    char tmp[PATH_MAX];
    int fd = -1;
    for (int attempt = 0; attempt < 8; ++attempt) {
        uint8_t rnd[8] = {0};
        size_t got = 0;
#ifdef __linux__
        while (got < sizeof(rnd)) {
            ssize_t r = getrandom(rnd + got, sizeof(rnd) - got, 0);
            if (r > 0) {
                got += (size_t)r;
                continue;
            }
            if (r < 0 && errno == EINTR) continue;
            break;
        }
#endif
        if (got < sizeof(rnd)) {
            int ufd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
            if (ufd >= 0) {
                while (got < sizeof(rnd)) {
                    ssize_t r = read(ufd, rnd + got, sizeof(rnd) - got);
                    if (r > 0) {
                        got += (size_t)r;
                        continue;
                    }
                    if (r < 0 && errno == EINTR) continue;
                    break;
                }
                close(ufd);
            }
        }
        static const char hex[] = "0123456789abcdef";
        char suffix[17];
        for (size_t i = 0; i < sizeof(rnd); ++i) {
            suffix[i * 2] = hex[rnd[i] >> 4];
            suffix[i * 2 + 1] = hex[rnd[i] & 0x0F];
        }
        suffix[16] = '\0';
        int tn = snprintf(tmp, sizeof(tmp), "%s.%ld.%s.tmp", path, (long)getpid(), suffix);
        if (tn <= 0 || (size_t)tn >= sizeof(tmp)) return false;
        fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (fd >= 0) break;
        if (errno != EEXIST) return false;
    }
    if (fd < 0) return false;
    if (fchmod(fd, 0600) != 0) {
        close(fd);
        (void)unlink(tmp);
        return false;
    }

    size_t written = 0;
    while (written < len) {
        ssize_t n = write(fd, data + written, len - written);
        if (n < 0) {
            if (errno == EINTR) continue;
            close(fd);
            (void)unlink(tmp);
            return false;
        }
        written += (size_t)n;
    }

    if (fsync(fd) != 0) {
        close(fd);
        (void)unlink(tmp);
        return false;
    }
    if (close(fd) != 0) {
        (void)unlink(tmp);
        return false;
    }
    if (rename(tmp, path) != 0) {
        (void)unlink(tmp);
        return false;
    }
    return true;
}

bool tr_settings_is_valid_direct_port(int port, uint16_t host_port) {
    if (port < 1024 || port > 65535) return false;
    if (port == 7443 || port == 17581) return false;
    if (host_port != 0 && port == (int)host_port) return false;
    return true;
}

bool tr_settings_parse_direct_port_jv(const tr_jv_t *v, uint16_t host_port, uint16_t *port_out) {
    if (!v || v->type != TR_JV_NUMBER) return false;
    int64_t p = 0;
    if (v->u.num.is_int) {
        p = v->u.num.i;
    } else {
        double d = v->u.num.d;
        if (!(d >= 1024.0 && d <= 65535.0)) return false;
        int64_t di = (int64_t)d;
        if ((double)di != d) return false;
        p = di;
    }
    if (p < 1024 || p > 65535) return false;
    if (!tr_settings_is_valid_direct_port((int)p, host_port)) return false;
    if (port_out) *port_out = (uint16_t)p;
    return true;
}

static tr_jv_t *read_settings_doc(void) {
    char path[PATH_MAX];
    if (!tr_settings_path(path, sizeof(path))) return NULL;
    if (!verify_or_repair_parent_dir(path, false)) return NULL;
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return NULL;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != geteuid()) {
        close(fd);
        return NULL;
    }
    if ((st.st_mode & 0777) != 0600) {
        (void)fchmod(fd, 0600);
    }
    enum { kMaxBytes = 65536 };
    char *buf = (char *)malloc(kMaxBytes);
    if (!buf) {
        close(fd);
        return NULL;
    }
    size_t n = 0;
    while (n < (size_t)(kMaxBytes - 1)) {
        ssize_t r = read(fd, buf + n, (size_t)(kMaxBytes - 1) - n);
        if (r < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (r == 0) break;
        n += (size_t)r;
    }
    close(fd);
    if (n == 0) {
        free(buf);
        return NULL;
    }
    buf[n] = '\0';
    tr_jv_t *root = tr_json_parse(buf, n);
    free(buf);
    if (!tr_jv_is_obj(root)) {
        tr_json_free(root);
        return NULL;
    }
    return root;
}

static void parse_direct_from_doc(const tr_jv_t *root, tr_direct_settings_t *out) {
    memset(out, 0, sizeof(*out));
    out->enabled = false;
    out->has_enabled = false;
    out->port = TR_DIRECT_DEFAULT_PORT;
    if (!root) return;

    const tr_jv_t *dn = tr_jv_get(root, "directNetwork");
    if (!tr_jv_is_obj(dn)) return;
    const tr_jv_t *en = tr_jv_get(dn, "enabled");
    if (en && en->type == TR_JV_BOOL) {
        out->enabled = en->u.b;
        out->has_enabled = true;
    }
    uint16_t p = TR_DIRECT_DEFAULT_PORT;
    if (tr_settings_parse_direct_port_jv(tr_jv_get(dn, "port"), 0, &p)) {
        out->port = p;
    }
    const char *tok = tr_jv_str(tr_jv_get(dn, "token"), NULL);
    if (tok && tok[0]) {
        snprintf(out->token, sizeof(out->token), "%s", tok);
    }
}

static bool parse_share_tab_from_doc(const tr_jv_t *root) {
    if (!root) return false;
    const char *tab = tr_jv_str(tr_jv_get(root, "shareTab"), NULL);
    return (tab && strcmp(tab, "direct") == 0);
}

static bool write_settings_state_locked(const char *path,
                                        const tr_direct_settings_t *dn,
                                        bool write_direct,
                                        bool share_tab_direct) {
    tr_jb_t jb;
    tr_jb_init(&jb, 256);
    tr_jb_obj_begin(&jb);
    if (write_direct) {
        tr_jb_kv_obj_begin(&jb, "directNetwork");
        tr_jb_kv_bool(&jb, "enabled", dn->enabled);
        tr_jb_kv_uint(&jb, "port", dn->port ? dn->port : TR_DIRECT_DEFAULT_PORT);
        tr_jb_kv_str(&jb, "token", dn->token);
        tr_jb_obj_end(&jb);
    }
    tr_jb_kv_str(&jb, "shareTab", share_tab_direct ? "direct" : "tailscale");
    tr_jb_obj_end(&jb);

    size_t len = 0;
    char *json = tr_jb_take(&jb, &len);
    if (!json) return false;
    bool ok = tr_settings_write_atomic_0600(path, json, len);
    free(json);
    return ok;
}

void tr_settings_load_direct(tr_direct_settings_t *out) {
    if (!out) return;
    tr_jv_t *root = read_settings_doc();
    parse_direct_from_doc(root, out);
    tr_json_free(root);
}

bool tr_settings_resolve_direct_enabled(const tr_direct_settings_t *cfg, bool tailscale_installed) {
    if (cfg && cfg->has_enabled) {
        return cfg->enabled;
    }
    return !tailscale_installed;
}

bool tr_settings_save_direct(const tr_direct_settings_t *cfg) {
    if (!cfg) return false;
    char path[PATH_MAX];
    if (!tr_settings_path(path, sizeof(path))) return false;
    int lock_fd = tr_settings_lock_acquire(path);
    if (lock_fd < 0) return false;
    tr_jv_t *root = read_settings_doc();
    bool share_tab_direct = parse_share_tab_from_doc(root);
    tr_json_free(root);
    bool ok = write_settings_state_locked(path, cfg, true, share_tab_direct);
    tr_settings_lock_release(lock_fd);
    return ok;
}

bool tr_settings_load_share_tab_is_direct(void) {
    tr_jv_t *root = read_settings_doc();
    bool is_direct = parse_share_tab_from_doc(root);
    tr_json_free(root);
    return is_direct;
}

bool tr_settings_local_key_path(char *out, size_t cap) {
    if (!out || cap == 0) return false;
    const char *override = getenv("TAILREMOTE_SETTINGS_PATH");
    if (override && override[0]) {
        const char *slash = strrchr(override, '/');
        if (slash && slash != override) {
            size_t dir_len = (size_t)(slash - override);
            int n = snprintf(out, cap, "%.*s/local.key", (int)dir_len, override);
            return n > 0 && (size_t)n < cap;
        }
        int n = snprintf(out, cap, "local.key");
        return n > 0 && (size_t)n < cap;
    }
    char dir[PATH_MAX];
    if (!tr_settings_config_dir(dir, sizeof(dir))) return false;
    int n = snprintf(out, cap, "%s/local.key", dir);
    return n > 0 && (size_t)n < cap;
}

bool tr_settings_is_valid_local_key(const char *key) {
    if (!key) return false;
    size_t len = strlen(key);
    if (len != TR_LOCAL_KEY_HEX_LEN) return false;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)key[i];
        bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        if (!ok) return false;
    }
    return true;
}

bool tr_settings_write_local_key(const char *key) {
    if (!tr_settings_is_valid_local_key(key)) return false;
    char path[PATH_MAX];
    if (!tr_settings_local_key_path(path, sizeof(path))) return false;
    int lock_fd = tr_settings_lock_acquire(path);
    if (lock_fd < 0) return false;
    char payload[TR_LOCAL_KEY_HEX_LEN + 2];
    int n = snprintf(payload, sizeof(payload), "%s\n", key);
    bool ok = (n == TR_LOCAL_KEY_HEX_LEN + 1) &&
              tr_settings_write_atomic_0600(path, payload, (size_t)n);
    tr_settings_lock_release(lock_fd);
    return ok;
}

bool tr_settings_read_local_key(char *out, size_t cap) {
    if (!out || cap < TR_LOCAL_KEY_HEX_LEN + 1) return false;
    out[0] = '\0';
    char path[PATH_MAX];
    if (!tr_settings_local_key_path(path, sizeof(path))) return false;
    if (!verify_or_repair_parent_dir(path, false)) return false;
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return false;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != geteuid() ||
        (st.st_mode & 0077) != 0 || st.st_size <= 0 || st.st_size > 256) {
        close(fd);
        return false;
    }
    char buf[257];
    size_t n = 0;
    while (n < sizeof(buf) - 1) {
        ssize_t r = read(fd, buf + n, sizeof(buf) - 1 - n);
        if (r < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return false;
        }
        if (r == 0) break;
        n += (size_t)r;
    }
    close(fd);
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' ||
                     buf[n - 1] == ' ' || buf[n - 1] == '\t')) {
        --n;
    }
    buf[n] = '\0';
    if (!tr_settings_is_valid_local_key(buf)) return false;
    memcpy(out, buf, TR_LOCAL_KEY_HEX_LEN + 1);
    return true;
}

static bool local_key_const_time_eq(const char *a, const char *b) {
    if (!a || !b) return false;
    size_t la = strlen(a), lb = strlen(b);
    if (la == 0 || la != lb) return false;
    unsigned char diff = 0;
    for (size_t i = 0; i < la; ++i) {
        diff |= (unsigned char)a[i] ^ (unsigned char)b[i];
    }
    return diff == 0;
}

void tr_settings_remove_local_key(const char *expected_key) {
    char path[PATH_MAX];
    if (!tr_settings_local_key_path(path, sizeof(path))) return;
    int lock_fd = tr_settings_lock_acquire(path);
    if (lock_fd < 0) return;
    if (expected_key && expected_key[0]) {
        char current[TR_LOCAL_KEY_HEX_LEN + 1];
        if (!tr_settings_read_local_key(current, sizeof(current)) ||
            !local_key_const_time_eq(current, expected_key)) {
            tr_settings_lock_release(lock_fd);
            return;
        }
    }
    (void)unlink(path);
    tr_settings_lock_release(lock_fd);
}

bool tr_settings_save_share_tab_is_direct(bool is_direct) {
    char path[PATH_MAX];
    if (!tr_settings_path(path, sizeof(path))) return false;
    int lock_fd = tr_settings_lock_acquire(path);
    if (lock_fd < 0) return false;
    tr_jv_t *root = read_settings_doc();
    tr_direct_settings_t dn;
    parse_direct_from_doc(root, &dn);
    tr_json_free(root);
    bool ok = write_settings_state_locked(path, &dn, dn.has_enabled, is_direct);
    tr_settings_lock_release(lock_fd);
    return ok;
}
