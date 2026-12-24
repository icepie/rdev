#include "tr_settings.h"
#include "tailhttp/tailhttp.h"

#undef NDEBUG
#include <assert.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *kKeyA =
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
static const char *kKeyB =
    "fedcba9876543210fedcba9876543210fedcba9876543210fedcba9876543210";

static void test_local_key_validation(void) {
    assert(tr_settings_is_valid_local_key(kKeyA));
    assert(tr_settings_is_valid_local_key(kKeyB));
    assert(!tr_settings_is_valid_local_key(NULL));
    assert(!tr_settings_is_valid_local_key(""));
    assert(!tr_settings_is_valid_local_key("0123456789abcdef"));
    assert(!tr_settings_is_valid_local_key(
        "0123456789ABCDEF0123456789abcdef0123456789abcdef0123456789abcdef"));
    assert(!tr_settings_is_valid_local_key(
        "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdeg"));
}

static void test_local_key_persistence_and_guards(void) {
    char tmpl[] = "/tmp/tr-local-auth-XXXXXX";
    char *dir = mkdtemp(tmpl);
    assert(dir != NULL);

    char cfg_dir[PATH_MAX];
    snprintf(cfg_dir, sizeof(cfg_dir), "%s/cfg", dir);
    char settings_path[PATH_MAX];
    snprintf(settings_path, sizeof(settings_path), "%s/settings.json", cfg_dir);
    assert(setenv("TAILREMOTE_SETTINGS_PATH", settings_path, 1) == 0);

    char key_path[PATH_MAX];
    assert(tr_settings_local_key_path(key_path, sizeof(key_path)));
    char expected_path[PATH_MAX];
    snprintf(expected_path, sizeof(expected_path), "%s/local.key", cfg_dir);
    assert(strcmp(key_path, expected_path) == 0);

    assert(tr_settings_write_local_key(kKeyA));

    struct stat st;
    assert(lstat(cfg_dir, &st) == 0);
    assert((st.st_mode & 0777) == 0700);
    assert(lstat(key_path, &st) == 0);
    assert(S_ISREG(st.st_mode));
    assert((st.st_mode & 0777) == 0600);

    char got[TR_LOCAL_KEY_HEX_LEN + 1] = {0};
    assert(tr_settings_read_local_key(got, sizeof(got)));
    assert(tailhttp_const_time_eq(got, kKeyA));

    /* Atomic replacement overwrites stale key. */
    assert(tr_settings_write_local_key(kKeyB));
    assert(tr_settings_read_local_key(got, sizeof(got)));
    assert(tailhttp_const_time_eq(got, kKeyB));

    /* Mismatched remove preserves current key. */
    tr_settings_remove_local_key(kKeyA);
    assert(tr_settings_read_local_key(got, sizeof(got)));
    assert(tailhttp_const_time_eq(got, kKeyB));

    /* Group/world-readable key file is rejected. */
    assert(chmod(key_path, 0644) == 0);
    assert(!tr_settings_read_local_key(got, sizeof(got)));
    assert(chmod(key_path, 0600) == 0);
    assert(tr_settings_read_local_key(got, sizeof(got)));

    /* Symlinked key file is rejected. */
    char outside[PATH_MAX];
    snprintf(outside, sizeof(outside), "%s/outside.key", dir);
    int fd = open(outside, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    assert(fd >= 0);
    assert(write(fd, kKeyB, strlen(kKeyB)) == (ssize_t)strlen(kKeyB));
    close(fd);
    assert(unlink(key_path) == 0);
    assert(symlink(outside, key_path) == 0);
    assert(!tr_settings_read_local_key(got, sizeof(got)));

    /* Writing atomically replaces the symlink with a regular 0600 file. */
    assert(tr_settings_write_local_key(kKeyA));
    assert(lstat(key_path, &st) == 0);
    assert(S_ISREG(st.st_mode));
    assert((st.st_mode & 0777) == 0600);
    assert(tr_settings_read_local_key(got, sizeof(got)));
    assert(tailhttp_const_time_eq(got, kKeyA));

    /* Matching remove deletes key file. */
    tr_settings_remove_local_key(kKeyA);
    assert(lstat(key_path, &st) != 0);

    char lock_path[PATH_MAX];
    snprintf(lock_path, sizeof(lock_path), "%s.lock", key_path);
    assert(lstat(lock_path, &st) == 0);
    assert((st.st_mode & 0777) == 0600);
    (void)unlink(lock_path);

    (void)unlink(outside);
    (void)rmdir(cfg_dir);
    (void)rmdir(dir);
    unsetenv("TAILREMOTE_SETTINGS_PATH");
}

int main(void) {
    test_local_key_validation();
    test_local_key_persistence_and_guards();
    printf("test_local_auth: PASS\n");
    return 0;
}
