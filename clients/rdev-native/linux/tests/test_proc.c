#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "tr_proc.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define CHECK(cond)                                                               \
    do {                                                                          \
        if (!(cond)) {                                                            \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
            exit(1);                                                              \
        }                                                                         \
    } while (0)

static int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000LL);
}

static void check_no_zombies(void) {
    int st = 0;
    pid_t r = waitpid(-1, &st, WNOHANG);
    CHECK(r == -1 && errno == ECHILD);
}

static void test_capture_normal_and_nonzero(void) {
    const char *argv_ok[] = { "sh", "-c", "printf 'hello world'", NULL };
    char *buf = NULL;
    size_t len = 0;
    int exit_code = -1;

    int rc = tr_proc_capture(argv_ok, 2000, 4096, false, &buf, &len, &exit_code);
    CHECK(rc == 0);
    CHECK(exit_code == 0);
    CHECK(buf != NULL);
    CHECK(len == 11);
    CHECK(strcmp(buf, "hello world") == 0);
    free(buf);

    const char *argv_nz[] = { "sh", "-c", "printf 'fail-body'; exit 42", NULL };
    buf = NULL;
    len = 0;
    exit_code = -1;
    rc = tr_proc_capture(argv_nz, 2000, 4096, false, &buf, &len, &exit_code);
    CHECK(rc == 0);
    CHECK(exit_code == 42);
    CHECK(buf != NULL);
    CHECK(len == 9);
    CHECK(strcmp(buf, "fail-body") == 0);
    free(buf);

    /* Missing executable returns -1 with errno == ENOENT, distinct from exit 127. */
    const char *argv_missing[] = { "tr_nonexistent_binary_99999", NULL };
    buf = (char *)0x1;
    len = 999;
    exit_code = 0;
    errno = 0;
    rc = tr_proc_capture(argv_missing, 2000, 4096, false, &buf, &len, &exit_code);
    CHECK(rc == -1);
    CHECK(errno == ENOENT);
    CHECK(buf == NULL);
    CHECK(len == 0);
    CHECK(exit_code == -1);

    const char *argv_127[] = { "sh", "-c", "exit 127", NULL };
    buf = NULL;
    len = 999;
    exit_code = -1;
    rc = tr_proc_capture(argv_127, 2000, 4096, false, &buf, &len, &exit_code);
    CHECK(rc == 0);
    CHECK(exit_code == 127);
    CHECK(buf != NULL);
    CHECK(len == 0);
    free(buf);

    check_no_zombies();
}

static void test_capture_merge_stderr(void) {
    const char *argv[] = { "sh", "-c", "printf 'OUT'; printf 'ERR' >&2", NULL };
    char *buf = NULL;
    size_t len = 0;
    int exit_code = -1;

    int rc = tr_proc_capture(argv, 2000, 4096, false, &buf, &len, &exit_code);
    CHECK(rc == 0);
    CHECK(exit_code == 0);
    CHECK(buf != NULL);
    CHECK(strcmp(buf, "OUT") == 0);
    free(buf);

    buf = NULL;
    len = 0;
    exit_code = -1;
    rc = tr_proc_capture(argv, 2000, 4096, true, &buf, &len, &exit_code);
    CHECK(rc == 0);
    CHECK(exit_code == 0);
    CHECK(buf != NULL);
    CHECK(strstr(buf, "OUT") != NULL);
    CHECK(strstr(buf, "ERR") != NULL);
    free(buf);

    check_no_zombies();
}

static void test_capture_timeout(void) {
    const char *argv[] = { "sh", "-c", "exec sleep 10", NULL };
    char *buf = (char *)0x1;
    size_t len = 999;
    int exit_code = 0;

    int64_t t0 = now_ms();
    int rc = tr_proc_capture(argv, 150, 4096, false, &buf, &len, &exit_code);
    int64_t elapsed = now_ms() - t0;

    CHECK(rc == -1);
    CHECK(buf == NULL);
    CHECK(len == 0);
    CHECK(exit_code == -1);
    CHECK(elapsed >= 100 && elapsed < 1500);
    check_no_zombies();
}

static void test_capture_max_bytes(void) {
    const char *argv[] = {
        "sh", "-c", "while true; do printf '0123456789abcdef0123456789abcdef'; done", NULL
    };
    char *buf = (char *)0x1;
    size_t len = 999;
    int exit_code = 0;

    int64_t t0 = now_ms();
    int rc = tr_proc_capture(argv, 2000, 64, false, &buf, &len, &exit_code);
    int64_t elapsed = now_ms() - t0;

    CHECK(rc == -1);
    CHECK(buf == NULL);
    CHECK(len == 0);
    CHECK(exit_code == -1);
    CHECK(elapsed < 1500);
    check_no_zombies();
}

