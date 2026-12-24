#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

const char *tr_clipboard_pick_mime(const char *types, const char *hint, size_t cap, bool x11);

/* Same contract as tr_clipboard_read / tr_clipboard_write (tr_input.h). */
int  tr_clipboard_x11_read(char *mime_out, size_t mime_cap, uint8_t **data_out, size_t *len_out);
int  tr_clipboard_x11_write(const char *mime, const uint8_t *data, size_t len);
void tr_clipboard_x11_shutdown(void);
