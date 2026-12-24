#pragma once

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

static inline bool tr_serve_log_error_if_changed(FILE *out,
                                                 const char *prev_err,
                                                 const char *new_err) {
    if (!out || !new_err || !new_err[0]) {
        return false;
    }
    if (prev_err && strcmp(prev_err, new_err) == 0) {
        return false;
    }

    char safe[256];
    size_t j = 0;
    bool prev_space = true;
    for (size_t i = 0; new_err[i] != '\0' && j + 1 < sizeof(safe); ++i) {
        unsigned char c = (unsigned char)new_err[i];
        if (c == '\r' || c == '\n' || c == '\t' || c == ' ') {
            if (!prev_space) {
                safe[j++] = ' ';
                prev_space = true;
            }
        } else if (c >= 0x20U && c < 0x7fU) {
            safe[j++] = (char)c;
            prev_space = false;
        }
    }
    while (j > 0 && safe[j - 1] == ' ') {
        --j;
    }
    safe[j] = '\0';
    if (j == 0) {
        return false;
    }

    fprintf(out, "[tailscale] serve failed (falling back to local URL): %s\n", safe);
    return true;
}
