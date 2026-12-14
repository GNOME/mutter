/* -*- mode: C; c-file-style: "gnu"; indent-tabs-mode: nil; -*- */

/*
 * Copyright (C) 2015-2017 Red Hat Inc.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, see <http://www.gnu.org/licenses/>.
 *
 */

#pragma once

#include <glib-object.h>

#include "backends/meta-backend-private.h"
#include "backends/meta-cursor-renderer.h"
#include "backends/meta-renderer.h"
#include "clutter/clutter.h"
#include "cogl/cogl.h"
#include "meta/boxes.h"

typedef struct _MetaScreenCastStream MetaScreenCastStream;

typedef enum _MetaScreenCastRecordFlag
{
  META_SCREEN_CAST_RECORD_FLAG_NONE = 0,
  META_SCREEN_CAST_RECORD_FLAG_CURSOR_ONLY = 1 << 0,
} MetaScreenCastRecordFlag;

typedef enum _MetaScreenCastRecordResult
{
  META_SCREEN_CAST_RECORD_RESULT_RECORDED_NOTHING = 0,
  META_SCREEN_CAST_RECORD_RESULT_RECORDED_FRAME = 1 << 0,
  META_SCREEN_CAST_RECORD_RESULT_RECORDED_CURSOR = 1 << 1,
} MetaScreenCastRecordResult;

typedef enum _MetaScreenCastPaintPhase
{
  META_SCREEN_CAST_PAINT_PHASE_DETACHED,
  META_SCREEN_CAST_PAINT_PHASE_PRE_PAINT,
  META_SCREEN_CAST_PAINT_PHASE_PRE_SWAP_BUFFER,
} MetaScreenCastPaintPhase;

typedef struct _MetaTagEntry
{
  char *key;
  char *value;
} MetaTagEntry;

typedef struct _MetaScreenCastFormat
{
  CoglPixelFormat format;
  ClutterColorState *color_state;
} MetaScreenCastFormat;

/* Declare some SPA types to avoid including the headers in too many places. */
struct spa_meta_cursor;
struct spa_video_info_raw;

#define META_TYPE_SCREEN_CAST_STREAM_SRC (meta_screen_cast_stream_src_get_type ())
G_DECLARE_DERIVABLE_TYPE (MetaScreenCastStreamSrc,
                          meta_screen_cast_stream_src,
                          META, SCREEN_CAST_STREAM_SRC,
                          GObject)

struct _MetaScreenCastStreamSrcClass
{
  GObjectClass parent_class;

  gboolean (* get_specs) (MetaScreenCastStreamSrc *src,
                          int                     *width,
                          int                     *height,
                          float                   *frame_rate);
  void (* enable) (MetaScreenCastStreamSrc *src);
  void (* disable) (MetaScreenCastStreamSrc *src);
  gboolean (* record_to_buffer) (MetaScreenCastStreamSrc  *src,
                                 MetaScreenCastRecordFlag  flags,
                                 MetaScreenCastPaintPhase  paint_phase,
                                 int                       width,
                                 int                       height,
                                 int                       stride,
                                 uint8_t                  *data,
                                 MtkRegion                *damage,
                                 GError                  **error);
  gboolean (* record_to_framebuffer) (MetaScreenCastStreamSrc   *src,
                                      MetaScreenCastPaintPhase   paint_phase,
                                      CoglFramebuffer           *framebuffer,
                                      MtkRegion                 *damage,
                                      GError                   **error);
  void (* queue_follow_up) (MetaScreenCastStreamSrc  *src,
                            MetaScreenCastRecordFlag  flags);

  gboolean (* get_videocrop) (MetaScreenCastStreamSrc *src,
                              MtkRectangle            *crop_rect);
  gboolean (* is_cursor_metadata_valid) (MetaScreenCastStreamSrc *src);
  void (* set_cursor_metadata) (MetaScreenCastStreamSrc *src,
                                struct spa_meta_cursor  *spa_meta_cursor);

  void (* notify_params_updated) (MetaScreenCastStreamSrc   *src,
                                  struct spa_video_info_raw *video_format);

  const MetaScreenCastFormat * (* get_formats) (MetaScreenCastStreamSrc *src);

  void (* dispatch) (MetaScreenCastStreamSrc *src);

  void (* append_tags) (MetaScreenCastStreamSrc *src,
                        GArray                  *tags);
  void (* tag_changed) (MetaScreenCastStreamSrc *src,
                        const char              *key,
                        const char              *value);
};

void meta_screen_cast_stream_src_close (MetaScreenCastStreamSrc *src);

gboolean meta_screen_cast_stream_src_is_enabled (MetaScreenCastStreamSrc *src);

