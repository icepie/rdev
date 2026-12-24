#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "tr_proc.h"
#include "util/tr_proc_internal.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

static char **build_envp(const char *const *extra_env_kv) {
    size_t base_n = 0;
    if (environ) {
        while (environ[base_n]) {
            base_n++;
        }
    }
    size_t extra_n = 0;
    while (extra_env_kv[extra_n]) {
        extra_n++;
    }

    char **envp = (char **)malloc((base_n + extra_n + 1) * sizeof(char *));
    if (!envp) {
        return NULL;
    }

    size_t out_n = 0;
    for (size_t i = 0; i < base_n; ++i) {
        envp[out_n++] = environ[i];
    }

    for (size_t j = 0; j < extra_n; ++j) {
        const char *spec = extra_env_kv[j];
        if (!spec || !spec[0]) {
            continue;
        }
        const char *eq = strchr(spec, '=');
        size_t klen = eq ? (size_t)(eq - spec) : strlen(spec);
        if (klen == 0) {
            continue;
        }

        size_t write_idx = 0;
        for (size_t i = 0; i < out_n; ++i) {
            if (!(strncmp(envp[i], spec, klen) == 0 && envp[i][klen] == '=')) {
                envp[write_idx++] = envp[i];
            }
        }
        out_n = write_idx;

        if (eq != NULL) {
            envp[out_n++] = (char *)spec;
        }
    }

    envp[out_n] = NULL;
    return envp;
}

static const char *envp_lookup(char *const *envp, const char *key) {
    size_t klen = strlen(key);
    for (size_t i = 0; envp[i]; ++i) {
        if (strncmp(envp[i], key, klen) == 0 && envp[i][klen] == '=') {
            return envp[i] + klen + 1;
        }
    }
    return NULL;
}

static void free_candidates(char **cands, size_t count) {
    if (!cands) {
        return;
    }
    for (size_t i = 0; i < count; ++i) {
        free(cands[i]);
    }
    free(cands);
}

static char **collect_exec_candidates(const char *cmd, const char *path_env, size_t *out_count) {
    *out_count = 0;
    if (strchr(cmd, '/') != NULL) {
        char **cands = (char **)malloc(sizeof(char *));
        if (!cands) {
            return NULL;
        }
        cands[0] = strdup(cmd);
        if (!cands[0]) {
            free(cands);
            return NULL;
        }
        *out_count = 1;
        return cands;
    }

    if (!path_env) {
        path_env = "/bin:/usr/bin";
    }

    size_t ncomp = 1;
    for (const char *p = path_env; *p; ++p) {
        if (*p == ':') {
            ncomp++;
        }
    }

    char **cands = (char **)calloc(ncomp, sizeof(char *));
    if (!cands) {
        return NULL;
    }

    size_t cmd_len = strlen(cmd);
    size_t count = 0;
    const char *p = path_env;
    for (;;) {
        const char *colon = strchr(p, ':');
        const char *dir = p;
        size_t dlen = colon ? (size_t)(colon - p) : strlen(p);
        if (dlen == 0) {
            dir = ".";
            dlen = 1;
        }
        char *entry = (char *)malloc(dlen + 1 + cmd_len + 1);
        if (!entry) {
            free_candidates(cands, count);
            return NULL;
        }
        memcpy(entry, dir, dlen);
        entry[dlen] = '/';
        memcpy(entry + dlen + 1, cmd, cmd_len + 1);
        cands[count++] = entry;

        if (!colon) {
            break;
        }
        p = colon + 1;
    }

    *out_count = count;
    return cands;
}

