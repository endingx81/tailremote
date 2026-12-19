#pragma once

#include "tr_capture.h"
#include "tr_portal_session.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    TR_PW_SPA_FMT_RGBX = 7u,
    TR_PW_SPA_FMT_BGRX = 8u,
    TR_PW_SPA_FMT_RGBA = 11u,
    TR_PW_SPA_FMT_BGRA = 12u,
    TR_PW_SPA_FMT_NV12 = 23u,
};

typedef struct tr_pw_cursor_state {
    bool show_cursor;
    bool has_bitmap;
    uint32_t drm_format;
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    int32_t hot_x;
    int32_t hot_y;
    uint8_t *pixels;
    size_t pixels_cap;
    uint8_t *scratch;
    size_t scratch_cap;
} tr_pw_cursor_state_t;

typedef struct tr_capture_pw tr_capture_pw_t;

uint32_t tr_pw_spa_format_to_drm(uint32_t spa_video_format);

bool tr_pw_calc_frame_layout(uint32_t drm_format,
                             uint32_t width,
                             uint32_t height,
                             uint32_t chunk_stride,
                             uint32_t chunk_offset,
                             uint32_t chunk_size,
                             size_t data_max_size,
                             uint32_t *out_stride,
                             size_t *out_min_size);

void tr_pw_cursor_state_init(tr_pw_cursor_state_t *cs, bool show_cursor);
void tr_pw_cursor_state_destroy(tr_pw_cursor_state_t *cs);
void tr_pw_cursor_state_set_visible(tr_pw_cursor_state_t *cs, bool show);
bool tr_pw_cursor_state_visible(const tr_pw_cursor_state_t *cs);
bool tr_pw_cursor_state_update_bitmap(tr_pw_cursor_state_t *cs,
                                      uint32_t drm_format,
                                      uint32_t width,
                                      uint32_t height,
                                      uint32_t stride,
                                      int32_t hot_x,
                                      int32_t hot_y,
                                      const uint8_t *pixels,
                                      size_t pixels_size);
void tr_pw_cursor_state_clear_bitmap(tr_pw_cursor_state_t *cs);
const uint8_t *tr_pw_cursor_state_apply(tr_pw_cursor_state_t *cs,
                                        const uint8_t *src_frame,
                                        size_t src_size,
                                        uint32_t frame_w,
                                        uint32_t frame_h,
                                        uint32_t frame_stride,
                                        uint32_t frame_drm_fmt,
                                        int32_t pos_x,
                                        int32_t pos_y);

tr_capture_pw_t *tr_capture_pw_create(tr_portal_session_t *portal,
                                      int target_fps,
                                      bool dmabuf_disabled,
                                      bool show_cursor,
                                      tr_frame_cb on_frame,
                                      void *userdata);

void tr_capture_pw_set_show_cursor(tr_capture_pw_t *pw, bool show);
void tr_capture_pw_disable_dmabuf(tr_capture_pw_t *pw);
void tr_capture_pw_destroy(tr_capture_pw_t *pw);

#ifdef __cplusplus
}
#endif
