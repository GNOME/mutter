/*
 * presentation-time protocol
 *
 * Copyright (C) 2020 Ivan Molodetskikh <yalterz@gmail.com>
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

#include "config.h"

#include <glib.h>

#include "compositor/meta-surface-actor-wayland.h"
#include "wayland/meta-wayland-cursor-surface.h"
#include "wayland/meta-wayland-presentation-time-private.h"
#include "wayland/meta-wayland-private.h"
#include "wayland/meta-wayland-surface-private.h"
#include "wayland/meta-wayland-outputs.h"
#include "wayland/meta-wayland-versions.h"

#include "presentation-time-server-protocol.h"

static void
wp_presentation_feedback_destructor (struct wl_resource *resource)
{
  MetaWaylandPresentationFeedback *feedback =
    wl_resource_get_user_data (resource);

  wl_list_remove (&feedback->link);
  g_clear_object (&feedback->surface);
  g_free (feedback);
}

static void
wp_presentation_destroy (struct wl_client   *client,
                         struct wl_resource *resource)
{
  wl_resource_destroy (resource);
}

static void
wp_presentation_feedback (struct wl_client   *client,
                          struct wl_resource *resource,
                          struct wl_resource *surface_resource,
                          uint32_t            callback_id)
{
  MetaWaylandSurface *surface = wl_resource_get_user_data (surface_resource);
  MetaWaylandSurfaceState *pending;
  MetaWaylandPresentationFeedback *feedback;

  feedback = g_new0 (MetaWaylandPresentationFeedback, 1);
  wl_list_init (&feedback->link);
  feedback->resource = wl_resource_create (client,
                                           &wp_presentation_feedback_interface,
                                           wl_resource_get_version (resource),
                                           callback_id);
  wl_resource_set_implementation (feedback->resource,
                                  NULL,
                                  feedback,
                                  wp_presentation_feedback_destructor);

  if (surface == NULL)
    {
      g_warn_if_reached ();
      meta_wayland_presentation_feedback_discard (feedback);
      return;
    }

  pending = meta_wayland_surface_get_pending_state (surface);
  wl_list_insert (&pending->presentation_feedback_list, &feedback->link);

  feedback->surface = g_object_ref (surface);
}

static const struct wp_presentation_interface
meta_wayland_presentation_interface = {
  wp_presentation_destroy,
  wp_presentation_feedback,
};

static void
wp_presentation_bind (struct wl_client *client,
                      void             *data,
                      uint32_t          version,
                      uint32_t          id)
{
  struct wl_resource *resource;

  resource = wl_resource_create (client,
                                 &wp_presentation_interface,
                                 version,
                                 id);
  wl_resource_set_implementation (resource,
                                  &meta_wayland_presentation_interface,
                                  NULL,
                                  NULL);

  /* Presentation timestamps in Mutter are guaranteed to be CLOCK_MONOTONIC. */
  wp_presentation_send_clock_id (resource, CLOCK_MONOTONIC);
}

static struct wl_list *
meta_wayland_presentation_time_ensure_feedbacks (MetaWaylandPresentationTime *presentation_time,
                                                 ClutterStageView            *stage_view,
                                                 int64_t                      view_frame_counter);

static void
on_after_paint (ClutterStage          *stage,
                ClutterStageView      *stage_view,
                ClutterFrame          *frame,
                MetaWaylandCompositor *compositor)
{
  struct wl_list *frame_feedbacks;
  GList *l;

  frame_feedbacks =
    meta_wayland_presentation_time_ensure_feedbacks (&compositor->presentation_time,
                                                     stage_view, frame->frame_count);

  l = compositor->presentation_time.feedback_surfaces;
  while (l)
    {
      GList *l_cur = l;
      MetaWaylandSurface *surface = l->data;
      MetaSurfaceActor *actor;

      l = l->next;

      actor = meta_wayland_surface_get_actor (surface);
      if (!actor)
        continue;

      if (!meta_surface_actor_wayland_is_view_primary (actor,
                                                       stage_view))
        continue;

      if (!wl_list_empty (&surface->presentation_time.feedback_list))
        {
          /* Add feedbacks to the list to be fired on presentation. */
          wl_list_insert_list (frame_feedbacks,
                               &surface->presentation_time.feedback_list);
          wl_list_init (&surface->presentation_time.feedback_list);
        }

      compositor->presentation_time.feedback_surfaces =
        g_list_delete_link (compositor->presentation_time.feedback_surfaces,
                            l_cur);
    }
}

