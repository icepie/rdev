#pragma once

#include "tr_xkb_abi.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define TR_XKB_MAX_KEYMAP_BYTES (4u * 1024u * 1024u)

typedef struct {
    void *dl_handle;
    bool loaded;
    bool has_reverse_lookup;
    PFN_xkb_context_new context_new;
    PFN_xkb_context_unref context_unref;
    PFN_xkb_context_set_log_level context_set_log_level;
    PFN_xkb_keymap_new_from_buffer keymap_new_from_buffer;
    PFN_xkb_keymap_unref keymap_unref;
    PFN_xkb_keymap_num_layouts keymap_num_layouts;
    PFN_xkb_keymap_mod_get_index keymap_mod_get_index;
    PFN_xkb_keymap_min_keycode keymap_min_keycode;
    PFN_xkb_keymap_max_keycode keymap_max_keycode;
    PFN_xkb_keymap_num_levels_for_key keymap_num_levels_for_key;
    PFN_xkb_keymap_key_get_syms_by_level keymap_key_get_syms_by_level;
    PFN_xkb_keymap_key_get_mods_for_level keymap_key_get_mods_for_level;
    PFN_xkb_keysym_to_utf32 keysym_to_utf32;
    PFN_xkb_state_new state_new;
    PFN_xkb_state_unref state_unref;
    PFN_xkb_state_update_key state_update_key;
    PFN_xkb_state_update_mask state_update_mask;
    PFN_xkb_state_serialize_mods state_serialize_mods;
    PFN_xkb_state_serialize_layout state_serialize_layout;
    PFN_xkb_state_key_get_utf32 state_key_get_utf32;
} tr_xkb_api_t;

typedef struct {
    tr_xkb_api_t api;
    struct xkb_context *ctx;
    struct xkb_keymap *keymap;
    struct xkb_state *state;

    char *keymap_str;      /* NUL-terminated active keymap text */
    size_t keymap_len;     /* length excluding trailing NUL */
    char *uploaded_str;    /* exact keymap last uploaded to vkbd (for echo dedup) */
    size_t uploaded_len;

    uint32_t num_layouts;
    uint32_t active_group;

    uint32_t shift_mask;
    uint32_t lock_mask;
    uint32_t ctrl_mask;
    uint32_t mod1_mask;
    uint32_t mod2_mask;
    uint32_t mod4_mask;

    uint64_t lock_keys[4]; /* held evdev keys that toggled XKB locked mods on press */
} tr_xkb_t;

void tr_xkb_init(tr_xkb_t *xkb);
void tr_xkb_destroy(tr_xkb_t *xkb);

/*
 * Validate and load a text XKB keymap.
 * Returns:
 *   1 if keymap was updated,
 *   0 if identical to current or last uploaded keymap (no-op / echo),
 *  -1 on invalid size, embedded NUL, OOM, or compile error (prior keymap retained).
 */
int tr_xkb_load_keymap(tr_xkb_t *xkb, const char *data, size_t len,
                       const uint64_t pressed_keys[4]);

/* Record that the currently active keymap has been uploaded to vkbd. */
void tr_xkb_mark_uploaded(tr_xkb_t *xkb);

/* Update active layout group. Returns true if effective group changed. */
bool tr_xkb_set_group(tr_xkb_t *xkb, uint32_t group, const uint64_t pressed_keys[4]);

/* Step XKB state for a physical evdev key transition (caller guards against key repeat). */
void tr_xkb_update_key(tr_xkb_t *xkb, uint32_t evdev_keycode, bool down);

/* Serialize current XKB modifier/group state, safely merging hint_mods if requested. */
void tr_xkb_serialize(const tr_xkb_t *xkb, const uint64_t pressed_keys[4],
                      uint8_t hint_mods, bool apply_hints,
                      uint32_t *depressed_out, uint32_t *latched_out,
                      uint32_t *locked_out, uint32_t *group_out);

/* Clear depressed/latched/locked modifiers while preserving active_group. */
void tr_xkb_reset_state(tr_xkb_t *xkb);

typedef struct {
    uint32_t evdev_keycode;
    uint32_t mods_mask;
    uint32_t group;
} tr_xkb_char_key_t;

/* Decode next UTF-8 codepoint; returns false at NUL or invalid sequence (advancing *p). */
bool tr_xkb_utf8_next(const char **p, uint32_t *out_cp);

/* Reverse-map a Unicode codepoint to an evdev keycode, modifier mask, and layout group. */
bool tr_xkb_lookup_char(const tr_xkb_t *xkb, uint32_t codepoint, tr_xkb_char_key_t *out);
