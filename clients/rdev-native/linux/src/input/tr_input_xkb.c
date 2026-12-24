#include "tr_input_xkb.h"
#include "tr_input.h"

#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>

enum {
    TR_XKB_KEY_LEFTCTRL   = 29,
    TR_XKB_KEY_LEFTSHIFT  = 42,
    TR_XKB_KEY_RIGHTSHIFT = 54,
    TR_XKB_KEY_LEFTALT    = 56,
    TR_XKB_KEY_RIGHTCTRL  = 97,
    TR_XKB_KEY_RIGHTALT   = 100,
    TR_XKB_KEY_LEFTMETA   = 125,
    TR_XKB_KEY_RIGHTMETA  = 126,
};

static bool bitset_get(const uint64_t bits[4], uint32_t keycode) {
    if (!bits || keycode >= 256u) {
        return false;
    }
    return (bits[keycode >> 6] & (1ULL << (keycode & 63u))) != 0;
}

static void bitset_set(uint64_t bits[4], uint32_t keycode, bool down) {
    if (!bits || keycode >= 256u) {
        return;
    }
    const uint64_t mask = 1ULL << (keycode & 63u);
    if (down) {
        bits[keycode >> 6] |= mask;
    } else {
        bits[keycode >> 6] &= ~mask;
    }
}

static bool load_xkb_api(tr_xkb_api_t *api) {
    memset(api, 0, sizeof(*api));
    void *h = dlopen("libxkbcommon.so.0", RTLD_LAZY | RTLD_LOCAL);
    if (!h) {
        return false;
    }

    api->context_new            = (PFN_xkb_context_new)dlsym(h, "xkb_context_new");
    api->context_unref          = (PFN_xkb_context_unref)dlsym(h, "xkb_context_unref");
    api->context_set_log_level  = (PFN_xkb_context_set_log_level)dlsym(h, "xkb_context_set_log_level");
    api->keymap_new_from_buffer = (PFN_xkb_keymap_new_from_buffer)dlsym(h, "xkb_keymap_new_from_buffer");
    api->keymap_unref           = (PFN_xkb_keymap_unref)dlsym(h, "xkb_keymap_unref");
    api->keymap_num_layouts     = (PFN_xkb_keymap_num_layouts)dlsym(h, "xkb_keymap_num_layouts");
    api->keymap_mod_get_index   = (PFN_xkb_keymap_mod_get_index)dlsym(h, "xkb_keymap_mod_get_index");
    api->keymap_min_keycode     = (PFN_xkb_keymap_min_keycode)dlsym(h, "xkb_keymap_min_keycode");
    api->keymap_max_keycode     = (PFN_xkb_keymap_max_keycode)dlsym(h, "xkb_keymap_max_keycode");
    api->keymap_num_levels_for_key =
        (PFN_xkb_keymap_num_levels_for_key)dlsym(h, "xkb_keymap_num_levels_for_key");
    api->keymap_key_get_syms_by_level =
        (PFN_xkb_keymap_key_get_syms_by_level)dlsym(h, "xkb_keymap_key_get_syms_by_level");
    api->keymap_key_get_mods_for_level =
        (PFN_xkb_keymap_key_get_mods_for_level)dlsym(h, "xkb_keymap_key_get_mods_for_level");
    api->keysym_to_utf32        = (PFN_xkb_keysym_to_utf32)dlsym(h, "xkb_keysym_to_utf32");
    api->state_new              = (PFN_xkb_state_new)dlsym(h, "xkb_state_new");
    api->state_unref            = (PFN_xkb_state_unref)dlsym(h, "xkb_state_unref");
    api->state_update_key       = (PFN_xkb_state_update_key)dlsym(h, "xkb_state_update_key");
    api->state_update_mask      = (PFN_xkb_state_update_mask)dlsym(h, "xkb_state_update_mask");
    api->state_serialize_mods   = (PFN_xkb_state_serialize_mods)dlsym(h, "xkb_state_serialize_mods");
    api->state_serialize_layout = (PFN_xkb_state_serialize_layout)dlsym(h, "xkb_state_serialize_layout");
    api->state_key_get_utf32    = (PFN_xkb_state_key_get_utf32)dlsym(h, "xkb_state_key_get_utf32");

    if (!api->context_new || !api->context_unref || !api->context_set_log_level ||
        !api->keymap_new_from_buffer || !api->keymap_unref ||
        !api->keymap_num_layouts || !api->keymap_mod_get_index ||
        !api->state_new || !api->state_unref || !api->state_update_key ||
        !api->state_update_mask || !api->state_serialize_mods ||
        !api->state_serialize_layout) {
        dlclose(h);
        memset(api, 0, sizeof(*api));
        return false;
    }

    api->dl_handle = h;
    api->loaded = true;
    api->has_reverse_lookup =
        api->keymap_min_keycode && api->keymap_max_keycode &&
        api->keymap_num_levels_for_key && api->keymap_key_get_syms_by_level &&
        api->keymap_key_get_mods_for_level && api->keysym_to_utf32;
    return true;
}

