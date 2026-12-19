#include "test_wl_panel_mock.h"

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

static void test_panel_fractional_scale_math(void) {
    int pw = 0, ph = 0;
    double sx = 0.0, sy = 0.0;
    bool use_vp = false;

    /* 125% (150/120) */
    tr_panel_compute_buffer_size(460, 532, 1, 150U, true, &pw, &ph, &sx, &sy, &use_vp);
    CHECK(use_vp && pw == 575 && ph == 665);
    CHECK(fabs(sx - 1.25) < 1e-9 && fabs(sy - 1.25) < 1e-9);

    /* 150% (180/120) */
    tr_panel_compute_buffer_size(460, 532, 1, 180U, true, &pw, &ph, &sx, &sy, &use_vp);
    CHECK(use_vp && pw == 690 && ph == 798);
    CHECK(fabs(sx - 1.5) < 1e-9 && fabs(sy - 1.5) < 1e-9);

    /* 175% (210/120) */
    tr_panel_compute_buffer_size(460, 532, 1, 210U, true, &pw, &ph, &sx, &sy, &use_vp);
    CHECK(use_vp && pw == 805 && ph == 931);
    CHECK(fabs(sx - 1.75) < 1e-9 && fabs(sy - 1.75) < 1e-9);

    /* 200% (240/120) */
    tr_panel_compute_buffer_size(460, 532, 1, 240U, true, &pw, &ph, &sx, &sy, &use_vp);
    CHECK(use_vp && pw == 920 && ph == 1064);
    CHECK(fabs(sx - 2.0) < 1e-9 && fabs(sy - 2.0) < 1e-9);

    /* Rounding boundary: 461x533 at 125% -> 576x666, exact buffer-to-logical ratio */
    tr_panel_compute_buffer_size(461, 533, 1, 150U, true, &pw, &ph, &sx, &sy, &use_vp);
    CHECK(use_vp && pw == 576 && ph == 666);
    CHECK(fabs(sx * 461.0 - 576.0) < 1e-9 && fabs(sy * 533.0 - 666.0) < 1e-9);

    /* Fallback to integer scale when scale_120 == 0 */
    tr_panel_compute_buffer_size(460, 532, 2, 0U, true, &pw, &ph, &sx, &sy, &use_vp);
    CHECK(!use_vp && pw == 920 && ph == 1064);
    CHECK(fabs(sx - 2.0) < 1e-9 && fabs(sy - 2.0) < 1e-9);

    /* Fallback to integer scale when viewport is unavailable */
    tr_panel_compute_buffer_size(460, 532, 2, 180U, false, &pw, &ph, &sx, &sy, &use_vp);
    CHECK(!use_vp && pw == 920 && ph == 1064);
    CHECK(fabs(sx - 2.0) < 1e-9 && fabs(sy - 2.0) < 1e-9);

    /* Cursor buffer_scale divisibility guard */
    CHECK(tr_panel_cursor_applied_scale(13U, 16U, 2) == 1);
    CHECK(tr_panel_cursor_applied_scale(16U, 13U, 2) == 1);
    CHECK(tr_panel_cursor_applied_scale(48U, 48U, 2) == 2);
    CHECK(tr_panel_cursor_applied_scale(72U, 72U, 3) == 3);
    CHECK(tr_panel_cursor_applied_scale(48U, 48U, 1) == 1);
    CHECK(tr_panel_cursor_applied_scale(0U, 0U, 2) == 1);
}

#ifdef TAILREMOTE_HAS_FRACTIONAL_SCALE
static void test_panel_fractional_scale_protocol(void) {
    mock_panel_server_t srv;
    memset(&srv, 0, sizeof(srv));
    srv.advertise_fractional = true;
    srv.fractional_scale_120 = 180U;
    mock_panel_server_start(&srv);

    CHECK(setenv("WAYLAND_DISPLAY", srv.sock_name, 1) == 0);

    tr_wl_panel_t p;
    memset(&p, 0, sizeof(p));
    CHECK(tr_panel_wayland_connect(&p));
    CHECK(p.fractional_scale_mgr != NULL);
    CHECK(p.viewporter != NULL);

    CHECK(tr_panel_wayland_create_window(&p));
    CHECK(p.fractional_scale != NULL);
    CHECK(p.viewport != NULL);
    CHECK(wl_display_roundtrip(p.display) >= 0);
    CHECK(wl_display_roundtrip(p.display) >= 0);
    CHECK(wl_display_get_error(p.display) == 0);
    CHECK(p.scale_120 == 180U);

    tr_panel_apply_surface_scale(&p, true);
    wl_surface_commit(p.surface);
    CHECK(wl_display_roundtrip(p.display) >= 0);
    CHECK(wl_display_get_error(p.display) == 0);

    pthread_mutex_lock(&srv.mu);
    CHECK(srv.last_buffer_scale == 1);
    CHECK(srv.last_vp_dest_w == p.width + 2 * p.state.shadow_pad);
    CHECK(srv.last_vp_dest_h == p.height + 2 * p.state.shadow_pad);
    pthread_mutex_unlock(&srv.mu);

    tr_panel_wayland_destroy_window(&p);
    CHECK(p.fractional_scale == NULL);
    CHECK(p.viewport == NULL);
    CHECK(p.scale_120 == 0U);
    CHECK(wl_display_roundtrip(p.display) >= 0);
    CHECK(wl_display_get_error(p.display) == 0);

    pthread_mutex_lock(&srv.mu);
    CHECK(srv.frac_destroy_seq > 0 && srv.vp_destroy_seq > 0 && srv.surf_destroy_seq > 0);
    CHECK(srv.frac_destroy_seq < srv.surf_destroy_seq);
    CHECK(srv.vp_destroy_seq < srv.surf_destroy_seq);
    pthread_mutex_unlock(&srv.mu);

    tr_panel_wayland_disconnect(&p);
    CHECK(p.fractional_scale_mgr == NULL);
    CHECK(p.viewporter == NULL);
    mock_panel_server_wait_disconnect(&srv);
    mock_panel_server_stop(&srv);
}
#endif

