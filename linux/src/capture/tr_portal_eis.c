#include "tr_portal_internal.h"

#include <fcntl.h>
#include <string.h>
#include <unistd.h>
#include <math.h>

#ifdef TAILREMOTE_HAS_LIBEI
#include <libei.h>

bool tr_portal_eis_open(tr_portal_session_t *ps) {
    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = NULL;
    int r = sd_bus_call_method(ps->bus, TR_PORTAL_DEST, TR_PORTAL_PATH,
                               TR_PORTAL_IFACE_RD, "ConnectToEIS", &err, &reply,
                               "oa{sv}", ps->session_handle, 0);
    sd_bus_error_free(&err);
    int fd = -1;
    if (r >= 0 && sd_bus_message_read(reply, "h", &fd) > 0) {
        fd = fcntl(fd, F_DUPFD_CLOEXEC, 0);
    }
    sd_bus_message_unref(reply);
    if (fd < 0) return false;
    ps->eis = ei_new_sender(NULL);
    if (!ps->eis) { close(fd); return false; }
    ei_configure_name(ps->eis, "TailRemote");
    r = ei_setup_backend_fd(ps->eis, fd);
    return r == 0;
}

void tr_portal_eis_dispatch(tr_portal_session_t *ps) {
    if (!ps->eis) return;
    ei_dispatch(ps->eis);
    struct ei_event *event;
    while ((event = ei_get_event(ps->eis))) {
        struct ei_device *device = ei_event_get_device(event);
        switch (ei_event_get_type(event)) {
        case EI_EVENT_SEAT_ADDED:
            ei_seat_bind_capabilities(ei_event_get_seat(event), EI_DEVICE_CAP_POINTER_ABSOLUTE, NULL);
            break;
        case EI_EVENT_DEVICE_RESUMED:
            if (ei_device_has_capability(device, EI_DEVICE_CAP_POINTER_ABSOLUTE)) {
                bool matches = false;
                for (size_t i = 0;; ++i) {
                    struct ei_region *region = ei_device_get_region(device, i);
                    if (!region) break;
                    const char *id = ei_region_get_mapping_id(region);
                    if (id && strcmp(id, ps->mapping_id) == 0) matches = true;
                }
                if (!matches) break;
                if (ps->eis_pointer) ei_device_unref(ps->eis_pointer);
                ps->eis_pointer = ei_device_ref(device);
                ei_device_start_emulating(device, ++ps->eis_sequence);
            }
            break;
        case EI_EVENT_DEVICE_PAUSED:
        case EI_EVENT_DEVICE_REMOVED:
            if (ps->eis_pointer == device) ps->eis_pointer = ei_device_unref(ps->eis_pointer);
            break;
        default: break;
        }
        ei_event_unref(event);
    }
}

int tr_portal_eis_fd(tr_portal_session_t *ps) {
    return ps->eis ? ei_get_fd(ps->eis) : -1;
}

int tr_portal_eis_motion(tr_portal_session_t *ps, double x, double y) {
    if (!atomic_load(&ps->open)) return -1;
    tr_portal_eis_dispatch(ps);
    if (!ps->eis_pointer) return -1;
    uint32_t w, h;
    tr_portal_session_stream_size(ps, &w, &h);
    if (!w || !h) return -1;
    for (size_t i = 0;; ++i) {
        struct ei_region *region = ei_device_get_region(ps->eis_pointer, i);
        if (!region) return -1;
        const char *id = ei_region_get_mapping_id(region);
        if (!id || strcmp(id, ps->mapping_id) != 0) continue;
        double rw = ei_region_get_width(region), rh = ei_region_get_height(region);
        double rx = ei_region_get_x(region) + fmin(x / w * rw, rw - 1);
        double ry = ei_region_get_y(region) + fmin(y / h * rh, rh - 1);
        ei_device_pointer_motion_absolute(ps->eis_pointer, rx, ry);
        ei_device_frame(ps->eis_pointer, ei_now(ps->eis));
        return 0;
    }
}

void tr_portal_eis_close(tr_portal_session_t *ps) {
    if (ps->eis_pointer) ps->eis_pointer = ei_device_unref(ps->eis_pointer);
    if (ps->eis) ps->eis = ei_unref(ps->eis);
}
#else
bool tr_portal_eis_open(tr_portal_session_t *ps) { (void)ps; return false; }
void tr_portal_eis_close(tr_portal_session_t *ps) { (void)ps; }
void tr_portal_eis_dispatch(tr_portal_session_t *ps) { (void)ps; }
int tr_portal_eis_fd(tr_portal_session_t *ps) { (void)ps; return -1; }
int tr_portal_eis_motion(tr_portal_session_t *ps, double x, double y) {
    (void)ps; (void)x; (void)y; return -1;
}
#endif
