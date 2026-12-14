/*
 * Copyright (C) 2024 Red Hat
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
 */

#include "config.h"

#include "backends/meta-backlight-private.h"

#include "backends/meta-backend-private.h"

#include <glib.h>

enum
{
  PROP_0,

  PROP_BACKEND,
  PROP_NAME,
  PROP_MONITOR,

  PROP_BRIGHTNESS_MIN,
  PROP_BRIGHTNESS_MAX,
  PROP_BRIGHTNESS,
  PROP_CONTENT_ADAPTIVE_MIN,
  PROP_CONTENT_ADAPTIVE_MAX,
  PROP_CONTENT_ADAPTIVE_LEVEL,

  PROP_LAST,
};

static GParamSpec *obj_props[PROP_LAST];

typedef struct _MetaBacklightPrivate
{
  MetaBackend *backend;
  char *name;

  MetaMonitor *monitor; /* (unowned) */

  GCancellable *cancellable;

  int brightness_min;
  int brightness_max;
  int brightness_target;
  gboolean pending;

  GQueue pending_values;

  int content_adaptive_min;
  int content_adaptive_max;
  int content_adaptive_level;
} MetaBacklightPrivate;

G_DEFINE_ABSTRACT_TYPE_WITH_PRIVATE (MetaBacklight,
                                     meta_backlight,
                                     G_TYPE_OBJECT)

MetaBackend *
meta_backlight_get_backend (MetaBacklight *backlight)
{
  MetaBacklightPrivate *priv = meta_backlight_get_instance_private (backlight);

  return priv->backend;
}

const char *
meta_backlight_get_name (MetaBacklight *backlight)
{
  MetaBacklightPrivate *priv = meta_backlight_get_instance_private (backlight);

  return priv->name;
}

static void
meta_backlight_real_assign (MetaBacklight *backlight,
                            MetaMonitor   *monitor)
{
  MetaBacklightPrivate *priv = meta_backlight_get_instance_private (backlight);

  priv->monitor = monitor;
}

void
meta_backlight_assign (MetaBacklight *backlight,
                       MetaMonitor   *monitor)
{
  g_return_if_fail (META_IS_BACKLIGHT (backlight));

  META_BACKLIGHT_GET_CLASS (backlight)->assign (backlight, monitor);
}

MetaMonitor *
meta_backlight_get_monitor (MetaBacklight *backlight)
{
  MetaBacklightPrivate *priv = meta_backlight_get_instance_private (backlight);

  return priv->monitor;
}

gboolean
meta_backlight_has_pending (MetaBacklight *backlight)
{
  MetaBacklightPrivate *priv = meta_backlight_get_instance_private (backlight);

  return priv->pending;
}

void
meta_backlight_update_brightness_target (MetaBacklight *backlight,
                                         int            brightness)
{
  MetaBacklightPrivate *priv = meta_backlight_get_instance_private (backlight);
  GList *match;
  int new_brightness;

  /* Find the newest pending write with this value. The match stays in the
   * queue: a change event can read a newer write's value, and that write's
   * own event reads it again. */
  for (match = priv->pending_values.tail; match; match = match->prev)
    {
      if (GPOINTER_TO_INT (match->data) == brightness)
        break;
    }

  if (match)
    {
      while (priv->pending_values.head != match)
        g_queue_pop_head (&priv->pending_values);
      return;
    }

  g_queue_clear (&priv->pending_values);

  if (priv->brightness_target == brightness)
    return;

  new_brightness = CLAMP (brightness,
                          priv->brightness_min, priv->brightness_max);

  if (brightness != new_brightness)
    {
      g_warning ("Trying to set out-of-range brightness on %s (%s)",
                 priv->name,
                 g_type_name (G_OBJECT_TYPE (backlight)));
    }

  priv->brightness_target = new_brightness;
  g_object_notify_by_pspec (G_OBJECT (backlight), obj_props[PROP_BRIGHTNESS]);
}

static void
on_brightness_set (GObject      *source_object,
                   GAsyncResult *res,
                   gpointer      user_data)
{
  MetaBacklight *backlight = META_BACKLIGHT (source_object);
  MetaBacklightPrivate *priv = meta_backlight_get_instance_private (backlight);
  g_autoptr (GError) error = NULL;
  int brightness;

  priv->pending = FALSE;

  brightness =
    META_BACKLIGHT_GET_CLASS (backlight)->set_brightness_finish (backlight,
                                                                 res,
                                                                 &error);
  if (brightness < 0)
    {
      if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        return;

      g_warning ("Setting backlight on %s (%s) failed: %s",
                 priv->name,
                 g_type_name (G_OBJECT_TYPE (backlight)),
                 error->message);
      return;
    }

  /* This means the brightness got updated from the system and tried to
   * set it at the same time. Let's try to set the brightness the system
   * was setting to make sure we're in the correct state.
   */
  if (priv->brightness_target != brightness)
    {
      priv->pending = TRUE;

      g_queue_push_tail (&priv->pending_values,
                         GINT_TO_POINTER (priv->brightness_target));
      META_BACKLIGHT_GET_CLASS (backlight)->set_brightness (backlight,
                                                            priv->brightness_target,
                                                            priv->cancellable,
                                                            on_brightness_set,
                                                            NULL);
    }
}