static uint32_t mod_mask_by_name(const tr_xkb_api_t *api, struct xkb_keymap *km,
                                 const char *name) {
    xkb_mod_index_t idx = api->keymap_mod_get_index(km, name);
    if (idx == TR_XKB_MOD_INVALID || idx >= 32u) {
        return 0u;
    }
    return 1u << idx;
}

static struct xkb_state *build_state_with_replay(const tr_xkb_t *xkb,
                                                 struct xkb_keymap *km,
                                                 uint32_t locked_mods,
                                                 uint32_t group,
                                                 const uint64_t pressed_keys[4]) {
    struct xkb_state *st = xkb->api.state_new(km);
    if (!st) {
        return NULL;
    }

    if (locked_mods != 0u || group != 0u) {
        (void)xkb->api.state_update_mask(st, 0u, 0u, locked_mods, 0u, 0u, group);
    }

    if (pressed_keys) {
        for (uint32_t kc = 0; kc < 256u; ++kc) {
            if (bitset_get(pressed_keys, kc) && !bitset_get(xkb->lock_keys, kc)) {
                (void)xkb->api.state_update_key(st, kc + 8u, TR_XKB_KEY_DOWN);
            }
        }
    }
    return st;
}

void tr_xkb_init(tr_xkb_t *xkb) {
    if (!xkb) {
        return;
    }
    memset(xkb, 0, sizeof(*xkb));
    xkb->num_layouts = 1u;

    if (load_xkb_api(&xkb->api)) {
        xkb->ctx = xkb->api.context_new(TR_XKB_CONTEXT_NO_FLAGS);
        if (xkb->ctx) {
            xkb->api.context_set_log_level(xkb->ctx, TR_XKB_LOG_LEVEL_CRITICAL);
        }
    }
}

void tr_xkb_destroy(tr_xkb_t *xkb) {
    if (!xkb) {
        return;
    }
    if (xkb->state && xkb->api.state_unref) {
        xkb->api.state_unref(xkb->state);
    }
    if (xkb->keymap && xkb->api.keymap_unref) {
        xkb->api.keymap_unref(xkb->keymap);
    }
    if (xkb->ctx && xkb->api.context_unref) {
        xkb->api.context_unref(xkb->ctx);
    }
    if (xkb->api.dl_handle) {
        dlclose(xkb->api.dl_handle);
    }
    free(xkb->keymap_str);
    free(xkb->uploaded_str);
    memset(xkb, 0, sizeof(*xkb));
}

