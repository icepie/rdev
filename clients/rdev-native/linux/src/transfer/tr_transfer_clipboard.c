#include "tr_transfer_internal.h"
#include "tr_input.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define TR_TRANSFER_MAX_DEPTH    34

static void remove_tree_recursive(const char *path, int depth) {
    if (!path || !path[0] || depth > TR_TRANSFER_MAX_DEPTH) return;
    struct stat st;
    if (lstat(path, &st) != 0) return;
    if (!S_ISDIR(st.st_mode) || S_ISLNK(st.st_mode)) {
        unlink(path);
        return;
    }
    DIR *d = opendir(path);
    if (d) {
        struct dirent *ent;
        while ((ent = readdir(d)) != NULL) {
            if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
            char child[PATH_MAX];
            int n = snprintf(child, sizeof(child), "%s/%s", path, ent->d_name);
            if (n > 0 && (size_t)n < sizeof(child)) {
                remove_tree_recursive(child, depth + 1);
            }
        }
        closedir(d);
    }
    rmdir(path);
}

static bool tree_is_active_or_recent(const char *path, time_t now, time_t max_age_sec, int depth) {
    if (!path || !path[0] || depth > TR_TRANSFER_MAX_DEPTH) return true;
    struct stat st;
    if (lstat(path, &st) != 0) return true;
    if (now <= st.st_mtime || (now - st.st_mtime) <= max_age_sec) return true;
    if (!S_ISDIR(st.st_mode) || S_ISLNK(st.st_mode)) return false;

    DIR *d = opendir(path);
    if (!d) return true;
    bool active = false;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
        if (strncmp(ent->d_name, ".tailremote.part.", 17) == 0 ||
            strstr(ent->d_name, ".part") != NULL) {
            active = true;
            break;
        }
        char child[PATH_MAX];
        int n = snprintf(child, sizeof(child), "%s/%s", path, ent->d_name);
        if (n <= 0 || (size_t)n >= sizeof(child) ||
            tree_is_active_or_recent(child, now, max_age_sec, depth + 1)) {
            active = true;
            break;
        }
    }
    closedir(d);
    return active;
}

void tr_transfer_prune_staging(const char *drops_dir, time_t max_age_sec, const char *skip_name) {
    if (!drops_dir || !drops_dir[0]) return;
    DIR *d = opendir(drops_dir);
    if (!d) return;
    time_t now = time(NULL);
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (ent->d_name[0] == '.') continue;
        if (skip_name && skip_name[0] && strcmp(ent->d_name, skip_name) == 0) continue;
        char child[PATH_MAX];
        int n = snprintf(child, sizeof(child), "%s/%s", drops_dir, ent->d_name);
        if (n <= 0 || (size_t)n >= sizeof(child)) continue;
        if (!tree_is_active_or_recent(child, now, max_age_sec, 0)) {
            remove_tree_recursive(child, 0);
        }
    }
    closedir(d);
}

void tr_transfer_ensure_staging_dir(char *out, size_t cap) {
    const char *home = getenv("HOME");
    if (home && home[0] == '/') {
        char cache_dir[PATH_MAX];
        char tr_dir[PATH_MAX];
        int n1 = snprintf(cache_dir, sizeof(cache_dir), "%s/.cache", home);
        int n2 = snprintf(tr_dir, sizeof(tr_dir), "%s/.cache/tailremote", home);
        int n3 = snprintf(out, cap, "%s/.cache/tailremote/drops", home);
        if (n1 > 0 && (size_t)n1 < sizeof(cache_dir) &&
            n2 > 0 && (size_t)n2 < sizeof(tr_dir) &&
            n3 > 0 && (size_t)n3 < cap) {
            (void)mkdir(cache_dir, 0755);
            (void)mkdir(tr_dir, 0700);
            if (mkdir(out, 0700) == 0 || errno == EEXIST) {
                return;
            }
        }
    }
    snprintf(out, cap, "/tmp/tailremote-clipboard-%u", (unsigned)getuid());
    (void)mkdir(out, 0700);
}

char *tr_transfer_clipboard_get_text(tr_transfer_t *t) {
    (void)t;
    char mime[128] = {0};
    uint8_t *data = NULL;
    size_t len = 0;
    if (tr_clipboard_read(mime, sizeof(mime), &data, &len) != 0 || !data) {
        free(data);
        return strdup("");
    }
    return (char *)data;
}

int tr_transfer_clipboard_set_text(tr_transfer_t *t, const char *text, size_t len) {
    (void)t;
    if (!text) return -1;
    return tr_clipboard_write("text/plain;charset=utf-8", (const uint8_t *)text, len);
}

int tr_transfer_clipboard_set_html(tr_transfer_t *t, const char *html, size_t html_len,
                                   const char *fallback_text, size_t text_len) {
    (void)t;
    if (!html) return -1;
    if (tr_clipboard_write("text/html", (const uint8_t *)html, html_len) == 0) {
        return 0;
    }
    if (fallback_text && text_len > 0) {
        return tr_clipboard_write("text/plain;charset=utf-8",
                                  (const uint8_t *)fallback_text, text_len);
    }
    return -1;
}

