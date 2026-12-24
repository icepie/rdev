#include "input/tr_input_portal.h"
#include "input/tr_input_xkb.h"

#include <math.h>
#include <string.h>

enum {
    TR_PORTAL_BTN_LEFT    = 0x110,
    TR_PORTAL_BTN_RIGHT   = 0x111,
    TR_PORTAL_BTN_MIDDLE  = 0x112,
    TR_PORTAL_BTN_SIDE    = 0x113,
    TR_PORTAL_BTN_EXTRA   = 0x114,
    TR_PORTAL_KEY_LCTRL   = 29,
};

static bool key_bit_get(const uint64_t bits[4], uint32_t keycode) {
    if (keycode >= 256u) return false;
    return (bits[keycode >> 6] & (1ULL << (keycode & 63u))) != 0u;
}

static void key_bit_set(uint64_t bits[4], uint32_t keycode, bool down) {
    if (keycode >= 256u) return;
    uint64_t mask = 1ULL << (keycode & 63u);
    if (down) {
        bits[keycode >> 6] |= mask;
    } else {
        bits[keycode >> 6] &= ~mask;
    }
}

uint32_t tr_input_portal_dom_button_to_evdev(uint32_t button_index) {
    switch (button_index) {
        case 0u: return TR_PORTAL_BTN_LEFT;
        case 1u: return TR_PORTAL_BTN_MIDDLE;
        case 2u: return TR_PORTAL_BTN_RIGHT;
        case 3u: return TR_PORTAL_BTN_SIDE;
        case 4u: return TR_PORTAL_BTN_EXTRA;
        default: return 0u;
    }
}

void tr_input_portal_norm_to_stream(double norm_x, double norm_y,
                                    uint32_t stream_w, uint32_t stream_h,
                                    double *out_x, double *out_y) {
    if (!isfinite(norm_x)) norm_x = 0.0;
    if (!isfinite(norm_y)) norm_y = 0.0;
    if (norm_x < 0.0) norm_x = 0.0;
    if (norm_x > 1.0) norm_x = 1.0;
    if (norm_y < 0.0) norm_y = 0.0;
    if (norm_y > 1.0) norm_y = 1.0;

    double w = (stream_w > 0u) ? (double)stream_w : 1920.0;
    double h = (stream_h > 0u) ? (double)stream_h : 1080.0;
    if (out_x) *out_x = norm_x * w;
    if (out_y) *out_y = norm_y * h;
}

uint32_t tr_input_portal_codepoint_to_keysym(uint32_t cp) {
    if (cp == '\n' || cp == '\r') return 0xff0du;
    if (cp == '\t') return 0xff09u;
    if (cp == 0x08u) return 0xff08u;
    if (cp == 0x1bu) return 0xff1bu;
    if (cp >= 0x20u && cp <= 0x7eu) return cp;
    if (cp >= 0xa0u && cp <= 0xffu) return cp;
    if (cp >= 0x100u && cp <= 0x10ffffu) return 0x01000000u | cp;
    return 0u;
}

void tr_input_portal_init(tr_input_portal_t *p) {
    if (!p) return;
    memset(p, 0, sizeof(*p));
}

void tr_input_portal_attach(tr_input_portal_t *p, const tr_portal_input_ops_t *ops, void *ctx) {
    if (!p) return;
    if (p->ops == ops && p->ctx == ctx) {
        return;
    }
    tr_input_portal_detach(p);
    if (ops && ctx) {
        if (ops->ref) {
            ops->ref(ctx);
        }
        p->ops = ops;
        p->ctx = ctx;
    }
}

void tr_input_portal_detach(tr_input_portal_t *p) {
    if (!p) return;
    tr_input_portal_release_all(p);
    if (p->ops && p->ctx && p->ops->unref) {
        p->ops->unref(p->ctx);
    }
    p->ops = NULL;
    p->ctx = NULL;
}

bool tr_input_portal_is_active(const tr_input_portal_t *p) {
    return p != NULL && p->ops != NULL && p->ctx != NULL;
}

void tr_input_portal_mouse_move(tr_input_portal_t *p, double norm_x, double norm_y) {
    if (!tr_input_portal_is_active(p) || !p->ops->pointer_motion_abs) {
        return;
    }
    uint32_t sw = 0u, sh = 0u;
    if (p->ops->stream_size) {
        p->ops->stream_size(p->ctx, &sw, &sh);
    }
    double x = 0.0, y = 0.0;
    tr_input_portal_norm_to_stream(norm_x, norm_y, sw, sh, &x, &y);
    (void)p->ops->pointer_motion_abs(p->ctx, x, y);
}

void tr_input_portal_mouse_button(tr_input_portal_t *p, uint32_t button_index, bool down) {
    if (!tr_input_portal_is_active(p) || !p->ops->pointer_button || button_index > 4u) {
        return;
    }
    uint32_t code = tr_input_portal_dom_button_to_evdev(button_index);
    if (code == 0u) {
        return;
    }
    uint32_t bit = 1u << button_index;
    if (down) {
        p->held_buttons |= bit;
    } else {
        p->held_buttons &= ~bit;
    }
    (void)p->ops->pointer_button(p->ctx, (int32_t)code, down ? 1u : 0u);
}

