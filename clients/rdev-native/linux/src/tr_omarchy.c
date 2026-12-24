#include "tr_omarchy.h"
#include "tr_proc.h"
#include "util/tr_proc_internal.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static char *trim_ws(char *s) {
    while (*s && isspace((unsigned char)*s)) {
        ++s;
    }
    size_t n = strlen(s);
    while (n > 0 && isspace((unsigned char)s[n - 1])) {
        s[--n] = '\0';
    }
    return s;
}

static bool extract_toml_value(char *raw, char *out, size_t cap) {
    char *v = trim_ws(raw);
    if (!*v) {
        return false;
    }

    if (*v == '"' || *v == '\'') {
        char q = *v++;
        char *end = strchr(v, q);
        if (!end) {
            return false;
        }
        *end = '\0';
        snprintf(out, cap, "%s", v);
        return out[0] != '\0';
    }

    /* Unquoted value: stop at inline comment */
    char *hash = strchr(v, '#');
    if (hash && hash != v) {
        *hash = '\0';
    }
    v = trim_ws(v);
    if (!*v) {
        return false;
    }
    snprintf(out, cap, "%s", v);
    return true;
}

static bool is_valid_hex_color(const char *s) {
    if (!s || s[0] != '#') {
        return false;
    }
    size_t len = strlen(s);
    if (len != 4 && len != 7 && len != 9) {
        return false;
    }
    for (size_t i = 1; i < len; ++i) {
        if (!isxdigit((unsigned char)s[i])) {
            return false;
        }
    }
    return true;
}

static void detect_theme_name(const char *config_base, char *name_out, size_t cap) {
    char theme_link[PATH_MAX];
    char resolved[PATH_MAX];
    snprintf(theme_link, sizeof(theme_link), "%s/omarchy/current/theme", config_base);

    ssize_t n = readlink(theme_link, resolved, sizeof(resolved) - 1);
    if (n > 0) {
        resolved[n] = '\0';
        while (n > 1 && resolved[n - 1] == '/') {
            resolved[--n] = '\0';
        }
        const char *slash = strrchr(resolved, '/');
        const char *base = (slash && slash[1]) ? (slash + 1) : resolved;
        if (base[0] != '\0') {
            snprintf(name_out, cap, "%s", base);
            return;
        }
    }

    char name_file[PATH_MAX];
    snprintf(name_file, sizeof(name_file), "%s/omarchy/current/theme.name", config_base);
    FILE *f = fopen(name_file, "r");
    if (f) {
        char buf[128];
        if (fgets(buf, sizeof(buf), f)) {
            char *t = trim_ws(buf);
            if (*t) {
                snprintf(name_out, cap, "%s", t);
                fclose(f);
                return;
            }
        }
        fclose(f);
    }

    snprintf(name_out, cap, "%s", "omarchy");
}

