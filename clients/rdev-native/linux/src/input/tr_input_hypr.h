#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    bool probed_dir;
    char hypr_dir[256];
    char main_kbd_name[128];
    int event_fd;
    char line_buf[512];
    size_t line_len;
    bool line_discard;
} tr_input_hypr_t;

void tr_input_hypr_init(tr_input_hypr_t *h);
void tr_input_hypr_close(tr_input_hypr_t *h);

bool tr_input_hypr_validate_sig(const char *sig);
bool tr_input_hypr_parse_devices_json(const char *json, size_t len,
                                      uint32_t *out_group,
                                      char *out_kbd_name, size_t kbd_name_cap);
bool tr_input_hypr_parse_event_line(const char *line, const char *main_kbd_name);

bool tr_input_hypr_query_active_group(tr_input_hypr_t *h, uint32_t *out_group);
void tr_input_hypr_open_events(tr_input_hypr_t *h);
bool tr_input_hypr_poll_events(tr_input_hypr_t *h);
