#pragma once

#include "tr_wol.h"
#include "tr_json.h"

#include <stdio.h>

void tr_wol_parse_lan_array(const tr_jv_t *lan_arr, tr_lan_iface_t *out,
                            size_t *count_out, size_t cap);

static inline void wol_set_error(char *err_buf, size_t err_cap, int *http_status_out,
                                 int status, const char *msg) {
    if (http_status_out) *http_status_out = status;
    if (err_buf && err_cap > 0) {
        snprintf(err_buf, err_cap, "%s", msg ? msg : "");
    }
}
