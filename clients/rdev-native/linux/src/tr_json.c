#include "tr_json.h"

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ============================================================================
 * JSON Builder
 * ============================================================================ */

static bool jb_reserve(tr_jb_t *jb, size_t extra) {
    if (jb->error) return false;
    if (extra > SIZE_MAX - jb->len - 1) {
        jb->error = true;
        return false;
    }
    size_t needed = jb->len + extra + 1;
    if (needed <= jb->cap) return true;
    size_t next = jb->cap ? jb->cap : 256;
    while (next < needed) {
        if (next > SIZE_MAX / 2) {
            next = needed;
            break;
        }
        next *= 2;
    }
    char *nb = (char *)realloc(jb->buf, next);
    if (!nb) {
        jb->error = true;
        return false;
    }
    jb->buf = nb;
    jb->cap = next;
    return true;
}

static void jb_append(tr_jb_t *jb, const char *s, size_t n) {
    if (!jb_reserve(jb, n)) return;
    if (n > 0) memcpy(jb->buf + jb->len, s, n);
    jb->len += n;
    jb->buf[jb->len] = '\0';
}

static void jb_putc(tr_jb_t *jb, char c) {
    if (!jb_reserve(jb, 1)) return;
    jb->buf[jb->len++] = c;
    jb->buf[jb->len] = '\0';
}

static void jb_comma_if_needed(tr_jb_t *jb) {
    if (jb->depth == 0) return;
    uint32_t bit = 1u << (jb->depth - 1);
    if (jb->has_item_mask & bit) {
        jb_putc(jb, ',');
    } else {
        jb->has_item_mask |= bit;
    }
}

static void jb_write_escaped_str(tr_jb_t *jb, const char *s, size_t len) {
    jb_putc(jb, '"');
    if (s) {
        for (size_t i = 0; i < len; ++i) {
            unsigned char c = (unsigned char)s[i];
            switch (c) {
            case '"':  jb_append(jb, "\\\"", 2); break;
            case '\\': jb_append(jb, "\\\\", 2); break;
            case '\b': jb_append(jb, "\\b", 2); break;
            case '\f': jb_append(jb, "\\f", 2); break;
            case '\n': jb_append(jb, "\\n", 2); break;
            case '\r': jb_append(jb, "\\r", 2); break;
            case '\t': jb_append(jb, "\\t", 2); break;
            default:
                if (c < 0x20) {
                    char esc[7];
                    snprintf(esc, sizeof(esc), "\\u%04x", (unsigned)c);
                    jb_append(jb, esc, 6);
                } else {
                    jb_putc(jb, (char)c);
                }
                break;
            }
        }
    }
    jb_putc(jb, '"');
}

void tr_jb_init(tr_jb_t *jb, size_t initial_cap) {
    memset(jb, 0, sizeof(*jb));
    if (initial_cap == 0) initial_cap = 256;
    jb->buf = (char *)malloc(initial_cap);
    if (!jb->buf) {
        jb->error = true;
        return;
    }
    jb->cap = initial_cap;
    jb->buf[0] = '\0';
}

void tr_jb_free(tr_jb_t *jb) {
    if (!jb) return;
    free(jb->buf);
    memset(jb, 0, sizeof(*jb));
}

char *tr_jb_take(tr_jb_t *jb, size_t *out_len) {
    if (!jb || jb->error || !jb->buf) {
        if (out_len) *out_len = 0;
        tr_jb_free(jb);
        return NULL;
    }
    char *res = jb->buf;
    if (out_len) *out_len = jb->len;
    jb->buf = NULL;
    jb->len = 0;
    jb->cap = 0;
    return res;
}

void tr_jb_obj_begin(tr_jb_t *jb) {
    jb_comma_if_needed(jb);
    jb_putc(jb, '{');
    if (jb->depth < 32) {
        jb->depth++;
        jb->has_item_mask &= ~(1u << (jb->depth - 1));
    } else {
        jb->error = true;
    }
}