static void
destroy_feedback_list (gpointer data)
{
  struct wl_list *feedbacks = data;

  while (!wl_list_empty (feedbacks))
    {
      MetaWaylandPresentationFeedback *feedback =
        wl_container_of (feedbacks->next, feedback, link);

      meta_wayland_presentation_feedback_discard (feedback);
    }

  g_free (feedbacks);
}

static void
on_monitors_changed (MetaMonitorManager    *manager,
                     MetaWaylandCompositor *compositor)
{
  /* All ClutterStageViews were re-created, so clear our map. */
  g_hash_table_remove_all (compositor->presentation_time.feedbacks);
}

void
meta_wayland_presentation_time_finalize (MetaWaylandCompositor *compositor)
{
  MetaBackend *backend = meta_context_get_backend (compositor->context);
  MetaMonitorManager *monitor_manager =
    meta_backend_get_monitor_manager (backend);

  g_hash_table_destroy (compositor->presentation_time.feedbacks);

  g_signal_handlers_disconnect_by_func (monitor_manager, on_monitors_changed,
                                        compositor);
  g_signal_handlers_disconnect_by_func (monitor_manager, on_after_paint,
                                        compositor);
}

void
meta_wayland_init_presentation_time (MetaWaylandCompositor *compositor)
{
  MetaContext *context = compositor->context;
  MetaBackend *backend = meta_context_get_backend (context);
  MetaMonitorManager *monitor_manager =
    meta_backend_get_monitor_manager (backend);
  ClutterActor *stage = meta_backend_get_stage (backend);

  compositor->presentation_time.feedbacks =
    g_hash_table_new_full (NULL, NULL, NULL,
                           (GDestroyNotify) g_hash_table_destroy);

  g_signal_connect (monitor_manager, "monitors-changed-internal",
                    G_CALLBACK (on_monitors_changed), compositor);

  g_signal_connect (stage, "after-paint",
                    G_CALLBACK (on_after_paint), compositor);

  if (wl_global_create (compositor->wayland_display,
                        &wp_presentation_interface,
                        META_WP_PRESENTATION_VERSION,
                        NULL,
                        wp_presentation_bind) == NULL)
    g_error ("Failed to register a global wp_presentation object");
}

void
meta_wayland_presentation_feedback_discard (MetaWaylandPresentationFeedback *feedback)
{
  wp_presentation_feedback_send_discarded (feedback->resource);
  wl_resource_destroy (feedback->resource);
}

static void
maybe_update_presentation_sequence (MetaWaylandSurface *surface,
                                    ClutterFrameInfo   *frame_info,
                                    MetaWaylandOutput  *output)
{
  unsigned int sequence_delta;

  if (surface->presentation_time.last_output == output &&
      surface->presentation_time.last_view_frame_counter ==
      frame_info->view_frame_counter)
    return;

  surface->presentation_time.last_view_frame_counter =
    frame_info->view_frame_counter;

  if (!(frame_info->flags & CLUTTER_FRAME_INFO_FLAG_VSYNC))
    goto invalid_sequence;

  /* Getting sequence = 0 after sequence = UINT_MAX is likely valid (32-bit
   * overflow, on a 144 Hz display that's ~173 days of operation). Getting it
   * otherwise is usually a driver bug.
   */
  if (frame_info->sequence == 0 &&
      !(surface->presentation_time.is_last_output_sequence_valid &&
        surface->presentation_time.last_output_sequence == UINT_MAX))
    {
      g_warning_once ("Invalid sequence for VSYNC frame info");
      goto invalid_sequence;
    }

  if (surface->presentation_time.is_last_output_sequence_valid &&
      surface->presentation_time.last_output == output)
    {
      sequence_delta =
        frame_info->sequence - surface->presentation_time.last_output_sequence;
    }
  else
    {
      /* Sequence generally has different base between different outputs, but we
       * want to keep it monotonic and without sudden jumps when the surface is
       * moved between outputs. This matches the Xorg behavior with regards to
       * the GLX_OML_sync_control implementation.
       */
      sequence_delta = 1;
    }

  surface->presentation_time.sequence += sequence_delta;
  surface->presentation_time.last_output = output;
  surface->presentation_time.last_output_sequence = frame_info->sequence;
  surface->presentation_time.is_last_output_sequence_valid = TRUE;

  return;

invalid_sequence:
  surface->presentation_time.sequence += 1;
  surface->presentation_time.last_output = output;
  surface->presentation_time.is_last_output_sequence_valid = FALSE;
}

