#include "tr_transfer_internal.h"
#include "tailhttp/tailhttp.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef __linux__
#include <sys/random.h>
#endif
#include <time.h>
#include <unistd.h>
#if defined(__linux__) && !defined(RENAME_NOREPLACE)
#include <linux/fs.h>
#endif

#define TR_PROBED_TTL_MS        (15ULL * 60ULL * 1000ULL)
#define TR_TRANSFER_MAX_SEGMENTS 32

static uint64_t monotonic_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000ULL);
}

static bool read_csprng_bytes(uint8_t *buf, size_t len) {
    size_t got = 0;
#ifdef __linux__
    while (got < len) {
        ssize_t r = getrandom(buf + got, len - got, 0);
        if (r > 0) {
            got += (size_t)r;
            continue;
        }
        if (r < 0 && errno == EINTR) continue;
        if (r < 0 && errno == ENOSYS) break;
        return false;
    }
    if (got == len) return true;
#endif
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    while (got < len) {
        ssize_t r = read(fd, buf + got, len - got);
        if (r > 0) {
            got += (size_t)r;
            continue;
        }
        if (r < 0 && errno == EINTR) continue;
        close(fd);
        return false;
    }
    close(fd);
    return true;
}

static bool random_hex(char *out, size_t bytes_count) {
    if (!out || bytes_count == 0 || bytes_count > 32) {
        if (out) out[0] = '\0';
        return false;
    }
    uint8_t raw[32];
    if (!read_csprng_bytes(raw, bytes_count)) {
        out[0] = '\0';
        return false;
    }
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < bytes_count; ++i) {
        out[i * 2]     = hex[raw[i] >> 4];
        out[i * 2 + 1] = hex[raw[i] & 0xF];
    }
    out[bytes_count * 2] = '\0';
    return true;
}

static bool has_control_chars(const char *s) {
    for (; *s; ++s) {
        unsigned char c = (unsigned char)*s;
        if (c < 0x20 || c == 0x7F) return true;
    }
    return false;
}

static bool canonicalize_real_dir(const char *raw_path, char *out, size_t out_cap) {
    if (!raw_path || !raw_path[0] || strlen(raw_path) >= PATH_MAX) return false;
    if (has_control_chars(raw_path)) return false;
    char resolved[PATH_MAX];
    if (!realpath(raw_path, resolved)) return false;
    struct stat st;
    if (stat(resolved, &st) != 0 || !S_ISDIR(st.st_mode)) return false;
    if (strlen(resolved) + 1 > out_cap) return false;
    memcpy(out, resolved, strlen(resolved) + 1);
    return true;
}

void tr_transfer_resolve_user_dir(const char *env_override, const char *subdir, char *out, size_t cap) {
    if (env_override) {
        const char *v = getenv(env_override);
        if (v && v[0] == '/') {
            snprintf(out, cap, "%s", v);
            mkdir(out, 0755);
            return;
        }
    }
    const char *home = getenv("HOME");
    if (home && home[0] == '/') {
        snprintf(out, cap, "%s/%s", home, subdir);
        mkdir(out, 0755);
        return;
    }
    snprintf(out, cap, "/tmp/tailremote-%s-%u", subdir, (unsigned)getuid());
    mkdir(out, 0700);
}

static size_t bidi_utf8_len(const unsigned char *p) {
    if (p[0] == 0xD8 && p[1] == 0x9C) return 2;
    if (p[0] == 0xE2 && p[1] == 0x80 &&
        (p[2] == 0x8E || p[2] == 0x8F || (p[2] >= 0xAA && p[2] <= 0xAE))) {
        return 3;
    }
    if (p[0] == 0xE2 && p[1] == 0x81 && (p[2] >= 0xA6 && p[2] <= 0xA9)) {
        return 3;
    }
    return 0;
}

static void strip_bidi_utf8_inplace(char *s) {
    char *r = s;
    char *w = s;
    while (*r) {
        size_t skip = bidi_utf8_len((const unsigned char *)r);
        if (skip > 0) {
            r += skip;
            continue;
        }
        *w++ = *r++;
    }
    *w = '\0';
}

