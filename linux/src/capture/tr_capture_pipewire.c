#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "tr_capture_pipewire.h"

#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#ifdef TAILREMOTE_HAS_PIPEWIRE
#include <pipewire/pipewire.h>
#include <spa/buffer/buffer.h>
#include <spa/buffer/meta.h>
#include <spa/param/buffers.h>
#include <spa/param/param.h>
#include <spa/param/video/format-utils.h>
#include <spa/pod/builder.h>

_Static_assert((uint32_t)TR_PW_SPA_FMT_RGBX == (uint32_t)SPA_VIDEO_FORMAT_RGBx, "SPA RGBx mismatch");
_Static_assert((uint32_t)TR_PW_SPA_FMT_BGRX == (uint32_t)SPA_VIDEO_FORMAT_BGRx, "SPA BGRx mismatch");
_Static_assert((uint32_t)TR_PW_SPA_FMT_RGBA == (uint32_t)SPA_VIDEO_FORMAT_RGBA, "SPA RGBA mismatch");
_Static_assert((uint32_t)TR_PW_SPA_FMT_BGRA == (uint32_t)SPA_VIDEO_FORMAT_BGRA, "SPA BGRA mismatch");
#endif

#define TR_FOURCC(a, b, c, d) \
    ((uint32_t)(a) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16) | ((uint32_t)(d) << 24))
#define TR_DRM_FORMAT_ARGB8888 TR_FOURCC('A', 'R', '2', '4')
#define TR_DRM_FORMAT_XRGB8888 TR_FOURCC('X', 'R', '2', '4')
#define TR_DRM_FORMAT_ABGR8888 TR_FOURCC('A', 'B', '2', '4')
#define TR_DRM_FORMAT_XBGR8888 TR_FOURCC('X', 'B', '2', '4')

uint32_t tr_pw_spa_format_to_drm(uint32_t spa_video_format) {
    switch (spa_video_format) {
        case TR_PW_SPA_FMT_BGRX:
            return TR_DRM_FORMAT_XRGB8888;
        case TR_PW_SPA_FMT_BGRA:
            return TR_DRM_FORMAT_ARGB8888;
        case TR_PW_SPA_FMT_RGBX:
            return TR_DRM_FORMAT_XBGR8888;
        case TR_PW_SPA_FMT_RGBA:
            return TR_DRM_FORMAT_ABGR8888;
        default:
            return 0u;
    }
}

bool tr_pw_calc_frame_layout(uint32_t drm_format,
                             uint32_t width,
                             uint32_t height,
                             uint32_t chunk_stride,
                             uint32_t chunk_offset,
                             uint32_t chunk_size,
                             size_t data_max_size,
                             uint32_t *out_stride,
                             size_t *out_min_size) {
    if (drm_format == 0u || width == 0u || height == 0u ||
        width > 16384u || height > 16384u) {
        return false;
    }

    if (drm_format != TR_DRM_FORMAT_XRGB8888 &&
        drm_format != TR_DRM_FORMAT_ARGB8888 &&
        drm_format != TR_DRM_FORMAT_XBGR8888 &&
        drm_format != TR_DRM_FORMAT_ABGR8888) {
        return false;
    }

    uint32_t min_stride = width * 4u;
    uint32_t stride = (chunk_stride > 0u) ? chunk_stride : min_stride;
    if (stride < min_stride) {
        return false;
    }
    size_t min_size = (size_t)stride * (size_t)height;
    if (out_stride) *out_stride = stride;
    if (out_min_size) *out_min_size = min_size;

    if (chunk_size < min_size) {
        return false;
    }
    if (data_max_size > 0u) {
        if ((size_t)chunk_offset > data_max_size ||
            (size_t)chunk_size > data_max_size - (size_t)chunk_offset) {
            return false;
        }
    }
    return true;
}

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