void meta_screen_cast_stream_src_accumulate_damage (MetaScreenCastStreamSrc  *src,
                                                    MetaScreenCastRecordFlag  flags,
                                                    const MtkRegion          *redraw_clip);
gboolean meta_screen_cast_stream_src_has_damage (MetaScreenCastStreamSrc *src);

MetaScreenCastRecordResult meta_screen_cast_stream_src_maybe_record_frame (MetaScreenCastStreamSrc  *src,
                                                                           MetaScreenCastRecordFlag  flags,
                                                                           MetaScreenCastPaintPhase  paint_phase,
                                                                           const MtkRegion          *redraw_clip);

MetaScreenCastRecordResult meta_screen_cast_stream_src_maybe_record_frame_with_timestamp (MetaScreenCastStreamSrc  *src,
                                                                                          MetaScreenCastRecordFlag  flags,
                                                                                          MetaScreenCastPaintPhase  paint_phase,
                                                                                          const MtkRegion          *redraw_clip,
                                                                                          int64_t                   frame_timestamp_us);

MetaScreenCastRecordResult meta_screen_cast_stream_src_record_frame (MetaScreenCastStreamSrc  *src,
                                                                     MetaScreenCastRecordFlag  flags,
                                                                     MetaScreenCastPaintPhase  paint_phase,
                                                                     const MtkRegion          *redraw_clip);

MetaScreenCastRecordResult meta_screen_cast_stream_src_record_frame_with_timestamp (MetaScreenCastStreamSrc  *src,
                                                                                    MetaScreenCastRecordFlag  flags,
                                                                                    MetaScreenCastPaintPhase  paint_phase,
                                                                                    const MtkRegion          *redraw_clip,
                                                                                    int64_t                   frame_timestamp_us);

gboolean meta_screen_cast_stream_src_is_driving (MetaScreenCastStreamSrc *src);

void meta_screen_cast_stream_src_request_process (MetaScreenCastStreamSrc *src);

MetaScreenCastStream * meta_screen_cast_stream_src_get_stream (MetaScreenCastStreamSrc *src);

void meta_screen_cast_stream_src_paint_to_framebuffer_clipped (MetaScreenCastStreamSrc *src,
                                                               CoglFramebuffer   *framebuffer,
                                                               MtkRectangle      *area,
                                                               float              scale,
                                                               ClutterColorState *color_state,
                                                               MtkRegion         *damage,
                                                               ClutterPaintFlag   paint_flags);

gboolean meta_screen_cast_stream_src_paint_to_buffer (MetaScreenCastStreamSrc   *src,
                                                      ClutterColorState         *color_state,
                                                      CoglFramebuffer           *framebuffer,
                                                      MtkRectangle              *area,
                                                      float                      scale,
                                                      int                        width,
                                                      int                        height,
                                                      int                        stride,
                                                      uint8_t                   *data,
                                                      CoglPixelFormat            format,
                                                      MtkRegion                 *damage,
                                                      GError                   **error);

gboolean meta_screen_cast_stream_src_draw_cursor_into (MetaScreenCastStreamSrc  *src,
                                                       CoglTexture              *cursor_texture,
                                                       int                       width,
                                                       int                       height,
                                                       const graphene_matrix_t  *matrix,
                                                       uint8_t                  *data,
                                                       GError                  **error);

void meta_screen_cast_stream_src_unset_cursor_metadata (MetaScreenCastStreamSrc *src,
                                                        struct spa_meta_cursor  *spa_meta_cursor);

void meta_screen_cast_stream_src_set_cursor_position_metadata (MetaScreenCastStreamSrc *src,
                                                               struct spa_meta_cursor  *spa_meta_cursor,
                                                               int                      x,
                                                               int                      y);

void meta_screen_cast_stream_src_set_empty_cursor_sprite_metadata (MetaScreenCastStreamSrc *src,
                                                                   struct spa_meta_cursor  *spa_meta_cursor,
                                                                   int                      x,
                                                                   int                      y);

void meta_screen_cast_stream_src_set_cursor_sprite_metadata (MetaScreenCastStreamSrc *src,
                                                             struct spa_meta_cursor  *spa_meta_cursor,
                                                             ClutterCursor           *cursor,
                                                             int                      x,
                                                             int                      y,
                                                             float                    view_scale);

gboolean meta_screen_cast_stream_src_uses_dma_bufs (MetaScreenCastStreamSrc *src);

const MetaScreenCastFormat * meta_screen_cast_stream_src_get_formats (MetaScreenCastStreamSrc *src);

void meta_screen_cast_stream_src_queue_empty_buffer (MetaScreenCastStreamSrc *src);

void meta_screen_cast_stream_src_renegotiate (MetaScreenCastStreamSrc *src);

ClutterColorState * meta_screen_cast_stream_src_get_color_state (MetaScreenCastStreamSrc *src);
