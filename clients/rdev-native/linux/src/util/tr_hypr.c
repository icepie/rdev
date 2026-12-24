#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "util/tr_hypr.h"
#include "tr_proc.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

static bool hypr_str_contains_ci(const char *hay, const char *needle) {
    if (!hay || !needle || !needle[0]) return false;
    size_t nlen = strlen(needle);
    for (const char *p = hay; *p; ++p) {
        size_t i = 0;
        while (i < nlen && p[i] &&
               tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) {
            ++i;
        }
        if (i == nlen) return true;
    }
    return false;
}

bool tr_hypr_validate_sig(const char *sig) {
    if (!sig || !sig[0]) {
        return false;
    }
    size_t len = 0;
    for (const char *p = sig; *p; ++p) {
        unsigned char c = (unsigned char)*p;
        if (c < 0x21u || c > 0x7Eu || c == '/' || c == '\\') {
            return false;
        }
        if (c == '.' && p[1] == '.') {
            return false;
        }
        if (++len >= 128u) {
            return false;
        }
    }
    if (strcmp(sig, ".") == 0 || strcmp(sig, "..") == 0) {
        return false;
    }
    return true;
}

static bool check_hypr_socket(const char *dir, const char *sock_name) {
    struct sockaddr_un addr;
    char path[sizeof(addr.sun_path)];
    int n = snprintf(path, sizeof(path), "%s/%s", dir, sock_name);
    if (n <= 0 || (size_t)n >= sizeof(path)) {
        return false;
    }
    struct stat st;
    if (lstat(path, &st) != 0) {
        return false;
    }
    return S_ISSOCK(st.st_mode) && st.st_uid == getuid();
}

bool tr_hypr_detect(void) {
    const char *sig = getenv("HYPRLAND_INSTANCE_SIGNATURE");
    if (sig && sig[0] != '\0') return true;

    const char *desktop = getenv("XDG_CURRENT_DESKTOP");
    if (desktop && hypr_str_contains_ci(desktop, "hyprland")) return true;

    char hypr_dir[PATH_MAX];
    const char *xdg_rt = getenv("XDG_RUNTIME_DIR");
    int n = (xdg_rt && xdg_rt[0] != '\0')
                ? snprintf(hypr_dir, sizeof(hypr_dir), "%s/hypr", xdg_rt)
                : snprintf(hypr_dir, sizeof(hypr_dir), "/run/user/%u/hypr", (unsigned)geteuid());
    if (n <= 0 || (size_t)n >= sizeof(hypr_dir)) return false;

    DIR *d = opendir(hypr_dir);
    if (!d) return false;
    bool found = false;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (ent->d_name[0] == '.' &&
            (ent->d_name[1] == '\0' || (ent->d_name[1] == '.' && ent->d_name[2] == '\0'))) {
            continue;
        }
        char sock[PATH_MAX];
        int sn = snprintf(sock, sizeof(sock), "%s/%s/.socket.sock", hypr_dir, ent->d_name);
        if (sn > 0 && (size_t)sn < sizeof(sock) && access(sock, F_OK) == 0) {
            found = true;
            break;
        }
    }
    closedir(d);
    return found;
}

bool tr_hypr_resolve_dir(char *out_dir, size_t cap, bool require_event_socket) {
    if (!out_dir || cap == 0) {
        return false;
    }
    out_dir[0] = '\0';

    const char *xdg = getenv("XDG_RUNTIME_DIR");
    if (!xdg || xdg[0] != '/') {
        return false;
    }

    const char *sig = getenv("HYPRLAND_INSTANCE_SIGNATURE");
    if (sig && sig[0]) {
        if (!tr_hypr_validate_sig(sig)) {
            return false;
        }
        char cand[PATH_MAX];
        int n = snprintf(cand, sizeof(cand), "%s/hypr/%s", xdg, sig);
        if (n > 0 && (size_t)n < sizeof(cand) && (size_t)n < cap &&
            check_hypr_socket(cand, ".socket.sock") &&
            (!require_event_socket || check_hypr_socket(cand, ".socket2.sock"))) {
            snprintf(out_dir, cap, "%s", cand);
            return true;
        }
        return false;
    }

    char base[PATH_MAX];
    int bn = snprintf(base, sizeof(base), "%s/hypr", xdg);
    if (bn <= 0 || (size_t)bn >= sizeof(base)) {
        return false;
    }
    DIR *d = opendir(base);
    if (!d) {
        return false;
    }
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (!tr_hypr_validate_sig(ent->d_name)) {
            continue;
        }
        char cand[PATH_MAX];
        int n = snprintf(cand, sizeof(cand), "%s/%s", base, ent->d_name);
        if (n > 0 && (size_t)n < sizeof(cand) && (size_t)n < cap &&
            check_hypr_socket(cand, ".socket.sock") &&
            (!require_event_socket || check_hypr_socket(cand, ".socket2.sock"))) {
            snprintf(out_dir, cap, "%s", cand);
            closedir(d);
            return true;
        }
    }
    closedir(d);
    return false;
}

int tr_hypr_connect_socket(const char *path, bool nonblock) {
    if (!path || !path[0]) {
        return -1;
    }
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    if (strlen(path) >= sizeof(addr.sun_path)) {
        return -1;
    }
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);

    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }
    if (fcntl(fd, F_SETFD, FD_CLOEXEC) != 0) {
        close(fd);
        return -1;
    }
    if (nonblock) {
        int flags = fcntl(fd, F_GETFL, 0);
        if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) != 0) {
            close(fd);
            return -1;
        }
    }

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        if (!nonblock || errno != EINPROGRESS) {
            close(fd);
            return -1;
        }
    }
    return fd;
}

int tr_hypr_ctl_run(const char *const argv[], int timeout_ms, size_t max_bytes,
                    char **out_buf, size_t *out_len) {
    int exit_code = -1;
    int rc = tr_proc_capture(argv, timeout_ms, max_bytes, false, out_buf, out_len, &exit_code);
    return (rc == 0 && exit_code == 0) ? 0 : -1;
}

tr_jv_t *tr_hypr_ctl_json(const char *subcmd, int timeout_ms, size_t max_bytes) {
    if (!subcmd || !subcmd[0]) {
        return NULL;
    }
    const char *argv[] = { "hyprctl", "-j", subcmd, NULL };
    char *raw = NULL;
    size_t raw_len = 0;
    if (tr_hypr_ctl_run(argv, timeout_ms, max_bytes, &raw, &raw_len) != 0 || !raw) {
        free(raw);
        return NULL;
    }
    tr_jv_t *root = tr_json_parse(raw, raw_len);
    free(raw);
    return root;
}