void tr_pw_cursor_state_clear_bitmap(tr_pw_cursor_state_t *cs) {
    if (!cs) return;
    cs->has_bitmap = false;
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
    return true;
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
    if (!cs || !src_frame || src_size == 0u || !cs->show_cursor || !cs->has_bitmap) {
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

#ifdef TAILREMOTE_HAS_PIPEWIRE

struct tr_capture_pw {
    tr_portal_session_t *portal;
    int target_fps;
    tr_frame_cb on_frame;
    void *userdata;
    atomic_bool dmabuf_disabled;
    atomic_bool show_cursor;
    atomic_bool stopping;

    struct pw_thread_loop *loop;
    struct pw_context *ctx;
    struct pw_core *core;
    struct pw_stream *stream;
    struct spa_hook stream_listener;

    uint32_t width;
    uint32_t height;
    uint32_t drm_format;
    bool has_format;

    tr_pw_cursor_state_t cursor;
    int32_t cursor_x;
    int32_t cursor_y;
    bool has_cursor_pos;
};

static pthread_once_t g_pw_cap_init_once = PTHREAD_ONCE_INIT;
static atomic_uint_fast64_t g_pw_dmabuf_seq = 1;

static void init_pw_cap_once(void) {
    pw_init(NULL, NULL);
}

static int64_t mono_us(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (int64_t)ts.tv_sec * 1000000LL + (int64_t)(ts.tv_nsec / 1000LL);
}

static void update_buffer_params_locked(tr_capture_pw_t *pw) {
    if (!pw || !pw->stream || !pw->has_format) {
        return;
    }

    uint32_t data_types = (1u << SPA_DATA_MemFd) | (1u << SPA_DATA_MemPtr);
    if (!atomic_load(&pw->dmabuf_disabled) && !atomic_load(&pw->show_cursor)) {
        data_types |= (1u << SPA_DATA_DmaBuf);
    }

    uint8_t pod_buf[512];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(pod_buf, sizeof(pod_buf));
    const struct spa_pod *params[2];
    params[0] = spa_pod_builder_add_object(
        &b,
        SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
        SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(4, 2, 8),
        SPA_PARAM_BUFFERS_dataType, SPA_POD_CHOICE_FLAGS_Int((int32_t)data_types));
    params[1] = spa_pod_builder_add_object(
        &b,
        SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta,
        SPA_PARAM_META_type, SPA_POD_Id(SPA_META_Cursor),
        SPA_PARAM_META_size, SPA_POD_CHOICE_RANGE_Int(
            (int32_t)(sizeof(struct spa_meta_cursor) + sizeof(struct spa_meta_bitmap) + 64 * 64 * 4),
            (int32_t)sizeof(struct spa_meta_cursor),
            (int32_t)(sizeof(struct spa_meta_cursor) + sizeof(struct spa_meta_bitmap) + 512 * 512 * 4)));

    pw_stream_update_params(pw->stream, params, 2);
}

static void on_stream_state_changed(void *userdata,
                                    enum pw_stream_state old_state,
                                    enum pw_stream_state state,
                                    const char *error) {
    (void)userdata;
    (void)old_state;
    (void)state;
    (void)error;
}

static void on_stream_param_changed(void *userdata, uint32_t id, const struct spa_pod *param) {
    tr_capture_pw_t *pw = (tr_capture_pw_t *)userdata;
    if (!pw || !param || id != SPA_PARAM_Format) {
        return;
    }

    struct spa_video_info info;
    memset(&info, 0, sizeof(info));
    if (spa_format_parse(param, &info.media_type, &info.media_subtype) < 0) {
        return;
    }
    if (info.media_type != SPA_MEDIA_TYPE_video ||
        info.media_subtype != SPA_MEDIA_SUBTYPE_raw) {
        return;
    }
    if (spa_format_video_raw_parse(param, &info.info.raw) < 0) {
        return;
    }

    uint32_t drm_fmt = tr_pw_spa_format_to_drm((uint32_t)info.info.raw.format);
    if (drm_fmt == 0u || info.info.raw.size.width == 0u || info.info.raw.size.height == 0u) {
        return;
    }

    pw->width      = info.info.raw.size.width;
    pw->height     = info.info.raw.size.height;
    pw->drm_format = drm_fmt;
    pw->has_format = true;

    tr_portal_session_update_stream_size(pw->portal, pw->width, pw->height);
    update_buffer_params_locked(pw);
}

static void on_stream_add_buffer(void *userdata, struct pw_buffer *buffer) {
    (void)userdata;
    if (!buffer) {
        return;
    }
    uintptr_t id = (uintptr_t)atomic_fetch_add(&g_pw_dmabuf_seq, 1);
    buffer->user_data = (void *)id;
}

static void on_stream_remove_buffer(void *userdata, struct pw_buffer *buffer) {
    (void)userdata;
    if (buffer) {
        buffer->user_data = NULL;
    }
}

static void update_cursor_meta(tr_capture_pw_t *pw, struct spa_buffer *buf) {
    struct spa_meta *meta = spa_buffer_find_meta(buf, SPA_META_Cursor);
    if (!meta || !meta->data || meta->size < sizeof(struct spa_meta_cursor)) {
        return;
    }
    const struct spa_meta_cursor *mc = (const struct spa_meta_cursor *)meta->data;
    if (!spa_meta_cursor_is_valid(mc)) {
        return;
    }
    pw->cursor_x = mc->position.x;
    pw->cursor_y = mc->position.y;
    pw->has_cursor_pos = true;

    if (mc->bitmap_offset >= sizeof(struct spa_meta_cursor) &&
        mc->bitmap_offset + sizeof(struct spa_meta_bitmap) <= meta->size) {
        const struct spa_meta_bitmap *mb =
            (const struct spa_meta_bitmap *)((const uint8_t *)mc + mc->bitmap_offset);
        if (!spa_meta_bitmap_is_valid(mb)) {
            return;
        }
        if (mb->offset == 0u || mb->size.width == 0u || mb->size.height == 0u) {
            tr_pw_cursor_state_clear_bitmap(&pw->cursor);
            return;
        }
        size_t data_off = (size_t)mc->bitmap_offset + (size_t)mb->offset;
        if (mb->offset >= sizeof(struct spa_meta_bitmap) && data_off < meta->size) {
            uint32_t drm_fmt = tr_pw_spa_format_to_drm(mb->format);
            if (drm_fmt != 0u) {
                const uint8_t *px = (const uint8_t *)mc + data_off;
                size_t px_avail = meta->size - data_off;
                uint32_t stride = mb->stride > 0 ? (uint32_t)mb->stride : 0u;
                (void)tr_pw_cursor_state_update_bitmap(
                    &pw->cursor, drm_fmt, mb->size.width, mb->size.height, stride,
                    mc->hotspot.x, mc->hotspot.y, px, px_avail);
            }
        }
    }
}

static void on_stream_process(void *userdata) {
    tr_capture_pw_t *pw = (tr_capture_pw_t *)userdata;
    if (!pw || !pw->stream || atomic_load(&pw->stopping)) {
        return;
    }

    struct pw_buffer *b = pw_stream_dequeue_buffer(pw->stream);
    if (!b) {
        return;
    }
    for (;;) {
        struct pw_buffer *next = pw_stream_dequeue_buffer(pw->stream);
        if (!next) {
            break;
        }
        pw_stream_queue_buffer(pw->stream, b);
        b = next;
    }

    if (!pw->has_format || !pw->on_frame || !b->buffer || b->buffer->n_datas < 1) {
        pw_stream_queue_buffer(pw->stream, b);
        return;
    }

    struct spa_data *d = &b->buffer->datas[0];
    if (!d->chunk || (d->chunk->flags & SPA_CHUNK_FLAG_CORRUPTED) != 0) {
        pw_stream_queue_buffer(pw->stream, b);
        return;
    }

    update_cursor_meta(pw, b->buffer);

    tr_frame_t frame;
    memset(&frame, 0, sizeof(frame));
    frame.width      = pw->width;
    frame.height     = pw->height;
    frame.drm_format = pw->drm_format;
    frame.dmabuf_fd  = -1;
    frame.pts_us     = mono_us();

    bool want_cursor = atomic_load(&pw->show_cursor);
    if (d->type == SPA_DATA_DmaBuf && d->fd >= 0 &&
        !atomic_load(&pw->dmabuf_disabled) && !want_cursor) {
        uint32_t stride = (d->chunk->stride > 0) ? (uint32_t)d->chunk->stride : (pw->width * 4u);
        uint64_t buf_id = (uint64_t)(uintptr_t)b->user_data;
        if (buf_id == 0u) {
            buf_id = (uint64_t)atomic_fetch_add(&g_pw_dmabuf_seq, 1);
        }
        frame.stride       = stride;
        frame.drm_modifier = 0;
        frame.dmabuf_id    = buf_id;
        frame.dmabuf_fd    = (int)d->fd;
        frame.is_dmabuf    = true;
        pw->on_frame(&frame, pw->userdata);
    } else if ((d->type == SPA_DATA_MemFd || d->type == SPA_DATA_MemPtr) && d->data != NULL) {
        uint32_t stride = 0u;
        size_t min_size = 0u;
        if (tr_pw_calc_frame_layout(pw->drm_format, pw->width, pw->height,
                                    d->chunk->stride > 0 ? (uint32_t)d->chunk->stride : 0u,
                                    d->chunk->offset,
                                    d->chunk->size,
                                    d->maxsize,
                                    &stride,
                                    &min_size)) {
            const uint8_t *pixels = (const uint8_t *)d->data + d->chunk->offset;
            if (want_cursor && pw->has_cursor_pos) {
                pixels = tr_pw_cursor_state_apply(
                    &pw->cursor, pixels, d->chunk->size,
                    pw->width, pw->height, stride, pw->drm_format,
                    pw->cursor_x, pw->cursor_y);
            }
            frame.stride   = stride;
            frame.shm_data = pixels;
            frame.shm_size = d->chunk->size;
            frame.is_dmabuf = false;
            pw->on_frame(&frame, pw->userdata);
        }
    }

    pw_stream_queue_buffer(pw->stream, b);
}

static const struct pw_stream_events k_pw_stream_events = {
    PW_VERSION_STREAM_EVENTS,
    .state_changed = on_stream_state_changed,
    .param_changed = on_stream_param_changed,
    .add_buffer    = on_stream_add_buffer,
    .remove_buffer = on_stream_remove_buffer,
    .process       = on_stream_process,
};

tr_capture_pw_t *tr_capture_pw_create(tr_portal_session_t *portal,
                                      int target_fps,
                                      bool dmabuf_disabled,
                                      bool show_cursor,
                                      tr_frame_cb on_frame,
                                      void *userdata) {
    if (!portal || !on_frame) {
        return NULL;
    }
    int src_fd = tr_portal_session_pw_fd(portal);
    uint32_t node_id = tr_portal_session_stream_node_id(portal);
    if (src_fd < 0 || node_id == 0u) {
        return NULL;
    }
    int dup_fd = fcntl(src_fd, F_DUPFD_CLOEXEC, 0);
    if (dup_fd < 0) {
        return NULL;
    }

    pthread_once(&g_pw_cap_init_once, init_pw_cap_once);

    tr_capture_pw_t *pw = (tr_capture_pw_t *)calloc(1, sizeof(*pw));
    if (!pw) {
        close(dup_fd);
        return NULL;
    }
    pw->portal     = tr_portal_session_ref(portal);
    pw->target_fps = target_fps > 0 ? target_fps : 60;
    pw->on_frame   = on_frame;
    pw->userdata   = userdata;
    atomic_init(&pw->dmabuf_disabled, dmabuf_disabled);
    atomic_init(&pw->show_cursor, show_cursor);
    atomic_init(&pw->stopping, false);
    tr_pw_cursor_state_init(&pw->cursor, show_cursor);

    pw->loop = pw_thread_loop_new("tailremote-pw-cap", NULL);
    if (!pw->loop) {
        close(dup_fd);
        tr_portal_session_unref(pw->portal);
        free(pw);
        return NULL;
    }

    pw_thread_loop_lock(pw->loop);
    pw->ctx = pw_context_new(pw_thread_loop_get_loop(pw->loop), NULL, 0);
    if (!pw->ctx) {
        close(dup_fd);
        goto fail_locked;
    }

    pw->core = pw_context_connect_fd(pw->ctx, dup_fd, NULL, 0);
    if (!pw->core) {
        goto fail_locked;
    }

    struct pw_properties *props = pw_properties_new(
        PW_KEY_MEDIA_TYPE, "Video",
        PW_KEY_MEDIA_CATEGORY, "Capture",
        PW_KEY_MEDIA_ROLE, "Screen",
        NULL);
    pw->stream = pw_stream_new(pw->core, "tailremote-screencast", props);
    if (!pw->stream) {
        goto fail_locked;
    }
    pw_stream_add_listener(pw->stream, &pw->stream_listener, &k_pw_stream_events, pw);

    uint8_t pod_buf[1024];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(pod_buf, sizeof(pod_buf));
    struct spa_rectangle def_size = SPA_RECTANGLE(1920, 1080);
    struct spa_rectangle min_size = SPA_RECTANGLE(1, 1);
    struct spa_rectangle max_size = SPA_RECTANGLE(16384, 16384);
    struct spa_fraction def_fps   = SPA_FRACTION((uint32_t)pw->target_fps, 1);
    struct spa_fraction min_fps   = SPA_FRACTION(0, 1);
    struct spa_fraction max_fps   = SPA_FRACTION((uint32_t)(pw->target_fps > 60 ? pw->target_fps : 60), 1);

    const struct spa_pod *params[1];
    params[0] = spa_pod_builder_add_object(
        &b,
        SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat,
        SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video),
        SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
        SPA_FORMAT_VIDEO_format, SPA_POD_CHOICE_ENUM_Id(
            5,
            SPA_VIDEO_FORMAT_BGRx,
            SPA_VIDEO_FORMAT_BGRx,
            SPA_VIDEO_FORMAT_BGRA,
            SPA_VIDEO_FORMAT_RGBx,
            SPA_VIDEO_FORMAT_RGBA),
        SPA_FORMAT_VIDEO_size, SPA_POD_CHOICE_RANGE_Rectangle(&def_size, &min_size, &max_size),
        SPA_FORMAT_VIDEO_framerate, SPA_POD_CHOICE_RANGE_Fraction(&def_fps, &min_fps, &max_fps));

    enum pw_stream_flags flags =
        (enum pw_stream_flags)(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS);

    if (pw_stream_connect(pw->stream, PW_DIRECTION_INPUT, node_id, flags, params, 1) < 0) {
        goto fail_locked;
    }
    if (pw_thread_loop_start(pw->loop) < 0) {
        pw_stream_disconnect(pw->stream);
        goto fail_locked;
    }

    pw_thread_loop_unlock(pw->loop);
    return pw;

fail_locked:
    if (pw->stream) {
        pw_stream_destroy(pw->stream);
        pw->stream = NULL;
    }
    if (pw->core) {
        pw_core_disconnect(pw->core);
        pw->core = NULL;
    }
    if (pw->ctx) {
        pw_context_destroy(pw->ctx);
        pw->ctx = NULL;
    }
    pw_thread_loop_unlock(pw->loop);
    pw_thread_loop_destroy(pw->loop);
    tr_portal_session_unref(pw->portal);
    free(pw);
    return NULL;
}

void tr_capture_pw_set_show_cursor(tr_capture_pw_t *pw, bool show) {
    if (!pw || !pw->loop) {
        return;
    }
    if (atomic_exchange(&pw->show_cursor, show) != show) {
        pw_thread_loop_lock(pw->loop);
        tr_pw_cursor_state_set_visible(&pw->cursor, show);
        update_buffer_params_locked(pw);
        pw_thread_loop_unlock(pw->loop);
    }
}

void tr_capture_pw_disable_dmabuf(tr_capture_pw_t *pw) {
    if (!pw || !pw->loop) {
        return;
    }
    if (!atomic_exchange(&pw->dmabuf_disabled, true)) {
        pw_thread_loop_lock(pw->loop);
        update_buffer_params_locked(pw);
        pw_thread_loop_unlock(pw->loop);
    }
}

void tr_capture_pw_destroy(tr_capture_pw_t *pw) {
    if (!pw) {
        return;
    }
    atomic_store(&pw->stopping, true);
    if (pw->loop) {
        pw_thread_loop_lock(pw->loop);
        if (pw->stream) {
            pw_stream_disconnect(pw->stream);
            pw_stream_destroy(pw->stream);
            pw->stream = NULL;
        }
        if (pw->core) {
            pw_core_disconnect(pw->core);
            pw->core = NULL;
        }
        if (pw->ctx) {
            pw_context_destroy(pw->ctx);
            pw->ctx = NULL;
        }
        pw_thread_loop_unlock(pw->loop);
        pw_thread_loop_stop(pw->loop);
        pw_thread_loop_destroy(pw->loop);
        pw->loop = NULL;
    }
    if (pw->portal) {
        tr_portal_session_unref(pw->portal);
        pw->portal = NULL;
    }
    tr_pw_cursor_state_destroy(&pw->cursor);
    free(pw);
}

#else

tr_capture_pw_t *tr_capture_pw_create(tr_portal_session_t *portal,
                                      int target_fps,
                                      bool dmabuf_disabled,
                                      bool show_cursor,
                                      tr_frame_cb on_frame,
                                      void *userdata) {
    (void)portal;
    (void)target_fps;
    (void)dmabuf_disabled;
    (void)show_cursor;
    (void)on_frame;
    (void)userdata;
    return NULL;
}

void tr_capture_pw_set_show_cursor(tr_capture_pw_t *pw, bool show) {
    (void)pw;
    (void)show;
}

void tr_capture_pw_disable_dmabuf(tr_capture_pw_t *pw) {
    (void)pw;
}

void tr_capture_pw_destroy(tr_capture_pw_t *pw) {
    (void)pw;
}

#endif /* TAILREMOTE_HAS_PIPEWIRE */
