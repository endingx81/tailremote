#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "tr_capture.h"
#include "tr_input.h"
#include "wlr-virtual-pointer-unstable-v1-server-protocol.h"
#include "xdg-output-unstable-v1-server-protocol.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <unistd.h>
#include <wayland-server.h>

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

typedef struct {
    int index;
    int32_t geom_x;
    int32_t geom_y;
    int32_t mode_w;
    int32_t mode_h;
    char xdg_name[32];
} mock_out_t;

typedef struct mock_srv mock_srv_t;

typedef struct {
    mock_srv_t *srv;
    int bound_output_index;
} mock_vptr_t;

struct mock_srv {
    struct wl_display *display;
    struct wl_event_loop *loop;
    struct wl_event_source *stop_src;
    struct wl_global *seat_global;
    struct wl_global *out_globals[2];
    struct wl_global *xdg_mgr_global;
    struct wl_global *vptr_mgr_global;
    int stop_fd;
    pthread_t thread;
    mock_out_t outs[2];
    bool enable_xdg_output;
    char sock_name[128];

    pthread_mutex_t mu;
    int unpinned_count;
    int pinned_count;
    int last_pinned_output;
    int motion_count;
    int last_motion_output;
    uint32_t last_x;
    uint32_t last_y;
};

static void seat_get_pointer(struct wl_client *c, struct wl_resource *r, uint32_t id) {
    (void)c; (void)r; (void)id;
}
static void seat_get_keyboard(struct wl_client *c, struct wl_resource *r, uint32_t id) {
    (void)c; (void)r; (void)id;
}
static void seat_get_touch(struct wl_client *c, struct wl_resource *r, uint32_t id) {
    (void)c; (void)r; (void)id;
}
static void seat_release(struct wl_client *c, struct wl_resource *r) {
    (void)c;
    wl_resource_destroy(r);
}
static const struct wl_seat_interface k_seat_impl = {
    .get_pointer  = seat_get_pointer,
    .get_keyboard = seat_get_keyboard,
    .get_touch    = seat_get_touch,
    .release      = seat_release,
};

static void bind_seat(struct wl_client *client, void *data, uint32_t ver, uint32_t id) {
    (void)data;
    struct wl_resource *res = wl_resource_create(client, &wl_seat_interface, (int)ver, id);
    if (!res) return;
    wl_resource_set_implementation(res, &k_seat_impl, NULL, NULL);
    wl_seat_send_capabilities(res, 0);
}

static void output_release_req(struct wl_client *c, struct wl_resource *r) {
    (void)c;
    wl_resource_destroy(r);
}
static const struct wl_output_interface k_output_impl = {
    .release = output_release_req,
};

static void bind_output(struct wl_client *client, void *data, uint32_t ver, uint32_t id) {
    mock_out_t *o = (mock_out_t *)data;
    struct wl_resource *res = wl_resource_create(client, &wl_output_interface, (int)ver, id);
    if (!res) return;
    wl_resource_set_implementation(res, &k_output_impl, o, NULL);
    wl_output_send_geometry(res, o->geom_x, o->geom_y, 500, 300,
                            WL_OUTPUT_SUBPIXEL_UNKNOWN, "Acme", "Disp",
                            WL_OUTPUT_TRANSFORM_NORMAL);
    wl_output_send_mode(res, WL_OUTPUT_MODE_CURRENT | WL_OUTPUT_MODE_PREFERRED,
                        o->mode_w, o->mode_h, 60000);
    if (ver >= WL_OUTPUT_SCALE_SINCE_VERSION) wl_output_send_scale(res, 1);
    if (ver >= WL_OUTPUT_DONE_SINCE_VERSION) wl_output_send_done(res);
}

static void xdg_out_destroy(struct wl_client *c, struct wl_resource *r) {
    (void)c;
    wl_resource_destroy(r);
}
static const struct zxdg_output_v1_interface k_xdg_out_impl = {
    .destroy = xdg_out_destroy,
};