static void
meta_wayland_presentation_feedback_present (MetaWaylandPresentationFeedback *feedback,
                                            ClutterFrameInfo                *frame_info,
                                            ClutterStageView                *stage_view,
                                            MetaWaylandOutput               *output)
{
  MetaWaylandSurface *surface = feedback->surface;
  ClutterFrameClock *frame_clock =
    clutter_stage_view_get_frame_clock (stage_view);
  ClutterFrameClockMode frame_clock_mode =
    clutter_frame_clock_get_mode (frame_clock);
  int64_t time_us = frame_info->presentation_time;
  uint64_t time_s;
  uint32_t tv_sec_hi, tv_sec_lo, tv_nsec;
  uint32_t refresh_interval_ns;
  uint32_t seq_hi, seq_lo;
  uint32_t flags;
  const GList *l;

  if (output == NULL)
    {
      g_warning ("Output is NULL while sending presentation feedback");
      meta_wayland_presentation_feedback_discard (feedback);
      return;
    }

  time_s = us2s (time_us);

  tv_sec_hi = time_s >> 32;
  tv_sec_lo = time_s;
  tv_nsec = (uint32_t) us2ns (time_us - s2us (time_s));

  /* The refresh rate interval is required to be 0 for vrr in version 1.*/
  if (frame_clock_mode == CLUTTER_FRAME_CLOCK_MODE_VARIABLE &&
      wl_resource_get_version (feedback->resource) == 1)
    refresh_interval_ns = 0;
  else
    refresh_interval_ns = (uint32_t) (0.5 + s2ns (1) / frame_info->refresh_rate);

  maybe_update_presentation_sequence (surface, frame_info, output);

  seq_hi = surface->presentation_time.sequence >> 32;
  seq_lo = surface->presentation_time.sequence;

  flags = WP_PRESENTATION_FEEDBACK_KIND_HW_COMPLETION;

  if (frame_info->flags & CLUTTER_FRAME_INFO_FLAG_HW_CLOCK)
    flags |= WP_PRESENTATION_FEEDBACK_KIND_HW_CLOCK;

  if (frame_info->flags & CLUTTER_FRAME_INFO_FLAG_ZERO_COPY)
    flags |= WP_PRESENTATION_FEEDBACK_KIND_ZERO_COPY;

  if (frame_info->flags & CLUTTER_FRAME_INFO_FLAG_VSYNC)
    flags |= WP_PRESENTATION_FEEDBACK_KIND_VSYNC;

  if (wl_resource_get_version (feedback->resource) >=
      WP_PRESENTATION_FEEDBACK_KIND_VARIABLE_RATE_SINCE_VERSION)
    {
      if (frame_clock_mode == CLUTTER_FRAME_CLOCK_MODE_VARIABLE)
        flags |= WP_PRESENTATION_FEEDBACK_KIND_VARIABLE_RATE;
      else if (frame_clock_mode == CLUTTER_FRAME_CLOCK_MODE_FIXED)
        flags |= WP_PRESENTATION_FEEDBACK_KIND_FIXED_RATE;
    }

  for (l = meta_wayland_output_get_resources (output); l; l = l->next)
    {
      struct wl_resource *output_resource = l->data;

      if (feedback->resource->client == output_resource->client)
        {
          wp_presentation_feedback_send_sync_output (feedback->resource,
                                                     output_resource);
        }
    }

  wp_presentation_feedback_send_presented (feedback->resource,
                                           tv_sec_hi,
                                           tv_sec_lo,
                                           tv_nsec,
                                           refresh_interval_ns,
                                           seq_hi,
                                           seq_lo,
                                           flags);

  wl_resource_destroy (feedback->resource);
}

