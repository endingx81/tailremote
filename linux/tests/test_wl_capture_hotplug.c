#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "capture/tr_capture_internal.h"
#include "wlr-screencopy-unstable-v1-server-protocol.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/stat.h>
#include <unistd.h>
#include <wayland-server.h>

extern int wl_display_roundtrip(struct wl_display *display);

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

typedef struct {
    char name[32];
    int32_t refresh_mhz;
    int id_tag;
} mock_out_t;

typedef struct {
    struct wl_display *display;
    struct wl_event_loop *loop;
    struct wl_event_source *cmd_src;
    struct wl_global *out_global;
    struct wl_global *out_global2;
    struct wl_global *sc_global;
    int cmd_fd;
    pthread_t thread;
    pthread_mutex_t mu;
    pthread_cond_t cv;

    mock_out_t current_out;
    mock_out_t second_out;
    int pending_cmd; /* 0=none, 1=remove_out, 2=add_out, 3=stop, 4=add_out2, 5=remove_out2 */
    bool cmd_done;

    atomic_int capture_count;
    atomic_int last_captured_tag;
    atomic_int frame_destroyed_count;
    atomic_int output_released_count;

    char sock_name[128];
} mock_server_t;

static void output_release(struct wl_client *client, struct wl_resource *resource) {
    (void)client;
    mock_server_t *srv = (mock_server_t *)wl_resource_get_user_data(resource);
    if (srv) {
        atomic_fetch_add(&srv->output_released_count, 1);
    }
    wl_resource_destroy(resource);
}

static const struct wl_output_interface k_out_impl = {
    .release = output_release,
};