static void test_close_fds_from(void) {
    int pfd[2] = { -1, -1 };
    CHECK(pipe(pfd) == 0);
    CHECK(pfd[0] >= 3 && pfd[1] >= 3);

    /* Ensure FD_CLOEXEC is clear so only tr_proc_close_fds_from(3) closes them. */
    CHECK(fcntl(pfd[0], F_SETFD, 0) == 0);
    CHECK(fcntl(pfd[1], F_SETFD, 0) == 0);

    char cmd[128];
    snprintf(cmd, sizeof(cmd),
             "if [ -e /proc/self/fd/%d ] || [ -e /proc/self/fd/%d ]; then echo LEAKED; else echo CLOSED; fi",
             pfd[0], pfd[1]);
    const char *argv[] = { "sh", "-c", cmd, NULL };
    char *buf = NULL;
    size_t len = 0;
    int exit_code = -1;

    int rc = tr_proc_capture(argv, 2000, 1024, false, &buf, &len, &exit_code);
    CHECK(rc == 0);
    CHECK(exit_code == 0);
    CHECK(buf != NULL);
    CHECK(strcmp(buf, "CLOSED\n") == 0);
    free(buf);

    /* Also verify tr_proc_close_fds_from directly in a forked child. */
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        tr_proc_close_fds_from(3);
        int ok = (fcntl(pfd[0], F_GETFD) == -1 && errno == EBADF &&
                  fcntl(pfd[1], F_GETFD) == -1 && errno == EBADF);
        _exit(ok ? 0 : 1);
    }
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);

    close(pfd[0]);
    close(pfd[1]);
    check_no_zombies();
}

static void test_find_in_path(void) {
    CHECK(tr_proc_find_in_path("sh") == true);
    CHECK(tr_proc_find_in_path("/bin/sh") == true);
    CHECK(tr_proc_find_in_path("tr_nonexistent_binary_99999") == false);
    CHECK(tr_proc_find_in_path("/tmp") == false);
    CHECK(tr_proc_find_in_path("") == false);
    CHECK(tr_proc_find_in_path(NULL) == false);
}

static void test_spawn_detached(void) {
    const char *ok_argv[] = { "sh", "-c", "true", NULL };
    const char *extra_env[] = { "TR_PROC_TEST_VAR=ok", "TR_PROC_UNSET_ME", NULL };
    CHECK(tr_proc_spawn_detached(ok_argv, extra_env) == 0);

    const char *bad_argv[] = { "tr_nonexistent_binary_99999", NULL };
    CHECK(tr_proc_spawn_detached(bad_argv, NULL) == -1);
    check_no_zombies();
}

static void test_spawn_detached_env_ordering(void) {
    CHECK(setenv("TR_PROC_TEST_C", "old", 1) == 0);

    char out_path[128];
    snprintf(out_path, sizeof(out_path), "/tmp/tr_proc_env_test_%ld", (long)getpid());
    (void)unlink(out_path);

    const char *argv[] = {
        "sh",
        "-c",
        "printf 'A=%s;B=%s;C=%s\\n' \"${TR_PROC_TEST_A-UNSET}\" \"${TR_PROC_TEST_B-UNSET}\" \"${TR_PROC_TEST_C-UNSET}\" > \"$1.tmp\" && mv \"$1.tmp\" \"$1\"",
        "_",
        out_path,
        NULL
    };
    const char *extra_env[] = {
        "TR_PROC_TEST_A=1",
        "TR_PROC_TEST_A=2",
        "TR_PROC_TEST_B=1",
        "TR_PROC_TEST_B",
        "TR_PROC_TEST_C",
        "TR_PROC_TEST_C=3",
        NULL
    };

    CHECK(tr_proc_spawn_detached(argv, extra_env) == 0);

    FILE *f = NULL;
    struct timespec nap = { .tv_sec = 0, .tv_nsec = 10 * 1000 * 1000 };
    for (int i = 0; i < 200; ++i) {
        f = fopen(out_path, "r");
        if (f) {
            break;
        }
        nanosleep(&nap, NULL);
    }
    CHECK(f != NULL);

    char line[128] = { 0 };
    CHECK(fgets(line, sizeof(line), f) != NULL);
    fclose(f);
    (void)unlink(out_path);
    (void)unsetenv("TR_PROC_TEST_C");

    CHECK(strcmp(line, "A=2;B=UNSET;C=3\n") == 0);
    check_no_zombies();
}