static struct wl_list *
meta_wayland_presentation_time_ensure_feedbacks (MetaWaylandPresentationTime *presentation_time,
                                                 ClutterStageView            *stage_view,
                                                 int64_t                      view_frame_counter)
{
  GHashTable *view_frames;
  struct wl_list *list;

  view_frames = g_hash_table_lookup (presentation_time->feedbacks, stage_view);
  if (!view_frames)
    {
      view_frames = g_hash_table_new_full (g_int64_hash, g_int64_equal, g_free,
                                           destroy_feedback_list);
      g_hash_table_insert (presentation_time->feedbacks, stage_view, view_frames);
    }

  list = g_hash_table_lookup (view_frames, &view_frame_counter);
  if (!list)
    {
      int64_t *key;

      key = g_new (int64_t, 1);
      *key = view_frame_counter;
      list = g_new0 (struct wl_list, 1);
      wl_list_init (list);
      g_hash_table_insert (view_frames, key, list);
    }

  return list;
}

static MetaWaylandOutput *
get_output_for_stage_view (MetaWaylandCompositor *compositor,
                           ClutterStageView      *stage_view)
{
  MetaCrtc *crtc;
  MetaOutput *output;
  MetaMonitor *monitor;

  crtc = meta_renderer_view_get_crtc (META_RENDERER_VIEW (stage_view));

  /*
   * All outputs occupy the same region of the screen, as their contents are
   * the same, so pick the first one.
   */
  output = meta_crtc_get_outputs (crtc)->data;

  monitor = meta_output_get_monitor (output);
  return g_hash_table_lookup (compositor->outputs,
                              meta_monitor_get_spec (monitor));
}

void
meta_wayland_presentation_time_notify_frame_presented (MetaWaylandCompositor *compositor,
                                                       ClutterStageView      *stage_view,
                                                       ClutterFrameInfo      *frame_info)
{
  struct wl_list *feedbacks;
  GHashTable *view_frames;
  GHashTableIter iter;
  int64_t *view_frame_counter;

  view_frames = g_hash_table_lookup (compositor->presentation_time.feedbacks,
                                     stage_view);
  if (!view_frames)
    return;

  g_hash_table_iter_init (&iter, view_frames);
  while (g_hash_table_iter_next (&iter,
                                 (gpointer *) &view_frame_counter,
                                 (gpointer *) &feedbacks))
    {
      MetaWaylandPresentationFeedback *feedback, *next;

      if (*view_frame_counter > frame_info->view_frame_counter)
        continue;

      if (*view_frame_counter == frame_info->view_frame_counter)
        {
          MetaWaylandOutput *output;

          output = get_output_for_stage_view (compositor, stage_view);
          wl_list_for_each_safe (feedback, next, feedbacks, link)
            {
              meta_wayland_presentation_feedback_present (feedback,
                                                          frame_info,
                                                          stage_view,
                                                          output);
            }
        }

      /* This discards feedbacks for older frames which were never presented */
      g_hash_table_iter_remove (&iter);
    }

  g_hash_table_remove (view_frames, &frame_info->view_frame_counter);
}

static gboolean
feedback_is_replaced (struct wl_list                  *feedbacks,
                      MetaWaylandPresentationFeedback *feedback)
{
  MetaWaylandPresentationFeedback *other_feedback;

  wl_list_for_each (other_feedback, feedbacks, link)
    {
      if (other_feedback->surface == feedback->surface)
        return TRUE;
    }

  return FALSE;
}

