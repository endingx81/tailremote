#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "capture/tr_capture_pipewire.h"
#include "capture/tr_portal_internal.h"
#include "capture/tr_portal_session.h"
#include "input/tr_input_portal.h"

#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define TR_CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

#define TR_FOURCC(a, b, c, d) \
    ((uint32_t)(a) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16) | ((uint32_t)(d) << 24))
#define TR_DRM_FORMAT_ARGB8888 TR_FOURCC('A', 'R', '2', '4')
#define TR_DRM_FORMAT_XRGB8888 TR_FOURCC('X', 'R', '2', '4')
#define TR_DRM_FORMAT_ABGR8888 TR_FOURCC('A', 'B', '2', '4')
#define TR_DRM_FORMAT_XBGR8888 TR_FOURCC('X', 'B', '2', '4')
#define TR_DRM_FORMAT_NV12     TR_FOURCC('N', 'V', '1', '2')

static void test_backend_selection(void) {
    TR_CHECK(tr_capture_select_backend(true, true) == TR_CAPTURE_BACKEND_WLR);
    TR_CHECK(tr_capture_select_backend(false, true) == TR_CAPTURE_BACKEND_PORTAL);
    TR_CHECK(tr_capture_select_backend(true, false) == TR_CAPTURE_BACKEND_NONE);
    TR_CHECK(tr_capture_select_backend(false, false) == TR_CAPTURE_BACKEND_NONE);
}

static void test_restore_token_persistence(void) {
    char tmpdir[] = "/tmp/tr-portal-tok-XXXXXX";
    TR_CHECK(mkdtemp(tmpdir) != NULL);

    char tok_path[512];
    snprintf(tok_path, sizeof(tok_path), "%s/portal_restore_token", tmpdir);
    TR_CHECK(setenv("TAILREMOTE_PORTAL_TOKEN_PATH", tok_path, 1) == 0);

    char out[256] = {0};
    TR_CHECK(tr_portal_token_path(out, sizeof(out)));
    TR_CHECK(strcmp(out, tok_path) == 0);

    TR_CHECK(!tr_portal_token_load(out, sizeof(out)));

    TR_CHECK(!tr_portal_token_save(""));
    TR_CHECK(!tr_portal_token_save("bad\ntoken"));
    TR_CHECK(!tr_portal_token_save("has space"));

    const char *tok1 = "portal-restore-token-abc123-XYZ";
    TR_CHECK(tr_portal_token_save(tok1));

    struct stat st;
    TR_CHECK(stat(tok_path, &st) == 0);
    TR_CHECK((st.st_mode & 0777) == 0600);

    memset(out, 0, sizeof(out));
    TR_CHECK(tr_portal_token_load(out, sizeof(out)));
    TR_CHECK(strcmp(out, tok1) == 0);

    const char *tok2 = "updated-token-987654";
    TR_CHECK(tr_portal_token_save(tok2));
    memset(out, 0, sizeof(out));
    TR_CHECK(tr_portal_token_load(out, sizeof(out)));
    TR_CHECK(strcmp(out, tok2) == 0);

    tr_portal_token_clear();
    TR_CHECK(!tr_portal_token_load(out, sizeof(out)));

    char lock_path[520];
    snprintf(lock_path, sizeof(lock_path), "%s.lock", tok_path);
    (void)unlink(lock_path);
    (void)rmdir(tmpdir);
    unsetenv("TAILREMOTE_PORTAL_TOKEN_PATH");
}

