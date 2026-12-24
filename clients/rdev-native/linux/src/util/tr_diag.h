#pragma once

#include <stddef.h>

void tr_diag_parse_os_release(const char *content, char *out, size_t cap);
void tr_diag_read_os_release(const char *path, char *out, size_t cap);
const char *tr_diag_detect_pkg_source_in(const char *pacman_local_dir,
                                         const char *dpkg_status_path);
const char *tr_diag_detect_pkg_source(void);
void tr_diag_format_render_nodes_in(const char *dri_dir, char *out, size_t cap);
void tr_diag_format_render_nodes(char *out, size_t cap);
const char *tr_diag_probe_portal(void);
void tr_diag_format_system_line(char *out, size_t cap);