int tr_xkb_load_keymap(tr_xkb_t *xkb, const char *data, size_t len,
                       const uint64_t pressed_keys[4]) {
    if (!xkb || !data || len == 0 || len > TR_XKB_MAX_KEYMAP_BYTES) {
        return -1;
    }

    const size_t clean_len = strnlen(data, len);
    if (clean_len == 0) {
        return -1;
    }
    for (size_t i = clean_len; i < len; ++i) {
        if (data[i] != '\0') {
            return -1; /* reject embedded NUL */
        }
    }

    if (xkb->uploaded_str && xkb->uploaded_len == clean_len &&
        memcmp(xkb->uploaded_str, data, clean_len) == 0) {
        return 0;
    }
    if (xkb->keymap_str && xkb->keymap_len == clean_len &&
        memcmp(xkb->keymap_str, data, clean_len) == 0) {
        return 0;
    }

    if (!xkb->ctx || !xkb->api.loaded) {
        return -1;
    }

    char *copy = (char *)malloc(clean_len + 1u);
    if (!copy) {
        return -1;
    }
    memcpy(copy, data, clean_len);
    copy[clean_len] = '\0';

    struct xkb_keymap *new_km = xkb->api.keymap_new_from_buffer(
        xkb->ctx, copy, clean_len, TR_XKB_KEYMAP_FORMAT_TEXT_V1,
        TR_XKB_KEYMAP_COMPILE_NO_FLAGS);
    if (!new_km) {
        free(copy);
        return -1;
    }

    uint32_t layouts = xkb->api.keymap_num_layouts(new_km);
    if (layouts == 0u) {
        layouts = 1u;
    }
    const uint32_t new_group = xkb->active_group < layouts ? xkb->active_group : 0u;
    const uint32_t prev_locked = xkb->state
        ? xkb->api.state_serialize_mods(xkb->state, TR_XKB_STATE_MODS_LOCKED)
        : 0u;

    struct xkb_state *new_st = build_state_with_replay(
        xkb, new_km, prev_locked, new_group, pressed_keys);
    if (!new_st) {
        xkb->api.keymap_unref(new_km);
        free(copy);
        return -1;
    }

    if (xkb->state) {
        xkb->api.state_unref(xkb->state);
    }
    if (xkb->keymap) {
        xkb->api.keymap_unref(xkb->keymap);
    }
    xkb->keymap = new_km;
    xkb->state = new_st;
    xkb->num_layouts = layouts;
    xkb->active_group = new_group;
    xkb->shift_mask = mod_mask_by_name(&xkb->api, new_km, "Shift");
    xkb->lock_mask  = mod_mask_by_name(&xkb->api, new_km, "Lock");
    xkb->ctrl_mask  = mod_mask_by_name(&xkb->api, new_km, "Control");
    xkb->mod1_mask  = mod_mask_by_name(&xkb->api, new_km, "Mod1");
    xkb->mod2_mask  = mod_mask_by_name(&xkb->api, new_km, "Mod2");
    xkb->mod4_mask  = mod_mask_by_name(&xkb->api, new_km, "Mod4");

    free(xkb->keymap_str);
    xkb->keymap_str = copy;
    xkb->keymap_len = clean_len;
    return 1;
}

void tr_xkb_mark_uploaded(tr_xkb_t *xkb) {
    if (!xkb || !xkb->keymap_str || xkb->keymap_len == 0) {
        return;
    }
    if (xkb->uploaded_str && xkb->uploaded_len == xkb->keymap_len &&
        memcmp(xkb->uploaded_str, xkb->keymap_str, xkb->keymap_len) == 0) {
        return;
    }
    char *copy = (char *)malloc(xkb->keymap_len + 1u);
    if (!copy) {
        return;
    }
    memcpy(copy, xkb->keymap_str, xkb->keymap_len + 1u);
    free(xkb->uploaded_str);
    xkb->uploaded_str = copy;
    xkb->uploaded_len = xkb->keymap_len;
}