static void sanitize_leaf(const char *raw, char *out, size_t cap) {
    char decoded[512];
    if (!raw || !raw[0] || !tailhttp_percent_decode(raw, decoded, sizeof(decoded))) {
        snprintf(decoded, sizeof(decoded), "%s", (raw && raw[0]) ? raw : "file");
    }
    /* Take last component after '/' or '\\' */
    const char *base = decoded;
    for (const char *p = decoded; *p; ++p) {
        if (*p == '/' || *p == '\\') base = p + 1;
    }
    size_t len = 0;
    for (const char *p = base; *p && len + 1 < cap; ) {
        size_t skip = bidi_utf8_len((const unsigned char *)p);
        if (skip > 0) {
            p += skip;
            continue;
        }
        unsigned char c = (unsigned char)*p++;
        if (c < 0x20 || c == 0x7F || c == '/' || c == '\\') {
            out[len++] = '_';
        } else {
            out[len++] = (char)c;
        }
    }
    out[len] = '\0';
    /* Trim leading/trailing spaces */
    size_t start = 0;
    while (out[start] == ' ' || out[start] == '\t') start++;
    if (start > 0) memmove(out, out + start, len - start + 1);
    len = strlen(out);
    while (len > 0 && (out[len - 1] == ' ' || out[len - 1] == '\t')) out[--len] = '\0';

    if (len == 0 || strcmp(out, ".") == 0 || strcmp(out, "..") == 0) {
        snprintf(out, cap, "file-%llu", (unsigned long long)time(NULL));
    }
}

static bool sanitize_transfer_id(const char *raw, char *out, size_t cap) {
    if (!raw || !raw[0]) return false;
    size_t len = 0;
    for (const char *p = raw; *p && len + 1 < cap; ++p) {
        unsigned char c = (unsigned char)*p;
        if (isalnum(c) || c == '-' || c == '_') {
            out[len++] = (char)c;
        } else {
            return false;
        }
    }
    out[len] = '\0';
    return len > 0 && len <= 64;
}

/* Split and validate a relative path into safe subdirectory segments.
 * Rejects "..", ".", leading '/', control characters, and symlinks along the path. */
static bool ensure_safe_subdirs(const char *root_dir, const char *raw_rel_path,
                                bool include_last_as_dir,
                                char *out_dir, size_t out_dir_cap,
                                char *out_leaf, size_t out_leaf_cap) {
    snprintf(out_dir, out_dir_cap, "%s", root_dir);
    if (out_leaf && out_leaf_cap > 0) out_leaf[0] = '\0';
    if (!raw_rel_path || !raw_rel_path[0]) return true;

    char decoded[1024];
    if (!tailhttp_percent_decode(raw_rel_path, decoded, sizeof(decoded))) return false;
    if (has_control_chars(decoded) || decoded[0] == '/' || decoded[0] == '\\') return false;

    /* Collect segments */
    char *segs[TR_TRANSFER_MAX_SEGMENTS];
    size_t seg_count = 0;
    char *p = decoded;
    while (*p) {
        while (*p == '/' || *p == '\\') p++;
        if (!*p) break;
        char *start = p;
        while (*p && *p != '/' && *p != '\\') p++;
        if (*p) *p++ = '\0';
        strip_bidi_utf8_inplace(start);
        if (strcmp(start, ".") == 0 || strcmp(start, "..") == 0 || start[0] == '\0') {
            return false;
        }
        if (seg_count >= TR_TRANSFER_MAX_SEGMENTS) return false;
        segs[seg_count++] = start;
    }
    if (seg_count == 0) return true;

    size_t dir_count = include_last_as_dir ? seg_count : (seg_count - 1);
    if (!include_last_as_dir && out_leaf && out_leaf_cap > 0) {
        sanitize_leaf(segs[seg_count - 1], out_leaf, out_leaf_cap);
    }

    for (size_t i = 0; i < dir_count; ++i) {
        char next[PATH_MAX];
        int n = snprintf(next, sizeof(next), "%s/%s", out_dir, segs[i]);
        if (n <= 0 || (size_t)n >= sizeof(next)) return false;

        struct stat st;
        if (lstat(next, &st) == 0) {
            if (S_ISLNK(st.st_mode) || !S_ISDIR(st.st_mode)) return false;
        } else if (errno == ENOENT) {
            if (mkdir(next, 0755) != 0 && errno != EEXIST) return false;
            if (lstat(next, &st) != 0 || S_ISLNK(st.st_mode) || !S_ISDIR(st.st_mode)) return false;
        } else {
            return false;
        }
        snprintf(out_dir, out_dir_cap, "%s", next);
    }
    return true;
}

tr_transfer_t *tr_transfer_create(void) {
    tr_transfer_t *t = (tr_transfer_t *)calloc(1, sizeof(*t));
    if (!t) return NULL;
    pthread_mutex_init(&t->mu, NULL);
    tr_transfer_ensure_staging_dir(t->clipboard_dir, sizeof(t->clipboard_dir));
    tr_transfer_prune_staging(t->clipboard_dir, 600, NULL);
    return t;
}

