#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct tr_transfer tr_transfer_t;

typedef struct {
    int fd;                     /* >= 0 for file upload, -1 for directory creation */
    char temp_path[1024];       /* Hidden sibling temp file path while uploading */
    char target_dir[1024];      /* Parent directory for final destination */
    char requested_leaf[256];   /* Sanitized requested leaf filename */
    char tid_clean[64];         /* Sanitized clipboard transfer ID, if any */
    char full_path[1024];       /* Absolute path on disk */
    char leaf_name[256];        /* Final sanitized filename */
    char rel_path[512];         /* Relative path for clipboard/response */
    char lease_key[1024];       /* Non-empty when holding a probedFolders lease */
} tr_upload_handle_t;

tr_transfer_t *tr_transfer_create(void);
void tr_transfer_destroy(tr_transfer_t *t);

/* Phase 2 dynamic drag-drop folder allowlist (15-min sliding lease) */
bool tr_transfer_register_probed_folder(tr_transfer_t *t, const char *raw_path);
void tr_transfer_release_folder_lease(tr_transfer_t *t, const char *lease_key);

/* Create an upload file (or directory when is_dir == true).
 * Returns 0 on success, -1 on failure (sets *http_status and err_out).
 * Caller MUST close out->fd (if >= 0) and call tr_transfer_release_folder_lease(t, out->lease_key). */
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
                             size_t err_cap);

/* Abort an in-progress upload: closes fd, unlinks partial file, releases folder lease. */
void tr_transfer_abort_upload(tr_transfer_t *t, tr_upload_handle_t *h);

/* Finish a successful upload: closes fd, atomically publishes temp file to a unique
 * final path, and releases folder lease (refreshing 15-min TTL).
 * Returns 0 on success, -1 on failure (unlinking temp file on error). */
int tr_transfer_finish_upload(tr_transfer_t *t, tr_upload_handle_t *h);

/* Clipboard bridge (calls tr_clipboard_read / tr_clipboard_write from tr_input.h) */
char *tr_transfer_clipboard_get_text(tr_transfer_t *t);
int tr_transfer_clipboard_set_text(tr_transfer_t *t, const char *text, size_t len);
int tr_transfer_clipboard_set_html(tr_transfer_t *t, const char *html, size_t html_len,
                                   const char *fallback_text, size_t text_len);
int tr_transfer_clipboard_set_files(tr_transfer_t *t, const char *const *rel_paths, size_t count,
                                    char *err_out, size_t err_cap);

/* Build an RFC 2483 text/uri-list for staged clipboard/drop files. Caller frees *uris_out. */
int tr_transfer_build_uri_list(tr_transfer_t *t, const char *const *rel_paths, size_t count,
                               char **uris_out, size_t *len_out,
                               char *err_out, size_t err_cap);

/* Move staged clipboard/drop files into ~/Downloads as a lossless fallback. Returns count moved. */
int tr_transfer_move_staged_to_downloads(tr_transfer_t *t, const char *const *rel_paths, size_t count);

#ifdef __cplusplus
}
#endif