static void xdg_mgr_destroy(struct wl_client *c, struct wl_resource *r) {
    (void)c;
    wl_resource_destroy(r);
}
static void xdg_mgr_get(struct wl_client *client, struct wl_resource *res,
                        uint32_t id, struct wl_resource *out_res) {
    const mock_out_t *o = (const mock_out_t *)wl_resource_get_user_data(out_res);
    uint32_t ver = (uint32_t)wl_resource_get_version(res);
    struct wl_resource *xo = wl_resource_create(client, &zxdg_output_v1_interface, (int)ver, id);
    if (!xo) return;
    wl_resource_set_implementation(xo, &k_xdg_out_impl, NULL, NULL);
    zxdg_output_v1_send_logical_position(xo, o->geom_x, o->geom_y);
    zxdg_output_v1_send_logical_size(xo, o->mode_w, o->mode_h);
    if (ver >= ZXDG_OUTPUT_V1_NAME_SINCE_VERSION && o->xdg_name[0]) {
        zxdg_output_v1_send_name(xo, o->xdg_name);
    }
}
static const struct zxdg_output_manager_v1_interface k_xdg_mgr_impl = {
    .destroy = xdg_mgr_destroy,
    .get_xdg_output = xdg_mgr_get,
};

static void bind_xdg_mgr(struct wl_client *client, void *data, uint32_t ver, uint32_t id) {
    (void)data;
    struct wl_resource *res = wl_resource_create(
        client, &zxdg_output_manager_v1_interface, (int)ver, id);
    if (!res) return;
    wl_resource_set_implementation(res, &k_xdg_mgr_impl, NULL, NULL);
}

static void vptr_motion(struct wl_client *c, struct wl_resource *r,
                        uint32_t t, wl_fixed_t dx, wl_fixed_t dy) {
    (void)c; (void)r; (void)t; (void)dx; (void)dy;
}
static void vptr_motion_abs(struct wl_client *c, struct wl_resource *r,
                            uint32_t t, uint32_t x, uint32_t y,
                            uint32_t x_ext, uint32_t y_ext) {
    (void)c; (void)t; (void)x_ext; (void)y_ext;
    mock_vptr_t *vp = (mock_vptr_t *)wl_resource_get_user_data(r);
    if (!vp || !vp->srv) return;
    pthread_mutex_lock(&vp->srv->mu);
    vp->srv->motion_count++;
    vp->srv->last_motion_output = vp->bound_output_index;
    vp->srv->last_x = x;
    vp->srv->last_y = y;
    pthread_mutex_unlock(&vp->srv->mu);
}
static void vptr_button(struct wl_client *c, struct wl_resource *r,
                        uint32_t t, uint32_t b, uint32_t s) {
    (void)c; (void)r; (void)t; (void)b; (void)s;
}
static void vptr_axis(struct wl_client *c, struct wl_resource *r,
                      uint32_t t, uint32_t a, wl_fixed_t v) {
    (void)c; (void)r; (void)t; (void)a; (void)v;
}
static void vptr_frame(struct wl_client *c, struct wl_resource *r) { (void)c; (void)r; }
static void vptr_axis_source(struct wl_client *c, struct wl_resource *r, uint32_t s) {
    (void)c; (void)r; (void)s;
}
static void vptr_axis_stop(struct wl_client *c, struct wl_resource *r, uint32_t t, uint32_t a) {
    (void)c; (void)r; (void)t; (void)a;
}
static void vptr_axis_discrete(struct wl_client *c, struct wl_resource *r,
                               uint32_t t, uint32_t a, wl_fixed_t v, int32_t d) {
    (void)c; (void)r; (void)t; (void)a; (void)v; (void)d;
}
static void vptr_destroy(struct wl_client *c, struct wl_resource *r) {
    (void)c;
    wl_resource_destroy(r);
}
static void vptr_resource_destroy(struct wl_resource *r) {
    free(wl_resource_get_user_data(r));
}
static const struct zwlr_virtual_pointer_v1_interface k_vptr_impl = {
    .motion          = vptr_motion,
    .motion_absolute = vptr_motion_abs,
    .button          = vptr_button,
    .axis            = vptr_axis,
    .frame           = vptr_frame,
    .axis_source     = vptr_axis_source,
    .axis_stop       = vptr_axis_stop,
    .axis_discrete   = vptr_axis_discrete,
    .destroy         = vptr_destroy,
};

static void create_vptr_common(struct wl_client *client, struct wl_resource *mgr_res,
                               uint32_t id, struct wl_resource *out_res) {
    mock_srv_t *srv = (mock_srv_t *)wl_resource_get_user_data(mgr_res);
    mock_vptr_t *vp = (mock_vptr_t *)calloc(1, sizeof(*vp));
    CHECK(vp != NULL);
    vp->srv = srv;
    vp->bound_output_index = -1;
    if (out_res) {
        const mock_out_t *o = (const mock_out_t *)wl_resource_get_user_data(out_res);
        vp->bound_output_index = o ? o->index : -1;
    }

    pthread_mutex_lock(&srv->mu);
    if (out_res) {
        srv->pinned_count++;
        srv->last_pinned_output = vp->bound_output_index;
    } else {
        srv->unpinned_count++;
    }
    pthread_mutex_unlock(&srv->mu);

    uint32_t ver = (uint32_t)wl_resource_get_version(mgr_res);
    struct wl_resource *res = wl_resource_create(
        client, &zwlr_virtual_pointer_v1_interface, (int)ver, id);
    if (!res) {
        free(vp);
        return;
    }
    wl_resource_set_implementation(res, &k_vptr_impl, vp, vptr_resource_destroy);
}