int tr_proc_spawn_detached_check(const char *const *argv,
                                 const char *const *extra_env_kv,
                                 int early_exit_ms) {
    if (!argv || !argv[0] || !argv[0][0]) {
        return -1;
    }

    char **envp = NULL;
    char **candidates = NULL;
    size_t cand_count = 0;
    char **sh_argv = NULL;
    if (extra_env_kv && extra_env_kv[0]) {
        envp = build_envp(extra_env_kv);
        if (!envp) {
            return -1;
        }
        candidates = collect_exec_candidates(argv[0], envp_lookup(envp, "PATH"), &cand_count);
        if (!candidates) {
            free(envp);
            return -1;
        }

        size_t argc = 0;
        while (argv[argc]) {
            argc++;
        }
        sh_argv = (char **)malloc((argc + 2) * sizeof(char *));
        if (!sh_argv) {
            free_candidates(candidates, cand_count);
            free(envp);
            return -1;
        }
        sh_argv[0] = (char *)"/bin/sh";
        sh_argv[1] = NULL;
        for (size_t i = 1; i < argc; ++i) {
            sh_argv[i + 1] = (char *)argv[i];
        }
        sh_argv[argc + 1] = NULL;
    }

    int epfd[2];
    if (tr_proc_open_cloexec_pipe(epfd) != 0) {
        free(sh_argv);
        free_candidates(candidates, cand_count);
        free(envp);
        return -1;
    }

    int fd_upper = tr_proc_probe_fd_upper_bound();

    pid_t pid = fork();
    if (pid < 0) {
        close(epfd[0]);
        close(epfd[1]);
        free(sh_argv);
        free_candidates(candidates, cand_count);
        free(envp);
        return -1;
    }

    if (pid == 0) {
        close(epfd[0]);
        int cefd[2] = { -1, -1 };
        if (early_exit_ms > 0 && tr_proc_open_cloexec_pipe(cefd) != 0) {
            tr_proc_write_err_fd(epfd[1], errno ? errno : EIO);
            _exit(1);
        }

        pid_t gpid = fork();
        if (gpid < 0) {
            int err = errno ? errno : ECHILD;
            if (cefd[0] >= 0) close(cefd[0]);
            if (cefd[1] >= 0) close(cefd[1]);
            tr_proc_write_err_fd(epfd[1], err);
            _exit(1);
        }
        if (gpid > 0) {
            if (early_exit_ms <= 0) _exit(0);
            close(cefd[1]);
            int exec_err = 0;
            ssize_t en = tr_proc_read_err_fd(cefd[0], &exec_err);
            close(cefd[0]);

            int st = 0;
            if (en != 0) {
                while (waitpid(gpid, &st, 0) < 0 && errno == EINTR) {}
                tr_proc_write_err_fd(epfd[1], (en == (ssize_t)sizeof(exec_err)) ? exec_err : ENOENT);
                _exit(0);
            }

            int64_t deadline = tr_proc_monotonic_ms() + early_exit_ms;
            struct timespec nap = { .tv_sec = 0, .tv_nsec = 10 * 1000 * 1000 };
            for (;;) {
                pid_t r = waitpid(gpid, &st, WNOHANG);
                if (r == gpid) {
                    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) tr_proc_write_err_fd(epfd[1], ECHILD);
                    break;
                }
                if (r < 0 && errno != EINTR) {
                    tr_proc_write_err_fd(epfd[1], errno);
                    break;
                }
                if (tr_proc_monotonic_ms() >= deadline) break;
                nanosleep(&nap, NULL);
            }
            close(epfd[1]);
            _exit(0);
        }

        int report_fd = (early_exit_ms > 0) ? cefd[1] : epfd[1];
        if (early_exit_ms > 0) {
            close(cefd[0]);
            close(epfd[1]);
        }

        (void)setsid();
        tr_proc_redirect_devnull(true, true);
        tr_proc_close_fds_except(3, report_fd, fd_upper);

        int err = ENOENT;
        if (envp) {
            bool got_eacces = false;
            int last_err = 0;
            for (size_t i = 0; i < cand_count; ++i) {
                execve(candidates[i], (char *const *)argv, envp);
                if (errno == ENOEXEC && sh_argv) {
                    sh_argv[1] = candidates[i];
                    execve("/bin/sh", sh_argv, envp);
                }
                last_err = errno;
                if (last_err == EACCES) {
                    got_eacces = true;
                    continue;
                }
                if (last_err == ENOENT || last_err == ENOTDIR || last_err == ESTALE ||
                    last_err == ENODEV || last_err == ETIMEDOUT || last_err == EISDIR) {
                    continue;
                }
                break;
            }
            err = got_eacces ? EACCES : (last_err ? last_err : ENOENT);
        } else {
            execvp(argv[0], (char *const *)argv);
            err = errno ? errno : ENOENT;
        }
        tr_proc_write_err_fd(report_fd, err);
        close(report_fd);
        _exit(127);
    }

    free(sh_argv);
    free_candidates(candidates, cand_count);
    free(envp);
    close(epfd[1]);

    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}

    int exec_err = 0;
    ssize_t rn = tr_proc_read_err_fd(epfd[0], &exec_err);
    close(epfd[0]);

    return (WIFEXITED(st) && WEXITSTATUS(st) == 0 && rn == 0) ? 0 : -1;
}

int tr_proc_spawn_detached(const char *const *argv, const char *const *extra_env_kv) {
    return tr_proc_spawn_detached_check(argv, extra_env_kv, 0);
}
