#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "tr_portal_internal.h"

#ifdef TAILREMOTE_HAS_SDBUS

static int portal_input_call(void *ctx, enum tr_portal_input op,
                             double x, double y, int32_t code, uint32_t state) {
    static const char *methods[] = {
        "NotifyPointerMotionAbsolute", "NotifyPointerMotion", "NotifyPointerButton",
        "NotifyPointerAxis", "NotifyPointerAxisDiscrete", "NotifyKeyboardKeycode",
        "NotifyKeyboardKeysym",
    };
    tr_portal_session_t *ps = ctx;
    pthread_mutex_lock(&ps->mu);
    int r = -1;
    if (!atomic_load(&ps->open)) goto done;
    if (ps->eis) {
        r = tr_portal_eis_input(ps, op, x, y, code, state);
        goto done;
    }
    if (!ps->bus) goto done;
    sd_bus_message *m = NULL;
    r = sd_bus_message_new_method_call(ps->bus, &m, TR_PORTAL_DEST, TR_PORTAL_PATH,
                                       TR_PORTAL_IFACE_RD, methods[op]);
    if (r >= 0) r = sd_bus_message_append(m, "oa{sv}", ps->session_handle, 0);
    if (r >= 0) {
        switch (op) {
        case TR_PORTAL_ABSOLUTE:
            r = sd_bus_message_append(m, "udd", ps->stream_node_id, x, y); break;
        case TR_PORTAL_RELATIVE:
        case TR_PORTAL_SCROLL:
            r = sd_bus_message_append(m, "dd", x, y); break;
        case TR_PORTAL_DISCRETE:
            r = sd_bus_message_append(m, "ui", state, code); break;
        default:
            r = sd_bus_message_append(m, "iu", code, state); break;
        }
    }
    if (r >= 0) {
        (void)sd_bus_message_set_expect_reply(m, 0);
        r = sd_bus_send(ps->bus, m, NULL);
    }
    sd_bus_message_unref(m);
done:
    pthread_mutex_unlock(&ps->mu);
    if (r >= 0) tr_portal_monitor_wake(ps);
    return r < 0 ? -1 : 0;
}

static void ops_ref(void *ctx) {
    (void)tr_portal_session_ref((tr_portal_session_t *)ctx);
}

static void ops_unref(void *ctx) {
    tr_portal_session_unref((tr_portal_session_t *)ctx);
}

static void ops_stream_size(void *ctx, uint32_t *w, uint32_t *h) {
    tr_portal_session_stream_size((const tr_portal_session_t *)ctx, w, h);
}

static int ops_pointer_motion_abs(void *ctx, double x, double y) {
    return portal_input_call(ctx, TR_PORTAL_ABSOLUTE, x, y, 0, 0);
}

static int ops_pointer_motion(void *ctx, double dx, double dy) {
    return portal_input_call(ctx, TR_PORTAL_RELATIVE, dx, dy, 0, 0);
}

static int ops_pointer_button(void *ctx, int32_t button_evdev, uint32_t state) {
    return portal_input_call(ctx, TR_PORTAL_BUTTON, 0, 0, button_evdev, state);
}

static int ops_pointer_axis(void *ctx, double dx, double dy) {
    return portal_input_call(ctx, TR_PORTAL_SCROLL, dx, dy, 0, 0);
}

static int ops_pointer_axis_discrete(void *ctx, uint32_t axis, int32_t steps) {
    return portal_input_call(ctx, TR_PORTAL_DISCRETE, 0, 0, steps, axis);
}

static int ops_keyboard_keycode(void *ctx, int32_t keycode_evdev, uint32_t state) {
    return portal_input_call(ctx, TR_PORTAL_KEYCODE, 0, 0, keycode_evdev, state);
}

static int ops_keyboard_keysym(void *ctx, int32_t keysym, uint32_t state) {
    return portal_input_call(ctx, TR_PORTAL_KEYSYM, 0, 0, keysym, state);
}

const tr_portal_input_ops_t tr_portal_sdbus_input_ops = {
    .ref                   = ops_ref,
    .unref                 = ops_unref,
    .stream_size           = ops_stream_size,
    .pointer_motion_abs    = ops_pointer_motion_abs,
    .pointer_motion        = ops_pointer_motion,
    .pointer_button        = ops_pointer_button,
    .pointer_axis          = ops_pointer_axis,
    .pointer_axis_discrete = ops_pointer_axis_discrete,
    .keyboard_keycode      = ops_keyboard_keycode,
    .keyboard_keysym       = ops_keyboard_keysym,
};

#endif /* TAILREMOTE_HAS_SDBUS */
