#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "tr_capture.h"
#include "xdg-output-unstable-v1-server-protocol.h"

#include <math.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/stat.h>
#include <unistd.h>
#include <wayland-server.h>

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

typedef struct {
    int32_t geom_x;
    int32_t geom_y;
    int32_t transform;
    int32_t mode_w;
    int32_t mode_h;
    int32_t refresh_mhz;
    int32_t int_scale;
    int32_t logical_x;
    int32_t logical_y;
    int32_t logical_w;
    int32_t logical_h;
    char make[32];
    char model[32];
    char wl_name[32];
    char wl_desc[64];
    char xdg_name[32];
    char xdg_desc[64];
    uint32_t wl_output_ver;
} mock_output_spec_t;

typedef struct {
    struct wl_display *display;
    struct wl_event_loop *loop;
    struct wl_event_source *stop_src;
    struct wl_global *out_globals[4];
    struct wl_global *xdg_mgr_global;
    int stop_fd;
    pthread_t thread;
    mock_output_spec_t specs[4];
    int spec_count;
    bool enable_xdg_output;
    char sock_name[128];
} mock_wl_server_t;

static void output_release_req(struct wl_client *client, struct wl_resource *resource) {
    (void)client;
    wl_resource_destroy(resource);
}

static const struct wl_output_interface k_output_impl = {
    .release = output_release_req,
};

