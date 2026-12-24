#include "util/tr_diag.h"

#include <ctype.h>
#include <dirent.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

#ifdef TAILREMOTE_HAS_SDBUS
#include <systemd/sd-bus.h>
#endif

static void sanitize_os_value(const char *raw, size_t raw_len, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!raw || raw_len == 0) return;

    while (raw_len > 0 && (*raw == ' ' || *raw == '\t')) {
        raw++;
        raw_len--;
    }
    while (raw_len > 0 && (raw[raw_len - 1] == ' ' || raw[raw_len - 1] == '\t' ||
                           raw[raw_len - 1] == '\r' || raw[raw_len - 1] == '\n')) {
        raw_len--;
    }
    if (raw_len == 0) return;

    char quote = '\0';
    if (raw_len >= 2 && (raw[0] == '"' || raw[0] == '\'') && raw[raw_len - 1] == raw[0]) {
        quote = raw[0];
        raw++;
        raw_len -= 2;
    }

    size_t w = 0;
    for (size_t i = 0; i < raw_len && w + 1 < cap; ++i) {
        unsigned char c = (unsigned char)raw[i];
        if (quote == '"' && c == '\\' && i + 1 < raw_len) {
            unsigned char nxt = (unsigned char)raw[i + 1];
            if (nxt == '"' || nxt == '\\' || nxt == '$' || nxt == '`') {
                c = nxt;
                i++;
            }
        }
        if (c < 0x20 || c == 0x7F || c == ' ') {
            if (w > 0 && out[w - 1] != ' ') {
                out[w++] = ' ';
            }
            continue;
        }
        out[w++] = (char)c;
    }
    while (w > 0 && out[w - 1] == ' ') {
        w--;
    }
    size_t lead = 0;
    while (lead < w && out[lead] == ' ') {
        lead++;
    }
    if (lead > 0) {
        memmove(out, out + lead, w - lead);
        w -= lead;
    }
    out[w] = '\0';
}

void tr_diag_parse_os_release(const char *content, char *out, size_t cap) {
    if (!out || cap == 0) return;
    snprintf(out, cap, "Linux");
    if (!content || !content[0]) return;

    char pretty[128] = {0};
    char name[128] = {0};

    const char *p = content;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        const char *line = p;
        size_t llen = len;
        while (llen > 0 && (*line == ' ' || *line == '\t')) {
            line++;
            llen--;
        }
        if (llen > 12 && strncmp(line, "PRETTY_NAME=", 12) == 0) {
            sanitize_os_value(line + 12, llen - 12, pretty, sizeof(pretty));
        } else if (llen > 5 && strncmp(line, "NAME=", 5) == 0) {
            sanitize_os_value(line + 5, llen - 5, name, sizeof(name));
        }
        if (!nl) break;
        p = nl + 1;
    }

    if (pretty[0]) {
        snprintf(out, cap, "%s", pretty);
    } else if (name[0]) {
        snprintf(out, cap, "%s", name);
    }
}

void tr_diag_read_os_release(const char *path, char *out, size_t cap) {
    if (!out || cap == 0) return;
    snprintf(out, cap, "Linux");
    const char *p = (path && path[0]) ? path : "/etc/os-release";
    FILE *f = fopen(p, "r");
    if (!f) return;

    char buf[8192];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    tr_diag_parse_os_release(buf, out, cap);
}

const char *tr_diag_detect_pkg_source_in(const char *pacman_local_dir,
                                         const char *dpkg_status_path) {
    if (pacman_local_dir && pacman_local_dir[0]) {
        DIR *d = opendir(pacman_local_dir);
        if (d) {
            struct dirent *ent;
            while ((ent = readdir(d)) != NULL) {
                if (strncmp(ent->d_name, "tailremote-", 11) == 0 &&
                    isdigit((unsigned char)ent->d_name[11])) {
                    closedir(d);
                    return "arch";
                }
            }
            closedir(d);
        }
    }

    if (dpkg_status_path && dpkg_status_path[0]) {
        FILE *f = fopen(dpkg_status_path, "r");
        if (f) {
            char line[512];
            bool in_pkg = false;
            while (fgets(line, sizeof(line), f)) {
                size_t len = strlen(line);
                while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) {
                    line[--len] = '\0';
                }
                if (len == 0) {
                    in_pkg = false;
                    continue;
                }
                if (strncmp(line, "Package:", 8) == 0) {
                    const char *v = line + 8;
                    while (*v == ' ' || *v == '\t') v++;
                    in_pkg = (strcmp(v, "tailremote") == 0);
                } else if (in_pkg && strncmp(line, "Status:", 7) == 0) {
                    char sel[32], flag[32], state[32];
                    if (sscanf(line + 7, "%31s %31s %31s", sel, flag, state) == 3 &&
                        strcmp(flag, "ok") == 0 && strcmp(state, "installed") == 0) {
                        fclose(f);
                        return "deb";
                    }
                }
            }
            fclose(f);
        }
    }

    return "manual";
}