static void test_pipewire_format_and_layout(void) {
    TR_CHECK(tr_pw_spa_format_to_drm(TR_PW_SPA_FMT_BGRX) == TR_DRM_FORMAT_XRGB8888);
    TR_CHECK(tr_pw_spa_format_to_drm(TR_PW_SPA_FMT_BGRA) == TR_DRM_FORMAT_ARGB8888);
    TR_CHECK(tr_pw_spa_format_to_drm(TR_PW_SPA_FMT_RGBX) == TR_DRM_FORMAT_XBGR8888);
    TR_CHECK(tr_pw_spa_format_to_drm(TR_PW_SPA_FMT_RGBA) == TR_DRM_FORMAT_ABGR8888);
    TR_CHECK(tr_pw_spa_format_to_drm(TR_PW_SPA_FMT_NV12) == 0u);
    TR_CHECK(tr_pw_spa_format_to_drm(0u) == 0u);
    TR_CHECK(tr_pw_spa_format_to_drm(9999u) == 0u);

    uint32_t stride = 0u;
    size_t min_size = 0u;

    TR_CHECK(tr_pw_calc_frame_layout(TR_DRM_FORMAT_XRGB8888, 1920u, 1080u,
                                   7680u, 0u, 7680u * 1080u, 7680u * 1080u,
                                   &stride, &min_size));
    TR_CHECK(stride == 7680u);
    TR_CHECK(min_size == 7680u * 1080u);

    TR_CHECK(tr_pw_calc_frame_layout(TR_DRM_FORMAT_ARGB8888, 1920u, 1080u,
                                   0u, 64u, 7680u * 1080u, 64u + 7680u * 1080u,
                                   &stride, &min_size));
    TR_CHECK(stride == 7680u);

    TR_CHECK(tr_pw_calc_frame_layout(TR_DRM_FORMAT_XBGR8888, 100u, 50u,
                                   512u, 0u, 512u * 50u, 512u * 50u,
                                   &stride, &min_size));
    TR_CHECK(stride == 512u);
    TR_CHECK(min_size == 512u * 50u);

    TR_CHECK(!tr_pw_calc_frame_layout(TR_DRM_FORMAT_XRGB8888, 100u, 50u,
                                    396u, 0u, 40000u, 40000u,
                                    &stride, &min_size));

    TR_CHECK(!tr_pw_calc_frame_layout(TR_DRM_FORMAT_XRGB8888, 100u, 50u,
                                    400u, 0u, 19999u, 20000u,
                                    &stride, &min_size));

    TR_CHECK(!tr_pw_calc_frame_layout(TR_DRM_FORMAT_XRGB8888, 100u, 50u,
                                    400u, 100u, 20000u, 20050u,
                                    &stride, &min_size));

    TR_CHECK(!tr_pw_calc_frame_layout(TR_DRM_FORMAT_NV12, 1920u, 1080u,
                                      1920u, 0u, 1920u * 1620u, 1920u * 1620u,
                                      &stride, &min_size));

    TR_CHECK(!tr_pw_calc_frame_layout(TR_DRM_FORMAT_XRGB8888, 0u, 1080u,
                                    0u, 0u, 1000u, 1000u, &stride, &min_size));
    TR_CHECK(!tr_pw_calc_frame_layout(TR_DRM_FORMAT_XRGB8888, 20000u, 1080u,
                                    0u, 0u, 1000u, 1000u, &stride, &min_size));
}

typedef struct {
    int refs;
    uint32_t stream_w;
    uint32_t stream_h;

    int motion_abs_count;
    double last_x;
    double last_y;

    int button_count;
    int32_t button_codes[32];
    uint32_t button_states[32];

    int axis_count;
    double last_dx;
    double last_dy;

    int key_count;
    int32_t key_codes[64];
    uint32_t key_states[64];

    int keysym_count;
    int32_t keysyms[64];
    uint32_t keysym_states[64];
} mock_portal_t;

static void mock_ref(void *ctx) {
    ((mock_portal_t *)ctx)->refs++;
}

static void mock_unref(void *ctx) {
    ((mock_portal_t *)ctx)->refs--;
}

static void mock_stream_size(void *ctx, uint32_t *w, uint32_t *h) {
    mock_portal_t *m = (mock_portal_t *)ctx;
    if (w) *w = m->stream_w;
    if (h) *h = m->stream_h;
}

static int mock_motion_abs(void *ctx, double x, double y) {
    mock_portal_t *m = (mock_portal_t *)ctx;
    m->motion_abs_count++;
    m->last_x = x;
    m->last_y = y;
    return 0;
}

static int mock_button(void *ctx, int32_t code, uint32_t state) {
    mock_portal_t *m = (mock_portal_t *)ctx;
    if (m->button_count < 32) {
        m->button_codes[m->button_count] = code;
        m->button_states[m->button_count] = state;
    }
    m->button_count++;
    return 0;
}

static int mock_axis(void *ctx, double dx, double dy) {
    mock_portal_t *m = (mock_portal_t *)ctx;
    m->axis_count++;
    m->last_dx = dx;
    m->last_dy = dy;
    return 0;
}