/**
 * meta_backlight_set_brightness:
 * @backlight: A #MetaBacklight object
 * @brightness: The brightness target
 *
 * Sets the brightness target of the backlight. The target is a value between
 * the minimum and maximum brightness of the backlight.
 */
void
meta_backlight_set_brightness (MetaBacklight *backlight,
                               int            brightness)
{
  MetaBacklightPrivate *priv;
  int new_brightness;

  g_return_if_fail (META_IS_BACKLIGHT (backlight));

  priv = meta_backlight_get_instance_private (backlight);

  new_brightness = CLAMP (brightness,
                          priv->brightness_min, priv->brightness_max);

  if (brightness != new_brightness)
    {
      g_warning ("Trying to set out-of-range brightness on %s (%s)",
                 priv->name,
                 g_type_name (G_OBJECT_TYPE (backlight)));
    }

  if (priv->brightness_target == new_brightness)
    return;

  priv->brightness_target = new_brightness;
  g_object_notify_by_pspec (G_OBJECT (backlight), obj_props[PROP_BRIGHTNESS]);

  if (!priv->pending)
    {
      priv->pending = TRUE;

      g_queue_push_tail (&priv->pending_values,
                         GINT_TO_POINTER (priv->brightness_target));
      META_BACKLIGHT_GET_CLASS (backlight)->set_brightness (backlight,
                                                            priv->brightness_target,
                                                            priv->cancellable,
                                                            on_brightness_set,
                                                            NULL);
    }
}

/**
 * meta_backlight_get_brightness:
 * @backlight: A #MetaBacklight object
 *
 * Returns the brightness target of the backlight. The target is a value between
 * the minimum and maximum brightness of the backlight.
 *
 * Returns: The brightness target of the backlight.
 */
int
meta_backlight_get_brightness (MetaBacklight *backlight)
{
  MetaBacklightPrivate *priv;

  g_return_val_if_fail (META_IS_BACKLIGHT (backlight), -1);

  priv = meta_backlight_get_instance_private (backlight);

  return priv->brightness_target;
}

/**
 * meta_backlight_get_brightness_info:
 * @backlight: A #MetaBacklight object
 * @brightness_min_out: (out caller-allocates): minimum brightness
 * @brightness_max_out: (out caller-allocates): maximum brightness
 *
 * Returns the minimum and maximum supported brightness of the monitor.
 */
void
meta_backlight_get_brightness_info (MetaBacklight *backlight,
                                    int           *brightness_min_out,
                                    int           *brightness_max_out)
{
  MetaBacklightPrivate *priv;

  g_return_if_fail (META_IS_BACKLIGHT (backlight));

  priv = meta_backlight_get_instance_private (backlight);

  if (brightness_min_out)
    *brightness_min_out = priv->brightness_min;
  if (brightness_max_out)
    *brightness_max_out = priv->brightness_max;
}

/**
 * meta_backlight_get_content_adaptive_info:
 * @backlight: A #MetaBacklight object
 * @content_adaptive_min_out: (out caller-allocates): minimum level
 * @content_adaptive_max_out: (out caller-allocates): maximum level
 *
 * Returns the range of content-adaptive levels the panel supports, where the
 * minimum is always "feature off". A panel that cannot do this, or that only
 * supports turning the feature off, reports a range of zero to zero.
 * Levels in between are assumed to be contiguous.
 */
void
meta_backlight_get_content_adaptive_info (MetaBacklight *backlight,
                                          int           *content_adaptive_min_out,
                                          int           *content_adaptive_max_out)
{
  MetaBacklightPrivate *priv;

  g_return_if_fail (META_IS_BACKLIGHT (backlight));

  priv = meta_backlight_get_instance_private (backlight);

  if (content_adaptive_min_out)
    *content_adaptive_min_out = priv->content_adaptive_min;
  if (content_adaptive_max_out)
    *content_adaptive_max_out = priv->content_adaptive_max;
}

