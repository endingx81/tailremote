#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "panel/tr_panel_internal.h"
#include "xdg-decoration-unstable-v1-server-protocol.h"
#include "xdg-shell-server-protocol.h"

#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <unistd.h>
#include <wayland-client.h>
#include <wayland-server.h>

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

typedef struct {
    struct wl_display *display;
    struct wl_event_loop *loop;
    struct wl_event_source *stop_src;
    struct wl_global *compositor_global;
    struct wl_global *wm_base_global;
    struct wl_global *deco_mgr_global;
    int stop_fd;
    pthread_t thread;
    bool advertise_decoration;
    uint32_t configure_mode;
    int32_t configure_w;
    int32_t configure_h;
    char sock_name[128];

    pthread_mutex_t mu;
    pthread_cond_t cv;
    bool client_listener_added;
    struct wl_listener client_destroy_listener;
    bool client_disconnected;

    struct wl_resource *xdg_surface_res;
    struct wl_resource *toplevel_res;
    bool initial_configure_sent;

    int seq;
    int get_decoration_calls;
    bool deco_matched_toplevel;
    int set_mode_calls;
    uint32_t last_requested_mode;
    int ack_configure_calls;
    int32_t last_min_w;
    int32_t last_min_h;
    int32_t last_max_w;
    int32_t last_max_h;
    char last_app_id[64];
    int deco_destroy_seq;
    int toplevel_destroy_seq;
    int deco_mgr_destroy_seq;
} mock_panel_server_t;

static void on_client_destroyed(struct wl_listener *listener, void *data) {
    (void)data;
    mock_panel_server_t *srv = wl_container_of(listener, srv, client_destroy_listener);
    pthread_mutex_lock(&srv->mu);
    srv->client_disconnected = true;
    pthread_cond_broadcast(&srv->cv);
    pthread_mutex_unlock(&srv->mu);
}

static void attach_client_destroy_once(mock_panel_server_t *srv, struct wl_client *client) {
    pthread_mutex_lock(&srv->mu);
    if (!srv->client_listener_added) {
        srv->client_destroy_listener.notify = on_client_destroyed;
        wl_client_add_destroy_listener(client, &srv->client_destroy_listener);
        srv->client_listener_added = true;
    }
    pthread_mutex_unlock(&srv->mu);
}

/* wl_surface */
static void surf_destroy(struct wl_client *c, struct wl_resource *r) {
    (void)c;
    wl_resource_destroy(r);
}
static void surf_attach(struct wl_client *c, struct wl_resource *r, struct wl_resource *b, int32_t x, int32_t y) {
    (void)c; (void)r; (void)b; (void)x; (void)y;
}
static void surf_damage(struct wl_client *c, struct wl_resource *r, int32_t x, int32_t y, int32_t w, int32_t h) {
    (void)c; (void)r; (void)x; (void)y; (void)w; (void)h;
}
static void surf_frame(struct wl_client *c, struct wl_resource *r, uint32_t cb) {
    (void)c; (void)r; (void)cb;
}
static void surf_set_opaque_region(struct wl_client *c, struct wl_resource *r, struct wl_resource *reg) {
    (void)c; (void)r; (void)reg;
}
static void surf_set_input_region(struct wl_client *c, struct wl_resource *r, struct wl_resource *reg) {
    (void)c; (void)r; (void)reg;
}
static void surf_commit(struct wl_client *c, struct wl_resource *r) {
    (void)c;
    mock_panel_server_t *srv = (mock_panel_server_t *)wl_resource_get_user_data(r);
    if (!srv->initial_configure_sent && srv->xdg_surface_res && srv->toplevel_res) {
        srv->initial_configure_sent = true;
        struct wl_array states;
        wl_array_init(&states);
        xdg_toplevel_send_configure(srv->toplevel_res, srv->configure_w, srv->configure_h, &states);
        wl_array_release(&states);
        xdg_surface_send_configure(srv->xdg_surface_res, 1);
    }
}
static void surf_set_buffer_transform(struct wl_client *c, struct wl_resource *r, int32_t t) {
    (void)c; (void)r; (void)t;
}
static void surf_set_buffer_scale(struct wl_client *c, struct wl_resource *r, int32_t s) {
    (void)c; (void)r; (void)s;
}
static void surf_damage_buffer(struct wl_client *c, struct wl_resource *r, int32_t x, int32_t y, int32_t w, int32_t h) {
    (void)c; (void)r; (void)x; (void)y; (void)w; (void)h;
}