void tr_input_portal_mouse_wheel(tr_input_portal_t *p, double dx, double dy) {
    if (!tr_input_portal_is_active(p) || !p->ops->pointer_axis) {
        return;
    }
    if (!isfinite(dx)) dx = 0.0;
    if (!isfinite(dy)) dy = 0.0;
    if (dx == 0.0 && dy == 0.0) {
        return;
    }
    if (dx < -10000.0) dx = -10000.0;
    if (dx >  10000.0) dx =  10000.0;
    if (dy < -10000.0) dy = -10000.0;
    if (dy >  10000.0) dy =  10000.0;
    (void)p->ops->pointer_axis(p->ctx, dx, dy);
}

static void set_magnify_ctrl(tr_input_portal_t *p, bool active) {
    if (!tr_input_portal_is_active(p) || !p->ops->keyboard_keycode) {
        return;
    }
    if (active) {
        if (p->magnify_synth_ctrl || key_bit_get(p->pressed_keys, TR_PORTAL_KEY_LCTRL)) {
            return;
        }
        p->magnify_synth_ctrl = true;
        (void)p->ops->keyboard_keycode(p->ctx, TR_PORTAL_KEY_LCTRL, 1u);
    } else {
        if (!p->magnify_synth_ctrl) {
            return;
        }
        p->magnify_synth_ctrl = false;
        if (!key_bit_get(p->pressed_keys, TR_PORTAL_KEY_LCTRL)) {
            (void)p->ops->keyboard_keycode(p->ctx, TR_PORTAL_KEY_LCTRL, 0u);
        }
    }
}

void tr_input_portal_magnify(tr_input_portal_t *p, tr_magnify_phase_t phase,
                             bool has_pos, double norm_x, double norm_y, double amount) {
    if (!tr_input_portal_is_active(p)) {
        return;
    }
    if (phase == TR_MAGNIFY_END) {
        set_magnify_ctrl(p, false);
        p->magnify_active = false;
        return;
    }
    if (phase == TR_MAGNIFY_BEGIN || phase == TR_MAGNIFY_CHANGE) {
        if (has_pos && isfinite(norm_x) && isfinite(norm_y)) {
            tr_input_portal_mouse_move(p, norm_x, norm_y);
        }
        p->magnify_active = true;
        set_magnify_ctrl(p, true);
        if (isfinite(amount) && amount != 0.0 && p->ops->pointer_axis) {
            if (amount < -4.0) amount = -4.0;
            if (amount >  4.0) amount =  4.0;
            (void)p->ops->pointer_axis(p->ctx, 0.0, -amount * 100.0);
        }
    }
}

void tr_input_portal_key(tr_input_portal_t *p, uint32_t evdev_keycode, bool down) {
    if (!tr_input_portal_is_active(p) || !p->ops->keyboard_keycode || evdev_keycode == 0u) {
        return;
    }
    if (down && evdev_keycode == TR_PORTAL_KEY_LCTRL && p->magnify_synth_ctrl) {
        p->magnify_synth_ctrl = false;
    }
    key_bit_set(p->pressed_keys, evdev_keycode, down);
    (void)p->ops->keyboard_keycode(p->ctx, (int32_t)evdev_keycode, down ? 1u : 0u);
}

void tr_input_portal_text(tr_input_portal_t *p, const char *utf8_text) {
    if (!tr_input_portal_is_active(p) || !p->ops->keyboard_keysym ||
        !utf8_text || !utf8_text[0]) {
        return;
    }
    const char *cur = utf8_text;
    uint32_t emitted = 0u;
    while (*cur && emitted < 4096u) {
        uint32_t cp = 0u;
        if (!tr_xkb_utf8_next(&cur, &cp)) {
            continue;
        }
        if (cp == '\r' && *cur == '\n') {
            cur++;
        }
        uint32_t sym = tr_input_portal_codepoint_to_keysym(cp);
        if (sym == 0u) {
            continue;
        }
        (void)p->ops->keyboard_keysym(p->ctx, (int32_t)sym, 1u);
        (void)p->ops->keyboard_keysym(p->ctx, (int32_t)sym, 0u);
        emitted++;
    }
}

void tr_input_portal_release_all(tr_input_portal_t *p) {
    if (!p) {
        return;
    }
    if (tr_input_portal_is_active(p)) {
        if (p->ops->pointer_button && p->held_buttons != 0u) {
            for (uint32_t idx = 0u; idx <= 4u; ++idx) {
                if (p->held_buttons & (1u << idx)) {
                    uint32_t code = tr_input_portal_dom_button_to_evdev(idx);
                    if (code != 0u) {
                        (void)p->ops->pointer_button(p->ctx, (int32_t)code, 0u);
                    }
                }
            }
        }
        if (p->ops->keyboard_keycode) {
            if (p->magnify_synth_ctrl && !key_bit_get(p->pressed_keys, TR_PORTAL_KEY_LCTRL)) {
                (void)p->ops->keyboard_keycode(p->ctx, TR_PORTAL_KEY_LCTRL, 0u);
            }
            for (uint32_t kc = 0u; kc < 256u; ++kc) {
                if (key_bit_get(p->pressed_keys, kc)) {
                    (void)p->ops->keyboard_keycode(p->ctx, (int32_t)kc, 0u);
                }
            }
        }
    }
    p->held_buttons = 0u;
    memset(p->pressed_keys, 0, sizeof(p->pressed_keys));
    p->magnify_active = false;
    p->magnify_synth_ctrl = false;
}
