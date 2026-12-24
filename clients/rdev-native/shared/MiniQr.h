#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MINIQR_VERSION_MAX 10
#define MINIQR_MAX_DATA_LEN 271
#define MINIQR_MAX_ALNUM_LEN 395
#define MINIQR_MAX_SIZE (MINIQR_VERSION_MAX * 4 + 17) /* 57 */
#define MINIQR_BUF_LEN (((MINIQR_MAX_SIZE * MINIQR_MAX_SIZE + 7) / 8) + 1) /* 408 */

/* Encodes UTF-8/byte or QR Alphanumeric payload `data` (`len` bytes) into `outBuf`.
 * Uses Alphanumeric mode when `len > 0` and all bytes are in the ISO/IEC 18004
 * Alphanumeric set, otherwise Byte mode; Versions 1..10, minimum ECC-L with
 * automatic ECC boost within the selected version, and automatic mask selection.
 * Returns true on success, false if payload exceeds Version 10 ECC-L capacity
 * or arguments are invalid. */
bool miniqr_encode(const uint8_t *data, size_t len, uint8_t outBuf[MINIQR_BUF_LEN]);

/* Returns module dimension (21..57), or 0 if invalid/empty. */
int miniqr_getSize(const uint8_t buf[MINIQR_BUF_LEN]);

/* Returns true if module (x, y) is dark, false if light or out of bounds. */
bool miniqr_getModule(const uint8_t buf[MINIQR_BUF_LEN], int x, int y);

#ifdef __cplusplus
}
#endif