static void bind_mock_output(struct wl_client *client, void *data,
                             uint32_t version, uint32_t id) {
    const mock_output_spec_t *spec = (const mock_output_spec_t *)data;
    struct wl_resource *res = wl_resource_create(client, &wl_output_interface, (int)version, id);
    if (!res) {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(res, &k_output_impl, (void *)spec, NULL);
    wl_output_send_geometry(res, spec->geom_x, spec->geom_y, 500, 300,
                            WL_OUTPUT_SUBPIXEL_UNKNOWN,
                            spec->make, spec->model, spec->transform);
    wl_output_send_mode(res, WL_OUTPUT_MODE_CURRENT | WL_OUTPUT_MODE_PREFERRED,
                        spec->mode_w, spec->mode_h, spec->refresh_mhz);
    if (version >= WL_OUTPUT_SCALE_SINCE_VERSION) {
        wl_output_send_scale(res, spec->int_scale);
    }
    if (version >= WL_OUTPUT_NAME_SINCE_VERSION && spec->wl_name[0]) {
        wl_output_send_name(res, spec->wl_name);
    }
    if (version >= WL_OUTPUT_DESCRIPTION_SINCE_VERSION && spec->wl_desc[0]) {
        wl_output_send_description(res, spec->wl_desc);
    }
    if (version >= WL_OUTPUT_DONE_SINCE_VERSION) {
        wl_output_send_done(res);
    }
}

static void xdg_output_destroy_req(struct wl_client *client, struct wl_resource *resource) {
    (void)client;
    wl_resource_destroy(resource);
}

static const struct zxdg_output_v1_interface k_xdg_output_impl = {
    .destroy = xdg_output_destroy_req,
};

static void xdg_mgr_destroy_req(struct wl_client *client, struct wl_resource *resource) {
    (void)client;
    wl_resource_destroy(resource);
}

static void xdg_mgr_get_xdg_output_req(struct wl_client *client, struct wl_resource *resource,
                                       uint32_t id, struct wl_resource *output_res) {
    const mock_output_spec_t *spec = (const mock_output_spec_t *)wl_resource_get_user_data(output_res);
    uint32_t ver = (uint32_t)wl_resource_get_version(resource);
    struct wl_resource *xo = wl_resource_create(client, &zxdg_output_v1_interface, (int)ver, id);
    if (!xo) {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(xo, &k_xdg_output_impl, NULL, NULL);
    zxdg_output_v1_send_logical_position(xo, spec->logical_x, spec->logical_y);
    zxdg_output_v1_send_logical_size(xo, spec->logical_w, spec->logical_h);
    if (ver >= ZXDG_OUTPUT_V1_NAME_SINCE_VERSION && spec->xdg_name[0]) {
        zxdg_output_v1_send_name(xo, spec->xdg_name);
    }
    if (ver >= ZXDG_OUTPUT_V1_DESCRIPTION_SINCE_VERSION && spec->xdg_desc[0]) {
        zxdg_output_v1_send_description(xo, spec->xdg_desc);
    }
    if (ver < 3u) {
        zxdg_output_v1_send_done(xo);
    }
}

static const struct zxdg_output_manager_v1_interface k_xdg_mgr_impl = {
    .destroy = xdg_mgr_destroy_req,
    .get_xdg_output = xdg_mgr_get_xdg_output_req,
};

static void bind_mock_xdg_mgr(struct wl_client *client, void *data,
                              uint32_t version, uint32_t id) {
    (void)data;
    struct wl_resource *res = wl_resource_create(
        client, &zxdg_output_manager_v1_interface, (int)version, id);
    if (!res) {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(res, &k_xdg_mgr_impl, NULL, NULL);
}

static int on_stop_event(int fd, uint32_t mask, void *data) {
    (void)mask;
    mock_wl_server_t *srv = (mock_wl_server_t *)data;
    uint64_t val = 0;
    ssize_t ign = read(fd, &val, sizeof(val));
    (void)ign;
    wl_display_terminate(srv->display);
    return 0;
}

static void *server_thread_main(void *arg) {
    mock_wl_server_t *srv = (mock_wl_server_t *)arg;
    wl_display_run(srv->display);
    return NULL;
}

static void mock_wl_server_start(mock_wl_server_t *srv) {
    srv->display = wl_display_create();
    CHECK(srv->display != NULL);

    const char *sock = wl_display_add_socket_auto(srv->display);
    CHECK(sock != NULL);
    snprintf(srv->sock_name, sizeof(srv->sock_name), "%s", sock);

    srv->loop = wl_display_get_event_loop(srv->display);
    srv->stop_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    CHECK(srv->stop_fd >= 0);
    srv->stop_src = wl_event_loop_add_fd(srv->loop, srv->stop_fd, WL_EVENT_READABLE,
                                         on_stop_event, srv);
    CHECK(srv->stop_src != NULL);

    for (int i = 0; i < srv->spec_count; ++i) {
        uint32_t ver = srv->specs[i].wl_output_ver ? srv->specs[i].wl_output_ver : 4u;
        srv->out_globals[i] = wl_global_create(
            srv->display, &wl_output_interface, (int)ver, &srv->specs[i], bind_mock_output);
        CHECK(srv->out_globals[i] != NULL);
    }
    if (srv->enable_xdg_output) {
        srv->xdg_mgr_global = wl_global_create(
            srv->display, &zxdg_output_manager_v1_interface, 3, srv, bind_mock_xdg_mgr);
        CHECK(srv->xdg_mgr_global != NULL);
    }

    CHECK(pthread_create(&srv->thread, NULL, server_thread_main, srv) == 0);
}

static void mock_wl_server_stop(mock_wl_server_t *srv) {
    uint64_t one = 1;
    ssize_t ign = write(srv->stop_fd, &one, sizeof(one));
    (void)ign;
    pthread_join(srv->thread, NULL);

    if (srv->xdg_mgr_global) wl_global_destroy(srv->xdg_mgr_global);
    for (int i = 0; i < srv->spec_count; ++i) {
        if (srv->out_globals[i]) wl_global_destroy(srv->out_globals[i]);
    }
    wl_event_source_remove(srv->stop_src);
    close(srv->stop_fd);
    wl_display_destroy(srv->display);
}

static void write_trap_hyprctl(const char *bin_dir, const char *trap_path) {
    char script_path[512];
    snprintf(script_path, sizeof(script_path), "%s/hyprctl", bin_dir);
    FILE *f = fopen(script_path, "w");
    CHECK(f != NULL);
    fprintf(f,
            "#!/bin/sh\n"
            "echo \"$*\" >> \"%s\"\n"
            "exit 1\n",
            trap_path);
    fclose(f);
    CHECK(chmod(script_path, 0755) == 0);
}

static void test_wlroots_enumeration_and_no_hyprctl(const char *tmpdir, const char *trap_path) {
    mock_wl_server_t srv;
    memset(&srv, 0, sizeof(srv));
    srv.enable_xdg_output = true;
    srv.spec_count = 2;

    srv.specs[0].geom_x = 0;
    srv.specs[0].geom_y = 0;
    srv.specs[0].transform = WL_OUTPUT_TRANSFORM_NORMAL;
    srv.specs[0].mode_w = 2560;
    srv.specs[0].mode_h = 1440;
    srv.specs[0].refresh_mhz = 143998;
    srv.specs[0].int_scale = 2;
    srv.specs[0].logical_x = 0;
    srv.specs[0].logical_y = 0;
    srv.specs[0].logical_w = 1707;
    srv.specs[0].logical_h = 960;
    snprintf(srv.specs[0].make, sizeof(srv.specs[0].make), "Dell");
    snprintf(srv.specs[0].model, sizeof(srv.specs[0].model), "U2723QE");
    snprintf(srv.specs[0].wl_name, sizeof(srv.specs[0].wl_name), "DP-1");
    snprintf(srv.specs[0].wl_desc, sizeof(srv.specs[0].wl_desc), "Dell U2723QE (DP-1)");
    srv.specs[0].wl_output_ver = 4;

    srv.specs[1].geom_x = 2560;
    srv.specs[1].geom_y = 0;
    srv.specs[1].transform = WL_OUTPUT_TRANSFORM_90;
    srv.specs[1].mode_w = 1920;
    srv.specs[1].mode_h = 1080;
    srv.specs[1].refresh_mhz = 60000;
    srv.specs[1].int_scale = 1;
    srv.specs[1].logical_x = 1707;
    srv.specs[1].logical_y = 0;
    srv.specs[1].logical_w = 1080;
    srv.specs[1].logical_h = 1920;
    snprintf(srv.specs[1].make, sizeof(srv.specs[1].make), "LG");
    snprintf(srv.specs[1].model, sizeof(srv.specs[1].model), "27GP850");
    snprintf(srv.specs[1].wl_name, sizeof(srv.specs[1].wl_name), "HDMI-A-1");
    snprintf(srv.specs[1].wl_desc, sizeof(srv.specs[1].wl_desc), "LG 27GP850 (HDMI-A-1)");
    srv.specs[1].wl_output_ver = 4;

    mock_wl_server_start(&srv);
    CHECK(setenv("WAYLAND_DISPLAY", srv.sock_name, 1) == 0);
    unsetenv("HYPRLAND_INSTANCE_SIGNATURE");
    unlink(trap_path);

    tr_display_t list[8];
    int n = tr_capture_list_displays(list, 8);
    CHECK(n == 2);

    CHECK(strcmp(list[0].id, "DP-1") == 0);
    CHECK(strcmp(list[0].name, "Dell U2723QE (DP-1)") == 0);
    CHECK(list[0].x == 0 && list[0].y == 0);
    CHECK(list[0].width == 2560 && list[0].height == 1440);
    CHECK(list[0].refresh_hz == 144);
    CHECK(fabsf(list[0].scale - (2560.0f / 1707.0f)) < 0.01f);
    CHECK(list[0].primary == true);
    CHECK(list[0].headless == false);

    CHECK(strcmp(list[1].id, "HDMI-A-1") == 0);
    CHECK(strcmp(list[1].name, "LG 27GP850 (HDMI-A-1)") == 0);
    CHECK(list[1].x == 1707 && list[1].y == 0);
    CHECK(list[1].width == 1080 && list[1].height == 1920);
    CHECK(list[1].refresh_hz == 60);
    CHECK(fabsf(list[1].scale - 1.0f) < 0.01f);
    CHECK(list[1].primary == false);
    CHECK(list[1].headless == false);

    char out_name[64] = {0};
    bool created = true;
    CHECK(tr_capture_ensure_headless(1920, 1080, 60, 1.0f, out_name, sizeof(out_name), &created) == -1);
    CHECK(created == false);
    CHECK(tr_capture_remove_headless("TAILREMOTE") == -1);
    CHECK(access(trap_path, F_OK) != 0);

    mock_wl_server_stop(&srv);
    (void)tmpdir;
}

static void test_wl_output_v3_without_xdg_output(const char *trap_path) {
    mock_wl_server_t srv;
    memset(&srv, 0, sizeof(srv));
    srv.enable_xdg_output = false;
    srv.spec_count = 1;

    srv.specs[0].geom_x = 100;
    srv.specs[0].geom_y = 200;
    srv.specs[0].transform = WL_OUTPUT_TRANSFORM_NORMAL;
    srv.specs[0].mode_w = 1920;
    srv.specs[0].mode_h = 1080;
    srv.specs[0].refresh_mhz = 60000;
    srv.specs[0].int_scale = 2;
    snprintf(srv.specs[0].make, sizeof(srv.specs[0].make), "BOE");
    snprintf(srv.specs[0].model, sizeof(srv.specs[0].model), "Panel");
    srv.specs[0].wl_output_ver = 3;

    mock_wl_server_start(&srv);
    CHECK(setenv("WAYLAND_DISPLAY", srv.sock_name, 1) == 0);
    unsetenv("HYPRLAND_INSTANCE_SIGNATURE");
    unlink(trap_path);

    tr_display_t list[4];
    int n = tr_capture_list_displays(list, 4);
    CHECK(n == 1);
    CHECK(strncmp(list[0].id, "wl_output-", 10) == 0);
    CHECK(strcmp(list[0].name, "BOE Panel") == 0);
    CHECK(list[0].x == 100 && list[0].y == 200);
    CHECK(list[0].width == 1920 && list[0].height == 1080);
    CHECK(list[0].refresh_hz == 60);
    CHECK(fabsf(list[0].scale - 2.0f) < 0.01f);
    CHECK(list[0].primary == true);
    CHECK(access(trap_path, F_OK) != 0);

    mock_wl_server_stop(&srv);
}

int main(void) {
    char tmpdir[] = "/tmp/tr_wl_disp_test_XXXXXX";
    CHECK(mkdtemp(tmpdir) != NULL);

    char trap_path[512];
    snprintf(trap_path, sizeof(trap_path), "%s/hyprctl.called", tmpdir);
    write_trap_hyprctl(tmpdir, trap_path);

    const char *old_path = getenv("PATH");
    char new_path[2048];
    snprintf(new_path, sizeof(new_path), "%s:%s", tmpdir, old_path ? old_path : "/usr/bin:/bin");
    CHECK(setenv("PATH", new_path, 1) == 0);
    CHECK(setenv("XDG_RUNTIME_DIR", tmpdir, 1) == 0);

    test_wlroots_enumeration_and_no_hyprctl(tmpdir, trap_path);
    test_wl_output_v3_without_xdg_output(trap_path);

    char script_path[512];
    snprintf(script_path, sizeof(script_path), "%s/hyprctl", tmpdir);
    unlink(script_path);
    unlink(trap_path);
    rmdir(tmpdir);

    printf("test_wl_displays: PASS\n");
    return 0;
}