void tr_jb_obj_end(tr_jb_t *jb) {
    if (jb->depth > 0) jb->depth--;
    jb_putc(jb, '}');
}

void tr_jb_arr_begin(tr_jb_t *jb) {
    jb_comma_if_needed(jb);
    jb_putc(jb, '[');
    if (jb->depth < 32) {
        jb->depth++;
        jb->has_item_mask &= ~(1u << (jb->depth - 1));
    } else {
        jb->error = true;
    }
}

void tr_jb_arr_end(tr_jb_t *jb) {
    if (jb->depth > 0) jb->depth--;
    jb_putc(jb, ']');
}

void tr_jb_key(tr_jb_t *jb, const char *key) {
    jb_comma_if_needed(jb);
    jb_write_escaped_str(jb, key ? key : "", key ? strlen(key) : 0);
    jb_putc(jb, ':');
    /* Clear current depth's item-present bit */
    if (jb->depth > 0) {
        jb->has_item_mask &= ~(1u << (jb->depth - 1));
    }
}

void tr_jb_strn(tr_jb_t *jb, const char *val, size_t len) {
    jb_comma_if_needed(jb);
    jb_write_escaped_str(jb, val ? val : "", val ? len : 0);
}

void tr_jb_str(tr_jb_t *jb, const char *val) {
    tr_jb_strn(jb, val, val ? strlen(val) : 0);
}

void tr_jb_int(tr_jb_t *jb, int64_t val) {
    jb_comma_if_needed(jb);
    char num[32];
    int n = snprintf(num, sizeof(num), "%" PRId64, val);
    if (n > 0) jb_append(jb, num, (size_t)n);
}

void tr_jb_uint(tr_jb_t *jb, uint64_t val) {
    jb_comma_if_needed(jb);
    char num[32];
    int n = snprintf(num, sizeof(num), "%" PRIu64, val);
    if (n > 0) jb_append(jb, num, (size_t)n);
}

void tr_jb_double(tr_jb_t *jb, double val) {
    jb_comma_if_needed(jb);
    if (!isfinite(val)) {
        jb_append(jb, "null", 4);
        return;
    }
    char num[64];
    int n = snprintf(num, sizeof(num), "%.6g", val);
    if (n > 0) jb_append(jb, num, (size_t)n);
}

void tr_jb_bool(tr_jb_t *jb, bool val) {
    jb_comma_if_needed(jb);
    if (val) jb_append(jb, "true", 4);
    else jb_append(jb, "false", 5);
}

void tr_jb_null(tr_jb_t *jb) {
    jb_comma_if_needed(jb);
    jb_append(jb, "null", 4);
}

void tr_jb_kv_str(tr_jb_t *jb, const char *key, const char *val) {
    tr_jb_key(jb, key);
    tr_jb_str(jb, val);
}

void tr_jb_kv_int(tr_jb_t *jb, const char *key, int64_t val) {
    tr_jb_key(jb, key);
    tr_jb_int(jb, val);
}

void tr_jb_kv_uint(tr_jb_t *jb, const char *key, uint64_t val) {
    tr_jb_key(jb, key);
    tr_jb_uint(jb, val);
}

void tr_jb_kv_double(tr_jb_t *jb, const char *key, double val) {
    tr_jb_key(jb, key);
    tr_jb_double(jb, val);
}

void tr_jb_kv_bool(tr_jb_t *jb, const char *key, bool val) {
    tr_jb_key(jb, key);
    tr_jb_bool(jb, val);
}

void tr_jb_kv_obj_begin(tr_jb_t *jb, const char *key) {
    tr_jb_key(jb, key);
    tr_jb_obj_begin(jb);
}

void tr_jb_kv_arr_begin(tr_jb_t *jb, const char *key) {
    tr_jb_key(jb, key);
    tr_jb_arr_begin(jb);
}