bool tr_omarchy_read_theme_file(const char *toml_path, const char *theme_name,
                                tr_omarchy_theme_t *out) {
    if (!out || !toml_path || toml_path[0] == '\0') {
        return false;
    }
    memset(out, 0, sizeof(*out));

    FILE *f = fopen(toml_path, "r");
    if (!f) {
        return false;
    }

    char color0[16] = { 0 };
    char line[512];

    while (fgets(line, sizeof(line), f)) {
        char *p = trim_ws(line);
        if (*p == '\0' || *p == '#' || *p == '[') {
            continue;
        }

        char *eq = strchr(p, '=');
        if (!eq) {
            continue;
        }
        *eq = '\0';
        char *key = trim_ws(p);
        char val[32];
        if (!extract_toml_value(eq + 1, val, sizeof(val))) {
            continue;
        }
        if (!is_valid_hex_color(val)) {
            continue;
        }

        if (strcmp(key, "background") == 0) {
            snprintf(out->bg, sizeof(out->bg), "%s", val);
        } else if (strcmp(key, "foreground") == 0) {
            snprintf(out->fg, sizeof(out->fg), "%s", val);
        } else if (strcmp(key, "accent") == 0) {
            snprintf(out->accent, sizeof(out->accent), "%s", val);
        } else if (strcmp(key, "surface") == 0) {
            snprintf(out->surface, sizeof(out->surface), "%s", val);
        } else if (strcmp(key, "color0") == 0) {
            snprintf(color0, sizeof(color0), "%s", val);
        } else if (strcmp(key, "color1") == 0) {
            snprintf(out->color1, sizeof(out->color1), "%s", val);
        } else if (strcmp(key, "color2") == 0) {
            snprintf(out->color2, sizeof(out->color2), "%s", val);
        } else if (strcmp(key, "color3") == 0) {
            snprintf(out->color3, sizeof(out->color3), "%s", val);
        } else if (strcmp(key, "color4") == 0) {
            snprintf(out->color4, sizeof(out->color4), "%s", val);
        } else if (strcmp(key, "color8") == 0) {
            snprintf(out->color8, sizeof(out->color8), "%s", val);
        }
    }

    fclose(f);

    if (out->surface[0] == '\0') {
        if (color0[0] != '\0') {
            snprintf(out->surface, sizeof(out->surface), "%s", color0);
        } else if (out->color8[0] != '\0') {
            snprintf(out->surface, sizeof(out->surface), "%s", out->color8);
        } else if (out->bg[0] != '\0') {
            snprintf(out->surface, sizeof(out->surface), "%s", out->bg);
        }
    }

    if (out->accent[0] == '\0' && out->color4[0] != '\0') {
        snprintf(out->accent, sizeof(out->accent), "%s", out->color4);
    }

    if (out->bg[0] == '\0' && out->fg[0] == '\0' && out->accent[0] == '\0') {
        return false;
    }

    if (theme_name && theme_name[0] != '\0') {
        snprintf(out->theme_name, sizeof(out->theme_name), "%s", theme_name);
    } else {
        /* Derive readable theme name from parent directory or filename. */
        const char *slash = strrchr(toml_path, '/');
        if (slash && slash > toml_path) {
            const char *prev = slash - 1;
            while (prev > toml_path && *prev != '/') {
                --prev;
            }
            const char *dir = (*prev == '/') ? (prev + 1) : prev;
            size_t dlen = (size_t)(slash - dir);
            if (dlen > 0 && dlen < sizeof(out->theme_name) &&
                strncmp(dir, "theme", dlen) != 0) {
                memcpy(out->theme_name, dir, dlen);
                out->theme_name[dlen] = '\0';
            }
        }
        if (out->theme_name[0] == '\0') {
            const char *base = slash ? (slash + 1) : toml_path;
            snprintf(out->theme_name, sizeof(out->theme_name), "%s", base);
            char *dot = strrchr(out->theme_name, '.');
            if (dot && dot != out->theme_name) {
                *dot = '\0';
            }
        }
    }

    out->detected = true;
    return true;
}

static bool path_exists_under(const char *base_dir, const char *suffix) {
    if (!base_dir || base_dir[0] == '\0') {
        return false;
    }
    char path[PATH_MAX];
    int n = snprintf(path, sizeof(path), "%s/%s", base_dir, suffix);
    if (n <= 0 || (size_t)n >= sizeof(path)) {
        return false;
    }
    return access(path, F_OK) == 0;
}

bool tr_omarchy_resolve_base(char *out, size_t cap) {
    if (!out || cap == 0) {
        return false;
    }
    out[0] = '\0';

    const char *home = getenv("HOME");
    char candidates[2][PATH_MAX];
    int count = 0;

    const char *xdg_state = getenv("XDG_STATE_HOME");
    if (xdg_state && xdg_state[0] != '\0') {
        snprintf(candidates[count++], PATH_MAX, "%s", xdg_state);
    } else if (home && home[0] != '\0') {
        snprintf(candidates[count++], PATH_MAX, "%s/.local/state", home);
    }

    const char *xdg_cfg = getenv("XDG_CONFIG_HOME");
    if (xdg_cfg && xdg_cfg[0] != '\0') {
        snprintf(candidates[count++], PATH_MAX, "%s", xdg_cfg);
    } else if (home && home[0] != '\0') {
        snprintf(candidates[count++], PATH_MAX, "%s/.config", home);
    }

    for (int i = 0; i < count; ++i) {
        if (path_exists_under(candidates[i], "omarchy/current/theme/colors.toml")) {
            snprintf(out, cap, "%s", candidates[i]);
            return true;
        }
    }
    for (int i = 0; i < count; ++i) {
        if (path_exists_under(candidates[i], "omarchy/current")) {
            snprintf(out, cap, "%s", candidates[i]);
            return true;
        }
    }
    return false;
}

static bool try_read_theme_base(const char *base_dir, tr_omarchy_theme_t *out) {
    if (!base_dir || base_dir[0] == '\0') {
        return false;
    }
    char toml_path[PATH_MAX];
    int n = snprintf(toml_path, sizeof(toml_path), "%s/omarchy/current/theme/colors.toml", base_dir);
    if (n <= 0 || (size_t)n >= sizeof(toml_path)) {
        return false;
    }
    char detected_name[64] = { 0 };
    detect_theme_name(base_dir, detected_name, sizeof(detected_name));
    return tr_omarchy_read_theme_file(toml_path, detected_name, out);
}

bool tr_omarchy_read_theme(tr_omarchy_theme_t *out) {
    if (!out) {
        return false;
    }
    memset(out, 0, sizeof(*out));

    char base[PATH_MAX];
    if (!tr_omarchy_resolve_base(base, sizeof(base))) {
        return false;
    }
    return try_read_theme_base(base, out);
}