/**
 * meta_backlight_set_content_adaptive_level:
 * @backlight: A #MetaBacklight object
 * @content_adaptive_level: The requested level
 *
 * Requests a content-adaptive level from the panel, where higher levels trade
 * more color accuracy for battery life. This is a hint: it is recorded even
 * when the panel cannot honor it, and it may take effect only on the next
 * frame.
 */
void
meta_backlight_set_content_adaptive_level (MetaBacklight *backlight,
                                           int            content_adaptive_level)
{
  MetaBacklightPrivate *priv;

  g_return_if_fail (META_IS_BACKLIGHT (backlight));
  g_return_if_fail (content_adaptive_level >= 0);

  priv = meta_backlight_get_instance_private (backlight);

  if (priv->content_adaptive_level == content_adaptive_level)
    return;

  priv->content_adaptive_level = content_adaptive_level;
  g_object_notify_by_pspec (G_OBJECT (backlight),
                            obj_props[PROP_CONTENT_ADAPTIVE_LEVEL]);
}

/**
 * meta_backlight_get_content_adaptive_level:
 * @backlight: A #MetaBacklight object
 *
 * Returns the requested level, which is not necessarily what the panel is
 * doing. It can also change on its own, to follow the panel when the level
 * was changed elsewhere.
 *
 * Returns: The requested level.
 */
int
meta_backlight_get_content_adaptive_level (MetaBacklight *backlight)
{
  MetaBacklightPrivate *priv;

  g_return_val_if_fail (META_IS_BACKLIGHT (backlight), 0);

  priv = meta_backlight_get_instance_private (backlight);

  return priv->content_adaptive_level;
}