static void vptr_mgr_create(struct wl_client *c, struct wl_resource *r,
                            struct wl_resource *seat, uint32_t id) {
    (void)seat;
    create_vptr_common(c, r, id, NULL);
}
static void vptr_mgr_create_with_out(struct wl_client *c, struct wl_resource *r,
                                     struct wl_resource *seat, struct wl_resource *output,
                                     uint32_t id) {
    (void)seat;
    create_vptr_common(c, r, id, output);
}
static void vptr_mgr_destroy(struct wl_client *c, struct wl_resource *r) {
    (void)c;
    wl_resource_destroy(r);
}
static const struct zwlr_virtual_pointer_manager_v1_interface k_vptr_mgr_impl = {
    .create_virtual_pointer             = vptr_mgr_create,
    .destroy                            = vptr_mgr_destroy,
    .create_virtual_pointer_with_output = vptr_mgr_create_with_out,
};

static void bind_vptr_mgr(struct wl_client *client, void *data, uint32_t ver, uint32_t id) {
    struct wl_resource *res = wl_resource_create(
        client, &zwlr_virtual_pointer_manager_v1_interface, (int)ver, id);
    if (!res) return;
    wl_resource_set_implementation(res, &k_vptr_mgr_impl, data, NULL);
}

static int on_stop_fd(int fd, uint32_t mask, void *data) {
    (void)mask;
    mock_srv_t *srv = (mock_srv_t *)data;
    uint64_t v = 0;
    ssize_t ign = read(fd, &v, sizeof(v));
    (void)ign;
    wl_display_terminate(srv->display);
    return 0;
}

static void *srv_thread(void *arg) {
    mock_srv_t *srv = (mock_srv_t *)arg;
    wl_display_run(srv->display);
    return NULL;
}

static void srv_start(mock_srv_t *srv, bool enable_xdg) {
    memset(srv, 0, sizeof(*srv));
    srv->enable_xdg_output = enable_xdg;
    srv->last_pinned_output = -1;
    srv->last_motion_output = -1;
    pthread_mutex_init(&srv->mu, NULL);

    srv->outs[0] = (mock_out_t){ .index = 0, .geom_x = 0, .geom_y = 0,
                                 .mode_w = 1920, .mode_h = 1080, .xdg_name = "DP-1" };
    srv->outs[1] = (mock_out_t){ .index = 1, .geom_x = 1920, .geom_y = 0,
                                 .mode_w = 2560, .mode_h = 1440, .xdg_name = "HDMI-A-1" };

    srv->display = wl_display_create();
    CHECK(srv->display != NULL);
    const char *sock = wl_display_add_socket_auto(srv->display);
    CHECK(sock != NULL);
    snprintf(srv->sock_name, sizeof(srv->sock_name), "%s", sock);

    srv->loop = wl_display_get_event_loop(srv->display);
    srv->stop_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    CHECK(srv->stop_fd >= 0);
    srv->stop_src = wl_event_loop_add_fd(srv->loop, srv->stop_fd, WL_EVENT_READABLE,
                                         on_stop_fd, srv);

    srv->seat_global = wl_global_create(srv->display, &wl_seat_interface, 5, srv, bind_seat);
    srv->out_globals[0] = wl_global_create(srv->display, &wl_output_interface, 3,
                                           &srv->outs[0], bind_output);
    srv->out_globals[1] = wl_global_create(srv->display, &wl_output_interface, 3,
                                           &srv->outs[1], bind_output);
    if (enable_xdg) {
        srv->xdg_mgr_global = wl_global_create(srv->display, &zxdg_output_manager_v1_interface,
                                               3, srv, bind_xdg_mgr);
    }
    srv->vptr_mgr_global = wl_global_create(srv->display,
                                            &zwlr_virtual_pointer_manager_v1_interface,
                                            2, srv, bind_vptr_mgr);
    CHECK(pthread_create(&srv->thread, NULL, srv_thread, srv) == 0);
}