int tr_transfer_build_uri_list(tr_transfer_t *t, const char *const *rel_paths, size_t count,
                               char **uris_out, size_t *len_out,
                               char *err_out, size_t err_cap) {
    if (uris_out) *uris_out = NULL;
    if (len_out) *len_out = 0;
    if (!t || !rel_paths || count == 0 || !uris_out || !len_out) {
        if (err_out) snprintf(err_out, err_cap, "No clipboard files specified.");
        return -1;
    }
    char root_real[PATH_MAX];
    if (!realpath(t->clipboard_dir, root_real)) {
        if (err_out) snprintf(err_out, err_cap, "Clipboard staging directory unavailable.");
        return -1;
    }
    size_t root_len = strlen(root_real);

    /* Build RFC 2483 text/uri-list */
    size_t cap = 4096;
    size_t len = 0;
    char *uris = (char *)malloc(cap);
    if (!uris) return -1;
    uris[0] = '\0';

    for (size_t i = 0; i < count; ++i) {
        const char *rp = rel_paths[i];
        if (!rp || !rp[0] || strstr(rp, "..") != NULL || rp[0] == '/') continue;
        char candidate[PATH_MAX];
        snprintf(candidate, sizeof(candidate), "%s/%s", root_real, rp);
        char resolved[PATH_MAX];
        if (!realpath(candidate, resolved)) continue;
        if (strncmp(resolved, root_real, root_len) != 0 || resolved[root_len] != '/') continue;

        /* Percent-encode path into file:// URI */
        size_t need = 7 + strlen(resolved) * 3 + 3;
        if (len + need > cap) {
            size_t ncap = (len + need) * 2;
            char *nb = (char *)realloc(uris, ncap);
            if (!nb) {
                free(uris);
                return -1;
            }
            uris = nb;
            cap = ncap;
        }
        memcpy(uris + len, "file://", 7);
        len += 7;
        for (const char *p = resolved; *p; ++p) {
            unsigned char c = (unsigned char)*p;
            if (isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' || c == '~') {
                uris[len++] = (char)c;
            } else {
                len += (size_t)snprintf(uris + len, 4, "%%%02X", (unsigned)c);
            }
        }
        uris[len++] = '\r';
        uris[len++] = '\n';
        uris[len] = '\0';
    }

    if (len == 0) {
        free(uris);
        if (err_out) snprintf(err_out, err_cap, "No valid clipboard files found.");
        return -1;
    }

    *uris_out = uris;
    *len_out = len;
    return 0;
}

int tr_transfer_clipboard_set_files(tr_transfer_t *t, const char *const *rel_paths, size_t count,
                                    char *err_out, size_t err_cap) {
    char *uris = NULL;
    size_t len = 0;
    if (tr_transfer_build_uri_list(t, rel_paths, count, &uris, &len, err_out, err_cap) != 0) {
        return -1;
    }
    int rc = tr_clipboard_write("text/uri-list", (const uint8_t *)uris, len);
    free(uris);
    if (rc != 0 && err_out) {
        snprintf(err_out, err_cap, "Clipboard write failed.");
    }
    return rc;
}

static bool copy_and_publish_unique_file(const char *src_path,
                                           const char *dst_dir,
                                           const char *leaf,
                                           char *out_path, size_t out_path_cap,
                                           char *out_leaf, size_t out_leaf_cap) {
    int in_fd = open(src_path, O_RDONLY | O_CLOEXEC);
    if (in_fd < 0) return false;

    char tmp_path[PATH_MAX];
    int out_fd = tr_transfer_open_temp(dst_dir, tmp_path, sizeof(tmp_path));
    if (out_fd < 0) {
        close(in_fd);
        return false;
    }

    uint8_t buf[65536];
    bool ok = true;
    for (;;) {
        ssize_t r = read(in_fd, buf, sizeof(buf));
        if (r == 0) break;
        if (r < 0) {
            if (errno == EINTR) continue;
            ok = false;
            break;
        }
        size_t off = 0;
        while (off < (size_t)r) {
            ssize_t w = write(out_fd, buf + off, (size_t)r - off);
            if (w < 0) {
                if (errno == EINTR) continue;
                ok = false;
                break;
            }
            off += (size_t)w;
        }
        if (!ok) break;
    }

    int close_rc = close(out_fd);
    close(in_fd);
    if (!ok || close_rc != 0 ||
        !tr_transfer_publish_file(tmp_path, dst_dir, leaf, out_path, out_path_cap,
                                  out_leaf, out_leaf_cap)) {
        unlink(tmp_path);
        return false;
    }
    unlink(src_path);
    return true;
}