char *tr_json_escape_inline_script(const char *json, size_t len, size_t *out_len) {
    tr_jb_t out;
    tr_jb_init(&out, len + 32);
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)json[i];
        if (c == '<') {
            jb_append(&out, "\\u003c", 6);
        } else if (c == '>') {
            jb_append(&out, "\\u003e", 6);
        } else if (c == '&') {
            jb_append(&out, "\\u0026", 6);
        } else if (c == 0xE2 && i + 2 < len &&
                   (unsigned char)json[i + 1] == 0x80 &&
                   ((unsigned char)json[i + 2] == 0xA8 || (unsigned char)json[i + 2] == 0xA9)) {
            jb_append(&out, (unsigned char)json[i + 2] == 0xA8 ? "\\u2028" : "\\u2029", 6);
            i += 2;
        } else {
            jb_putc(&out, (char)c);
        }
    }
    return tr_jb_take(&out, out_len);
}

/* ============================================================================
 * JSON Parser
 * ============================================================================ */

typedef struct {
    const char *p;
    const char *end;
    int depth;
} json_parser_t;

static void skip_ws(json_parser_t *jp) {
    while (jp->p < jp->end) {
        char c = *jp->p;
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            jp->p++;
        } else {
            break;
        }
    }
}

static tr_jv_t *jv_alloc(tr_jv_type_t type) {
    tr_jv_t *v = (tr_jv_t *)calloc(1, sizeof(tr_jv_t));
    if (v) v->type = type;
    return v;
}

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool parse_hex4(json_parser_t *jp, uint32_t *out) {
    if (jp->end - jp->p < 4) return false;
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) {
        int h = hex_val(jp->p[i]);
        if (h < 0) return false;
        v = (v << 4) | (uint32_t)h;
    }
    jp->p += 4;
    *out = v;
    return true;
}