int tr_omarchy_notify(const char *title, const char *body) {
    if (!title || title[0] == '\0') {
        return -1;
    }

    if (body && body[0] != '\0') {
        const char *argv[] = {
            "notify-send", "-a", "TailRemote", "--", title, body, NULL
        };
        return tr_proc_spawn_detached(argv, NULL);
    }

    const char *argv[] = {
        "notify-send", "-a", "TailRemote", "--", title, NULL
    };
    return tr_proc_spawn_detached(argv, NULL);
}

static const char *const k_ai_clis[] = {
    "claude", "codex", "opencode", "gemini", "copilot", NULL
};
static const char *const k_terminals[] = {
    "xdg-terminal-exec", "ghostty", "alacritty", "kitty", "foot", NULL
};

static const char *find_first_in_path(const char *const *names) {
    for (size_t i = 0; names[i]; ++i) {
        if (tr_proc_find_in_path(names[i])) {
            return names[i];
        }
    }
    return NULL;
}

bool tr_omarchy_detect_ai_cli(char *out_name, size_t cap) {
    if (out_name && cap > 0) out_name[0] = '\0';
    const char *cli = find_first_in_path(k_ai_clis);
    const char *term = find_first_in_path(k_terminals);
    if (!cli || !term) return false;
    if (out_name && cap > 0) snprintf(out_name, cap, "%s", cli);
    return true;
}

pid_t tr_omarchy_copy_text_spawn(const char *text) {
    if (!text || !*text || !tr_proc_find_in_path("wl-copy")) return -1;

    int mfd = memfd_create("tr-clip", MFD_CLOEXEC);
    if (mfd < 0) return -1;

    size_t len = strlen(text);
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(mfd, text + off, len - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            close(mfd);
            return -1;
        }
        off += (size_t)w;
    }
    if (lseek(mfd, 0, SEEK_SET) != 0) {
        close(mfd);
        return -1;
    }

    pid_t pid = fork();
    if (pid < 0) {
        close(mfd);
        return -1;
    }
    if (pid == 0) {
        if (mfd != STDIN_FILENO) {
            if (dup2(mfd, STDIN_FILENO) < 0) _exit(126);
            close(mfd);
        } else {
            (void)fcntl(STDIN_FILENO, F_SETFD, 0);
        }

        int dn = open("/dev/null", O_WRONLY);
        if (dn >= 0) {
            (void)dup2(dn, STDOUT_FILENO);
            (void)dup2(dn, STDERR_FILENO);
            if (dn > 2) close(dn);
        }
        tr_proc_close_fds_from(3);

        char *argv[] = { "wl-copy", "--type", "text/plain;charset=utf-8", NULL };
        execvp(argv[0], argv);
        _exit(127);
    }

    close(mfd);
    return pid;
}

bool tr_omarchy_copy_text(const char *text) {
    pid_t pid = tr_omarchy_copy_text_spawn(text);
    if (pid <= 0) return false;

    int st = 0;
    struct timespec nap = { .tv_sec = 0, .tv_nsec = 5 * 1000 * 1000 };
    for (int i = 0; i < 400; ++i) {
        pid_t r = waitpid(pid, &st, WNOHANG);
        if (r == pid) {
            return WIFEXITED(st) && WEXITSTATUS(st) == 0;
        }
        if (r < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        nanosleep(&nap, NULL);
    }
    (void)kill(pid, SIGKILL);
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    return false;
}

static bool build_ai_terminal_argv(const char *prompt, const char *argv[8],
                                   const char **out_cli) {
    const char *cli = find_first_in_path(k_ai_clis);
    const char *term = find_first_in_path(k_terminals);
    if (!cli || !term) return false;

    int argc = 0;
    argv[argc++] = term;
    if (strcmp(term, "ghostty") == 0 || strcmp(term, "alacritty") == 0) {
        argv[argc++] = "-e";
    } else if (strcmp(term, "kitty") == 0) {
        argv[argc++] = "--";
    }
    argv[argc++] = cli;
    if (strcmp(cli, "opencode") == 0) {
        argv[argc++] = "--prompt";
    } else if (strcmp(cli, "gemini") == 0 || strcmp(cli, "copilot") == 0) {
        argv[argc++] = "-i";
    }
    argv[argc++] = prompt;
    argv[argc] = NULL;
    if (out_cli) *out_cli = cli;
    return true;
}

static pid_t spawn_ai_terminal_cli_async(const char *prompt, char *out_cli, size_t cli_cap) {
    const char *argv[8];
    const char *cli = NULL;
    if (!build_ai_terminal_argv(prompt, argv, &cli)) return -1;

    int fd_upper = tr_proc_probe_fd_upper_bound();

    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        int epfd[2];
        if (tr_proc_open_cloexec_pipe(epfd) != 0) _exit(1);

        pid_t gpid = fork();
        if (gpid < 0) _exit(1);
        if (gpid > 0) {
            close(epfd[1]);
            int exec_err = 0;
            ssize_t rn = tr_proc_read_err_fd(epfd[0], &exec_err);
            close(epfd[0]);
            if (rn != 0) {
                int st = 0;
                while (waitpid(gpid, &st, 0) < 0 && errno == EINTR) {}
                _exit(1);
            }
            _exit(0);
        }

        close(epfd[0]);
        (void)setsid();
        tr_proc_redirect_devnull(true, true);
        tr_proc_close_fds_except(3, epfd[1], fd_upper);
        execvp(argv[0], (char *const *)argv);
        tr_proc_write_err_fd(epfd[1], errno ? errno : ENOENT);
        close(epfd[1]);
        _exit(127);
    }

    if (out_cli && cli_cap > 0) snprintf(out_cli, cli_cap, "%s", cli);
    return pid;
}