const char *tr_diag_detect_pkg_source(void) {
    return tr_diag_detect_pkg_source_in("/var/lib/pacman/local", "/var/lib/dpkg/status");
}

void tr_diag_format_render_nodes_in(const char *dri_dir, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    const char *dir = (dri_dir && dri_dir[0]) ? dri_dir : "/dev/dri";

    size_t pos = 0;
    int found = 0;
    for (int idx = 128; idx <= 135; ++idx) {
        char path[PATH_MAX];
        int pn = snprintf(path, sizeof(path), "%s/renderD%d", dir, idx);
        if (pn <= 0 || (size_t)pn >= sizeof(path)) continue;
        struct stat st;
        if (stat(path, &st) != 0) continue;

        const char *state = (access(path, R_OK | W_OK) == 0) ? "rw" : "denied";
        int wn = snprintf(out + pos, cap - pos, "%srenderD%d=%s",
                          found > 0 ? ", " : "", idx, state);
        if (wn > 0) {
            size_t added = (size_t)wn;
            pos = (pos + added < cap) ? (pos + added) : (cap - 1);
        }
        found++;
    }

    if (found == 0) {
        snprintf(out, cap, "renderD=none");
    }
}

void tr_diag_format_render_nodes(char *out, size_t cap) {
    tr_diag_format_render_nodes_in("/dev/dri", out, cap);
}

const char *tr_diag_probe_portal(void) {
#ifdef TAILREMOTE_HAS_SDBUS
    sd_bus *bus = NULL;
    if (sd_bus_open_user(&bus) < 0 || !bus) {
        return "none";
    }
    (void)sd_bus_set_method_call_timeout(bus, 200000);

    bool ok = false;
    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = NULL;
    int r = sd_bus_call_method(bus,
                               "org.freedesktop.DBus",
                               "/org/freedesktop/DBus",
                               "org.freedesktop.DBus",
                               "NameHasOwner",
                               &err, &reply,
                               "s", "org.freedesktop.portal.Desktop");
    if (r >= 0 && reply) {
        int owned = 0;
        if (sd_bus_message_read(reply, "b", &owned) >= 0 && owned) {
            ok = true;
        }
    }
    sd_bus_message_unref(reply);
    sd_bus_error_free(&err);

    if (!ok) {
        reply = NULL;
        r = sd_bus_call_method(bus,
                               "org.freedesktop.DBus",
                               "/org/freedesktop/DBus",
                               "org.freedesktop.DBus",
                               "ListActivatableNames",
                               &err, &reply, "");
        if (r >= 0 && reply && sd_bus_message_enter_container(reply, 'a', "s") >= 0) {
            const char *name = NULL;
            while (sd_bus_message_read(reply, "s", &name) > 0) {
                if (name && strcmp(name, "org.freedesktop.portal.Desktop") == 0) {
                    ok = true;
                    break;
                }
            }
            (void)sd_bus_message_exit_container(reply);
        }
        sd_bus_message_unref(reply);
        sd_bus_error_free(&err);
    }

    sd_bus_flush_close_unref(bus);
    return ok ? "ok" : "none";
#else
    DIR *d = opendir("/proc");
    if (!d) return "none";
    struct dirent *ent;
    bool ok = false;
    while ((ent = readdir(d)) != NULL) {
        if (!isdigit((unsigned char)ent->d_name[0])) continue;
        char path[64];
        snprintf(path, sizeof(path), "/proc/%.20s/comm", ent->d_name);
        FILE *f = fopen(path, "r");
        if (!f) continue;
        char comm[32] = {0};
        if (fgets(comm, sizeof(comm), f) && strncmp(comm, "xdg-desktop-por", 15) == 0) {
            ok = true;
            fclose(f);
            break;
        }
        fclose(f);
    }
    closedir(d);
    return ok ? "ok" : "none";
#endif
}

void tr_diag_format_system_line(char *out, size_t cap) {
    if (!out || cap == 0) return;
    char os_name[128];
    tr_diag_read_os_release("/etc/os-release", os_name, sizeof(os_name));

    struct utsname u;
    const char *release = "unknown";
    const char *machine = "unknown";
    if (uname(&u) == 0) {
        if (u.release[0]) release = u.release;
        if (u.machine[0]) machine = u.machine;
    }

    const char *pkg = tr_diag_detect_pkg_source();
    snprintf(out, cap, "%s (kernel %s, %s, pkg=%s)", os_name, release, machine, pkg);
}