static bool append_utf8(char **buf, size_t *len, size_t *cap, uint32_t cp) {
    if (*len + 5 > *cap) {
        size_t ncap = (*cap == 0) ? 64 : (*cap * 2);
        while (ncap < *len + 5) ncap *= 2;
        char *nb = (char *)realloc(*buf, ncap);
        if (!nb) return false;
        *buf = nb;
        *cap = ncap;
    }
    char *b = *buf;
    if (cp <= 0x7F) {
        b[(*len)++] = (char)cp;
    } else if (cp <= 0x7FF) {
        b[(*len)++] = (char)(0xC0 | (cp >> 6));
        b[(*len)++] = (char)(0x80 | (cp & 0x3F));
    } else if (cp <= 0xFFFF) {
        b[(*len)++] = (char)(0xE0 | (cp >> 12));
        b[(*len)++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        b[(*len)++] = (char)(0x80 | (cp & 0x3F));
    } else if (cp <= 0x10FFFF) {
        b[(*len)++] = (char)(0xF0 | (cp >> 18));
        b[(*len)++] = (char)(0x80 | ((cp >> 12) & 0x3F));
        b[(*len)++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        b[(*len)++] = (char)(0x80 | (cp & 0x3F));
    } else {
        return false;
    }
    b[*len] = '\0';
    return true;
}

static bool parse_raw_string(json_parser_t *jp, char **out_s, size_t *out_len) {
    if (jp->p >= jp->end || *jp->p != '"') return false;
    jp->p++;
    char *buf = (char *)malloc(64);
    if (!buf) return false;
    size_t len = 0, cap = 64;
    buf[0] = '\0';

    while (jp->p < jp->end) {
        unsigned char c = (unsigned char)*jp->p++;
        if (c == '"') {
            *out_s = buf;
            if (out_len) *out_len = len;
            return true;
        }
        if (c < 0x20) {
            free(buf);
            return false;
        }
        if (c == '\\') {
            if (jp->p >= jp->end) {
                free(buf);
                return false;
            }
            char esc = *jp->p++;
            uint32_t cp = 0;
            switch (esc) {
            case '"':  cp = '"'; break;
            case '\\': cp = '\\'; break;
            case '/':  cp = '/'; break;
            case 'b':  cp = '\b'; break;
            case 'f':  cp = '\f'; break;
            case 'n':  cp = '\n'; break;
            case 'r':  cp = '\r'; break;
            case 't':  cp = '\t'; break;
            case 'u': {
                uint32_t hi = 0;
                if (!parse_hex4(jp, &hi)) {
                    free(buf);
                    return false;
                }
                if (hi >= 0xD800 && hi <= 0xDBFF) {
                    if (jp->end - jp->p >= 6 && jp->p[0] == '\\' && jp->p[1] == 'u') {
                        jp->p += 2;
                        uint32_t lo = 0;
                        if (!parse_hex4(jp, &lo) || lo < 0xDC00 || lo > 0xDFFF) {
                            free(buf);
                            return false;
                        }
                        cp = 0x10000 + (((hi - 0xD800) << 10) | (lo - 0xDC00));
                    } else {
                        cp = 0xFFFD;
                    }
                } else {
                    cp = hi;
                }
                break;
            }
            default:
                free(buf);
                return false;
            }
            if (!append_utf8(&buf, &len, &cap, cp)) {
                free(buf);
                return false;
            }
        } else {
            if (len + 2 > cap) {
                size_t ncap = cap * 2;
                char *nb = (char *)realloc(buf, ncap);
                if (!nb) {
                    free(buf);
                    return false;
                }
                buf = nb;
                cap = ncap;
            }
            buf[len++] = (char)c;
            buf[len] = '\0';
        }
    }
    free(buf);
    return false;
}

static tr_jv_t *parse_value(json_parser_t *jp);

static tr_jv_t *parse_array(json_parser_t *jp) {
    jp->p++; /* skip '[' */
    tr_jv_t *v = jv_alloc(TR_JV_ARRAY);
    if (!v) return NULL;
    skip_ws(jp);
    if (jp->p < jp->end && *jp->p == ']') {
        jp->p++;
        return v;
    }
    while (jp->p < jp->end) {
        tr_jv_t *item = parse_value(jp);
        if (!item) {
            tr_json_free(v);
            return NULL;
        }
        if (v->u.arr.count == v->u.arr.cap) {
            size_t ncap = v->u.arr.cap ? v->u.arr.cap * 2 : 8;
            tr_jv_t **ni = (tr_jv_t **)realloc(v->u.arr.items, ncap * sizeof(tr_jv_t *));
            if (!ni) {
                tr_json_free(item);
                tr_json_free(v);
                return NULL;
            }
            v->u.arr.items = ni;
            v->u.arr.cap = ncap;
        }
        v->u.arr.items[v->u.arr.count++] = item;
        skip_ws(jp);
        if (jp->p < jp->end && *jp->p == ',') {
            jp->p++;
            continue;
        }
        if (jp->p < jp->end && *jp->p == ']') {
            jp->p++;
            return v;
        }
        break;
    }
    tr_json_free(v);
    return NULL;
}

static tr_jv_t *parse_object(json_parser_t *jp) {
    jp->p++; /* skip '{' */
    tr_jv_t *v = jv_alloc(TR_JV_OBJECT);
    if (!v) return NULL;
    skip_ws(jp);
    if (jp->p < jp->end && *jp->p == '}') {
        jp->p++;
        return v;
    }
    while (jp->p < jp->end) {
        skip_ws(jp);
        char *key = NULL;
        if (!parse_raw_string(jp, &key, NULL)) {
            tr_json_free(v);
            return NULL;
        }
        skip_ws(jp);
        if (jp->p >= jp->end || *jp->p != ':') {
            free(key);
            tr_json_free(v);
            return NULL;
        }
        jp->p++;
        tr_jv_t *val = parse_value(jp);
        if (!val) {
            free(key);
            tr_json_free(v);
            return NULL;
        }
        if (v->u.obj.count == v->u.obj.cap) {
            size_t ncap = v->u.obj.cap ? v->u.obj.cap * 2 : 8;
            tr_jv_pair_t *np = (tr_jv_pair_t *)realloc(v->u.obj.pairs, ncap * sizeof(tr_jv_pair_t));
            if (!np) {
                free(key);
                tr_json_free(val);
                tr_json_free(v);
                return NULL;
            }
            v->u.obj.pairs = np;
            v->u.obj.cap = ncap;
        }
        v->u.obj.pairs[v->u.obj.count].key = key;
        v->u.obj.pairs[v->u.obj.count].val = val;
        v->u.obj.count++;

        skip_ws(jp);
        if (jp->p < jp->end && *jp->p == ',') {
            jp->p++;
            continue;
        }
        if (jp->p < jp->end && *jp->p == '}') {
            jp->p++;
            return v;
        }
        break;
    }
    tr_json_free(v);
    return NULL;
}

static tr_jv_t *parse_number(json_parser_t *jp) {
    const char *start = jp->p;
    bool is_float = false;
    if (jp->p < jp->end && *jp->p == '-') jp->p++;
    if (jp->p >= jp->end || !isdigit((unsigned char)*jp->p)) return NULL;
    if (*jp->p == '0') {
        jp->p++;
    } else {
        while (jp->p < jp->end && isdigit((unsigned char)*jp->p)) jp->p++;
    }
    if (jp->p < jp->end && *jp->p == '.') {
        is_float = true;
        jp->p++;
        if (jp->p >= jp->end || !isdigit((unsigned char)*jp->p)) return NULL;
        while (jp->p < jp->end && isdigit((unsigned char)*jp->p)) jp->p++;
    }
    if (jp->p < jp->end && (*jp->p == 'e' || *jp->p == 'E')) {
        is_float = true;
        jp->p++;
        if (jp->p < jp->end && (*jp->p == '+' || *jp->p == '-')) jp->p++;
        if (jp->p >= jp->end || !isdigit((unsigned char)*jp->p)) return NULL;
        while (jp->p < jp->end && isdigit((unsigned char)*jp->p)) jp->p++;
    }
    size_t nlen = (size_t)(jp->p - start);
    if (nlen == 0 || nlen >= 128) return NULL;
    char tmp[128];
    memcpy(tmp, start, nlen);
    tmp[nlen] = '\0';

    tr_jv_t *v = jv_alloc(TR_JV_NUMBER);
    if (!v) return NULL;
    errno = 0;
    char *ep = NULL;
    v->u.num.d = strtod(tmp, &ep);
    if (ep != tmp + nlen || !isfinite(v->u.num.d)) {
        free(v);
        return NULL;
    }
    if (!is_float) {
        errno = 0;
        long long iv = strtoll(tmp, &ep, 10);
        if (errno == 0 && ep == tmp + nlen) {
            v->u.num.i = (int64_t)iv;
            v->u.num.is_int = true;
        }
    }
    return v;
}

static tr_jv_t *parse_value(json_parser_t *jp) {
    if (jp->depth > 64) return NULL;
    skip_ws(jp);
    if (jp->p >= jp->end) return NULL;

    char c = *jp->p;
    if (c == '{') {
        jp->depth++;
        tr_jv_t *v = parse_object(jp);
        jp->depth--;
        return v;
    }
    if (c == '[') {
        jp->depth++;
        tr_jv_t *v = parse_array(jp);
        jp->depth--;
        return v;
    }
    if (c == '"') {
        char *s = NULL;
        size_t len = 0;
        if (!parse_raw_string(jp, &s, &len)) return NULL;
        tr_jv_t *v = jv_alloc(TR_JV_STRING);
        if (!v) {
            free(s);
            return NULL;
        }
        v->u.str.s = s;
        v->u.str.len = len;
        return v;
    }
    if (c == 't' && jp->end - jp->p >= 4 && memcmp(jp->p, "true", 4) == 0) {
        jp->p += 4;
        tr_jv_t *v = jv_alloc(TR_JV_BOOL);
        if (v) v->u.b = true;
        return v;
    }
    if (c == 'f' && jp->end - jp->p >= 5 && memcmp(jp->p, "false", 5) == 0) {
        jp->p += 5;
        tr_jv_t *v = jv_alloc(TR_JV_BOOL);
        if (v) v->u.b = false;
        return v;
    }
    if (c == 'n' && jp->end - jp->p >= 4 && memcmp(jp->p, "null", 4) == 0) {
        jp->p += 4;
        return jv_alloc(TR_JV_NULL);
    }
    if (c == '-' || isdigit((unsigned char)c)) {
        return parse_number(jp);
    }
    return NULL;
}

tr_jv_t *tr_json_parse(const char *text, size_t len) {
    if (!text) return NULL;
    json_parser_t jp = { .p = text, .end = text + len, .depth = 0 };
    tr_jv_t *root = parse_value(&jp);
    if (!root) return NULL;
    skip_ws(&jp);
    if (jp.p != jp.end) {
        tr_json_free(root);
        return NULL;
    }
    return root;
}

void tr_json_free(tr_jv_t *v) {
    if (!v) return;
    switch (v->type) {
    case TR_JV_STRING:
        free(v->u.str.s);
        break;
    case TR_JV_ARRAY:
        for (size_t i = 0; i < v->u.arr.count; ++i) {
            tr_json_free(v->u.arr.items[i]);
        }
        free(v->u.arr.items);
        break;
    case TR_JV_OBJECT:
        for (size_t i = 0; i < v->u.obj.count; ++i) {
            free(v->u.obj.pairs[i].key);
            tr_json_free(v->u.obj.pairs[i].val);
        }
        free(v->u.obj.pairs);
        break;
    default:
        break;
    }
    free(v);
}

const tr_jv_t *tr_jv_get(const tr_jv_t *obj, const char *key) {
    if (!obj || obj->type != TR_JV_OBJECT || !key) return NULL;
    for (size_t i = 0; i < obj->u.obj.count; ++i) {
        if (strcmp(obj->u.obj.pairs[i].key, key) == 0) {
            return obj->u.obj.pairs[i].val;
        }
    }
    return NULL;
}

const tr_jv_t *tr_jv_at(const tr_jv_t *arr, size_t index) {
    if (!arr || arr->type != TR_JV_ARRAY || index >= arr->u.arr.count) return NULL;
    return arr->u.arr.items[index];
}

size_t tr_jv_len(const tr_jv_t *v) {
    if (!v) return 0;
    if (v->type == TR_JV_ARRAY) return v->u.arr.count;
    if (v->type == TR_JV_OBJECT) return v->u.obj.count;
    if (v->type == TR_JV_STRING) return v->u.str.len;
    return 0;
}

const char *tr_jv_str(const tr_jv_t *v, const char *fallback) {
    if (!v || v->type != TR_JV_STRING || !v->u.str.s) return fallback;
    return v->u.str.s;
}

bool tr_jv_bool(const tr_jv_t *v, bool fallback) {
    if (!v || v->type != TR_JV_BOOL) return fallback;
    return v->u.b;
}

int64_t tr_jv_i64(const tr_jv_t *v, int64_t fallback) {
    if (!v || v->type != TR_JV_NUMBER) return fallback;
    if (v->u.num.is_int) return v->u.num.i;
    return (int64_t)v->u.num.d;
}

double tr_jv_num(const tr_jv_t *v, double fallback) {
    if (!v || v->type != TR_JV_NUMBER) return fallback;
    return v->u.num.d;
}

bool tr_jv_is_obj(const tr_jv_t *v)  { return v && v->type == TR_JV_OBJECT; }
bool tr_jv_is_arr(const tr_jv_t *v)  { return v && v->type == TR_JV_ARRAY; }
bool tr_jv_is_str(const tr_jv_t *v)  { return v && v->type == TR_JV_STRING; }
bool tr_jv_is_num(const tr_jv_t *v)  { return v && v->type == TR_JV_NUMBER; }
bool tr_jv_is_int(const tr_jv_t *v)  { return v && v->type == TR_JV_NUMBER && v->u.num.is_int; }
bool tr_jv_is_bool(const tr_jv_t *v) { return v && v->type == TR_JV_BOOL; }
