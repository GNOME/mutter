/*
 * Copyright (C) 2025 Red Hat Inc.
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

#include "backends/meta-backend-private.h"
#include "backends/meta-dbus-session-manager.h"
#include "backends/meta-remote-desktop-session.h"
#include "meta/display.h"
#include "meta/meta-selection.h"
#include "tests/meta-test-utils.h"
#include "tests/meta-test/meta-context-test.h"

typedef struct _ClipboardRead
{
  GOutputStream *output;
  int64_t start_time_us;
  int64_t end_time_us;
  gboolean done;
  GError *error;
} ClipboardRead;

static MetaContext *test_context;
static ClipboardRead *clipboard_read;

static void
meta_test_remote_desktop_emit_after_unbind (void)
{
  g_autoptr (GSubprocess) subprocess = NULL;

  subprocess = meta_launch_test_executable (G_SUBPROCESS_FLAGS_NONE,
                                            "mutter-remote-desktop-tests-client",
                                            "emit-after-unbind",
                                            NULL);
  meta_wait_test_process (subprocess);
}

static void
set_keymap_cb (GObject      *source_object,
               GAsyncResult *result,
               gpointer      user_data)
{
  MetaBackend *backend = META_BACKEND (source_object);
  gboolean *done = user_data;
  g_autoptr (GError) error = NULL;

  g_assert_true (meta_backend_set_keymap_finish (backend, result, &error));
  g_assert_no_error (error);

  *done = TRUE;
}

static void
clipboard_transfer_cb (GObject      *source_object,
                       GAsyncResult *result,
                       gpointer      user_data)
{
  ClipboardRead *read_data = user_data;

  meta_selection_transfer_finish (META_SELECTION (source_object),
                                  result,
                                  &read_data->error);
  read_data->end_time_us = g_get_monotonic_time ();
  read_data->done = TRUE;
}

static gboolean
remote_desktop_test_client_command (int      argc,
                                    GStrv    argv,
                                    gpointer user_data)
{
  if (argc == 1 && strcmp (argv[0], "flush_input") == 0)
    {
      g_debug ("Flushing input");
      meta_flush_input (test_context);
      return TRUE;
    }
  else if (argc == 3 && strcmp (argv[0], "switch_keyboard_layout") == 0)
    {
      MetaBackend *backend = meta_context_get_backend (test_context);
      const char *layout = argv[1];
      const char *variant = argv[2];
      g_autoptr (MetaKeymapDescription) keymap_description = NULL;
      gboolean done = FALSE;

      g_debug ("Switching keyboard layout to %s, %s", layout, variant);
      keymap_description = meta_keymap_description_new_from_rules (NULL,
                                                                   layout,
                                                                   variant,
                                                                   NULL,
                                                                   NULL,
                                                                   NULL);
      meta_backend_set_keymap_async (backend, keymap_description, 0,
                                     NULL, set_keymap_cb, &done);
      while (!done)
        g_main_context_iteration (NULL, TRUE);

      return TRUE;
    }
  else if (argc == 2 && strcmp (argv[0], "update_viewports") == 0)
    {
      MetaBackend *backend = meta_context_get_backend (test_context);
      MetaRemoteDesktop *remote_desktop =
        meta_backend_get_remote_desktop (backend);
      MetaDbusSessionManager *session_manager =
        META_DBUS_SESSION_MANAGER (remote_desktop);
      MetaDbusSession *dbus_session;
      MetaRemoteDesktopSession *session;
      MetaEis *eis;

      dbus_session =
        meta_dbus_session_manager_get_session (session_manager,
                                               argv[1]);
      session =
        META_REMOTE_DESKTOP_SESSION (dbus_session);
      eis = meta_remote_desktop_session_get_eis (session);

      g_signal_emit_by_name (eis, "viewports-changed");

      return TRUE;
    }
  else if (argc == 2 && strcmp (argv[0], "start_clipboard_read") == 0)
    {
      MetaDisplay *display = meta_context_get_display (test_context);
      MetaSelection *selection = meta_display_get_selection (display);

      g_debug ("Reading clipboard as %s", argv[1]);
      g_assert_null (clipboard_read);
      clipboard_read = g_new0 (ClipboardRead, 1);
      clipboard_read->output = g_memory_output_stream_new_resizable ();
      clipboard_read->start_time_us = g_get_monotonic_time ();
      meta_selection_transfer_async (selection,
                                     META_SELECTION_CLIPBOARD,
                                     argv[1],
                                     -1,
                                     clipboard_read->output,
                                     NULL,
                                     clipboard_transfer_cb,
                                     clipboard_read);

      return TRUE;
    }
  else if (argc == 1 && strcmp (argv[0], "wait_clipboard_read_failed") == 0)
    {
      int64_t elapsed_us;

      g_assert_nonnull (clipboard_read);
      while (!clipboard_read->done)
        g_main_context_iteration (NULL, TRUE);

      elapsed_us = clipboard_read->end_time_us - clipboard_read->start_time_us;
      g_debug ("Clipboard read finished after %" G_GINT64_FORMAT " us",
               elapsed_us);

      /*
       * The transfer cleanup timeout is 15 seconds; a failed transfer must end
       * long before that.
       */
      g_assert_error (clipboard_read->error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
      g_assert_cmpint (elapsed_us, <, s2us (5));

      g_clear_error (&clipboard_read->error);
      g_clear_object (&clipboard_read->output);
      g_clear_pointer (&clipboard_read, g_free);

      return TRUE;
    }
  else
    {
      return FALSE;
    }
}

