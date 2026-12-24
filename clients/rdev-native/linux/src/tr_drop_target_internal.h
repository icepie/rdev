#pragma once

#include "tr_input.h"
#include "tr_json.h"

#include <ctype.h>
#include <dirent.h>
#include <limits.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct {
    int id;
    char name[64];
    int x;
    int y;
    int width;
    int height;
    double scale;
    int transform;
    bool focused;
    int active_workspace_id;
    int special_workspace_id;
} hypr_monitor_t;

typedef struct {
    char address[64];
    int monitor_id;
    int x, y;
    int w, h;
    int workspace_id;
    bool mapped;
    bool hidden;
    bool floating;
    bool pinned;
    int fullscreen;
    int focus_history_id;
    int pid;
    char cls[128];
    char title[PATH_MAX];
} hypr_client_t;

typedef struct {
    int ws_ids[32];
    size_t ws_n;
    int sp_ids[32];
    size_t sp_n;
} hypr_visible_ws_t;

bool tr_hypr_select_monitor(const tr_jv_t *monitors_arr, const char *display_id, hypr_monitor_t *out);
void tr_hypr_monitor_logical_size(const hypr_monitor_t *mon, double *out_w, double *out_h);
void tr_hypr_collect_visible_workspaces(const tr_jv_t *monitors_arr, hypr_visible_ws_t *out);
bool tr_hypr_client_visible_on_monitor(const hypr_client_t *c, const hypr_monitor_t *mon, const hypr_visible_ws_t *vis);
bool tr_hypr_find_client_by_address(const tr_jv_t *clients_arr, const char *address, hypr_client_t *out);
bool tr_hypr_has_ambiguous_occluder(const tr_jv_t *clients_arr, const hypr_monitor_t *mon, const hypr_visible_ws_t *vis, const hypr_client_t *target, double px, double py);
bool tr_hypr_find_monitor_containing_point(const tr_jv_t *monitors_arr, int px, int py, hypr_monitor_t *out);
bool tr_hypr_hit_test_clients(const tr_jv_t *clients_arr, const hypr_monitor_t *mon, const hypr_visible_ws_t *vis, double px, double py, hypr_client_t *out);