static const struct wl_surface_interface k_surface_impl = {
    .destroy = surf_destroy,
    .attach = surf_attach,
    .damage = surf_damage,
    .frame = surf_frame,
    .set_opaque_region = surf_set_opaque_region,
    .set_input_region = surf_set_input_region,
    .commit = surf_commit,
    .set_buffer_transform = surf_set_buffer_transform,
    .set_buffer_scale = surf_set_buffer_scale,
    .damage_buffer = surf_damage_buffer,
};

/* wl_compositor */
static void comp_create_surface(struct wl_client *client, struct wl_resource *resource, uint32_t id) {
    mock_panel_server_t *srv = (mock_panel_server_t *)wl_resource_get_user_data(resource);
    struct wl_resource *res = wl_resource_create(client, &wl_surface_interface,
                                                 wl_resource_get_version(resource), id);
    if (!res) {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(res, &k_surface_impl, srv, NULL);
}

static void comp_create_region(struct wl_client *client, struct wl_resource *resource, uint32_t id) {
    (void)resource;
    struct wl_resource *res = wl_resource_create(client, &wl_region_interface, 1, id);
    if (!res) wl_client_post_no_memory(client);
}

static const struct wl_compositor_interface k_compositor_impl = {
    .create_surface = comp_create_surface,
    .create_region = comp_create_region,
};

static void bind_compositor(struct wl_client *client, void *data, uint32_t version, uint32_t id) {
    mock_panel_server_t *srv = (mock_panel_server_t *)data;
    attach_client_destroy_once(srv, client);
    struct wl_resource *res = wl_resource_create(client, &wl_compositor_interface, (int)version, id);
    if (!res) {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(res, &k_compositor_impl, srv, NULL);
}

/* xdg_toplevel */
static void toplevel_destroy(struct wl_client *c, struct wl_resource *r) {
    (void)c;
    mock_panel_server_t *srv = (mock_panel_server_t *)wl_resource_get_user_data(r);
    pthread_mutex_lock(&srv->mu);
    srv->toplevel_destroy_seq = ++srv->seq;
    if (srv->toplevel_res == r) srv->toplevel_res = NULL;
    pthread_mutex_unlock(&srv->mu);
    wl_resource_destroy(r);
}
static void toplevel_set_parent(struct wl_client *c, struct wl_resource *r, struct wl_resource *p) {
    (void)c; (void)r; (void)p;
}
static void toplevel_set_title(struct wl_client *c, struct wl_resource *r, const char *t) {
    (void)c; (void)r; (void)t;
}
static void toplevel_set_app_id(struct wl_client *c, struct wl_resource *r, const char *id) {
    (void)c;
    mock_panel_server_t *srv = (mock_panel_server_t *)wl_resource_get_user_data(r);
    pthread_mutex_lock(&srv->mu);
    snprintf(srv->last_app_id, sizeof(srv->last_app_id), "%s", id ? id : "");
    pthread_mutex_unlock(&srv->mu);
}
static void toplevel_show_window_menu(struct wl_client *c, struct wl_resource *r,
                                      struct wl_resource *s, uint32_t ser, int32_t x, int32_t y) {
    (void)c; (void)r; (void)s; (void)ser; (void)x; (void)y;
}
static void toplevel_move(struct wl_client *c, struct wl_resource *r, struct wl_resource *s, uint32_t ser) {
    (void)c; (void)r; (void)s; (void)ser;
}
static void toplevel_resize(struct wl_client *c, struct wl_resource *r,
                            struct wl_resource *s, uint32_t ser, uint32_t edges) {
    (void)c; (void)r; (void)s; (void)ser; (void)edges;
}
static void toplevel_set_max_size(struct wl_client *c, struct wl_resource *r, int32_t w, int32_t h) {
    (void)c;
    mock_panel_server_t *srv = (mock_panel_server_t *)wl_resource_get_user_data(r);
    pthread_mutex_lock(&srv->mu);
    srv->last_max_w = w;
    srv->last_max_h = h;
    pthread_mutex_unlock(&srv->mu);
}
static void toplevel_set_min_size(struct wl_client *c, struct wl_resource *r, int32_t w, int32_t h) {
    (void)c;
    mock_panel_server_t *srv = (mock_panel_server_t *)wl_resource_get_user_data(r);
    pthread_mutex_lock(&srv->mu);
    srv->last_min_w = w;
    srv->last_min_h = h;
    pthread_mutex_unlock(&srv->mu);
}
static void toplevel_set_maximized(struct wl_client *c, struct wl_resource *r) { (void)c; (void)r; }
static void toplevel_unset_maximized(struct wl_client *c, struct wl_resource *r) { (void)c; (void)r; }
static void toplevel_set_fullscreen(struct wl_client *c, struct wl_resource *r, struct wl_resource *o) {
    (void)c; (void)r; (void)o;
}
static void toplevel_unset_fullscreen(struct wl_client *c, struct wl_resource *r) { (void)c; (void)r; }
static void toplevel_set_minimized(struct wl_client *c, struct wl_resource *r) { (void)c; (void)r; }

static const struct xdg_toplevel_interface k_toplevel_impl = {
    .destroy = toplevel_destroy,
    .set_parent = toplevel_set_parent,
    .set_title = toplevel_set_title,
    .set_app_id = toplevel_set_app_id,
    .show_window_menu = toplevel_show_window_menu,
    .move = toplevel_move,
    .resize = toplevel_resize,
    .set_max_size = toplevel_set_max_size,
    .set_min_size = toplevel_set_min_size,
    .set_maximized = toplevel_set_maximized,
    .unset_maximized = toplevel_unset_maximized,
    .set_fullscreen = toplevel_set_fullscreen,
    .unset_fullscreen = toplevel_unset_fullscreen,
    .set_minimized = toplevel_set_minimized,
};

/* xdg_surface */
static void xdg_surf_destroy(struct wl_client *c, struct wl_resource *r) {
    (void)c;
    mock_panel_server_t *srv = (mock_panel_server_t *)wl_resource_get_user_data(r);
    if (srv->xdg_surface_res == r) srv->xdg_surface_res = NULL;
    wl_resource_destroy(r);
}
static void xdg_surf_get_toplevel(struct wl_client *client, struct wl_resource *resource, uint32_t id) {
    mock_panel_server_t *srv = (mock_panel_server_t *)wl_resource_get_user_data(resource);
    struct wl_resource *res = wl_resource_create(client, &xdg_toplevel_interface,
                                                 wl_resource_get_version(resource), id);
    if (!res) {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(res, &k_toplevel_impl, srv, NULL);
    srv->toplevel_res = res;
}
static void xdg_surf_get_popup(struct wl_client *c, struct wl_resource *r,
                               uint32_t id, struct wl_resource *parent, struct wl_resource *pos) {
    (void)c; (void)r; (void)id; (void)parent; (void)pos;
}
static void xdg_surf_set_window_geometry(struct wl_client *c, struct wl_resource *r,
                                         int32_t x, int32_t y, int32_t w, int32_t h) {
    (void)c; (void)r; (void)x; (void)y; (void)w; (void)h;
}
static void xdg_surf_ack_configure(struct wl_client *c, struct wl_resource *r, uint32_t serial) {
    (void)c; (void)serial;
    mock_panel_server_t *srv = (mock_panel_server_t *)wl_resource_get_user_data(r);
    pthread_mutex_lock(&srv->mu);
    srv->ack_configure_calls++;
    pthread_mutex_unlock(&srv->mu);
}

static const struct xdg_surface_interface k_xdg_surface_impl = {
    .destroy = xdg_surf_destroy,
    .get_toplevel = xdg_surf_get_toplevel,
    .get_popup = xdg_surf_get_popup,
    .set_window_geometry = xdg_surf_set_window_geometry,
    .ack_configure = xdg_surf_ack_configure,
};

/* xdg_wm_base */
static void wm_base_destroy(struct wl_client *c, struct wl_resource *r) {
    (void)c;
    wl_resource_destroy(r);
}
static void wm_base_create_positioner(struct wl_client *c, struct wl_resource *r, uint32_t id) {
    (void)c; (void)r; (void)id;
}
static void wm_base_get_xdg_surface(struct wl_client *client, struct wl_resource *resource,
                                    uint32_t id, struct wl_resource *surface) {
    (void)surface;
    mock_panel_server_t *srv = (mock_panel_server_t *)wl_resource_get_user_data(resource);
    struct wl_resource *res = wl_resource_create(client, &xdg_surface_interface,
                                                 wl_resource_get_version(resource), id);
    if (!res) {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(res, &k_xdg_surface_impl, srv, NULL);
    srv->xdg_surface_res = res;
}
static void wm_base_pong(struct wl_client *c, struct wl_resource *r, uint32_t serial) {
    (void)c; (void)r; (void)serial;
}

static const struct xdg_wm_base_interface k_wm_base_impl = {
    .destroy = wm_base_destroy,
    .create_positioner = wm_base_create_positioner,
    .get_xdg_surface = wm_base_get_xdg_surface,
    .pong = wm_base_pong,
};

static void bind_wm_base(struct wl_client *client, void *data, uint32_t version, uint32_t id) {
    mock_panel_server_t *srv = (mock_panel_server_t *)data;
    struct wl_resource *res = wl_resource_create(client, &xdg_wm_base_interface, (int)version, id);
    if (!res) {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(res, &k_wm_base_impl, srv, NULL);
}

/* zxdg_toplevel_decoration_v1 */
static void deco_destroy(struct wl_client *c, struct wl_resource *r) {
    (void)c;
    mock_panel_server_t *srv = (mock_panel_server_t *)wl_resource_get_user_data(r);
    pthread_mutex_lock(&srv->mu);
    srv->deco_destroy_seq = ++srv->seq;
    pthread_mutex_unlock(&srv->mu);
    wl_resource_destroy(r);
}
static void deco_set_mode(struct wl_client *c, struct wl_resource *r, uint32_t mode) {
    (void)c;
    mock_panel_server_t *srv = (mock_panel_server_t *)wl_resource_get_user_data(r);
    pthread_mutex_lock(&srv->mu);
    srv->set_mode_calls++;
    srv->last_requested_mode = mode;
    uint32_t resp_mode = srv->configure_mode
                             ? srv->configure_mode
                             : ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE;
    pthread_mutex_unlock(&srv->mu);
    zxdg_toplevel_decoration_v1_send_configure(r, resp_mode);
}
static void deco_unset_mode(struct wl_client *c, struct wl_resource *r) {
    (void)c; (void)r;
}

static const struct zxdg_toplevel_decoration_v1_interface k_deco_impl = {
    .destroy = deco_destroy,
    .set_mode = deco_set_mode,
    .unset_mode = deco_unset_mode,
};

/* zxdg_decoration_manager_v1 */
static void deco_mgr_destroy(struct wl_client *c, struct wl_resource *r) {
    (void)c;
    mock_panel_server_t *srv = (mock_panel_server_t *)wl_resource_get_user_data(r);
    pthread_mutex_lock(&srv->mu);
    srv->deco_mgr_destroy_seq = ++srv->seq;
    pthread_mutex_unlock(&srv->mu);
    wl_resource_destroy(r);
}
static void deco_mgr_get_toplevel_decoration(struct wl_client *client, struct wl_resource *resource,
                                             uint32_t id, struct wl_resource *toplevel) {
    mock_panel_server_t *srv = (mock_panel_server_t *)wl_resource_get_user_data(resource);
    struct wl_resource *res = wl_resource_create(client, &zxdg_toplevel_decoration_v1_interface,
                                                 wl_resource_get_version(resource), id);
    if (!res) {
        wl_client_post_no_memory(client);
        return;
    }
    pthread_mutex_lock(&srv->mu);
    srv->get_decoration_calls++;
    srv->deco_matched_toplevel = (toplevel == srv->toplevel_res);
    pthread_mutex_unlock(&srv->mu);
    wl_resource_set_implementation(res, &k_deco_impl, srv, NULL);
}

static const struct zxdg_decoration_manager_v1_interface k_deco_mgr_impl = {
    .destroy = deco_mgr_destroy,
    .get_toplevel_decoration = deco_mgr_get_toplevel_decoration,
};

static void bind_deco_mgr(struct wl_client *client, void *data, uint32_t version, uint32_t id) {
    mock_panel_server_t *srv = (mock_panel_server_t *)data;
    struct wl_resource *res = wl_resource_create(client, &zxdg_decoration_manager_v1_interface,
                                                 (int)version, id);
    if (!res) {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(res, &k_deco_mgr_impl, srv, NULL);
}

static int on_stop_event(int fd, uint32_t mask, void *data) {
    (void)mask;
    mock_panel_server_t *srv = (mock_panel_server_t *)data;
    uint64_t val = 0;
    ssize_t ign = read(fd, &val, sizeof(val));
    (void)ign;
    wl_display_terminate(srv->display);
    return 0;
}

static void *server_thread_main(void *arg) {
    mock_panel_server_t *srv = (mock_panel_server_t *)arg;
    wl_display_run(srv->display);
    return NULL;
}

static void mock_panel_server_start(mock_panel_server_t *srv) {
    CHECK(pthread_mutex_init(&srv->mu, NULL) == 0);
    CHECK(pthread_cond_init(&srv->cv, NULL) == 0);

    srv->display = wl_display_create();
    CHECK(srv->display != NULL);
    CHECK(wl_display_init_shm(srv->display) == 0);

    const char *sock = wl_display_add_socket_auto(srv->display);
    CHECK(sock != NULL);
    snprintf(srv->sock_name, sizeof(srv->sock_name), "%s", sock);

    srv->loop = wl_display_get_event_loop(srv->display);
    srv->stop_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    CHECK(srv->stop_fd >= 0);
    srv->stop_src = wl_event_loop_add_fd(srv->loop, srv->stop_fd, WL_EVENT_READABLE,
                                         on_stop_event, srv);
    CHECK(srv->stop_src != NULL);

    srv->compositor_global = wl_global_create(
        srv->display, &wl_compositor_interface, 4, srv, bind_compositor);
    CHECK(srv->compositor_global != NULL);

    srv->wm_base_global = wl_global_create(
        srv->display, &xdg_wm_base_interface, 1, srv, bind_wm_base);
    CHECK(srv->wm_base_global != NULL);

    if (srv->advertise_decoration) {
        srv->deco_mgr_global = wl_global_create(
            srv->display, &zxdg_decoration_manager_v1_interface, 1, srv, bind_deco_mgr);
        CHECK(srv->deco_mgr_global != NULL);
    }

    CHECK(pthread_create(&srv->thread, NULL, server_thread_main, srv) == 0);
}

static void mock_panel_server_wait_disconnect(mock_panel_server_t *srv) {
    pthread_mutex_lock(&srv->mu);
    while (!srv->client_disconnected) {
        pthread_cond_wait(&srv->cv, &srv->mu);
    }
    pthread_mutex_unlock(&srv->mu);
}

static void mock_panel_server_stop(mock_panel_server_t *srv) {
    uint64_t one = 1;
    ssize_t ign = write(srv->stop_fd, &one, sizeof(one));
    (void)ign;
    pthread_join(srv->thread, NULL);

    if (srv->deco_mgr_global) wl_global_destroy(srv->deco_mgr_global);
    if (srv->wm_base_global) wl_global_destroy(srv->wm_base_global);
    if (srv->compositor_global) wl_global_destroy(srv->compositor_global);
    wl_event_source_remove(srv->stop_src);
    close(srv->stop_fd);
    wl_display_destroy(srv->display);
    pthread_cond_destroy(&srv->cv);
    pthread_mutex_destroy(&srv->mu);
}

static void test_panel_requests_client_side_decoration(void) {
    mock_panel_server_t srv;
    memset(&srv, 0, sizeof(srv));
    srv.advertise_decoration = true;
    srv.configure_mode = ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE;
    mock_panel_server_start(&srv);

    CHECK(setenv("WAYLAND_DISPLAY", srv.sock_name, 1) == 0);

    tr_wl_panel_t p;
    memset(&p, 0, sizeof(p));
    CHECK(tr_panel_wayland_connect(&p));
    CHECK(p.decoration_mgr != NULL);
    tr_panel_compute_layout(p.width, p.height, &p.state, &p.layout);
    CHECK(tr_panel_wayland_create_window(&p));
    CHECK(p.toplevel_decoration != NULL);

    CHECK(wl_display_roundtrip(p.display) >= 0);
    CHECK(wl_display_roundtrip(p.display) >= 0);
    CHECK(wl_display_get_error(p.display) == 0);
    CHECK(p.configured == true);
    CHECK(p.layout.width == p.width && p.layout.height == p.height);
    CHECK(p.layout.footer.y + p.layout.footer.h <= (double)p.height);
    CHECK(p.state.server_decorations == false);
    CHECK(p.has_pending_decoration_mode == false);
    CHECK(p.layout.close_btn.w > 0.0 && p.layout.close_btn.h > 0.0);
    CHECK(tr_panel_hit_test(&p.layout, &p.state, 0.0,
                            p.layout.close_btn.x + p.layout.close_btn.w * 0.5,
                            p.layout.close_btn.y + p.layout.close_btn.h * 0.5).kind == TR_HIT_CLOSE_BTN);
    CHECK(tr_panel_hit_test(&p.layout, &p.state, 0.0, 4.0, 23.0).kind == TR_HIT_HEADER_DRAG);

    pthread_mutex_lock(&srv.mu);
    CHECK(srv.get_decoration_calls == 1);
    CHECK(srv.deco_matched_toplevel == true);
    CHECK(srv.set_mode_calls == 1);
    CHECK(srv.last_requested_mode == ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE);
    CHECK(srv.ack_configure_calls >= 1);
    pthread_mutex_unlock(&srv.mu);

    tr_panel_wayland_destroy_window(&p);
    CHECK(p.toplevel_decoration == NULL);
    CHECK(p.xdg_toplevel == NULL);
    CHECK(wl_display_roundtrip(p.display) >= 0);
    CHECK(wl_display_get_error(p.display) == 0);

    pthread_mutex_lock(&srv.mu);
    CHECK(srv.deco_destroy_seq > 0);
    CHECK(srv.toplevel_destroy_seq > 0);
    CHECK(srv.deco_destroy_seq < srv.toplevel_destroy_seq);
    pthread_mutex_unlock(&srv.mu);

    tr_panel_wayland_disconnect(&p);
    CHECK(p.decoration_mgr == NULL);
    mock_panel_server_wait_disconnect(&srv);

    mock_panel_server_stop(&srv);
}

static void test_panel_server_enforced_ssd_mode(void) {
    mock_panel_server_t srv;
    memset(&srv, 0, sizeof(srv));
    srv.advertise_decoration = true;
    srv.configure_mode = ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE;
    mock_panel_server_start(&srv);

    CHECK(setenv("WAYLAND_DISPLAY", srv.sock_name, 1) == 0);

    tr_wl_panel_t p;
    memset(&p, 0, sizeof(p));
    CHECK(tr_panel_wayland_connect(&p));
    CHECK(p.decoration_mgr != NULL);
    tr_panel_compute_layout(p.width, p.height, &p.state, &p.layout);
    CHECK(p.layout.close_btn.w > 0.0);
    p.hovered = (tr_hit_t){ TR_HIT_CLOSE_BTN, -1 };
    p.pressed = (tr_hit_t){ TR_HIT_HEADER_DRAG, -1 };

    CHECK(tr_panel_wayland_create_window(&p));
    CHECK(p.toplevel_decoration != NULL);

    CHECK(wl_display_roundtrip(p.display) >= 0);
    CHECK(wl_display_roundtrip(p.display) >= 0);
    CHECK(wl_display_get_error(p.display) == 0);
    CHECK(p.configured == true);
    CHECK(p.state.server_decorations == true);
    CHECK(p.has_pending_decoration_mode == false);
    CHECK(p.hovered.kind == TR_HIT_NONE);
    CHECK(p.pressed.kind == TR_HIT_NONE);
    CHECK(p.layout.close_btn.w == 0.0 && p.layout.close_btn.h == 0.0);

    double old_close_x = (double)p.width - (double)TR_OUTER_MARGIN - 13.0;
    CHECK(tr_panel_hit_test(&p.layout, &p.state, 0.0, old_close_x, 23.0).kind == TR_HIT_NONE);
    CHECK(tr_panel_hit_test(&p.layout, &p.state, 0.0, 4.0, 23.0).kind == TR_HIT_NONE);
    CHECK(tr_panel_hit_test(&p.layout, &p.state, 0.0,
                            p.layout.tab_tailscale.x + p.layout.tab_tailscale.w * 0.5,
                            p.layout.tab_tailscale.y + p.layout.tab_tailscale.h * 0.5).kind == TR_HIT_TAB_TAILSCALE);
    CHECK(tr_panel_hit_test(&p.layout, &p.state, 0.0,
                            p.layout.tab_direct.x + p.layout.tab_direct.w * 0.5,
                            p.layout.tab_direct.y + p.layout.tab_direct.h * 0.5).kind == TR_HIT_TAB_DIRECT);

    pthread_mutex_lock(&srv.mu);
    CHECK(srv.get_decoration_calls == 1);
    CHECK(srv.set_mode_calls == 1);
    CHECK(srv.last_requested_mode == ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE);
    pthread_mutex_unlock(&srv.mu);

    tr_panel_wayland_destroy_window(&p);
    CHECK(wl_display_roundtrip(p.display) >= 0);
    CHECK(wl_display_get_error(p.display) == 0);

    tr_panel_wayland_disconnect(&p);
    mock_panel_server_wait_disconnect(&srv);
    mock_panel_server_stop(&srv);
}

static void test_panel_without_decoration_manager(void) {
    mock_panel_server_t srv;
    memset(&srv, 0, sizeof(srv));
    srv.advertise_decoration = false;
    mock_panel_server_start(&srv);

    CHECK(setenv("WAYLAND_DISPLAY", srv.sock_name, 1) == 0);

    tr_wl_panel_t p;
    memset(&p, 0, sizeof(p));
    CHECK(tr_panel_wayland_connect(&p));
    CHECK(p.decoration_mgr == NULL);
    CHECK(tr_panel_wayland_create_window(&p));
    CHECK(p.toplevel_decoration == NULL);

    CHECK(wl_display_roundtrip(p.display) >= 0);
    CHECK(wl_display_get_error(p.display) == 0);
    CHECK(p.configured == true);

    tr_panel_wayland_destroy_window(&p);
    CHECK(wl_display_roundtrip(p.display) >= 0);
    CHECK(wl_display_get_error(p.display) == 0);

    tr_panel_wayland_disconnect(&p);
    mock_panel_server_wait_disconnect(&srv);

    pthread_mutex_lock(&srv.mu);
    CHECK(srv.get_decoration_calls == 0);
    CHECK(srv.set_mode_calls == 0);
    CHECK(srv.deco_destroy_seq == 0);
    CHECK(srv.toplevel_destroy_seq > 0);
    pthread_mutex_unlock(&srv.mu);

    mock_panel_server_stop(&srv);
}

static void test_panel_fixed_size_and_oversized_configure(void) {
    mock_panel_server_t srv;
    memset(&srv, 0, sizeof(srv));
    srv.advertise_decoration = false;
    srv.configure_w = 1280;
    srv.configure_h = 800;
    mock_panel_server_start(&srv);

    CHECK(setenv("WAYLAND_DISPLAY", srv.sock_name, 1) == 0);

    tr_wl_panel_t p;
    memset(&p, 0, sizeof(p));
    CHECK(tr_panel_wayland_connect(&p));
    CHECK(tr_panel_wayland_create_window(&p));
    CHECK(wl_display_roundtrip(p.display) >= 0);
    CHECK(wl_display_roundtrip(p.display) >= 0);
    CHECK(wl_display_get_error(p.display) == 0);

    int expected_w = 0, expected_h = 0;
    tr_panel_preferred_size(&p.state, &expected_w, &expected_h);
    pthread_mutex_lock(&srv.mu);
    CHECK(strcmp(srv.last_app_id, "tailremote") == 0);
    CHECK(srv.last_min_w == expected_w && srv.last_max_w == expected_w);
    CHECK(srv.last_min_h == expected_h && srv.last_max_h == expected_h);
    pthread_mutex_unlock(&srv.mu);

    CHECK(p.width == 1280 && p.height == 800);
    CHECK(p.layout.width == 1280 && p.layout.height == 800);
    CHECK(p.layout.content_w == (double)TR_PANEL_MAX_W);
    CHECK(p.layout.content_h == (double)TR_PANEL_MAX_H);
    CHECK(p.layout.content_x > 0.0 && p.layout.content_y > 0.0);
    CHECK(tr_panel_hit_test(&p.layout, &p.state, 0.0,
                            p.layout.tab_direct.x + p.layout.tab_direct.w * 0.5,
                            p.layout.tab_direct.y + p.layout.tab_direct.h * 0.5).kind == TR_HIT_TAB_DIRECT);

    p.state.peer_count = 5;
    tr_panel_relayout(&p);
    CHECK(wl_display_roundtrip(p.display) >= 0);
    int grown_w = 0, grown_h = 0;
    tr_panel_preferred_size(&p.state, &grown_w, &grown_h);
    CHECK(grown_h > expected_h);
    pthread_mutex_lock(&srv.mu);
    CHECK(srv.last_min_w == grown_w && srv.last_max_w == grown_w);
    CHECK(srv.last_min_h == grown_h && srv.last_max_h == grown_h);
    pthread_mutex_unlock(&srv.mu);

    tr_panel_wayland_disconnect(&p);
    mock_panel_server_wait_disconnect(&srv);
    mock_panel_server_stop(&srv);
}

static void test_panel_floating_resize_with_content(void) {
    mock_panel_server_t srv;
    memset(&srv, 0, sizeof(srv));
    srv.configure_w = TR_PANEL_DEFAULT_W;
    srv.configure_h = TR_PANEL_MIN_H;
    mock_panel_server_start(&srv);

    CHECK(setenv("WAYLAND_DISPLAY", srv.sock_name, 1) == 0);

    tr_wl_panel_t p;
    memset(&p, 0, sizeof(p));
    CHECK(tr_panel_wayland_connect(&p));
    CHECK(tr_panel_wayland_create_window(&p));
    CHECK(wl_display_roundtrip(p.display) >= 0);
    CHECK(wl_display_roundtrip(p.display) >= 0);
    CHECK(!p.compositor_sized);
    CHECK(p.width == TR_PANEL_DEFAULT_W && p.height == TR_PANEL_MIN_H);
    CHECK(p.layout.height == p.height);
    CHECK(p.layout.footer.y + p.layout.footer.h <= (double)p.height);

    p.state.share_tab = TR_TAB_DIRECT;
    p.state.direct_enabled = true;
    p.state.peer_count = 4;
    tr_panel_relayout(&p);
    CHECK(wl_display_roundtrip(p.display) >= 0);
    int want_w = 0, want_h = 0;
    tr_panel_preferred_size(&p.state, &want_w, &want_h);
    CHECK(want_h > TR_PANEL_MIN_H);
    CHECK(p.width == want_w && p.height == want_h);
    CHECK(p.layout.height == want_h);
    CHECK(p.layout.footer.y + p.layout.footer.h <= (double)p.height);

    tr_panel_wayland_disconnect(&p);
    mock_panel_server_wait_disconnect(&srv);
    mock_panel_server_stop(&srv);
}

static void test_panel_portal_theme_selection(void) {
    CHECK(tr_panel_detect_desktop_env("KDE", NULL) == TR_DESKTOP_KDE);
    CHECK(tr_panel_detect_desktop_env("KDE", "stale-hypr") == TR_DESKTOP_KDE);
    CHECK(tr_panel_detect_desktop_env("ubuntu:GNOME", NULL) == TR_DESKTOP_GNOME);
    CHECK(tr_panel_detect_desktop_env("Hyprland", NULL) == TR_DESKTOP_OMARCHY_HYPR);
    CHECK(tr_panel_detect_desktop_env("sway", NULL) == TR_DESKTOP_OTHER);
    CHECK(tr_panel_detect_desktop_env(NULL, "hypr-sig") == TR_DESKTOP_OMARCHY_HYPR);

    tr_omarchy_theme_t t;
    tr_palette_t pal;
    tr_portal_appearance_t portal;

    memset(&portal, 0, sizeof(portal));
    portal.has_color_scheme = true;
    portal.color_scheme = 2u;
    portal.has_accent = true;
    portal.accent_r = 0.20;
    portal.accent_g = 0.45;
    portal.accent_b = 0.85;
    tr_panel_theme_from_portal(TR_DESKTOP_KDE, &portal, &t);
    tr_panel_build_palette(&t, &pal);
    CHECK(t.detected && pal.is_light);
    CHECK(strcmp(t.bg, "#F5F6F8") == 0);
    CHECK(strcmp(t.accent, "#3373D9") == 0);

    memset(&portal, 0, sizeof(portal));
    portal.has_color_scheme = true;
    portal.color_scheme = 0u;
    tr_panel_theme_from_portal(TR_DESKTOP_GNOME, &portal, &t);
    tr_panel_build_palette(&t, &pal);
    CHECK(t.detected && pal.is_light);

    tr_panel_theme_from_portal(TR_DESKTOP_OTHER, &portal, &t);
    tr_panel_build_palette(&t, &pal);
    CHECK(!t.detected && !pal.is_light);

    memset(&portal, 0, sizeof(portal));
    portal.has_color_scheme = true;
    portal.color_scheme = 1u;
    portal.has_accent = true;
    portal.accent_r = 0.24;
    portal.accent_g = 0.68;
    portal.accent_b = 0.91;
    tr_panel_theme_from_portal(TR_DESKTOP_KDE, &portal, &t);
    tr_panel_build_palette(&t, &pal);
    CHECK(t.detected && !pal.is_light);
    CHECK(strcmp(t.accent, "#3DADE8") == 0);

    portal.color_scheme = 2u;
    portal.accent_r = 1.0;
    portal.accent_g = 1.0;
    portal.accent_b = 1.0;
    tr_panel_theme_from_portal(TR_DESKTOP_KDE, &portal, &t);
    CHECK(strcmp(t.accent, "#1D6CE0") == 0);
}

int main(void) {
    char tmpdir[] = "/tmp/tr_wl_panel_csd_XXXXXX";
    CHECK(mkdtemp(tmpdir) != NULL);
    CHECK(setenv("XDG_RUNTIME_DIR", tmpdir, 1) == 0);

    test_panel_requests_client_side_decoration();
    test_panel_server_enforced_ssd_mode();
    test_panel_without_decoration_manager();
    test_panel_fixed_size_and_oversized_configure();
    test_panel_floating_resize_with_content();
    test_panel_portal_theme_selection();

    rmdir(tmpdir);
    printf("test_wl_panel_csd: PASS\n");
    return 0;
}