bool tr_xkb_set_group(tr_xkb_t *xkb, uint32_t group, const uint64_t pressed_keys[4]) {
    if (!xkb) {
        return false;
    }
    const uint32_t max_layouts = xkb->num_layouts > 0u ? xkb->num_layouts : 1u;
    if (group >= max_layouts) {
        group = 0u;
    }
    if (group == xkb->active_group) {
        return false;
    }

    if (xkb->state && xkb->keymap && xkb->api.loaded) {
        const uint32_t prev_locked =
            xkb->api.state_serialize_mods(xkb->state, TR_XKB_STATE_MODS_LOCKED);
        struct xkb_state *new_st = build_state_with_replay(
            xkb, xkb->keymap, prev_locked, group, pressed_keys);
        if (!new_st) {
            return false;
        }
        xkb->api.state_unref(xkb->state);
        xkb->state = new_st;
    }

    xkb->active_group = group;
    return true;
}

void tr_xkb_update_key(tr_xkb_t *xkb, uint32_t evdev_keycode, bool down) {
    if (!xkb || !xkb->state || !xkb->api.loaded || evdev_keycode >= 256u) {
        return;
    }
    const int changed = xkb->api.state_update_key(
        xkb->state, evdev_keycode + 8u, down ? TR_XKB_KEY_DOWN : TR_XKB_KEY_UP);
    if (down) {
        bitset_set(xkb->lock_keys, evdev_keycode,
                   (changed & (int)(TR_XKB_STATE_MODS_LOCKED | TR_XKB_STATE_LAYOUT_LOCKED)) != 0);
    } else {
        bitset_set(xkb->lock_keys, evdev_keycode, false);
    }
    if ((changed & (int)TR_XKB_STATE_LAYOUT_LOCKED) != 0) {
        const uint32_t locked_grp =
            xkb->api.state_serialize_layout(xkb->state, TR_XKB_STATE_LAYOUT_LOCKED);
        if (locked_grp < xkb->num_layouts) {
            xkb->active_group = locked_grp;
        }
    }
}

void tr_xkb_serialize(const tr_xkb_t *xkb, const uint64_t pressed_keys[4],
                      uint8_t hint_mods, bool apply_hints,
                      uint32_t *depressed_out, uint32_t *latched_out,
                      uint32_t *locked_out, uint32_t *group_out) {
    uint32_t dep = 0u;
    uint32_t lat = 0u;
    uint32_t lock = 0u;
    uint32_t grp = xkb ? xkb->active_group : 0u;

    if (xkb && xkb->state && xkb->api.loaded) {
        dep  = xkb->api.state_serialize_mods(xkb->state, TR_XKB_STATE_MODS_DEPRESSED);
        lat  = xkb->api.state_serialize_mods(xkb->state, TR_XKB_STATE_MODS_LATCHED);
        lock = xkb->api.state_serialize_mods(xkb->state, TR_XKB_STATE_MODS_LOCKED);
        grp  = xkb->api.state_serialize_layout(xkb->state, TR_XKB_STATE_LAYOUT_EFFECTIVE);

        if (apply_hints && hint_mods != 0u) {
            const bool shift_held = bitset_get(pressed_keys, TR_XKB_KEY_LEFTSHIFT) ||
                                    bitset_get(pressed_keys, TR_XKB_KEY_RIGHTSHIFT);
            const bool ctrl_held  = bitset_get(pressed_keys, TR_XKB_KEY_LEFTCTRL) ||
                                    bitset_get(pressed_keys, TR_XKB_KEY_RIGHTCTRL);
            const bool ralt_held  = bitset_get(pressed_keys, TR_XKB_KEY_RIGHTALT);
            const bool alt_held   = bitset_get(pressed_keys, TR_XKB_KEY_LEFTALT) || ralt_held;
            const bool meta_held  = bitset_get(pressed_keys, TR_XKB_KEY_LEFTMETA) ||
                                    bitset_get(pressed_keys, TR_XKB_KEY_RIGHTMETA);

            if ((hint_mods & TR_MOD_SHIFT) && !shift_held) {
                dep |= xkb->shift_mask;
            }
            if ((hint_mods & TR_MOD_CTRL) && !ctrl_held && !ralt_held) {
                dep |= xkb->ctrl_mask;
            }
            if ((hint_mods & TR_MOD_ALT) && !alt_held) {
                dep |= xkb->mod1_mask;
            }
            if ((hint_mods & TR_MOD_META) && !meta_held) {
                dep |= xkb->mod4_mask;
            }
        }
    }

    if (depressed_out) *depressed_out = dep;
    if (latched_out)   *latched_out   = lat;
    if (locked_out)    *locked_out    = lock;
    if (group_out)     *group_out     = grp;
}