void tr_transfer_destroy(tr_transfer_t *t) {
    if (!t) return;
    pthread_mutex_destroy(&t->mu);
    free(t);
}

bool tr_transfer_register_probed_folder(tr_transfer_t *t, const char *raw_path) {
    if (!t || !raw_path || !raw_path[0]) return false;
    char canon[PATH_MAX];
    if (!canonicalize_real_dir(raw_path, canon, sizeof(canon))) return false;

    uint64_t now = monotonic_ms();
    uint64_t expiry = now + TR_PROBED_TTL_MS;

    pthread_mutex_lock(&t->mu);
    /* Purge expired inactive entries and check for existing match */
    int free_idx = -1;
    int oldest_inactive_idx = -1;
    uint64_t oldest_expiry = UINT64_MAX;

    for (int i = 0; i < TR_MAX_PROBED_FOLDERS; ++i) {
        probed_folder_t *e = &t->probed[i];
        if (e->in_use && e->active_count <= 0 && e->expires_at_ms <= now) {
            e->in_use = false;
        }
        if (e->in_use) {
            if (strcmp(e->key, canon) == 0) {
                e->expires_at_ms = expiry;
                pthread_mutex_unlock(&t->mu);
                return true;
            }
            if (e->active_count <= 0 && e->expires_at_ms < oldest_expiry) {
                oldest_expiry = e->expires_at_ms;
                oldest_inactive_idx = i;
            }
        } else if (free_idx < 0) {
            free_idx = i;
        }
    }

    int slot = free_idx >= 0 ? free_idx : oldest_inactive_idx;
    if (slot < 0) {
        pthread_mutex_unlock(&t->mu);
        return false;
    }
    probed_folder_t *dst = &t->probed[slot];
    dst->in_use = true;
    snprintf(dst->key, sizeof(dst->key), "%s", canon);
    dst->active_count = 0;
    dst->expires_at_ms = expiry;
    pthread_mutex_unlock(&t->mu);
    return true;
}

void tr_transfer_release_folder_lease(tr_transfer_t *t, const char *lease_key) {
    if (!t || !lease_key || !lease_key[0]) return;
    uint64_t now = monotonic_ms();
    pthread_mutex_lock(&t->mu);
    for (int i = 0; i < TR_MAX_PROBED_FOLDERS; ++i) {
        probed_folder_t *e = &t->probed[i];
        if (e->in_use && strcmp(e->key, lease_key) == 0) {
            if (e->active_count > 0) e->active_count--;
            e->expires_at_ms = now + TR_PROBED_TTL_MS;
            break;
        }
    }
    pthread_mutex_unlock(&t->mu);
}

static bool acquire_probed_folder_lease(tr_transfer_t *t, const char *raw_dest_path,
                                        bool take_lease, char *out_canon, size_t out_cap,
                                        char *out_lease_key, size_t lease_cap,
                                        int *http_status, char *err_out, size_t err_cap) {
    if (!raw_dest_path || !raw_dest_path[0] || strlen(raw_dest_path) > 2048) {
        if (http_status) *http_status = 400;
        if (err_out) snprintf(err_out, err_cap, "Invalid destination folder.");
        return false;
    }
    char decoded[PATH_MAX];
    if (!tailhttp_percent_decode(raw_dest_path, decoded, sizeof(decoded)) ||
        has_control_chars(decoded)) {
        if (http_status) *http_status = 400;
        if (err_out) snprintf(err_out, err_cap, "Invalid destination folder.");
        return false;
    }
    char canon[PATH_MAX];
    if (!canonicalize_real_dir(decoded, canon, sizeof(canon))) {
        if (http_status) *http_status = 400;
        if (err_out) snprintf(err_out, err_cap, "Invalid destination folder.");
        return false;
    }

    uint64_t now = monotonic_ms();
    bool permitted = false;
    pthread_mutex_lock(&t->mu);
    for (int i = 0; i < TR_MAX_PROBED_FOLDERS; ++i) {
        probed_folder_t *e = &t->probed[i];
        if (e->in_use && strcmp(e->key, canon) == 0 &&
            (e->active_count > 0 || e->expires_at_ms > now)) {
            e->expires_at_ms = now + TR_PROBED_TTL_MS;
            if (take_lease) {
                e->active_count++;
                if (out_lease_key && lease_cap > 0) {
                    snprintf(out_lease_key, lease_cap, "%s", e->key);
                }
            }
            permitted = true;
            break;
        }
    }
    pthread_mutex_unlock(&t->mu);

    if (!permitted) {
        if (http_status) *http_status = 403;
        if (err_out) snprintf(err_out, err_cap, "Destination folder is not permitted.");
        return false;
    }
    snprintf(out_canon, out_cap, "%s", canon);
    return true;
}