void
meta_wayland_presentation_time_notify_frame_discarded (MetaWaylandCompositor *compositor,
                                                       ClutterStageView      *stage_view,
                                                       CoglFrameInfo         *frame_info)
{
  int64_t view_frame_counter;
  GHashTable *view_frames;
  struct wl_list *frame_feedbacks;
  MetaWaylandPresentationFeedback *feedback, *next;

  view_frame_counter = cogl_frame_info_get_view_frame_counter (frame_info);

  view_frames = g_hash_table_lookup (compositor->presentation_time.feedbacks,
                                     stage_view);
  if (!view_frames)
    return;

  frame_feedbacks = g_hash_table_lookup (view_frames, &view_frame_counter);

  if (frame_feedbacks)
    {
      GHashTableIter iter;
      int64_t *other_view_frame_counter;
      struct wl_list *other_feedbacks;
      struct wl_list *follow_up_frame_feedbacks = NULL;
      int64_t follow_up_frame_counter = INT64_MAX;
      struct wl_list pending_surface_feedbacks;

      g_hash_table_iter_init (&iter, view_frames);
      while (g_hash_table_iter_next (&iter,
                                     (gpointer *) &other_view_frame_counter,
                                     (gpointer *) &other_feedbacks))
        {
          if (*other_view_frame_counter > view_frame_counter &&
              *other_view_frame_counter < follow_up_frame_counter)
            {
              follow_up_frame_counter = MIN (follow_up_frame_counter,
                                             *other_view_frame_counter);
              follow_up_frame_feedbacks = other_feedbacks;
            }
        }

      /* For each feedback associated with the discarded frame, find if there is
       * any new pending frame that should cause it to be discarded, or whether
       * it should be migrated to the new frame.
       *
       * If no new frame is found, and there was no surface level feedbacks,
       * move it back to the surface so that any future frame can handle it
       * again.
       */
      wl_list_init (&pending_surface_feedbacks);
      wl_list_for_each_safe (feedback, next, frame_feedbacks, link)
        {
          MetaWaylandSurface *surface = feedback->surface;

          /* Conditionally migrate feedback; if not migrated, it'll be
           * discarded when removed from the hash table.
           */
          if (follow_up_frame_feedbacks)
            {
              if (!feedback_is_replaced (follow_up_frame_feedbacks, feedback))
                {
                  wl_list_remove (&feedback->link);
                  wl_list_insert (follow_up_frame_feedbacks, &feedback->link);
                }
            }
          else if (wl_list_empty (&surface->presentation_time.feedback_list))
            {
              wl_list_remove (&feedback->link);
              wl_list_insert (&pending_surface_feedbacks, &feedback->link);
            }
        }

      wl_list_for_each_safe (feedback, next, &pending_surface_feedbacks, link)
        {
          MetaWaylandSurface *surface = feedback->surface;

          wl_list_remove (&feedback->link);
          wl_list_insert (&surface->presentation_time.feedback_list,
                          &feedback->link);

          meta_wayland_compositor_ensure_presentation_feedback_surface (
            compositor,
            surface);
        }
    }

  g_hash_table_remove (view_frames, &view_frame_counter);
}

void
meta_wayland_presentation_time_cursor_painted (MetaWaylandPresentationTime *presentation_time,
                                               ClutterStageView            *stage_view,
                                               int64_t                      view_frame_counter,
                                               MetaWaylandCursorSurface    *cursor_surface)
{
  MetaWaylandSurfaceRole *role = META_WAYLAND_SURFACE_ROLE (cursor_surface);
  MetaWaylandSurface *surface = meta_wayland_surface_role_get_surface (role);
  struct wl_list *feedbacks;

  if (wl_list_empty (&surface->presentation_time.feedback_list))
    return;

  /* Add new feedbacks. */
  feedbacks =
    meta_wayland_presentation_time_ensure_feedbacks (presentation_time,
                                                     stage_view,
                                                     view_frame_counter);
  wl_list_insert_list (feedbacks,
                       &surface->presentation_time.feedback_list);
  wl_list_init (&surface->presentation_time.feedback_list);
}