void tr_xkb_reset_state(tr_xkb_t *xkb) {
    if (!xkb) {
        return;
    }
    memset(xkb->lock_keys, 0, sizeof(xkb->lock_keys));
    if (xkb->keymap && xkb->api.loaded) {
        struct xkb_state *fresh = build_state_with_replay(
            xkb, xkb->keymap, 0u, xkb->active_group, NULL);
        if (fresh) {
            if (xkb->state) {
                xkb->api.state_unref(xkb->state);
            }
            xkb->state = fresh;
        }
    }
}

bool tr_xkb_utf8_next(const char **p, uint32_t *out_cp) {
    if (!p || !*p || !**p) {
        if (out_cp) {
            *out_cp = 0u;
        }
        return false;
    }

    const unsigned char *s = (const unsigned char *)*p;
    const unsigned char c0 = s[0];
    if (c0 < 0x80u) {
        *p += 1;
        if (out_cp) *out_cp = c0;
        return true;
    }
    if (c0 >= 0xC2u && c0 <= 0xDFu) {
        if ((s[1] & 0xC0u) == 0x80u) {
            uint32_t cp = ((uint32_t)(c0 & 0x1Fu) << 6) | (uint32_t)(s[1] & 0x3Fu);
            *p += 2;
            if (out_cp) *out_cp = cp;
            return true;
        }
    } else if ((c0 & 0xF0u) == 0xE0u) {
        if ((s[1] & 0xC0u) == 0x80u && (s[2] & 0xC0u) == 0x80u) {
            uint32_t cp = ((uint32_t)(c0 & 0x0Fu) << 12) |
                          ((uint32_t)(s[1] & 0x3Fu) << 6) |
                          (uint32_t)(s[2] & 0x3Fu);
            if (cp >= 0x800u && !(cp >= 0xD800u && cp <= 0xDFFFu)) {
                *p += 3;
                if (out_cp) *out_cp = cp;
                return true;
            }
        }
    } else if (c0 >= 0xF0u && c0 <= 0xF4u) {
        if ((s[1] & 0xC0u) == 0x80u && (s[2] & 0xC0u) == 0x80u &&
            (s[3] & 0xC0u) == 0x80u) {
            uint32_t cp = ((uint32_t)(c0 & 0x07u) << 18) |
                          ((uint32_t)(s[1] & 0x3Fu) << 12) |
                          ((uint32_t)(s[2] & 0x3Fu) << 6) |
                          (uint32_t)(s[3] & 0x3Fu);
            if (cp >= 0x10000u && cp <= 0x10FFFFu) {
                *p += 4;
                if (out_cp) *out_cp = cp;
                return true;
            }
        }
    }

    *p += 1;
    if (out_cp) {
        *out_cp = 0u;
    }
    return false;
}

static bool is_keypad_evdev(uint32_t ev) {
    return ev == 55u || (ev >= 71u && ev <= 83u) ||
           ev == 96u || ev == 98u || ev == 117u || ev == 121u;
}

static uint32_t popcount32(uint32_t v) {
    uint32_t c = 0u;
    while (v != 0u) {
        v &= (v - 1u);
        c++;
    }
    return c;
}