static void bind_output_spec(struct wl_client *client, mock_server_t *srv,
                             const mock_out_t *spec, uint32_t version, uint32_t id) {
    struct wl_resource *res = wl_resource_create(client, &wl_output_interface, (int)version, id);
    if (!res) {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(res, &k_out_impl, srv, NULL);
    wl_output_send_geometry(res, 0, 0, 500, 300, WL_OUTPUT_SUBPIXEL_UNKNOWN,
                            "Test", "Mock", WL_OUTPUT_TRANSFORM_NORMAL);
    wl_output_send_mode(res, WL_OUTPUT_MODE_CURRENT | WL_OUTPUT_MODE_PREFERRED,
                        1920, 1080, spec->refresh_mhz);
    if (version >= WL_OUTPUT_NAME_SINCE_VERSION) {
        wl_output_send_name(res, spec->name);
    }
    if (version >= WL_OUTPUT_DONE_SINCE_VERSION) {
        wl_output_send_done(res);
    }
}

static void bind_output(struct wl_client *client, void *data, uint32_t version, uint32_t id) {
    mock_server_t *srv = (mock_server_t *)data;
    bind_output_spec(client, srv, &srv->current_out, version, id);
}

static void bind_output2(struct wl_client *client, void *data, uint32_t version, uint32_t id) {
    mock_server_t *srv = (mock_server_t *)data;
    bind_output_spec(client, srv, &srv->second_out, version, id);
}

static void sc_frame_copy(struct wl_client *client, struct wl_resource *resource,
                          struct wl_resource *buffer) {
    (void)client; (void)resource; (void)buffer;
}

static void sc_frame_destroy(struct wl_client *client, struct wl_resource *resource) {
    (void)client;
    wl_resource_destroy(resource);
}

static void sc_frame_copy_with_damage(struct wl_client *client, struct wl_resource *resource,
                                      struct wl_resource *buffer) {
    (void)client; (void)resource; (void)buffer;
}

static const struct zwlr_screencopy_frame_v1_interface k_sc_frame_impl = {
    .copy = sc_frame_copy,
    .destroy = sc_frame_destroy,
    .copy_with_damage = sc_frame_copy_with_damage,
};

static void sc_frame_on_destroy(struct wl_resource *resource) {
    mock_server_t *srv = (mock_server_t *)wl_resource_get_user_data(resource);
    if (srv) {
        atomic_fetch_add(&srv->frame_destroyed_count, 1);
    }
}

static void sc_capture_output(struct wl_client *client, struct wl_resource *resource,
                              uint32_t frame_id, int32_t overlay_cursor,
                              struct wl_resource *output) {
    (void)overlay_cursor; (void)output;
    mock_server_t *srv = (mock_server_t *)wl_resource_get_user_data(resource);
    uint32_t ver = (uint32_t)wl_resource_get_version(resource);
    struct wl_resource *fres = wl_resource_create(
        client, &zwlr_screencopy_frame_v1_interface, (int)ver, frame_id);
    if (!fres) {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(fres, &k_sc_frame_impl, srv, sc_frame_on_destroy);
    atomic_store(&srv->last_captured_tag, srv->current_out.id_tag);
    atomic_fetch_add(&srv->capture_count, 1);
}

static void sc_capture_output_region(struct wl_client *client, struct wl_resource *resource,
                                     uint32_t frame_id, int32_t overlay_cursor,
                                     struct wl_resource *output,
                                     int32_t x, int32_t y, int32_t w, int32_t h) {
    (void)x; (void)y; (void)w; (void)h;
    sc_capture_output(client, resource, frame_id, overlay_cursor, output);
}

static void sc_mgr_destroy(struct wl_client *client, struct wl_resource *resource) {
    (void)client;
    wl_resource_destroy(resource);
}

static const struct zwlr_screencopy_manager_v1_interface k_sc_mgr_impl = {
    .capture_output = sc_capture_output,
    .capture_output_region = sc_capture_output_region,
    .destroy = sc_mgr_destroy,
};

static void bind_sc_mgr(struct wl_client *client, void *data, uint32_t version, uint32_t id) {
    mock_server_t *srv = (mock_server_t *)data;
    struct wl_resource *res = wl_resource_create(
        client, &zwlr_screencopy_manager_v1_interface, (int)version, id);
    if (!res) {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(res, &k_sc_mgr_impl, srv, NULL);
}

static int on_cmd_fd(int fd, uint32_t mask, void *data) {
    (void)mask;
    mock_server_t *srv = (mock_server_t *)data;
    uint64_t val = 0;
    ssize_t ign = read(fd, &val, sizeof(val));
    (void)ign;

    pthread_mutex_lock(&srv->mu);
    int cmd = srv->pending_cmd;
    srv->pending_cmd = 0;
    if (cmd == 1) {
        if (srv->out_global) {
            wl_global_destroy(srv->out_global);
            srv->out_global = NULL;
        }
        wl_display_flush_clients(srv->display);
    } else if (cmd == 2) {
        srv->out_global = wl_global_create(srv->display, &wl_output_interface, 4, srv, bind_output);
        wl_display_flush_clients(srv->display);
    } else if (cmd == 3) {
        wl_display_terminate(srv->display);
    } else if (cmd == 4) {
        srv->out_global2 = wl_global_create(srv->display, &wl_output_interface, 4, srv, bind_output2);
        wl_display_flush_clients(srv->display);
    } else if (cmd == 5) {
        if (srv->out_global2) {
            wl_global_destroy(srv->out_global2);
            srv->out_global2 = NULL;
        }
        wl_display_flush_clients(srv->display);
    }
    srv->cmd_done = true;
    pthread_cond_signal(&srv->cv);
    pthread_mutex_unlock(&srv->mu);
    return 0;
}

static void *server_thread_main(void *arg) {
    mock_server_t *srv = (mock_server_t *)arg;
    wl_display_run(srv->display);
    return NULL;
}

static void server_run_cmd(mock_server_t *srv, int cmd) {
    pthread_mutex_lock(&srv->mu);
    srv->pending_cmd = cmd;
    srv->cmd_done = false;
    uint64_t one = 1;
    ssize_t ign = write(srv->cmd_fd, &one, sizeof(one));
    (void)ign;
    while (!srv->cmd_done) {
        pthread_cond_wait(&srv->cv, &srv->mu);
    }
    pthread_mutex_unlock(&srv->mu);
}

int main(void) {
    char xdg_dir[] = "/tmp/tr-wl-hotplug-XXXXXX";
    CHECK(mkdtemp(xdg_dir) != NULL);
    CHECK(chmod(xdg_dir, 0700) == 0);
    CHECK(setenv("XDG_RUNTIME_DIR", xdg_dir, 1) == 0);
    unsetenv("HYPRLAND_INSTANCE_SIGNATURE");

    mock_server_t srv;
    memset(&srv, 0, sizeof(srv));
    pthread_mutex_init(&srv.mu, NULL);
    pthread_cond_init(&srv.cv, NULL);
    srv.cmd_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    CHECK(srv.cmd_fd >= 0);

    srv.display = wl_display_create();
    CHECK(srv.display != NULL);
    CHECK(wl_display_init_shm(srv.display) == 0);
    srv.loop = wl_display_get_event_loop(srv.display);
    srv.cmd_src = wl_event_loop_add_fd(srv.loop, srv.cmd_fd, WL_EVENT_READABLE, on_cmd_fd, &srv);
    CHECK(srv.cmd_src != NULL);

    snprintf(srv.current_out.name, sizeof(srv.current_out.name), "DP-1");
    srv.current_out.refresh_mhz = 60000;
    srv.current_out.id_tag = 1;
    srv.out_global = wl_global_create(srv.display, &wl_output_interface, 4, &srv, bind_output);
    srv.sc_global = wl_global_create(srv.display, &zwlr_screencopy_manager_v1_interface, 3, &srv, bind_sc_mgr);
    CHECK(srv.out_global && srv.sc_global);

    const char *sock = wl_display_add_socket_auto(srv.display);
    CHECK(sock != NULL);
    snprintf(srv.sock_name, sizeof(srv.sock_name), "%s", sock);
    CHECK(setenv("WAYLAND_DISPLAY", srv.sock_name, 1) == 0);
    CHECK(pthread_create(&srv.thread, NULL, server_thread_main, &srv) == 0);

    tr_capture_t cap;
    memset(&cap, 0, sizeof(cap));
    for (int i = 0; i < TR_BUF_SLOTS; i++) {
        cap.bufs[i].fd = -1;
        cap.dmabufs[i].fd = -1;
    }
    cap.drm_fd = -1;
    atomic_init(&cap.dmabuf_disabled, true);
    atomic_init(&cap.show_cursor, false);
    snprintf(cap.display_id, sizeof(cap.display_id), "DP-1");

    CHECK(tr_capture_open_wayland(&cap));
    CHECK(cap.target_output != NULL);
    CHECK(cap.output_count == 1);
    CHECK(strcmp(cap.target_output_name, "DP-1") == 0);
    CHECK(cap.monitor_hz == 60);

    /* Start initial screencopy frame on DP-1 */
    tr_capture_start_frame(&cap);
    CHECK(cap.active_frame != NULL);
    CHECK(wl_display_roundtrip(cap.dpy) >= 0);
    CHECK(atomic_load(&srv.capture_count) == 1);
    CHECK(atomic_load(&srv.last_captured_tag) == 1);

    /* Remove DP-1 while frame is pending -> clears target_output and destroys active_frame */
    server_run_cmd(&srv, 1);
    CHECK(wl_display_roundtrip(cap.dpy) >= 0);
    CHECK(cap.target_output == NULL);
    CHECK(cap.active_frame == NULL);
    CHECK(cap.output_count == 0);
    CHECK(wl_display_roundtrip(cap.dpy) >= 0);
    CHECK(atomic_load(&srv.frame_destroyed_count) == 1);
    CHECK(atomic_load(&srv.output_released_count) == 1);

    /* Reconnect DP-1 at 120 Hz -> automatically rebinds target_output and restarts capture */
    snprintf(srv.current_out.name, sizeof(srv.current_out.name), "DP-1");
    srv.current_out.refresh_mhz = 120000;
    srv.current_out.id_tag = 2;
    server_run_cmd(&srv, 2);
    CHECK(wl_display_roundtrip(cap.dpy) >= 0); /* registry global -> bind wl_output */
    CHECK(wl_display_roundtrip(cap.dpy) >= 0); /* wl_output name/mode/done -> rebind + start_frame */
    CHECK(wl_display_roundtrip(cap.dpy) >= 0); /* capture_output delivered to server */
    CHECK(cap.target_output != NULL);
    CHECK(cap.output_count == 1);
    CHECK(cap.monitor_hz == 120);
    CHECK(cap.active_frame != NULL);
    CHECK(atomic_load(&srv.capture_count) == 2);
    CHECK(atomic_load(&srv.last_captured_tag) == 2);

    /* Remove DP-1 and add HDMI-A-1 -> falls back to replacement output */
    server_run_cmd(&srv, 1);
    CHECK(wl_display_roundtrip(cap.dpy) >= 0);
    CHECK(cap.target_output == NULL);
    CHECK(cap.active_frame == NULL);

    snprintf(srv.current_out.name, sizeof(srv.current_out.name), "HDMI-A-1");
    srv.current_out.refresh_mhz = 75000;
    srv.current_out.id_tag = 3;
    server_run_cmd(&srv, 2);
    CHECK(wl_display_roundtrip(cap.dpy) >= 0);
    CHECK(wl_display_roundtrip(cap.dpy) >= 0);
    CHECK(wl_display_roundtrip(cap.dpy) >= 0);
    CHECK(cap.target_output != NULL);
    CHECK(strcmp(cap.target_output_name, "HDMI-A-1") == 0);
    CHECK(cap.monitor_hz == 75);
    CHECK(cap.active_frame != NULL);
    CHECK(atomic_load(&srv.capture_count) == 3);
    CHECK(atomic_load(&srv.last_captured_tag) == 3);

    /* Multi-monitor: add DP-2 while HDMI-A-1 is active, then remove HDMI-A-1.
     * Capture must immediately rebind to already-connected DP-2 without waiting for new events. */
    snprintf(srv.second_out.name, sizeof(srv.second_out.name), "DP-2");
    srv.second_out.refresh_mhz = 144000;
    srv.second_out.id_tag = 4;
    server_run_cmd(&srv, 4);
    CHECK(wl_display_roundtrip(cap.dpy) >= 0); /* registry global -> bind DP-2 */
    CHECK(wl_display_roundtrip(cap.dpy) >= 0); /* DP-2 name/mode/done */
    CHECK(cap.output_count == 2);
    CHECK(strcmp(cap.target_output_name, "HDMI-A-1") == 0);

    server_run_cmd(&srv, 1); /* remove active HDMI-A-1 */
    CHECK(wl_display_roundtrip(cap.dpy) >= 0); /* global_remove -> immediate rebind to DP-2 */
    CHECK(wl_display_roundtrip(cap.dpy) >= 0); /* capture_output delivered to server */
    CHECK(cap.target_output != NULL);
    CHECK(cap.output_count == 1);
    CHECK(strcmp(cap.target_output_name, "DP-2") == 0);
    CHECK(cap.monitor_hz == 144);
    CHECK(cap.active_frame != NULL);
    CHECK(atomic_load(&srv.capture_count) == 4);

    tr_capture_close_wayland(&cap);
    server_run_cmd(&srv, 3);
    pthread_join(srv.thread, NULL);

    if (srv.out_global) wl_global_destroy(srv.out_global);
    if (srv.out_global2) wl_global_destroy(srv.out_global2);
    if (srv.sc_global) wl_global_destroy(srv.sc_global);
    wl_event_source_remove(srv.cmd_src);
    wl_display_destroy(srv.display);
    close(srv.cmd_fd);
    pthread_cond_destroy(&srv.cv);
    pthread_mutex_destroy(&srv.mu);

    char sock_path[256];
    snprintf(sock_path, sizeof(sock_path), "%s/%s", xdg_dir, srv.sock_name);
    unlink(sock_path);
    snprintf(sock_path, sizeof(sock_path), "%s/%s.lock", xdg_dir, srv.sock_name);
    unlink(sock_path);
    rmdir(xdg_dir);

    printf("test_wl_capture_hotplug: OK\n");
    return 0;
}