static void test_closed_stdio(void) {
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        close(STDIN_FILENO);
        close(STDOUT_FILENO);
        close(STDERR_FILENO);

        const char *argv_out[] = { "sh", "-c", "printf 'closed-ok'", NULL };
        char *buf = NULL;
        size_t len = 0;
        int exit_code = -1;
        if (tr_proc_capture(argv_out, 2000, 4096, false, &buf, &len, &exit_code) != 0 ||
            exit_code != 0 || !buf || len != 9 || strcmp(buf, "closed-ok") != 0) {
            _exit(1);
        }
        free(buf);

        const char *argv_err[] = { "sh", "-c", "printf 'O'; printf 'E' >&2", NULL };
        buf = NULL;
        len = 0;
        exit_code = -1;
        if (tr_proc_capture(argv_err, 2000, 4096, true, &buf, &len, &exit_code) != 0 ||
            exit_code != 0 || !buf || strstr(buf, "O") == NULL || strstr(buf, "E") == NULL) {
            _exit(2);
        }
        free(buf);

        const char *bad_argv[] = { "tr_nonexistent_binary_99999", NULL };
        if (tr_proc_spawn_detached(bad_argv, NULL) != -1) {
            _exit(3);
        }

        const char *ok_argv[] = { "sh", "-c", "true", NULL };
        if (tr_proc_spawn_detached(ok_argv, NULL) != 0) {
            _exit(4);
        }

        _exit(0);
    }

    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    check_no_zombies();
}

static void test_spawn_detached_path_override(void) {
    char dir_path[128];
    char script_path[192];
    char out_path[192];
    char path_env[256];
    snprintf(dir_path, sizeof(dir_path), "/tmp/tr_proc_path_test_%ld", (long)getpid());
    snprintf(script_path, sizeof(script_path), "%s/tr_custom_tool", dir_path);
    snprintf(out_path, sizeof(out_path), "%s/out.txt", dir_path);
    snprintf(path_env, sizeof(path_env), "PATH=%s:/usr/bin:/bin", dir_path);

    (void)unlink(out_path);
    (void)unlink(script_path);
    (void)rmdir(dir_path);
    CHECK(mkdir(dir_path, 0700) == 0);

    FILE *sf = fopen(script_path, "w");
    CHECK(sf != NULL);
    fputs("#!/bin/sh\nprintf 'CUSTOM_OK\\n' > \"$1.tmp\" && mv \"$1.tmp\" \"$1\"\n", sf);
    fclose(sf);
    CHECK(chmod(script_path, 0700) == 0);

    const char *argv[] = { "tr_custom_tool", out_path, NULL };
    const char *custom_env[] = { path_env, NULL };
    CHECK(tr_proc_spawn_detached(argv, custom_env) == 0);

    FILE *f = NULL;
    struct timespec nap = { .tv_sec = 0, .tv_nsec = 10 * 1000 * 1000 };
    for (int i = 0; i < 200; ++i) {
        f = fopen(out_path, "r");
        if (f) {
            break;
        }
        nanosleep(&nap, NULL);
    }
    CHECK(f != NULL);

    char line[64] = { 0 };
    CHECK(fgets(line, sizeof(line), f) != NULL);
    fclose(f);
    CHECK(strcmp(line, "CUSTOM_OK\n") == 0);

    /* Unrelated PATH must NOT find tr_custom_tool */
    const char *miss_env[] = { "PATH=/nonexistent_tr_proc_dir", NULL };
    CHECK(tr_proc_spawn_detached(argv, miss_env) == -1);

    (void)unlink(out_path);
    (void)unlink(script_path);
    (void)rmdir(dir_path);
    check_no_zombies();
}

