#pragma once

#include <stddef.h>
#include <stdint.h>

/*
 * Minimal runtime ABI declarations for libxkbcommon.so.0.
 * Loaded lazily via dlopen() so builds and packages require zero new
 * compile-time or runtime package dependencies.
 */

struct xkb_context;
struct xkb_keymap;
struct xkb_state;

typedef uint32_t xkb_keycode_t;
typedef uint32_t xkb_keysym_t;
typedef uint32_t xkb_mod_index_t;
typedef uint32_t xkb_mod_mask_t;
typedef uint32_t xkb_layout_index_t;
typedef uint32_t xkb_level_index_t;

enum {
    TR_XKB_CONTEXT_NO_FLAGS        = 0,
    TR_XKB_KEYMAP_FORMAT_TEXT_V1   = 1,
    TR_XKB_KEYMAP_COMPILE_NO_FLAGS = 0,
    TR_XKB_KEY_UP                  = 0,
    TR_XKB_KEY_DOWN                = 1,
    TR_XKB_LOG_LEVEL_CRITICAL      = 10,
};

enum {
    TR_XKB_STATE_MODS_DEPRESSED    = 1u << 0,
    TR_XKB_STATE_MODS_LATCHED      = 1u << 1,
    TR_XKB_STATE_MODS_LOCKED       = 1u << 2,
    TR_XKB_STATE_MODS_EFFECTIVE    = 1u << 3,
    TR_XKB_STATE_LAYOUT_DEPRESSED  = 1u << 4,
    TR_XKB_STATE_LAYOUT_LATCHED    = 1u << 5,
    TR_XKB_STATE_LAYOUT_LOCKED     = 1u << 6,
    TR_XKB_STATE_LAYOUT_EFFECTIVE  = 1u << 7,
};

#define TR_XKB_MOD_INVALID 0xffffffffu

typedef struct xkb_context *(*PFN_xkb_context_new)(int flags);
typedef void (*PFN_xkb_context_unref)(struct xkb_context *context);
typedef void (*PFN_xkb_context_set_log_level)(struct xkb_context *context, int level);

typedef struct xkb_keymap *(*PFN_xkb_keymap_new_from_buffer)(
    struct xkb_context *context, const char *buffer, size_t length, int format, int flags);
typedef void (*PFN_xkb_keymap_unref)(struct xkb_keymap *keymap);
typedef xkb_layout_index_t (*PFN_xkb_keymap_num_layouts)(struct xkb_keymap *keymap);
typedef xkb_mod_index_t (*PFN_xkb_keymap_mod_get_index)(
    struct xkb_keymap *keymap, const char *name);
typedef xkb_keycode_t (*PFN_xkb_keymap_min_keycode)(struct xkb_keymap *keymap);
typedef xkb_keycode_t (*PFN_xkb_keymap_max_keycode)(struct xkb_keymap *keymap);
typedef xkb_level_index_t (*PFN_xkb_keymap_num_levels_for_key)(
    struct xkb_keymap *keymap, xkb_keycode_t key, xkb_layout_index_t layout);
typedef int (*PFN_xkb_keymap_key_get_syms_by_level)(
    struct xkb_keymap *keymap, xkb_keycode_t key, xkb_layout_index_t layout,
    xkb_level_index_t level, const xkb_keysym_t **syms_out);
typedef size_t (*PFN_xkb_keymap_key_get_mods_for_level)(
    struct xkb_keymap *keymap, xkb_keycode_t key, xkb_layout_index_t layout,
    xkb_level_index_t level, xkb_mod_mask_t *masks_out, size_t masks_size);
typedef uint32_t (*PFN_xkb_keysym_to_utf32)(xkb_keysym_t keysym);

typedef struct xkb_state *(*PFN_xkb_state_new)(struct xkb_keymap *keymap);
typedef void (*PFN_xkb_state_unref)(struct xkb_state *state);
typedef int (*PFN_xkb_state_update_key)(
    struct xkb_state *state, xkb_keycode_t key, int direction);
typedef int (*PFN_xkb_state_update_mask)(
    struct xkb_state *state,
    xkb_mod_mask_t depressed_mods,
    xkb_mod_mask_t latched_mods,
    xkb_mod_mask_t locked_mods,
    xkb_layout_index_t depressed_layout,
    xkb_layout_index_t latched_layout,
    xkb_layout_index_t locked_layout);
typedef xkb_mod_mask_t (*PFN_xkb_state_serialize_mods)(
    struct xkb_state *state, int components);
typedef xkb_layout_index_t (*PFN_xkb_state_serialize_layout)(
    struct xkb_state *state, int components);
typedef uint32_t (*PFN_xkb_state_key_get_utf32)(
    struct xkb_state *state, xkb_keycode_t key);