static bool lookup_in_group(const tr_xkb_t *xkb, uint32_t group, uint32_t codepoint,
                            tr_xkb_char_key_t *out) {
    xkb_keycode_t min_kc = xkb->api.keymap_min_keycode(xkb->keymap);
    xkb_keycode_t max_kc = xkb->api.keymap_max_keycode(xkb->keymap);
    if (min_kc < 8u) min_kc = 8u;
    if (max_kc > 255u + 8u) max_kc = 255u + 8u;
    if (min_kc > max_kc) {
        return false;
    }

    const uint32_t disallowed =
        xkb->ctrl_mask | xkb->mod1_mask | xkb->mod4_mask |
        xkb->lock_mask | xkb->mod2_mask;

    bool found = false;
    uint32_t best_score = UINT32_MAX;
    tr_xkb_char_key_t best = {0};

    for (xkb_keycode_t kc = min_kc; kc <= max_kc; ++kc) {
        const uint32_t ev = kc - 8u;
        xkb_level_index_t levels = xkb->api.keymap_num_levels_for_key(xkb->keymap, kc, group);
        if (levels > 8u) levels = 8u;

        for (xkb_level_index_t lvl = 0u; lvl < levels; ++lvl) {
            const xkb_keysym_t *syms = NULL;
            const int nsyms = xkb->api.keymap_key_get_syms_by_level(
                xkb->keymap, kc, group, lvl, &syms);
            if (nsyms != 1 || !syms) {
                continue;
            }
            if (xkb->api.keysym_to_utf32(syms[0]) != codepoint) {
                continue;
            }

            xkb_mod_mask_t masks[8];
            const size_t nmasks = xkb->api.keymap_key_get_mods_for_level(
                xkb->keymap, kc, group, lvl, masks, 8u);

            bool have_mask = false;
            uint32_t chosen_mask = 0u;
            uint32_t chosen_bits = UINT32_MAX;
            for (size_t i = 0; i < nmasks; ++i) {
                if ((masks[i] & disallowed) != 0u) {
                    continue;
                }
                const uint32_t bits = popcount32(masks[i]);
                if (!have_mask || bits < chosen_bits) {
                    have_mask = true;
                    chosen_mask = masks[i];
                    chosen_bits = bits;
                }
            }
            if (!have_mask) {
                continue;
            }

            const uint32_t score = (is_keypad_evdev(ev) ? 1000u : 0u) +
                                   chosen_bits * 10u + lvl;
            if (!found || score < best_score) {
                found = true;
                best_score = score;
                best.evdev_keycode = ev;
                best.mods_mask = chosen_mask;
                best.group = group;
                if (score == 0u) {
                    *out = best;
                    return true;
                }
            }
        }
    }

    if (found) {
        *out = best;
        return true;
    }
    return false;
}

