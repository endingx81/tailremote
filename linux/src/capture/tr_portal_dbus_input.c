#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "tr_portal_internal.h"

#ifdef TAILREMOTE_HAS_SDBUS

#include <stdarg.h>

static int portal_send_notify_locked(tr_portal_session_t *ps, sd_bus_message *m) {
    if (!ps || !atomic_load(&ps->open) || !ps->bus || !m) {
        if (m) sd_bus_message_unref(m);
        return -1;
    }
    (void)sd_bus_message_set_expect_reply(m, 0);
    int r = sd_bus_send(ps->bus, m, NULL);
    sd_bus_message_unref(m);
    return r < 0 ? -1 : 0;
}

static int portal_notify_call(void *ctx, const char *method, const char *extra_types, ...) {
    tr_portal_session_t *ps = (tr_portal_session_t *)ctx;
    pthread_mutex_lock(&ps->mu);
    if (!atomic_load(&ps->open) || !ps->bus) {
        pthread_mutex_unlock(&ps->mu);
        return -1;
    }
    sd_bus_message *m = NULL;
    int r = sd_bus_message_new_method_call(ps->bus, &m, TR_PORTAL_DEST, TR_PORTAL_PATH,
                                           TR_PORTAL_IFACE_RD, method);
    if (r >= 0) {
        r = sd_bus_message_append(m, "oa{sv}", ps->session_handle, 0);
    }
    if (r >= 0 && extra_types && extra_types[0]) {
        va_list ap;
        va_start(ap, extra_types);
        r = sd_bus_message_appendv(m, extra_types, ap);
        va_end(ap);
    }
    if (r < 0) {
        if (m) sd_bus_message_unref(m);
        pthread_mutex_unlock(&ps->mu);
        return -1;
    }
    r = portal_send_notify_locked(ps, m);
    pthread_mutex_unlock(&ps->mu);
    if (r == 0) {
        tr_portal_monitor_wake(ps);
    }
    return r;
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
    tr_portal_session_t *ps = (tr_portal_session_t *)ctx;
    if (ps->is_virtual) {
        pthread_mutex_lock(&ps->mu);
        int r = tr_portal_eis_motion(ps, x, y);
        pthread_mutex_unlock(&ps->mu);
        tr_portal_monitor_wake(ps);
        return r;
    }
    return portal_notify_call(ctx, "NotifyPointerMotionAbsolute", "udd", ps->stream_node_id, x, y);
}

static int ops_pointer_motion(void *ctx, double dx, double dy) {
    return portal_notify_call(ctx, "NotifyPointerMotion", "dd", dx, dy);
}

static int ops_pointer_button(void *ctx, int32_t button_evdev, uint32_t state) {
    return portal_notify_call(ctx, "NotifyPointerButton", "iu", button_evdev, state);
}

static int ops_pointer_axis(void *ctx, double dx, double dy) {
    return portal_notify_call(ctx, "NotifyPointerAxis", "dd", dx, dy);
}

static int ops_pointer_axis_discrete(void *ctx, uint32_t axis, int32_t steps) {
    return portal_notify_call(ctx, "NotifyPointerAxisDiscrete", "ui", axis, steps);
}

static int ops_keyboard_keycode(void *ctx, int32_t keycode_evdev, uint32_t state) {
    return portal_notify_call(ctx, "NotifyKeyboardKeycode", "iu", keycode_evdev, state);
}

static int ops_keyboard_keysym(void *ctx, int32_t keysym, uint32_t state) {
    return portal_notify_call(ctx, "NotifyKeyboardKeysym", "iu", keysym, state);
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