static bool copy_dir_tree_contents(const char *src_dir, const char *dst_dir, int depth) {
    if (!src_dir || !dst_dir || depth > TR_TRANSFER_MAX_DEPTH) return false;
    DIR *d = opendir(src_dir);
    if (!d) return false;

    bool ok = true;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
        char src_child[PATH_MAX];
        char dst_child[PATH_MAX];
        int n1 = snprintf(src_child, sizeof(src_child), "%s/%s", src_dir, ent->d_name);
        int n2 = snprintf(dst_child, sizeof(dst_child), "%s/%s", dst_dir, ent->d_name);
        if (n1 <= 0 || (size_t)n1 >= sizeof(src_child) ||
            n2 <= 0 || (size_t)n2 >= sizeof(dst_child)) {
            ok = false;
            break;
        }
        struct stat st;
        if (lstat(src_child, &st) != 0) {
            ok = false;
            break;
        }
        if (S_ISLNK(st.st_mode)) {
            continue;
        }
        if (S_ISDIR(st.st_mode)) {
            if (mkdir(dst_child, 0755) != 0 ||
                !copy_dir_tree_contents(src_child, dst_child, depth + 1)) {
                ok = false;
                break;
            }
        } else if (S_ISREG(st.st_mode)) {
            int in_fd = open(src_child, O_RDONLY | O_CLOEXEC);
            if (in_fd < 0) {
                ok = false;
                break;
            }
            int out_fd = open(dst_child, O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0644);
            if (out_fd < 0) {
                close(in_fd);
                ok = false;
                break;
            }
            uint8_t buf[65536];
            for (;;) {
                ssize_t r = read(in_fd, buf, sizeof(buf));
                if (r == 0) break;
                if (r < 0) {
                    if (errno == EINTR) continue;
                    ok = false;
                    break;
                }
                size_t off = 0;
                while (off < (size_t)r) {
                    ssize_t w = write(out_fd, buf + off, (size_t)r - off);
                    if (w < 0) {
                        if (errno == EINTR) continue;
                        ok = false;
                        break;
                    }
                    off += (size_t)w;
                }
                if (!ok) break;
            }
            int close_rc = close(out_fd);
            close(in_fd);
            if (!ok || close_rc != 0) {
                ok = false;
                break;
            }
        }
    }
    closedir(d);
    return ok;
}

static bool copy_and_publish_unique_dir(const char *src_dir, const char *dst_parent,
                                        const char *leaf) {
    for (int attempt = 0; attempt < 1000; ++attempt) {
        char cand[320];
        if (attempt == 0) {
            snprintf(cand, sizeof(cand), "%s", leaf);
        } else {
            snprintf(cand, sizeof(cand), "%s (%d)", leaf, attempt + 1);
        }
        char dst_path[PATH_MAX];
        int n = snprintf(dst_path, sizeof(dst_path), "%s/%s", dst_parent, cand);
        if (n <= 0 || (size_t)n >= sizeof(dst_path)) return false;

        if (mkdir(dst_path, 0755) == 0) {
            if (!copy_dir_tree_contents(src_dir, dst_path, 0)) {
                remove_tree_recursive(dst_path, 0);
                return false;
            }
            remove_tree_recursive(src_dir, 0);
            return true;
        }
        if (errno != EEXIST) return false;
    }
    return false;
}

int tr_transfer_move_staged_to_downloads(tr_transfer_t *t, const char *const *rel_paths, size_t count) {
    if (!t || !rel_paths || count == 0) return 0;
    char root_real[PATH_MAX];
    if (!realpath(t->clipboard_dir, root_real)) return 0;
    size_t root_len = strlen(root_real);

    char dl_dir[PATH_MAX];
    tr_transfer_resolve_user_dir("XDG_DOWNLOAD_DIR", "Downloads", dl_dir, sizeof(dl_dir));

    int moved = 0;
    for (size_t i = 0; i < count; ++i) {
        const char *rp = rel_paths[i];
        if (!rp || !rp[0] || strstr(rp, "..") != NULL || rp[0] == '/') continue;
        char candidate[PATH_MAX];
        snprintf(candidate, sizeof(candidate), "%s/%s", root_real, rp);
        char resolved[PATH_MAX];
        if (!realpath(candidate, resolved)) continue;
        if (strncmp(resolved, root_real, root_len) != 0 || resolved[root_len] != '/') continue;

        const char *slash = strrchr(resolved, '/');
        const char *leaf = (slash && slash[1]) ? (slash + 1) : "file";
        char out_path[PATH_MAX];
        char out_leaf[256];
        if (tr_transfer_publish_file(resolved, dl_dir, leaf, out_path, sizeof(out_path),
                                     out_leaf, sizeof(out_leaf))) {
            moved++;
        } else if (errno == EXDEV) {
            struct stat st;
            if (lstat(resolved, &st) == 0 && S_ISDIR(st.st_mode)) {
                if (copy_and_publish_unique_dir(resolved, dl_dir, leaf)) {
                    moved++;
                }
            } else if (copy_and_publish_unique_file(resolved, dl_dir, leaf, out_path,
                                                    sizeof(out_path), out_leaf, sizeof(out_leaf))) {
                moved++;
            }
        }
    }
    return moved;
}