int tr_transfer_open_temp(const char *dir, char *out_temp_path, size_t out_cap) {
    for (int attempt = 0; attempt < 16; ++attempt) {
        char rand_hex[25];
        if (!random_hex(rand_hex, 12)) return -1;
        char tmp[PATH_MAX];
        int n = snprintf(tmp, sizeof(tmp), "%s/.tailremote.part.%s.tmp", dir, rand_hex);
        if (n <= 0 || (size_t)n >= sizeof(tmp) || (size_t)n >= out_cap) return -1;

        int flags = O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC;
#ifdef O_NOFOLLOW
        flags |= O_NOFOLLOW;
#endif
        int fd = open(tmp, flags, 0644);
        if (fd >= 0) {
            snprintf(out_temp_path, out_cap, "%s", tmp);
            return fd;
        }
        if (errno != EEXIST) return -1;
    }
    return -1;
}

bool tr_transfer_publish_file(const char *temp_path, const char *dir, const char *leaf,
                              char *out_path, size_t out_path_cap,
                              char *out_leaf, size_t out_leaf_cap) {
    const char *dot = strrchr(leaf, '.');
    char stem[256];
    char ext[64];
    if (dot && dot != leaf && strlen(dot) < sizeof(ext)) {
        size_t slen = (size_t)(dot - leaf);
        if (slen >= sizeof(stem)) slen = sizeof(stem) - 1;
        memcpy(stem, leaf, slen);
        stem[slen] = '\0';
        snprintf(ext, sizeof(ext), "%s", dot);
    } else {
        snprintf(stem, sizeof(stem), "%s", leaf);
        ext[0] = '\0';
    }

    for (int attempt = 0; attempt < 1000; ++attempt) {
        char candidate_leaf[320];
        if (attempt == 0) {
            snprintf(candidate_leaf, sizeof(candidate_leaf), "%s%s", stem, ext);
        } else {
            snprintf(candidate_leaf, sizeof(candidate_leaf), "%s (%d)%s", stem, attempt + 1, ext);
        }
        char full[PATH_MAX];
        int n = snprintf(full, sizeof(full), "%s/%s", dir, candidate_leaf);
        if (n <= 0 || (size_t)n >= sizeof(full) || (size_t)n >= out_path_cap) return false;

#if defined(__linux__) && defined(RENAME_NOREPLACE)
        if (renameat2(AT_FDCWD, temp_path, AT_FDCWD, full, RENAME_NOREPLACE) == 0) {
            snprintf(out_path, out_path_cap, "%s", full);
            snprintf(out_leaf, out_leaf_cap, "%s", candidate_leaf);
            return true;
        }
        if (errno == EEXIST) continue;
        if (errno != EINVAL && errno != ENOSYS && errno != EOPNOTSUPP) return false;
#endif

        if (link(temp_path, full) == 0) {
            if (unlink(temp_path) != 0 && errno != ENOENT) {
                unlink(full);
                return false;
            }
            snprintf(out_path, out_path_cap, "%s", full);
            snprintf(out_leaf, out_leaf_cap, "%s", candidate_leaf);
            return true;
        }
        if (errno == EEXIST) continue;
        return false;
    }
    return false;
}

