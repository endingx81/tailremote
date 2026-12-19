#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "tr_capture_pipewire.h"

#include <stdlib.h>
#include <string.h>

#define TR_FOURCC(a, b, c, d) \
    ((uint32_t)(a) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16) | ((uint32_t)(d) << 24))
#define TR_DRM_FORMAT_ARGB8888 TR_FOURCC('A', 'R', '2', '4')
#define TR_DRM_FORMAT_XRGB8888 TR_FOURCC('X', 'R', '2', '4')
#define TR_DRM_FORMAT_ABGR8888 TR_FOURCC('A', 'B', '2', '4')
#define TR_DRM_FORMAT_XBGR8888 TR_FOURCC('X', 'B', '2', '4')

void tr_pw_cursor_state_init(tr_pw_cursor_state_t *cs, bool show_cursor) {
    if (!cs) return;
    memset(cs, 0, sizeof(*cs));
    cs->show_cursor = show_cursor;
}

void tr_pw_cursor_state_destroy(tr_pw_cursor_state_t *cs) {
    if (!cs) return;
    free(cs->pixels);
    free(cs->scratch);
    memset(cs, 0, sizeof(*cs));
}

void tr_pw_cursor_state_set_visible(tr_pw_cursor_state_t *cs, bool show) {
    if (!cs) return;
    cs->show_cursor = show;
}

bool tr_pw_cursor_state_visible(const tr_pw_cursor_state_t *cs) {
    return cs != NULL && cs->show_cursor;
}

void tr_pw_cursor_state_set_cursor_visible(tr_pw_cursor_state_t *cs, bool visible) {
    if (!cs) return;
    cs->cursor_visible = visible;
}

bool tr_pw_cursor_state_is_cursor_visible(const tr_pw_cursor_state_t *cs) {
    return cs != NULL && cs->cursor_visible;
}

void tr_pw_cursor_state_clear_bitmap(tr_pw_cursor_state_t *cs) {
    if (!cs) return;
    cs->has_bitmap = false;
    cs->cursor_visible = false;
    cs->width = 0u;
    cs->height = 0u;
    cs->stride = 0u;
}

bool tr_pw_cursor_state_update_bitmap(tr_pw_cursor_state_t *cs,
                                      uint32_t drm_format,
                                      uint32_t width,
                                      uint32_t height,
                                      uint32_t stride,
                                      int32_t hot_x,
                                      int32_t hot_y,
                                      const uint8_t *pixels,
                                      size_t pixels_size) {
    if (!cs || !pixels || width == 0u || height == 0u || width > 512u || height > 512u) {
        return false;
    }
    if (drm_format != TR_DRM_FORMAT_ARGB8888 && drm_format != TR_DRM_FORMAT_XRGB8888 &&
        drm_format != TR_DRM_FORMAT_ABGR8888 && drm_format != TR_DRM_FORMAT_XBGR8888) {
        return false;
    }
    uint32_t min_stride = width * 4u;
    uint32_t use_stride = (stride >= min_stride) ? stride : min_stride;
    size_t need = (size_t)use_stride * (size_t)height;
    if (pixels_size < need) {
        return false;
    }
    if (cs->pixels_cap < need) {
        uint8_t *nb = (uint8_t *)realloc(cs->pixels, need);
        if (!nb) {
            return false;
        }
        cs->pixels = nb;
        cs->pixels_cap = need;
    }
    memcpy(cs->pixels, pixels, need);
    cs->drm_format = drm_format;
    cs->width = width;
    cs->height = height;
    cs->stride = use_stride;
    cs->hot_x = hot_x;
    cs->hot_y = hot_y;
    cs->has_bitmap = true;
    cs->cursor_visible = true;
    return true;
}

void tr_pw_cursor_state_handle_meta(tr_pw_cursor_state_t *cs,
                                    uint32_t cursor_id,
                                    int32_t pos_x,
                                    int32_t pos_y,
                                    bool has_bitmap_hdr,
                                    uint32_t spa_bitmap_fmt,
                                    uint32_t bmp_w,
                                    uint32_t bmp_h,
                                    uint32_t bmp_stride,
                                    uint32_t bmp_offset,
                                    int32_t hot_x,
                                    int32_t hot_y,
                                    const uint8_t *pixels,
                                    size_t pixels_size,
                                    int32_t *out_x,
                                    int32_t *out_y,
                                    bool *out_has_pos) {
    if (!cs) return;
    if (cursor_id == 0u) {
        tr_pw_cursor_state_set_cursor_visible(cs, false);
        return;
    }
    if (out_x) *out_x = pos_x;
    if (out_y) *out_y = pos_y;
    if (out_has_pos) *out_has_pos = true;

    if (!has_bitmap_hdr) {
        tr_pw_cursor_state_set_cursor_visible(cs, cs->has_bitmap);
        return;
    }
    if (spa_bitmap_fmt == 0u || bmp_offset == 0u || bmp_w == 0u || bmp_h == 0u) {
        tr_pw_cursor_state_clear_bitmap(cs);
        return;
    }
    uint32_t drm_fmt = tr_pw_spa_format_to_drm(spa_bitmap_fmt);
    if (drm_fmt != 0u && pixels != NULL) {
        (void)tr_pw_cursor_state_update_bitmap(
            cs, drm_fmt, bmp_w, bmp_h, bmp_stride, hot_x, hot_y, pixels, pixels_size);
    }
}