static void test_panel_shadow_pad_rules(void) {
    CHECK(TR_SHADOW_PAD == 34);
    CHECK(tr_panel_compute_shadow_pad(false, false, false) == TR_SHADOW_PAD);
    CHECK(tr_panel_compute_shadow_pad(true, false, false) == 0);
    CHECK(tr_panel_compute_shadow_pad(false, true, false) == 0);
    CHECK(tr_panel_compute_shadow_pad(false, false, true) == 0);

    tr_panel_state_t st;
    memset(&st, 0, sizeof(st));
    tr_layout_t l;
    tr_panel_compute_layout(TR_PANEL_DEFAULT_W, TR_PANEL_DEFAULT_H, &st, &l);
    CHECK(tr_panel_hit_test(&l, &st, 0.0, -5.0, 20.0).kind == TR_HIT_NONE);
    CHECK(tr_panel_hit_test(&l, &st, 0.0, (double)TR_PANEL_DEFAULT_W + 5.0, 20.0).kind == TR_HIT_NONE);

    /* Verify Wayland window geometry + input region exclude the transparent shadow margin */
    mock_panel_server_t srv;
    memset(&srv, 0, sizeof(srv));
    mock_panel_server_start(&srv);
    CHECK(setenv("WAYLAND_DISPLAY", srv.sock_name, 1) == 0);

    tr_wl_panel_t p;
    memset(&p, 0, sizeof(p));
    CHECK(tr_panel_wayland_connect(&p));
    CHECK(tr_panel_wayland_create_window(&p));

    p.state.shadow_pad = TR_SHADOW_PAD;
    tr_panel_apply_window_geometry_and_input(&p);
    wl_surface_commit(p.surface);
    CHECK(wl_display_roundtrip(p.display) >= 0);
    CHECK(wl_display_get_error(p.display) == 0);

    pthread_mutex_lock(&srv.mu);
    CHECK(srv.last_geom_x == TR_SHADOW_PAD && srv.last_geom_y == TR_SHADOW_PAD);
    CHECK(srv.last_geom_w == p.width && srv.last_geom_h == p.height);
    CHECK(srv.set_input_region_calls == 1 && !srv.input_region_is_null);
    CHECK(srv.last_region_x == TR_SHADOW_PAD && srv.last_region_y == TR_SHADOW_PAD);
    CHECK(srv.last_region_w == p.width && srv.last_region_h == p.height);
    CHECK(srv.region_destroy_calls == 1);
    pthread_mutex_unlock(&srv.mu);

    p.state.shadow_pad = 0;
    tr_panel_apply_window_geometry_and_input(&p);
    wl_surface_commit(p.surface);
    CHECK(wl_display_roundtrip(p.display) >= 0);
    CHECK(wl_display_get_error(p.display) == 0);

    pthread_mutex_lock(&srv.mu);
    CHECK(srv.last_geom_x == 0 && srv.last_geom_y == 0);
    CHECK(srv.last_geom_w == p.width && srv.last_geom_h == p.height);
    CHECK(srv.set_input_region_calls == 2 && srv.input_region_is_null);
    pthread_mutex_unlock(&srv.mu);

    tr_panel_wayland_disconnect(&p);
    mock_panel_server_wait_disconnect(&srv);
    mock_panel_server_stop(&srv);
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
    test_panel_fractional_scale_math();
    test_panel_shadow_pad_rules();
#ifdef TAILREMOTE_HAS_FRACTIONAL_SCALE
    test_panel_fractional_scale_protocol();
#endif

    rmdir(tmpdir);
    printf("test_wl_panel_csd: PASS\n");
    return 0;
}