int tr_transfer_begin_upload(tr_transfer_t *t,
                             const char *raw_filename,
                             const char *destination,
                             const char *raw_rel_path,
                             const char *transfer_id,
                             const char *raw_dest_path,
                             bool is_dir,
                             tr_upload_handle_t *out,
                             int *http_status,
                             char *err_out,
                             size_t err_cap) {
    if (!t || !out) return -1;
    memset(out, 0, sizeof(*out));
    out->fd = -1;
    if (http_status) *http_status = 500;

    const char *dest = (destination && destination[0]) ? destination : "downloads";
    char root_dir[PATH_MAX];
    char tid_clean[64] = {0};

    if (strcmp(dest, "folder") == 0) {
        if (!acquire_probed_folder_lease(t, raw_dest_path, !is_dir,
                                         root_dir, sizeof(root_dir),
                                         out->lease_key, sizeof(out->lease_key),
                                         http_status, err_out, err_cap)) {
            return -1;
        }
    } else if (strcmp(dest, "desktop") == 0) {
        tr_transfer_resolve_user_dir("XDG_DESKTOP_DIR", "Desktop", root_dir, sizeof(root_dir));
    } else if (strcmp(dest, "clipboard") == 0) {
        tr_transfer_ensure_staging_dir(t->clipboard_dir, sizeof(t->clipboard_dir));
        bool have_tid = sanitize_transfer_id(transfer_id, tid_clean, sizeof(tid_clean));
        tr_transfer_prune_staging(t->clipboard_dir, 600, have_tid ? tid_clean : NULL);
        if (have_tid) {
            snprintf(root_dir, sizeof(root_dir), "%s/%s", t->clipboard_dir, tid_clean);
            mkdir(root_dir, 0700);
        } else {
            snprintf(root_dir, sizeof(root_dir), "%s", t->clipboard_dir);
        }
    } else {
        tr_transfer_resolve_user_dir("XDG_DOWNLOAD_DIR", "Downloads", root_dir, sizeof(root_dir));
    }

    char leaf[256];
    sanitize_leaf(raw_filename, leaf, sizeof(leaf));

    char target_dir[PATH_MAX];
    char rel_leaf[256] = {0};
    if (is_dir) {
        const char *rel = (raw_rel_path && raw_rel_path[0]) ? raw_rel_path : leaf;
        if (!ensure_safe_subdirs(root_dir, rel, true, target_dir, sizeof(target_dir), NULL, 0)) {
            tr_transfer_release_folder_lease(t, out->lease_key);
            out->lease_key[0] = '\0';
            if (http_status) *http_status = 400;
            if (err_out) snprintf(err_out, err_cap, "Invalid relative directory path.");
            return -1;
        }
        snprintf(out->full_path, sizeof(out->full_path), "%s", target_dir);
        snprintf(out->leaf_name, sizeof(out->leaf_name), "%s", leaf);
        if (tid_clean[0]) {
            snprintf(out->rel_path, sizeof(out->rel_path), "%s/%s", tid_clean, rel);
        } else {
            snprintf(out->rel_path, sizeof(out->rel_path), "%s", rel);
        }
        return 0;
    }

    if (!ensure_safe_subdirs(root_dir, raw_rel_path, false,
                             target_dir, sizeof(target_dir),
                             rel_leaf, sizeof(rel_leaf))) {
        tr_transfer_release_folder_lease(t, out->lease_key);
        out->lease_key[0] = '\0';
        if (http_status) *http_status = 400;
        if (err_out) snprintf(err_out, err_cap, "Invalid relative path.");
        return -1;
    }

    const char *final_leaf_req = rel_leaf[0] ? rel_leaf : leaf;
    int fd = tr_transfer_open_temp(target_dir, out->temp_path, sizeof(out->temp_path));
    if (fd < 0) {
        tr_transfer_release_folder_lease(t, out->lease_key);
        out->lease_key[0] = '\0';
        if (http_status) *http_status = 500;
        if (err_out) snprintf(err_out, err_cap, "Could not create temporary upload file.");
        return -1;
    }
    out->fd = fd;
    snprintf(out->target_dir, sizeof(out->target_dir), "%s", target_dir);
    snprintf(out->requested_leaf, sizeof(out->requested_leaf), "%s", final_leaf_req);
    snprintf(out->tid_clean, sizeof(out->tid_clean), "%s", tid_clean);
    return 0;
}

void tr_transfer_abort_upload(tr_transfer_t *t, tr_upload_handle_t *h) {
    if (!h) return;
    if (h->fd >= 0) {
        close(h->fd);
        h->fd = -1;
    }
    if (h->temp_path[0]) {
        unlink(h->temp_path);
        h->temp_path[0] = '\0';
    }
    if (t && h->lease_key[0]) {
        tr_transfer_release_folder_lease(t, h->lease_key);
        h->lease_key[0] = '\0';
    }
}

int tr_transfer_finish_upload(tr_transfer_t *t, tr_upload_handle_t *h) {
    if (!h) return -1;
    int close_rc = 0;
    if (h->fd >= 0) {
        close_rc = close(h->fd);
        h->fd = -1;
    }
    int rc = 0;
    if (h->temp_path[0]) {
        if (close_rc != 0 ||
            !tr_transfer_publish_file(h->temp_path, h->target_dir, h->requested_leaf,
                                      h->full_path, sizeof(h->full_path),
                                      h->leaf_name, sizeof(h->leaf_name))) {
            unlink(h->temp_path);
            rc = -1;
        } else {
            if (h->tid_clean[0]) {
                snprintf(h->rel_path, sizeof(h->rel_path), "%s/%s", h->tid_clean, h->leaf_name);
            } else {
                snprintf(h->rel_path, sizeof(h->rel_path), "%s", h->leaf_name);
            }
        }
        h->temp_path[0] = '\0';
    }
    if (t && h->lease_key[0]) {
        tr_transfer_release_folder_lease(t, h->lease_key);
        h->lease_key[0] = '\0';
    }
    return rc;
}