static void
meta_test_remote_desktop_keyboard_layout (void)
{
  g_autoptr (GSubprocess) subprocess = NULL;

  subprocess = meta_launch_test_executable (G_SUBPROCESS_FLAGS_STDOUT_PIPE |
                                            G_SUBPROCESS_FLAGS_STDIN_PIPE,
                                            "mutter-remote-desktop-tests-client",
                                            "keyboard-layout",
                                            NULL);
  meta_test_process_watch_commands (subprocess,
                                    remote_desktop_test_client_command,
                                    NULL);
  meta_wait_test_process (subprocess);
}

static void
meta_test_remote_desktop_change_viewport (void)
{
  MetaBackend *backend = meta_context_get_backend (test_context);
  MetaRemoteDesktop *remote_desktop = meta_backend_get_remote_desktop (backend);
  MetaDbusSessionManager *session_manager =
    META_DBUS_SESSION_MANAGER (remote_desktop);
  ClutterSeat *seat = meta_backend_get_default_seat (backend);
  g_autoptr (GSubprocess) subprocess = NULL;
  graphene_point_t pos;

  subprocess = meta_launch_test_executable (G_SUBPROCESS_FLAGS_STDOUT_PIPE |
                                            G_SUBPROCESS_FLAGS_STDIN_PIPE,
                                            "mutter-remote-desktop-tests-client",
                                            "change-viewport",
                                            NULL);
  meta_test_process_watch_commands (subprocess,
                                    remote_desktop_test_client_command,
                                    NULL);
  meta_wait_test_process (subprocess);

  while (meta_dbus_session_manager_get_num_sessions (session_manager) > 0)
    g_main_context_iteration (NULL, TRUE);

  meta_flush_input (test_context);

  clutter_seat_query_state (seat, NULL, &pos, NULL);

  g_assert_cmpfloat_with_epsilon (pos.x, 1.0f, DBL_EPSILON);
  g_assert_cmpfloat_with_epsilon (pos.y, 1.0f, DBL_EPSILON);
}

static void
meta_test_remote_desktop_selection_write_done_failure (void)
{
  MetaBackend *backend = meta_context_get_backend (test_context);
  MetaRemoteDesktop *remote_desktop = meta_backend_get_remote_desktop (backend);
  MetaDbusSessionManager *session_manager =
    META_DBUS_SESSION_MANAGER (remote_desktop);
  g_autoptr (GSubprocess) subprocess = NULL;

  subprocess = meta_launch_test_executable (G_SUBPROCESS_FLAGS_STDOUT_PIPE |
                                            G_SUBPROCESS_FLAGS_STDIN_PIPE,
                                            "mutter-remote-desktop-tests-client",
                                            "selection-write-done-failure",
                                            NULL);
  meta_test_process_watch_commands (subprocess,
                                    remote_desktop_test_client_command,
                                    NULL);
  meta_wait_test_process (subprocess);

  while (meta_dbus_session_manager_get_num_sessions (session_manager) > 0)
    g_main_context_iteration (NULL, TRUE);
}

static void
init_tests (void)
{
  g_test_add_func ("/backends/native/remote-desktop/emit-after-unbind",
                   meta_test_remote_desktop_emit_after_unbind);
  g_test_add_func ("/backends/native/remote-desktop/keyboard-layout",
                   meta_test_remote_desktop_keyboard_layout);
  g_test_add_func ("/backends/native/remote-desktop/change-viewport",
                   meta_test_remote_desktop_change_viewport);
  g_test_add_func ("/backends/native/remote-desktop/selection-write-done-failure",
                   meta_test_remote_desktop_selection_write_done_failure);
}

int
main (int    argc,
      char **argv)
{
  g_autoptr (MetaContext) context = NULL;

  context = meta_create_test_context (META_CONTEXT_TEST_TYPE_HEADLESS,
                                      META_CONTEXT_TEST_FLAG_NO_X11);
  g_assert_true (meta_context_configure (context, &argc, &argv, NULL));

  test_context = context;

  init_tests ();

  return meta_context_test_run_tests (META_CONTEXT_TEST (context),
                                      META_TEST_RUN_FLAG_NONE);
}