static int mock_keycode(void *ctx, int32_t code, uint32_t state) {
    mock_portal_t *m = (mock_portal_t *)ctx;
    if (m->key_count < 64) {
        m->key_codes[m->key_count] = code;
        m->key_states[m->key_count] = state;
    }
    m->key_count++;
    return 0;
}

static int mock_keysym(void *ctx, int32_t sym, uint32_t state) {
    mock_portal_t *m = (mock_portal_t *)ctx;
    if (m->keysym_count < 64) {
        m->keysyms[m->keysym_count] = sym;
        m->keysym_states[m->keysym_count] = state;
    }
    m->keysym_count++;
    return 0;
}

static const tr_portal_input_ops_t k_mock_ops = {
    .ref                = mock_ref,
    .unref              = mock_unref,
    .stream_size        = mock_stream_size,
    .pointer_motion_abs = mock_motion_abs,
    .pointer_button     = mock_button,
    .pointer_axis       = mock_axis,
    .keyboard_keycode   = mock_keycode,
    .keyboard_keysym    = mock_keysym,
};

static void test_portal_input_and_release(void) {
    TR_CHECK(tr_input_portal_dom_button_to_evdev(0u) == 0x110u);
    TR_CHECK(tr_input_portal_dom_button_to_evdev(1u) == 0x112u);
    TR_CHECK(tr_input_portal_dom_button_to_evdev(2u) == 0x111u);
    TR_CHECK(tr_input_portal_dom_button_to_evdev(3u) == 0x113u);
    TR_CHECK(tr_input_portal_dom_button_to_evdev(4u) == 0x114u);
    TR_CHECK(tr_input_portal_dom_button_to_evdev(5u) == 0u);

    TR_CHECK(tr_input_portal_codepoint_to_keysym('A') == 'A');
    TR_CHECK(tr_input_portal_codepoint_to_keysym('\n') == 0xff0du);
    TR_CHECK(tr_input_portal_codepoint_to_keysym('\t') == 0xff09u);
    TR_CHECK(tr_input_portal_codepoint_to_keysym(0x4e2du) == (0x01000000u | 0x4e2du));

    mock_portal_t mock;
    memset(&mock, 0, sizeof(mock));
    mock.stream_w = 2560u;
    mock.stream_h = 1440u;

    tr_input_portal_t p;
    tr_input_portal_init(&p);
    TR_CHECK(!tr_input_portal_is_active(&p));

    tr_input_portal_attach(&p, &k_mock_ops, &mock);
    TR_CHECK(tr_input_portal_is_active(&p));
    TR_CHECK(mock.refs == 1);

    tr_input_portal_mouse_move(&p, 0.5, 0.25);
    TR_CHECK(mock.motion_abs_count == 1);
    TR_CHECK(fabs(mock.last_x - 1280.0) < 1e-6);
    TR_CHECK(fabs(mock.last_y - 360.0) < 1e-6);

    tr_input_portal_mouse_move(&p, -0.5, 2.0);
    TR_CHECK(fabs(mock.last_x - 0.0) < 1e-6);
    TR_CHECK(fabs(mock.last_y - 1440.0) < 1e-6);

    tr_input_portal_mouse_wheel(&p, 25000.0, -25000.0);
    TR_CHECK(mock.axis_count == 1);
    TR_CHECK(fabs(mock.last_dx - 10000.0) < 1e-6);
    TR_CHECK(fabs(mock.last_dy - (-10000.0)) < 1e-6);

    tr_input_portal_mouse_button(&p, 0u, true);
    tr_input_portal_mouse_button(&p, 2u, true);
    TR_CHECK(mock.button_count == 2);
    TR_CHECK(mock.button_codes[0] == 0x110 && mock.button_states[0] == 1u);
    TR_CHECK(mock.button_codes[1] == 0x111 && mock.button_states[1] == 1u);

    tr_input_portal_key(&p, 30u, true);
    tr_input_portal_key(&p, 42u, true);
    TR_CHECK(mock.key_count == 2);
    TR_CHECK(mock.key_codes[0] == 30 && mock.key_states[0] == 1u);
    TR_CHECK(mock.key_codes[1] == 42 && mock.key_states[1] == 1u);

    tr_input_portal_magnify(&p, TR_MAGNIFY_BEGIN, true, 0.5, 0.5, 0.5);
    TR_CHECK(mock.key_count == 3);
    TR_CHECK(mock.key_codes[2] == 29 && mock.key_states[2] == 1u);
    TR_CHECK(mock.axis_count == 2);
    TR_CHECK(fabs(mock.last_dy - (-50.0)) < 1e-6);

    tr_input_portal_text(&p, "Hi\r\n");
    TR_CHECK(mock.keysym_count == 6);
    TR_CHECK(mock.keysyms[0] == 'H' && mock.keysym_states[0] == 1u);
    TR_CHECK(mock.keysyms[1] == 'H' && mock.keysym_states[1] == 0u);
    TR_CHECK(mock.keysyms[4] == 0xff0d && mock.keysym_states[4] == 1u);
    TR_CHECK(mock.keysyms[5] == 0xff0d && mock.keysym_states[5] == 0u);

    tr_input_portal_release_all(&p);
    TR_CHECK(mock.button_count == 4);
    TR_CHECK(mock.button_codes[2] == 0x110 && mock.button_states[2] == 0u);
    TR_CHECK(mock.button_codes[3] == 0x111 && mock.button_states[3] == 0u);

    TR_CHECK(mock.key_count == 6);
    TR_CHECK(mock.key_codes[3] == 29 && mock.key_states[3] == 0u);
    TR_CHECK(mock.key_codes[4] == 30 && mock.key_states[4] == 0u);
    TR_CHECK(mock.key_codes[5] == 42 && mock.key_states[5] == 0u);

    tr_input_portal_release_all(&p);
    TR_CHECK(mock.button_count == 4);
    TR_CHECK(mock.key_count == 6);

    tr_input_portal_detach(&p);
    TR_CHECK(!tr_input_portal_is_active(&p));
    TR_CHECK(mock.refs == 0);
}

