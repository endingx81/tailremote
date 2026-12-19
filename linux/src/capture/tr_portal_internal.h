#pragma once

#include "tr_portal_session.h"

#include <pthread.h>
#include <stdatomic.h>

#ifdef TAILREMOTE_HAS_SDBUS
#include <systemd/sd-bus.h>
#endif

#define TR_PORTAL_DEST       "org.freedesktop.portal.Desktop"
#define TR_PORTAL_PATH       "/org/freedesktop/portal/desktop"
#define TR_PORTAL_IFACE_RD   "org.freedesktop.portal.RemoteDesktop"
#define TR_PORTAL_IFACE_SC   "org.freedesktop.portal.ScreenCast"
#define TR_PORTAL_IFACE_REQ  "org.freedesktop.portal.Request"
#define TR_PORTAL_IFACE_SESS "org.freedesktop.portal.Session"

struct tr_portal_session {
    struct tr_portal_session_base base;
    atomic_int refcount;
    pthread_mutex_t mu;
    bool open;
    char session_handle[256];
    int pw_fd;
    uint32_t stream_node_id;
    atomic_uint stream_w;
    atomic_uint stream_h;
#ifdef TAILREMOTE_HAS_SDBUS
    sd_bus *bus;
#endif
};

#ifdef TAILREMOTE_HAS_SDBUS
extern const tr_portal_input_ops_t tr_portal_sdbus_input_ops;
#endif