const uint8_t *tr_pw_cursor_state_apply(tr_pw_cursor_state_t *cs,
                                        const uint8_t *src_frame,
                                        size_t src_size,
                                        uint32_t frame_w,
                                        uint32_t frame_h,
                                        uint32_t frame_stride,
                                        uint32_t frame_drm_fmt,
                                        int32_t pos_x,
                                        int32_t pos_y) {
    if (!cs || !src_frame || src_size == 0u ||
        !cs->show_cursor || !cs->cursor_visible || !cs->has_bitmap) {
        return src_frame;
    }
    if (frame_w == 0u || frame_h == 0u || frame_stride < frame_w * 4u ||
        src_size < (size_t)frame_stride * (size_t)frame_h) {
        return src_frame;
    }

    int32_t dst_x0 = pos_x - cs->hot_x;
    int32_t dst_y0 = pos_y - cs->hot_y;
    int32_t dst_x1 = dst_x0 + (int32_t)cs->width;
    int32_t dst_y1 = dst_y0 + (int32_t)cs->height;
    if (dst_x1 <= 0 || dst_y1 <= 0 ||
        dst_x0 >= (int32_t)frame_w || dst_y0 >= (int32_t)frame_h) {
        return src_frame;
    }

    if (cs->scratch_cap < src_size) {
        uint8_t *nb = (uint8_t *)realloc(cs->scratch, src_size);
        if (!nb) {
            return src_frame;
        }
        cs->scratch = nb;
        cs->scratch_cap = src_size;
    }
    memcpy(cs->scratch, src_frame, src_size);

    const bool dst_is_rgbx = (frame_drm_fmt == TR_DRM_FORMAT_ABGR8888 ||
                              frame_drm_fmt == TR_DRM_FORMAT_XBGR8888);
    const bool src_is_rgbx = (cs->drm_format == TR_DRM_FORMAT_ABGR8888 ||
                              cs->drm_format == TR_DRM_FORMAT_XBGR8888);
    const bool src_has_alpha = (cs->drm_format == TR_DRM_FORMAT_ARGB8888 ||
                                cs->drm_format == TR_DRM_FORMAT_ABGR8888);
    const int dr = dst_is_rgbx ? 0 : 2;
    const int db = dst_is_rgbx ? 2 : 0;
    const int sr = src_is_rgbx ? 0 : 2;
    const int sb = src_is_rgbx ? 2 : 0;

    int32_t cy_start = (dst_y0 < 0) ? -dst_y0 : 0;
    int32_t cx_start = (dst_x0 < 0) ? -dst_x0 : 0;
    int32_t cy_end = (dst_y1 > (int32_t)frame_h) ? ((int32_t)frame_h - dst_y0) : (int32_t)cs->height;
    int32_t cx_end = (dst_x1 > (int32_t)frame_w) ? ((int32_t)frame_w - dst_x0) : (int32_t)cs->width;

    for (int32_t cy = cy_start; cy < cy_end; ++cy) {
        uint8_t *drow = cs->scratch + (size_t)(dst_y0 + cy) * frame_stride;
        const uint8_t *srow = cs->pixels + (size_t)cy * cs->stride;
        for (int32_t cx = cx_start; cx < cx_end; ++cx) {
            const uint8_t *sp = srow + (size_t)cx * 4u;
            uint8_t a = src_has_alpha ? sp[3] : 255u;
            if (a == 0u) {
                continue;
            }
            uint8_t *dp = drow + (size_t)(dst_x0 + cx) * 4u;
            if (a == 255u) {
                dp[dr] = sp[sr];
                dp[1]  = sp[1];
                dp[db] = sp[sb];
                dp[3]  = 255u;
            } else {
                uint32_t inv = 255u - (uint32_t)a;
                dp[dr] = (uint8_t)((sp[sr] * (uint32_t)a + dp[dr] * inv + 127u) / 255u);
                dp[1]  = (uint8_t)((sp[1]  * (uint32_t)a + dp[1]  * inv + 127u) / 255u);
                dp[db] = (uint8_t)((sp[sb] * (uint32_t)a + dp[db] * inv + 127u) / 255u);
                dp[3]  = 255u;
            }
        }
    }
    return cs->scratch;
}