static void srv_stop(mock_srv_t *srv) {
    uint64_t one = 1;
    ssize_t ign = write(srv->stop_fd, &one, sizeof(one));
    (void)ign;
    pthread_join(srv->thread, NULL);

    if (srv->vptr_mgr_global) wl_global_destroy(srv->vptr_mgr_global);
    if (srv->xdg_mgr_global) wl_global_destroy(srv->xdg_mgr_global);
    wl_global_destroy(srv->out_globals[1]);
    wl_global_destroy(srv->out_globals[0]);
    wl_global_destroy(srv->seat_global);
    wl_event_source_remove(srv->stop_src);
    close(srv->stop_fd);
    wl_display_destroy(srv->display);
    pthread_mutex_destroy(&srv->mu);
}

static void wait_for_motions(mock_srv_t *srv, int want_count) {
    for (int i = 0; i < 100; ++i) {
        pthread_mutex_lock(&srv->mu);
        int c = srv->motion_count;
        pthread_mutex_unlock(&srv->mu);
        if (c >= want_count) return;
        usleep(5000);
    }
}

static void test_v3_with_xdg_output_binds_second_monitor(void) {
    mock_srv_t srv;
    srv_start(&srv, true);
    CHECK(setenv("WAYLAND_DISPLAY", srv.sock_name, 1) == 0);
    unsetenv("HYPRLAND_INSTANCE_SIGNATURE");

    tr_display_t list[4];
    int n = tr_capture_list_displays(list, 4);
    CHECK(n == 2);
    CHECK(strcmp(list[0].id, "DP-1") == 0);
    CHECK(strcmp(list[1].id, "HDMI-A-1") == 0);

    tr_input_t *in = tr_input_create_for_display(list[1].id);
    CHECK(in != NULL);
    tr_input_mouse_move(in, 0.5, 0.25);
    wait_for_motions(&srv, 1);

    pthread_mutex_lock(&srv.mu);
    CHECK(srv.unpinned_count == 0);
    CHECK(srv.pinned_count == 1);
    CHECK(srv.last_pinned_output == 1);
    CHECK(srv.motion_count == 1);
    CHECK(srv.last_motion_output == 1);
    CHECK(srv.last_x == 32768u);
    CHECK(srv.last_y == 16384u);
    pthread_mutex_unlock(&srv.mu);

    tr_input_destroy(in);
    srv_stop(&srv);
}

static void test_v3_synthetic_id_binds_and_rebinds_monitors(void) {
    mock_srv_t srv;
    srv_start(&srv, false);
    CHECK(setenv("WAYLAND_DISPLAY", srv.sock_name, 1) == 0);
    unsetenv("HYPRLAND_INSTANCE_SIGNATURE");

    tr_display_t list[4];
    int n = tr_capture_list_displays(list, 4);
    CHECK(n == 2);
    CHECK(strncmp(list[0].id, "wl_output-", 10) == 0);
    CHECK(strncmp(list[1].id, "wl_output-", 10) == 0);
    CHECK(strcmp(list[0].id, list[1].id) != 0);

    tr_input_t *in = tr_input_create_for_display(list[1].id);
    CHECK(in != NULL);
    tr_input_mouse_move(in, 0.25, 0.75);
    wait_for_motions(&srv, 1);

    pthread_mutex_lock(&srv.mu);
    CHECK(srv.unpinned_count == 0);
    CHECK(srv.pinned_count == 1);
    CHECK(srv.last_pinned_output == 1);
    CHECK(srv.last_motion_output == 1);
    pthread_mutex_unlock(&srv.mu);

    tr_input_set_output(in, list[0].id);
    tr_input_mouse_move(in, 0.75, 0.5);
    wait_for_motions(&srv, 2);

    pthread_mutex_lock(&srv.mu);
    CHECK(srv.unpinned_count == 0);
    CHECK(srv.pinned_count == 2);
    CHECK(srv.last_pinned_output == 0);
    CHECK(srv.last_motion_output == 0);
    pthread_mutex_unlock(&srv.mu);

    tr_input_destroy(in);
    srv_stop(&srv);
}

int main(void) {
    char tmpdir[] = "/tmp/tr_wl_input_test_XXXXXX";
    CHECK(mkdtemp(tmpdir) != NULL);
    CHECK(setenv("XDG_RUNTIME_DIR", tmpdir, 1) == 0);

    test_v3_with_xdg_output_binds_second_monitor();
    test_v3_synthetic_id_binds_and_rebinds_monitors();

    rmdir(tmpdir);
    printf("test_wl_input_output: PASS\n");
    return 0;
}