static void test_portal_cursor_visibility_toggle(void) {
    tr_pw_cursor_state_t cs;
    tr_pw_cursor_state_init(&cs, false);
    TR_CHECK(!tr_pw_cursor_state_visible(&cs));

    uint8_t frame[4 * 4 * 4];
    memset(frame, 0x10, sizeof(frame));
    uint8_t cursor[2 * 2 * 4] = {
        0x00, 0x00, 0xff, 0xff,  0x00, 0xff, 0x00, 0x80,
        0xff, 0x00, 0x00, 0xff,  0x00, 0x00, 0x00, 0x00,
    };
    TR_CHECK(tr_pw_cursor_state_update_bitmap(
        &cs, TR_DRM_FORMAT_ARGB8888, 2u, 2u, 8u, 0, 0, cursor, sizeof(cursor)));

    const uint8_t *out = tr_pw_cursor_state_apply(
        &cs, frame, sizeof(frame), 4u, 4u, 16u, TR_DRM_FORMAT_XRGB8888, 1, 1);
    TR_CHECK(out == frame);

    tr_pw_cursor_state_set_visible(&cs, true);
    TR_CHECK(tr_pw_cursor_state_visible(&cs));
    out = tr_pw_cursor_state_apply(
        &cs, frame, sizeof(frame), 4u, 4u, 16u, TR_DRM_FORMAT_XRGB8888, 1, 1);
    TR_CHECK(out != frame);
    const uint8_t *p11 = out + 1 * 16 + 1 * 4;
    TR_CHECK(p11[0] == 0x00 && p11[1] == 0x00 && p11[2] == 0xff);
    const uint8_t *p21 = out + 1 * 16 + 2 * 4;
    TR_CHECK(p21[1] > 0x80);
    const uint8_t *p22 = out + 2 * 16 + 2 * 4;
    TR_CHECK(p22[0] == 0x10 && p22[1] == 0x10 && p22[2] == 0x10);

    tr_pw_cursor_state_set_visible(&cs, false);
    TR_CHECK(!tr_pw_cursor_state_visible(&cs));
    out = tr_pw_cursor_state_apply(
        &cs, frame, sizeof(frame), 4u, 4u, 16u, TR_DRM_FORMAT_XRGB8888, 1, 1);
    TR_CHECK(out == frame);

    tr_pw_cursor_state_set_visible(&cs, true);
    out = tr_pw_cursor_state_apply(
        &cs, frame, sizeof(frame), 4u, 4u, 16u, TR_DRM_FORMAT_XRGB8888, 3, 3);
    TR_CHECK(out != frame);
    const uint8_t *p33 = out + 3 * 16 + 3 * 4;
    TR_CHECK(p33[0] == 0x00 && p33[1] == 0x00 && p33[2] == 0xff);

    tr_pw_cursor_state_destroy(&cs);
}