static bool lookup_us_ascii_fallback(uint32_t codepoint, uint32_t shift_mask,
                                     uint32_t group, tr_xkb_char_key_t *out) {
    if (codepoint < 0x20u || codepoint > 0x7Eu) {
        return false;
    }
    static const struct {
        uint8_t evdev;
        uint8_t shift;
    } k_us_ascii[95] = {
        {57, 0}, /* ' ' */ { 2, 1}, /* '!' */ {40, 1}, /* '"' */ { 4, 1}, /* '#' */
        { 5, 1}, /* '$' */ { 6, 1}, /* '%' */ { 8, 1}, /* '&' */ {40, 0}, /* '\'' */
        {10, 1}, /* '(' */ {11, 1}, /* ')' */ { 9, 1}, /* '*' */ {13, 1}, /* '+' */
        {51, 0}, /* ',' */ {12, 0}, /* '-' */ {52, 0}, /* '.' */ {53, 0}, /* '/' */
        {11, 0}, /* '0' */ { 2, 0}, /* '1' */ { 3, 0}, /* '2' */ { 4, 0}, /* '3' */
        { 5, 0}, /* '4' */ { 6, 0}, /* '5' */ { 7, 0}, /* '6' */ { 8, 0}, /* '7' */
        { 9, 0}, /* '8' */ {10, 0}, /* '9' */ {39, 1}, /* ':' */ {39, 0}, /* ';' */
        {51, 1}, /* '<' */ {13, 0}, /* '=' */ {52, 1}, /* '>' */ {53, 1}, /* '?' */
        { 3, 1}, /* '@' */ {30, 1}, /* 'A' */ {48, 1}, /* 'B' */ {46, 1}, /* 'C' */
        {32, 1}, /* 'D' */ {18, 1}, /* 'E' */ {33, 1}, /* 'F' */ {34, 1}, /* 'G' */
        {35, 1}, /* 'H' */ {23, 1}, /* 'I' */ {36, 1}, /* 'J' */ {37, 1}, /* 'K' */
        {38, 1}, /* 'L' */ {50, 1}, /* 'M' */ {49, 1}, /* 'N' */ {24, 1}, /* 'O' */
        {25, 1}, /* 'P' */ {16, 1}, /* 'Q' */ {19, 1}, /* 'R' */ {31, 1}, /* 'S' */
        {20, 1}, /* 'T' */ {22, 1}, /* 'U' */ {47, 1}, /* 'V' */ {17, 1}, /* 'W' */
        {45, 1}, /* 'X' */ {21, 1}, /* 'Y' */ {44, 1}, /* 'Z' */ {26, 0}, /* '[' */
        {43, 0}, /* '\\' */ {27, 0}, /* ']' */ { 7, 1}, /* '^' */ {12, 1}, /* '_' */
        {41, 0}, /* '`' */ {30, 0}, /* 'a' */ {48, 0}, /* 'b' */ {46, 0}, /* 'c' */
        {32, 0}, /* 'd' */ {18, 0}, /* 'e' */ {33, 0}, /* 'f' */ {34, 0}, /* 'g' */
        {35, 0}, /* 'h' */ {23, 0}, /* 'i' */ {36, 0}, /* 'j' */ {37, 0}, /* 'k' */
        {38, 0}, /* 'l' */ {50, 0}, /* 'm' */ {49, 0}, /* 'n' */ {24, 0}, /* 'o' */
        {25, 0}, /* 'p' */ {16, 0}, /* 'q' */ {19, 0}, /* 'r' */ {31, 0}, /* 's' */
        {20, 0}, /* 't' */ {22, 0}, /* 'u' */ {47, 0}, /* 'v' */ {17, 0}, /* 'w' */
        {45, 0}, /* 'x' */ {21, 0}, /* 'y' */ {44, 0}, /* 'z' */ {26, 1}, /* '{' */
        {43, 1}, /* '|' */ {27, 1}, /* '}' */ {41, 1}, /* '~' */
    };
    const uint32_t idx = codepoint - 0x20u;
    out->evdev_keycode = k_us_ascii[idx].evdev;
    out->mods_mask = k_us_ascii[idx].shift ? shift_mask : 0u;
    out->group = group;
    return true;
}

bool tr_xkb_lookup_char(const tr_xkb_t *xkb, uint32_t codepoint, tr_xkb_char_key_t *out) {
    if (!out) {
        return false;
    }
    const uint32_t active = xkb ? xkb->active_group : 0u;
    if (codepoint == '\n' || codepoint == '\r') {
        out->evdev_keycode = 28u;
        out->mods_mask = 0u;
        out->group = active;
        return true;
    }
    if (codepoint == '\t') {
        out->evdev_keycode = 15u;
        out->mods_mask = 0u;
        out->group = active;
        return true;
    }
    if (codepoint < 0x20u || codepoint == 0x7Fu) {
        return false;
    }

    if (xkb && xkb->keymap && xkb->api.loaded && xkb->api.has_reverse_lookup) {
        const uint32_t layouts = xkb->num_layouts > 0u ? xkb->num_layouts : 1u;
        const uint32_t start = active < layouts ? active : 0u;
        if (lookup_in_group(xkb, start, codepoint, out)) {
            return true;
        }
        for (uint32_t g = 0u; g < layouts; ++g) {
            if (g == start) {
                continue;
            }
            if (lookup_in_group(xkb, g, codepoint, out)) {
                return true;
            }
        }
        return false;
    }

    const uint32_t shift_mask = (xkb && xkb->shift_mask != 0u) ? xkb->shift_mask : 1u;
    return lookup_us_ascii_fallback(codepoint, shift_mask, active, out);
}
