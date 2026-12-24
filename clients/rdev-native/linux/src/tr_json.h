#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * Minimal zero-dependency JSON builder
 * ============================================================================ */

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
    bool error;
    /* Tracks whether the current container (depth <= 32) already has an item */
    uint8_t depth;
    uint32_t has_item_mask;
} tr_jb_t;

void tr_jb_init(tr_jb_t *jb, size_t initial_cap);
void tr_jb_free(tr_jb_t *jb);
/* Takes ownership of NUL-terminated buffer (caller frees). Returns NULL on error. */
char *tr_jb_take(tr_jb_t *jb, size_t *out_len);

void tr_jb_obj_begin(tr_jb_t *jb);
void tr_jb_obj_end(tr_jb_t *jb);
void tr_jb_arr_begin(tr_jb_t *jb);
void tr_jb_arr_end(tr_jb_t *jb);

void tr_jb_key(tr_jb_t *jb, const char *key);
void tr_jb_str(tr_jb_t *jb, const char *val);
void tr_jb_strn(tr_jb_t *jb, const char *val, size_t len);
void tr_jb_int(tr_jb_t *jb, int64_t val);
void tr_jb_uint(tr_jb_t *jb, uint64_t val);
void tr_jb_double(tr_jb_t *jb, double val);
void tr_jb_bool(tr_jb_t *jb, bool val);
void tr_jb_null(tr_jb_t *jb);

/* Convenience key-value helpers inside an object */
void tr_jb_kv_str(tr_jb_t *jb, const char *key, const char *val);
void tr_jb_kv_int(tr_jb_t *jb, const char *key, int64_t val);
void tr_jb_kv_uint(tr_jb_t *jb, const char *key, uint64_t val);
void tr_jb_kv_double(tr_jb_t *jb, const char *key, double val);
void tr_jb_kv_bool(tr_jb_t *jb, const char *key, bool val);
void tr_jb_kv_obj_begin(tr_jb_t *jb, const char *key);
void tr_jb_kv_arr_begin(tr_jb_t *jb, const char *key);

/* Escape JSON string safely for inline <script> embedding (<, >, &, U+2028/2029). Caller frees. */
char *tr_json_escape_inline_script(const char *json, size_t len, size_t *out_len);

/* ============================================================================
 * Minimal zero-dependency JSON DOM parser
 * ============================================================================ */

typedef enum {
    TR_JV_NULL = 0,
    TR_JV_BOOL,
    TR_JV_NUMBER,
    TR_JV_STRING,
    TR_JV_ARRAY,
    TR_JV_OBJECT,
} tr_jv_type_t;

typedef struct tr_jv tr_jv_t;

typedef struct {
    char *key;
    tr_jv_t *val;
} tr_jv_pair_t;

struct tr_jv {
    tr_jv_type_t type;
    union {
        bool b;
        struct {
            double d;
            int64_t i;
            bool is_int;
        } num;
        struct {
            char *s;
            size_t len;
        } str;
        struct {
            tr_jv_t **items;
            size_t count;
            size_t cap;
        } arr;
        struct {
            tr_jv_pair_t *pairs;
            size_t count;
            size_t cap;
        } obj;
    } u;
};

/* Parse UTF-8 JSON text. Returns root value or NULL on syntax error. */
tr_jv_t *tr_json_parse(const char *text, size_t len);
void tr_json_free(tr_jv_t *v);

/* Safe accessors (NULL-safe) */
const tr_jv_t *tr_jv_get(const tr_jv_t *obj, const char *key);
const tr_jv_t *tr_jv_at(const tr_jv_t *arr, size_t index);
size_t tr_jv_len(const tr_jv_t *v);

const char *tr_jv_str(const tr_jv_t *v, const char *fallback);
bool tr_jv_bool(const tr_jv_t *v, bool fallback);
int64_t tr_jv_i64(const tr_jv_t *v, int64_t fallback);
double tr_jv_num(const tr_jv_t *v, double fallback);

bool tr_jv_is_obj(const tr_jv_t *v);
bool tr_jv_is_arr(const tr_jv_t *v);
bool tr_jv_is_str(const tr_jv_t *v);
bool tr_jv_is_num(const tr_jv_t *v);
bool tr_jv_is_int(const tr_jv_t *v);
bool tr_jv_is_bool(const tr_jv_t *v);

#ifdef __cplusplus
}
#endif