int tr_omarchy_launch_ai_fix_async(const char *prompt, char *out_cli, size_t cli_cap,
                                   pid_t *out_copy_pid, pid_t *out_helper_pid) {
    if (out_cli && cli_cap > 0) out_cli[0] = '\0';
    if (out_copy_pid) *out_copy_pid = -1;
    if (out_helper_pid) *out_helper_pid = -1;
    if (!prompt || !*prompt) return -1;

    pid_t copy_pid = tr_omarchy_copy_text_spawn(prompt);
    if (out_copy_pid) *out_copy_pid = copy_pid;

    pid_t helper_pid = spawn_ai_terminal_cli_async(prompt, out_cli, cli_cap);
    if (out_helper_pid) *out_helper_pid = helper_pid;
    if (helper_pid > 0) {
        return 1;
    }
    return (copy_pid > 0) ? 0 : -1;
}

void tr_sleep_inhibit_init(tr_sleep_inhibit_t *inh) {
    if (!inh) return;
    inh->pid = -1;
    inh->pipe_fd = -1;
}

static void sleep_inhibit_wait_reap(pid_t pid) {
    int st = 0;
    struct timespec ts = { .tv_sec = 0, .tv_nsec = 10000000L };
    for (int i = 0; i < 50; ++i) {
        pid_t r = waitpid(pid, &st, WNOHANG);
        if (r == pid || (r < 0 && errno != EINTR)) return;
        nanosleep(&ts, NULL);
    }
    (void)kill(pid, SIGTERM);
    for (int i = 0; i < 20; ++i) {
        pid_t r = waitpid(pid, &st, WNOHANG);
        if (r == pid || (r < 0 && errno != EINTR)) return;
        nanosleep(&ts, NULL);
    }
    (void)kill(pid, SIGKILL);
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
}

void tr_sleep_inhibit_set(tr_sleep_inhibit_t *inh, bool active) {
    if (!inh) return;

    if (!active) {
        if (inh->pipe_fd >= 0) {
            close(inh->pipe_fd);
            inh->pipe_fd = -1;
        }
        if (inh->pid > 0) {
            pid_t pid = inh->pid;
            inh->pid = -1;
            sleep_inhibit_wait_reap(pid);
        }
        return;
    }

    if (inh->pid > 0) {
        int st = 0;
        pid_t r = waitpid(inh->pid, &st, WNOHANG);
        if (r == 0) return;
        if (inh->pipe_fd >= 0) {
            close(inh->pipe_fd);
            inh->pipe_fd = -1;
        }
        inh->pid = -1;
    }

    if (!tr_proc_find_in_path("systemd-inhibit") || !tr_proc_find_in_path("cat")) return;

    int pfd[2];
    if (pipe(pfd) != 0) return;
    (void)fcntl(pfd[0], F_SETFD, FD_CLOEXEC);
    (void)fcntl(pfd[1], F_SETFD, FD_CLOEXEC);

    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return;
    }
    if (pid == 0) {
        if (pfd[0] != STDIN_FILENO) {
            (void)dup2(pfd[0], STDIN_FILENO);
            close(pfd[0]);
        } else {
            (void)fcntl(STDIN_FILENO, F_SETFD, 0);
        }
        close(pfd[1]);
        int dn = open("/dev/null", O_WRONLY);
        if (dn >= 0) {
            (void)dup2(dn, STDOUT_FILENO);
            (void)dup2(dn, STDERR_FILENO);
            if (dn > 2) close(dn);
        }
        tr_proc_close_fds_from(3);
        char *argv[] = {
            "systemd-inhibit",
            "--what=idle:sleep",
            "--who=TailRemote",
            "--why=Active remote desktop session",
            "--mode=block",
            "cat",
            NULL
        };
        execvp(argv[0], argv);
        _exit(127);
    }

    close(pfd[0]);
    inh->pid = pid;
    inh->pipe_fd = pfd[1];
}