static void test_portal_cursor_hide_and_empty_sprite(void) {
    tr_pw_cursor_state_t cs;
    tr_pw_cursor_state_init(&cs, true);
    TR_CHECK(tr_pw_cursor_state_visible(&cs));
    TR_CHECK(!tr_pw_cursor_state_is_cursor_visible(&cs));

    uint8_t frame[4 * 4 * 4];
    memset(frame, 0x10, sizeof(frame));
    uint8_t cursor[2 * 2 * 4] = {
        0x00, 0x00, 0xff, 0xff,  0x00, 0xff, 0x00, 0xff,
        0xff, 0x00, 0x00, 0xff,  0x00, 0x00, 0x00, 0x00,
    };

    int32_t cx = 0, cy = 0;
    bool has_pos = false;

    /* Valid cursor arrives -> visible and composited */
    tr_pw_cursor_state_handle_meta(
        &cs, 1u, 1, 1, true, TR_PW_SPA_FMT_BGRA, 2u, 2u, 8u, 16u, 0, 0,
        cursor, sizeof(cursor), &cx, &cy, &has_pos);
    TR_CHECK(has_pos && cx == 1 && cy == 1);
    TR_CHECK(tr_pw_cursor_state_is_cursor_visible(&cs));
    const uint8_t *out = tr_pw_cursor_state_apply(
        &cs, frame, sizeof(frame), 4u, 4u, 16u, TR_DRM_FORMAT_XRGB8888, cx, cy);
    TR_CHECK(out != frame);

    /* Pointer leaves monitor / hides (cursor->id == 0) -> hidden, sprite retained */
    tr_pw_cursor_state_handle_meta(
        &cs, 0u, 2, 2, false, 0u, 0u, 0u, 0u, 0u, 0, 0,
        NULL, 0u, &cx, &cy, &has_pos);
    TR_CHECK(!tr_pw_cursor_state_is_cursor_visible(&cs));
    TR_CHECK(cs.has_bitmap);
    out = tr_pw_cursor_state_apply(
        &cs, frame, sizeof(frame), 4u, 4u, 16u, TR_DRM_FORMAT_XRGB8888, cx, cy);
    TR_CHECK(out == frame);

    /* Pointer returns with position-only update (cursor->id != 0) -> restored */
    tr_pw_cursor_state_handle_meta(
        &cs, 2u, 2, 2, false, 0u, 0u, 0u, 0u, 0u, 0, 0,
        NULL, 0u, &cx, &cy, &has_pos);
    TR_CHECK(cx == 2 && cy == 2);
    TR_CHECK(tr_pw_cursor_state_is_cursor_visible(&cs));
    out = tr_pw_cursor_state_apply(
        &cs, frame, sizeof(frame), 4u, 4u, 16u, TR_DRM_FORMAT_XRGB8888, cx, cy);
    TR_CHECK(out != frame);

    /* Zeroed empty-sprite update (format == 0) -> clears visibility and cached bitmap */
    tr_pw_cursor_state_handle_meta(
        &cs, 3u, 2, 2, true, 0u, 0u, 0u, 0u, 0u, 0, 0,
        NULL, 0u, &cx, &cy, &has_pos);
    TR_CHECK(!tr_pw_cursor_state_is_cursor_visible(&cs));
    TR_CHECK(!cs.has_bitmap);
    out = tr_pw_cursor_state_apply(
        &cs, frame, sizeof(frame), 4u, 4u, 16u, TR_DRM_FORMAT_XRGB8888, cx, cy);
    TR_CHECK(out == frame);

    /* Position-only update after empty sprite stays hidden until new bitmap arrives */
    tr_pw_cursor_state_handle_meta(
        &cs, 4u, 1, 1, false, 0u, 0u, 0u, 0u, 0u, 0, 0,
        NULL, 0u, &cx, &cy, &has_pos);
    TR_CHECK(!tr_pw_cursor_state_is_cursor_visible(&cs));
    out = tr_pw_cursor_state_apply(
        &cs, frame, sizeof(frame), 4u, 4u, 16u, TR_DRM_FORMAT_XRGB8888, cx, cy);
    TR_CHECK(out == frame);

    /* New valid sprite restores visibility */
    tr_pw_cursor_state_handle_meta(
        &cs, 5u, 0, 0, true, TR_PW_SPA_FMT_BGRA, 2u, 2u, 8u, 16u, 0, 0,
        cursor, sizeof(cursor), &cx, &cy, &has_pos);
    TR_CHECK(tr_pw_cursor_state_is_cursor_visible(&cs));
    TR_CHECK(cs.has_bitmap);
    out = tr_pw_cursor_state_apply(
        &cs, frame, sizeof(frame), 4u, 4u, 16u, TR_DRM_FORMAT_XRGB8888, cx, cy);
    TR_CHECK(out != frame);

    /* Zero-size sprite update also clears visibility and bitmap */
    tr_pw_cursor_state_handle_meta(
        &cs, 6u, 0, 0, true, TR_PW_SPA_FMT_BGRA, 0u, 0u, 0u, 16u, 0, 0,
        NULL, 0u, &cx, &cy, &has_pos);
    TR_CHECK(!tr_pw_cursor_state_is_cursor_visible(&cs));
    TR_CHECK(!cs.has_bitmap);

    tr_pw_cursor_state_destroy(&cs);
}

