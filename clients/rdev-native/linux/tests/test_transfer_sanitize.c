#include "transfer/tr_transfer_internal.h"

#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

void tr_transfer_ensure_staging_dir(char *out, size_t cap) {
    if (out && cap > 0) snprintf(out, cap, "/tmp");
}

void tr_transfer_prune_staging(const char *drops_dir, time_t max_age_sec, const char *skip_name) {
    (void)drops_dir;
    (void)max_age_sec;
    (void)skip_name;
}

static void assert_upload_name(tr_transfer_t *t, const char *raw_name, const char *raw_rel,
                               const char *expected_leaf) {
    tr_upload_handle_t h;
    int status = 0;
    char err[128] = {0};
    int rc = tr_transfer_begin_upload(t, raw_name, "downloads", raw_rel, NULL, NULL, false,
                                      &h, &status, err, sizeof(err));
    assert(rc == 0);
    assert(tr_transfer_finish_upload(t, &h) == 0);
    assert(strcmp(h.leaf_name, expected_leaf) == 0);
    assert(unlink(h.full_path) == 0);
}

int main(void) {
    char tmpl[] = "/tmp/tr-transfer-sanitize-XXXXXX";
    char *dir = mkdtemp(tmpl);
    assert(dir != NULL);
    assert(setenv("XDG_DOWNLOAD_DIR", dir, 1) == 0);

    tr_transfer_t *t = tr_transfer_create();
    assert(t != NULL);

    assert_upload_name(t, "invoice_\xE2\x80\xAEgpj.exe", NULL, "invoice_gpj.exe");

    const char *all_bidi =
        "a\xD8\x9C\xE2\x80\x8E\xE2\x80\x8F"
        "\xE2\x80\xAA\xE2\x80\xAB\xE2\x80\xAC\xE2\x80\xAD\xE2\x80\xAE"
        "\xE2\x81\xA6\xE2\x81\xA7\xE2\x81\xA8\xE2\x81\xA9"
        "b.txt";
    assert_upload_name(t, all_bidi, NULL, "ab.txt");

    assert_upload_name(t, "\xE6\xB5\x8B\xE8\xAF\x95_\xD9\x85\xD9\x84\xD9\x81.txt", NULL,
                       "\xE6\xB5\x8B\xE8\xAF\x95_\xD9\x85\xD9\x84\xD9\x81.txt");
    assert_upload_name(t, "photo_\xF0\x9F\x8E\x89_caf\xC3\xA9.png", NULL,
                       "photo_\xF0\x9F\x8E\x89_caf\xC3\xA9.png");

    assert_upload_name(t, "ignored.txt", "sub/invoice_\xE2\x80\xAEgpj.exe", "invoice_gpj.exe");
    char sub_dir[512];
    snprintf(sub_dir, sizeof(sub_dir), "%s/sub", dir);
    assert(rmdir(sub_dir) == 0);

    {
        tr_upload_handle_t h;
        int status = 0;
        char err[128] = {0};
        assert(tr_transfer_begin_upload(t, "ignored.txt", "downloads", "sub/.\xE2\x80\xAE.",
                                        NULL, NULL, false, &h, &status, err, sizeof(err)) != 0);
        assert(status == 400);
    }
    {
        tr_upload_handle_t h;
        int status = 0;
        char err[128] = {0};
        assert(tr_transfer_begin_upload(t, "ignored.txt", "downloads", "sub/\xE2\x80\xAE",
                                        NULL, NULL, false, &h, &status, err, sizeof(err)) != 0);
        assert(status == 400);
    }
    {
        char tmp_path[512] = {0};
        int fd = tr_transfer_open_temp(dir, tmp_path, sizeof(tmp_path));
        assert(fd >= 0);
        close(fd);
        assert(unlink(tmp_path) == 0);
    }

    tr_transfer_destroy(t);
    assert(rmdir(dir) == 0);
    printf("test_transfer_sanitize: PASS\n");
    return 0;
}