static void test_spawn_detached_enoexec_script(void) {
    char dir_path[128];
    char script_path[192];
    char out_path[192];
    snprintf(dir_path, sizeof(dir_path), "/tmp/tr_proc_enoexec_test_%ld", (long)getpid());
    snprintf(script_path, sizeof(script_path), "%s/no_shebang.sh", dir_path);
    snprintf(out_path, sizeof(out_path), "%s/out.txt", dir_path);

    (void)unlink(out_path);
    (void)unlink(script_path);
    (void)rmdir(dir_path);
    CHECK(mkdir(dir_path, 0700) == 0);

    FILE *sf = fopen(script_path, "w");
    CHECK(sf != NULL);
    fputs("printf 'NO_SHEBANG=%s\\n' \"${TR_PROC_ENOEXEC_VAR-UNSET}\" > \"$1.tmp\" && mv \"$1.tmp\" \"$1\"\n", sf);
    fclose(sf);
    CHECK(chmod(script_path, 0700) == 0);

    const char *argv[] = { script_path, out_path, NULL };
    const char *extra_env[] = { "TR_PROC_ENOEXEC_VAR=yes", NULL };
    CHECK(tr_proc_spawn_detached(argv, extra_env) == 0);

    FILE *f = NULL;
    struct timespec nap = { .tv_sec = 0, .tv_nsec = 10 * 1000 * 1000 };
    for (int i = 0; i < 200; ++i) {
        f = fopen(out_path, "r");
        if (f) {
            break;
        }
        nanosleep(&nap, NULL);
    }
    CHECK(f != NULL);

    char line[64] = { 0 };
    CHECK(fgets(line, sizeof(line), f) != NULL);
    fclose(f);
    CHECK(strcmp(line, "NO_SHEBANG=yes\n") == 0);

    (void)unlink(out_path);
    (void)unlink(script_path);
    (void)rmdir(dir_path);
    check_no_zombies();
}

static void test_spawn_detached_path_broken_shebang(void) {
    char base_dir[128];
    char dir1[160];
    char dir2[160];
    char bad_script[200];
    char good_script[200];
    char out_path[200];
    char path_env[384];
    snprintf(base_dir, sizeof(base_dir), "/tmp/tr_proc_shebang_test_%ld", (long)getpid());
    snprintf(dir1, sizeof(dir1), "%s/d1", base_dir);
    snprintf(dir2, sizeof(dir2), "%s/d2", base_dir);
    snprintf(bad_script, sizeof(bad_script), "%s/tr_tool", dir1);
    snprintf(good_script, sizeof(good_script), "%s/tr_tool", dir2);
    snprintf(out_path, sizeof(out_path), "%s/out.txt", base_dir);
    snprintf(path_env, sizeof(path_env), "PATH=%s:%s:/usr/bin:/bin", dir1, dir2);

    (void)unlink(out_path);
    (void)unlink(bad_script);
    (void)unlink(good_script);
    (void)rmdir(dir1);
    (void)rmdir(dir2);
    (void)rmdir(base_dir);
    CHECK(mkdir(base_dir, 0700) == 0);
    CHECK(mkdir(dir1, 0700) == 0);
    CHECK(mkdir(dir2, 0700) == 0);

    FILE *bf = fopen(bad_script, "w");
    CHECK(bf != NULL);
    fputs("#!/nonexistent_interp_tr_proc\nexit 1\n", bf);
    fclose(bf);
    CHECK(chmod(bad_script, 0700) == 0);

    FILE *gf = fopen(good_script, "w");
    CHECK(gf != NULL);
    fputs("#!/bin/sh\nprintf 'DIR2_OK\\n' > \"$1.tmp\" && mv \"$1.tmp\" \"$1\"\n", gf);
    fclose(gf);
    CHECK(chmod(good_script, 0700) == 0);

    const char *argv[] = { "tr_tool", out_path, NULL };
    const char *extra_env[] = { path_env, NULL };
    CHECK(tr_proc_spawn_detached(argv, extra_env) == 0);

    FILE *f = NULL;
    struct timespec nap = { .tv_sec = 0, .tv_nsec = 10 * 1000 * 1000 };
    for (int i = 0; i < 200; ++i) {
        f = fopen(out_path, "r");
        if (f) {
            break;
        }
        nanosleep(&nap, NULL);
    }
    CHECK(f != NULL);

    char line[64] = { 0 };
    CHECK(fgets(line, sizeof(line), f) != NULL);
    fclose(f);
    CHECK(strcmp(line, "DIR2_OK\n") == 0);

    (void)unlink(out_path);
    (void)unlink(bad_script);
    (void)unlink(good_script);
    (void)rmdir(dir1);
    (void)rmdir(dir2);
    (void)rmdir(base_dir);
    check_no_zombies();
}

int main(void) {
    test_capture_normal_and_nonzero();
    test_capture_merge_stderr();
    test_capture_timeout();
    test_capture_max_bytes();
    test_close_fds_from();
    test_find_in_path();
    test_spawn_detached();
    test_spawn_detached_env_ordering();
    test_spawn_detached_path_override();
    test_spawn_detached_enoexec_script();
    test_spawn_detached_path_broken_shebang();
    test_closed_stdio();
    printf("test_proc: all checks passed\n");
    return 0;
}