static void test_pipewire_dmabuf_modifier_selection(void) {
    const uint64_t tiled = 0x0100000000000001ULL;
    const uint64_t list_with_linear[] = { TR_DRM_FORMAT_MOD_INVALID, tiled, TR_DRM_FORMAT_MOD_LINEAR };
    TR_CHECK(tr_pw_select_dmabuf_modifier(list_with_linear, 3u) == TR_DRM_FORMAT_MOD_LINEAR);

    const uint64_t list_tiled_only[] = { TR_DRM_FORMAT_MOD_INVALID, tiled };
    TR_CHECK(tr_pw_select_dmabuf_modifier(list_tiled_only, 2u) == tiled);

    const uint64_t list_invalid_only[] = { TR_DRM_FORMAT_MOD_INVALID };
    TR_CHECK(tr_pw_select_dmabuf_modifier(list_invalid_only, 1u) == TR_DRM_FORMAT_MOD_INVALID);
    TR_CHECK(tr_pw_select_dmabuf_modifier(NULL, 0u) == TR_DRM_FORMAT_MOD_INVALID);
}

static void test_portal_dup_pipewire_fd(void) {
    int pipefds[2] = {-1, -1};
    TR_CHECK(pipe(pipefds) == 0);

    tr_portal_session_t ps;
    memset(&ps, 0, sizeof(ps));
    atomic_init(&ps.open, true);
    ps.pw_fd = pipefds[0];
    pthread_mutex_init(&ps.mu, NULL);
    pthread_mutex_init(&ps.cb_mu, NULL);

    int dup_fd = tr_portal_session_dup_pipewire_fd(&ps);
    TR_CHECK(dup_fd >= 0 && dup_fd != pipefds[0]);
    TR_CHECK((fcntl(dup_fd, F_GETFD) & FD_CLOEXEC) != 0);
    close(dup_fd);

    atomic_store(&ps.open, false);
    TR_CHECK(tr_portal_session_dup_pipewire_fd(&ps) == -1);

    close(pipefds[0]);
    close(pipefds[1]);
    pthread_mutex_destroy(&ps.cb_mu);
    pthread_mutex_destroy(&ps.mu);
}

int main(void) {
    test_backend_selection();
    test_restore_token_persistence();
    test_pipewire_format_and_layout();
    test_pipewire_dmabuf_modifier_selection();
    test_portal_input_and_release();
    test_portal_cursor_visibility_toggle();
    test_portal_cursor_hide_and_empty_sprite();
    test_portal_dup_pipewire_fd();
    printf("test_portal_pipewire: OK\n");
    return 0;
}