static void
meta_backlight_set_property (GObject      *object,
                             guint         prop_id,
                             const GValue *value,
                             GParamSpec   *pspec)
{
  MetaBacklight *backlight = META_BACKLIGHT (object);
  MetaBacklightPrivate *priv = meta_backlight_get_instance_private (backlight);

  switch (prop_id)
    {
    case PROP_BACKEND:
      priv->backend = g_value_get_object (value);
      break;
    case PROP_NAME:
      priv->name = g_strdup (g_value_get_string (value));
      break;
    case PROP_MONITOR:
      priv->monitor = g_value_get_object (value);
      break;
    case PROP_BRIGHTNESS_MIN:
      priv->brightness_min = g_value_get_int (value);
      break;
    case PROP_BRIGHTNESS_MAX:
      priv->brightness_max = g_value_get_int (value);
      break;
    case PROP_BRIGHTNESS:
      meta_backlight_set_brightness (backlight, g_value_get_int (value));
      break;
    case PROP_CONTENT_ADAPTIVE_MIN:
      priv->content_adaptive_min = g_value_get_int (value);
      break;
    case PROP_CONTENT_ADAPTIVE_MAX:
      priv->content_adaptive_max = g_value_get_int (value);
      break;
    case PROP_CONTENT_ADAPTIVE_LEVEL:
      meta_backlight_set_content_adaptive_level (backlight, g_value_get_int (value));
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
meta_backlight_get_property (GObject    *object,
                             guint       prop_id,
                             GValue     *value,
                             GParamSpec *pspec)
{
  MetaBacklight *backlight = META_BACKLIGHT (object);
  MetaBacklightPrivate *priv = meta_backlight_get_instance_private (backlight);

  switch (prop_id)
    {
    case PROP_BACKEND:
      g_value_set_object (value, priv->backend);
      break;
    case PROP_NAME:
      g_value_set_string (value, priv->name);
      break;
    case PROP_MONITOR:
      g_value_set_object (value, priv->monitor);
      break;
    case PROP_BRIGHTNESS_MIN:
      g_value_set_int (value, priv->brightness_min);
      break;
    case PROP_BRIGHTNESS_MAX:
      g_value_set_int (value, priv->brightness_max);
      break;
    case PROP_BRIGHTNESS:
      g_value_set_int (value, priv->brightness_target);
      break;
    case PROP_CONTENT_ADAPTIVE_MIN:
      g_value_set_int (value, priv->content_adaptive_min);
      break;
    case PROP_CONTENT_ADAPTIVE_MAX:
      g_value_set_int (value, priv->content_adaptive_max);
      break;
    case PROP_CONTENT_ADAPTIVE_LEVEL:
      g_value_set_int (value, priv->content_adaptive_level);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

static void
on_prepare_shutdown (MetaContext   *context,
                     MetaBacklight *backlight)
{
  MetaBacklightPrivate *priv = meta_backlight_get_instance_private (backlight);

  g_cancellable_cancel (priv->cancellable);
  g_clear_object (&priv->cancellable);
}

static void
meta_backlight_constructed (GObject *object)
{
  MetaBacklight *backlight = META_BACKLIGHT (object);
  MetaBacklightPrivate *priv = meta_backlight_get_instance_private (backlight);

  g_assert (META_IS_BACKEND (priv->backend));

  priv->cancellable = g_cancellable_new ();

  g_signal_connect_object (meta_backend_get_context (priv->backend),
                           "prepare-shutdown",
                           G_CALLBACK (on_prepare_shutdown),
                           backlight,
                           G_CONNECT_DEFAULT);

  meta_backlight_assign (backlight, priv->monitor);

  G_OBJECT_CLASS (meta_backlight_parent_class)->constructed (object);
}

static void
meta_backlight_dispose (GObject *object)
{
  MetaBacklight *backlight = META_BACKLIGHT (object);
  MetaBacklightPrivate *priv = meta_backlight_get_instance_private (backlight);

  g_clear_pointer (&priv->name, g_free);
  g_queue_clear (&priv->pending_values);

  g_cancellable_cancel (priv->cancellable);
  g_clear_object (&priv->cancellable);

  G_OBJECT_CLASS (meta_backlight_parent_class)->dispose (object);
}

static void
meta_backlight_class_init (MetaBacklightClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->constructed = meta_backlight_constructed;
  object_class->dispose = meta_backlight_dispose;
  object_class->get_property = meta_backlight_get_property;
  object_class->set_property = meta_backlight_set_property;

  klass->assign = meta_backlight_real_assign;

  obj_props[PROP_BACKEND] =
    g_param_spec_object ("backend", NULL, NULL,
                         META_TYPE_BACKEND,
                         G_PARAM_READWRITE |
                         G_PARAM_CONSTRUCT_ONLY |
                         G_PARAM_STATIC_STRINGS);
  obj_props[PROP_NAME] =
    g_param_spec_string ("name", NULL, NULL,
                         "unknown",
                         G_PARAM_READWRITE |
                         G_PARAM_CONSTRUCT_ONLY |
                         G_PARAM_STATIC_STRINGS);
  obj_props[PROP_MONITOR] =
    g_param_spec_object ("monitor", NULL, NULL,
                         META_TYPE_MONITOR,
                         G_PARAM_READWRITE |
                         G_PARAM_CONSTRUCT_ONLY |
                         G_PARAM_STATIC_STRINGS);
  obj_props[PROP_BRIGHTNESS_MIN] =
    g_param_spec_int ("brightness-min", NULL, NULL,
                      0, G_MAXINT, 0,
                      G_PARAM_READWRITE |
                      G_PARAM_CONSTRUCT_ONLY |
                      G_PARAM_STATIC_STRINGS);
  obj_props[PROP_BRIGHTNESS_MAX] =
    g_param_spec_int ("brightness-max", NULL, NULL,
                      0, G_MAXINT, 0,
                      G_PARAM_READWRITE |
                      G_PARAM_CONSTRUCT_ONLY |
                      G_PARAM_STATIC_STRINGS);
  obj_props[PROP_BRIGHTNESS] =
    g_param_spec_int ("brightness", NULL, NULL,
                      0, G_MAXINT, 0,
                      G_PARAM_READWRITE |
                      G_PARAM_EXPLICIT_NOTIFY |
                      G_PARAM_STATIC_STRINGS);
  obj_props[PROP_CONTENT_ADAPTIVE_MIN] =
    g_param_spec_int ("content-adaptive-min", NULL, NULL,
                      0, G_MAXINT, 0,
                      G_PARAM_READWRITE |
                      G_PARAM_CONSTRUCT_ONLY |
                      G_PARAM_STATIC_STRINGS);
  obj_props[PROP_CONTENT_ADAPTIVE_MAX] =
    g_param_spec_int ("content-adaptive-max", NULL, NULL,
                      0, G_MAXINT, 0,
                      G_PARAM_READWRITE |
                      G_PARAM_CONSTRUCT_ONLY |
                      G_PARAM_STATIC_STRINGS);
  obj_props[PROP_CONTENT_ADAPTIVE_LEVEL] =
    g_param_spec_int ("content-adaptive-level", NULL, NULL,
                      0, G_MAXINT, 0,
                      G_PARAM_READWRITE |
                      G_PARAM_EXPLICIT_NOTIFY |
                      G_PARAM_STATIC_STRINGS);

  g_object_class_install_properties (object_class, PROP_LAST, obj_props);
}

static void
meta_backlight_init (MetaBacklight *backlight)
{
  MetaBacklightPrivate *priv = meta_backlight_get_instance_private (backlight);

  g_queue_init (&priv->pending_values);
}
