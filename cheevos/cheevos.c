/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2015-2018 - Andre Leiradella
 *  Copyright (C) 2019-2026 - Brian Weiss
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with RetroArch.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

#include <string.h>
#include <ctype.h>

#include <file/file_path.h>
#include <string/stdstring.h>
#include <streams/interface_stream.h>
#include <streams/file_stream.h>
#include <features/features_cpu.h>
#include <formats/cdfs.h>
#include <streams/cdfs_file.h>
#include <compat/strl.h>
#include <retro_miscellaneous.h>
#include <retro_math.h>
#include <retro_timers.h>
#include <net/net_http.h>
#include <libretro.h>
#include <lrc_hash.h>

#ifdef HAVE_CONFIG_H
#include "../config.h"
#endif

#ifdef HAVE_GFX_WIDGETS
#include "../gfx/gfx_widgets.h"
#endif

#ifdef HAVE_THREADS
#include <rthreads/rthreads.h>
#endif

#ifdef HAVE_CHEATS
#include "../cheat_manager.h"
#endif

#ifdef HAVE_CHD
#include "streams/chd_stream.h"
#endif

/* RVZ images are read with formats/rvz, which needs Zstandard for
 * nearly every file */
#if defined(HAVE_CHEEVOS_RVZ) && defined(HAVE_RZSTD)
#define CHEEVOS_RVZ_READER
#include <formats/rvz.h>
#endif

#include "cheevos.h"
#include "cheevos_ciso.h"
#include "cheevos_client.h"
#include "cheevos_menu.h"
#include "cheevos_locals.h"

#include "../network/netplay/netplay.h"

#include "../audio/audio_driver.h"
#include "../file_path_special.h"
#include "../paths.h"
#include "../command.h"
#include "../configuration.h"
#include "../content.h"
#include "../performance_counters.h"
#include "../msg_hash.h"
#include "../retroarch.h"
#include "../runloop.h"
#include "../runtime_file.h"
#include "../core.h"
#include "../core_session.h"
#include "../core_option_manager.h"

#include "../tasks/tasks_internal.h"

#include "../deps/rcheevos/include/rc_runtime.h"
#include "../deps/rcheevos/include/rc_runtime_types.h"
#include "../deps/rcheevos/include/rc_hash.h"
#include "../deps/rcheevos/src/rc_libretro.h"

/* Define this macro to prevent cheevos from being deactivated when they trigger. */
#undef CHEEVOS_DONT_DEACTIVATE

static rcheevos_locals_t rcheevos_locals =
{
   NULL, /* client */
   {{0}},/* memory */
#ifdef HAVE_THREADS
   /* queued_command (atomic). CMD_EVENT_NONE == 0. The initializer macro
    * expands to a braced form only under CXX_BUILD, where
    * retro_atomic_int_t is std::atomic<int> and list-initialization is
    * required; the C backends are plain scalars. */
   RETRO_ATOMIC_INT_INITIALIZER(0),
   /* load_generation (atomic). Starts at 0; bumped by
    * rcheevos_unload and rcheevos_load. */
   RETRO_ATOMIC_INT_INITIALIZER(0),
   RETRO_ATOMIC_INT_INITIALIZER(0), /* hash_done_generation */
#endif
   NULL, /* hash_data */
   NULL, /* hash_lend */
   "",   /* user_agent_prefix */
   "",   /* user_agent_core */
#ifdef HAVE_MENU
   NULL, /* menuitems */
   0,    /* menuitem_capacity */
   0,    /* menuitem_count */
   0,    /* menuitem_info_type */
   0,    /* menuitem_submenu_type */
   0,    /* menuitem_submenu_id */
#endif
   NULL, /* hash_error */
   true, /* hardcore_allowed */
   false,/* hardcore_requires_reload */
   false,/* hardcore_being_enabled */
   true, /* core_supports */
   false,/* hash_data_owned */
#ifndef HAVE_THREADS
   false,/* hash_pending */
#endif
   false,/* has_unsupported_achievements */
   false,/* badges_loaded */
   false /* badges_loading */
};

rcheevos_locals_t* get_rcheevos_locals(void)
{
   return &rcheevos_locals;
}

#define CHEEVOS_MB(x)   ((x) * 1024 * 1024)

/*****************************************************************************
Supporting functions.
*****************************************************************************/

static void rcheevos_finalize_game_load_on_ui_thread(void);

#ifndef CHEEVOS_VERBOSE
void rcheevos_log(const char* fmt, ...)
{
   (void)fmt;
}
#endif

static void rcheevos_handle_log_message(const char* message)
{
   CHEEVOS_LOG(RCHEEVOS_TAG "%s\n", message);
}

static void rcheevos_get_core_memory_info(uint32_t id,
      rc_libretro_core_memory_info_t* info)
{
   retro_ctx_memory_info_t ctx_info;
   if (!info)
      return;

   ctx_info.id = id;
   if (core_get_memory(&ctx_info))
   {
      info->data = (unsigned char*)ctx_info.data;
      info->size = ctx_info.size;
   }
   else
   {
      info->data = NULL;
      info->size = 0;
   }
}

static int rcheevos_init_memory(rcheevos_locals_t* locals)
{
   struct retro_memory_map mmap;
   const rc_client_game_t* game;
   rarch_system_info_t *sys_info               = &runloop_state_get_ptr()->system;
   rarch_memory_map_t *mmaps                   = &sys_info->mmaps;
   unsigned console_id;

   /* if no game is loaded, fallback to a default mapping (SYSTEM RAM followed by SAVE RAM) */
   game = rc_client_get_game_info(locals->client);
   console_id = game ? game->console_id : 0;

   mmap.descriptors = mmaps->descriptors;
   mmap.num_descriptors = mmaps->num_descriptors;

   rc_libretro_init_verbose_message_callback(rcheevos_handle_log_message);
   return rc_libretro_memory_init(&locals->memory, &mmap,
         rcheevos_get_core_memory_info, console_id);
}

uint8_t* rcheevos_patch_address(unsigned address)
{
   /* Memory map was not previously initialized
    * (no achievements for this game?), try now */
   if (rcheevos_locals.memory.count == 0)
      rcheevos_init_memory(&rcheevos_locals);
   return rc_libretro_memory_find(&rcheevos_locals.memory, address);
}

uint8_t* rcheevos_patch_address_avail(unsigned address, unsigned *avail)
{
   uint32_t n = 0;
   uint8_t *p;
   if (rcheevos_locals.memory.count == 0)
      rcheevos_init_memory(&rcheevos_locals);
   p = rc_libretro_memory_find_avail(&rcheevos_locals.memory, address, &n);
   if (avail)
      *avail = p ? (unsigned)n : 0;
   return p;
}

static bool rcheevos_is_game_loaded(void)
{
   return rc_client_is_game_loaded(rcheevos_locals.client);
}

static bool rcheevos_is_player_active(void)
{
   if (netplay_is_spectating())
      return false;

   /* TODO: disallow player slots other than player one unless it's a [Multi] set */

   return true;
}

void rcheevos_spectating_changed(void)
{
   /* don't update spectator mode while a game is loading - it prevents being able to change it later */
   if (rcheevos_is_game_loaded())
   {
      const bool spectating = !rcheevos_is_player_active();
      if (spectating != rc_client_get_spectator_mode_enabled(rcheevos_locals.client))
         rc_client_set_spectator_mode_enabled(rcheevos_locals.client, !rcheevos_is_player_active());
   }
}

bool rcheevos_is_pause_allowed(void)
{
   return rc_client_can_pause(rcheevos_locals.client, NULL);
}

static void rcheevos_show_completion_placard(const char* title, const char* badge_name)
{
   const settings_t* settings = config_get_ptr();
   if (settings->bools.cheevos_visibility_mastery)
   {
      char message[256];
      size_t _len = snprintf(message, sizeof(message),
         msg_hash_to_str(rc_client_get_hardcore_enabled(rcheevos_locals.client)
            ? MSG_CHEEVOS_MASTERED_GAME
            : MSG_CHEEVOS_COMPLETED_GAME),
         title);
      message[sizeof(message) - 1] = '\0';

#if defined (HAVE_GFX_WIDGETS)
      if (gfx_widgets_ready())
      {
         char msg[128];
         char badge[32];
         const char* displayname = rc_client_get_user_info(rcheevos_locals.client)->display_name;
         const bool content_runtime_log      = settings->bools.content_runtime_log;
         const bool content_runtime_log_aggr = settings->bools.content_runtime_log_aggregate;
         size_t __len = strlcpy(msg, displayname, sizeof(msg));

         if (__len < sizeof(msg) - 12
            && (content_runtime_log || content_runtime_log_aggr))
         {
            const char* content_path = path_get(RARCH_PATH_CONTENT);
            const char* core_path = path_get(RARCH_PATH_CORE);
            runtime_log_t* runtime_log = runtime_log_init(
               content_path, core_path,
               settings->paths.directory_runtime_log,
               settings->paths.directory_playlist,
               !content_runtime_log_aggr);

            if (runtime_log)
            {
               const runloop_state_t* runloop_state = runloop_state_get_ptr();
               runtime_log_add_runtime_usec(runtime_log,
                  runloop_state->core_runtime_usec);

               __len += strlcpy_lit(msg + __len, " | ", sizeof(msg) - __len);
               runtime_log_get_runtime_str(runtime_log, msg + __len, sizeof(msg) - __len);
               msg[sizeof(msg) - 1] = '\0';

               free(runtime_log);
            }
         }

         /* badge image = "iBADGENAME" */
         badge[0] = 'i';
         strlcpy(&badge[1], badge_name, sizeof(badge) - 1);
         gfx_widgets_push_achievement(message, msg, badge);
      }
      else
#endif
         runloop_msg_queue_push(message, _len, 0, 3 * 60, false, NULL,
               MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
   }
}

static void rcheevos_show_mastery_placard(void)
{
   const rc_client_game_t* game = rc_client_get_game_info(rcheevos_locals.client);
   rcheevos_show_completion_placard(game->title, game->badge_name);
}

static void rcheevos_show_subset_completion_placard(const rc_client_subset_t* subset)
{
   char badge[32];
   badge[0] = 'i';
   strlcpy(&badge[1], subset->badge_name, sizeof(badge) - 1);
   rcheevos_client_download_badge_from_url(subset->badge_url, badge);

   rcheevos_show_completion_placard(subset->title, subset->badge_name);
}

#if defined(HAVE_GFX_WIDGETS)

static void rcheevos_show_achievement_popup(const rc_client_achievement_t* cheevo, float rarity)
{
   char title[128], subtitle[96];

   if (rarity >= 10.0)
      snprintf(title, sizeof(title), "%s - %0.2f%%",
         msg_hash_to_str(MSG_ACHIEVEMENT_UNLOCKED), rarity);
   else if (rarity > 0.0)
      snprintf(title, sizeof(title), "%s - %0.2f%%",
         msg_hash_to_str(MSG_RARE_ACHIEVEMENT_UNLOCKED), rarity);
   else
      strlcpy(title,
         msg_hash_to_str(MSG_ACHIEVEMENT_UNLOCKED), sizeof(title));

   snprintf(subtitle, sizeof(subtitle), "%s (%lu)", cheevo->title, (unsigned long)cheevo->points);

   gfx_widgets_push_achievement(title, subtitle, cheevo->badge_name);

   /* if all badges haven't been loaded, preload the next one assuming it will be the next needed */
   if (!rcheevos_locals.badges_loaded)
   {
      const rc_client_achievement_t* next_locked_achievement =
         rc_client_get_next_achievement_info(rcheevos_locals.client, cheevo, RC_CLIENT_ACHIEVEMENT_BUCKET_LOCKED);
      if (next_locked_achievement)
         rcheevos_client_download_badge_from_url(next_locked_achievement->badge_url, next_locked_achievement->badge_name);
   }
}

struct rcheevos_retry_achievement_info_t
{
   uint32_t achievement_id;
   float rarity;
   /* The badge file this retry is waiting for, built when the task is
    * armed: the handler runs on the threaded task queue's worker, and
    * checking a captured path is plain VFS where rebuilding it would
    * read the config and the menu theme mid-wait. */
   char badge_fullpath[PATH_MAX_LENGTH];
};

/* The task's callback: the main thread, at task retrieval. The popup
 * measures text and starts a widget, which is the main thread's to do;
 * the worker only decides when this runs. */
static void rcheevos_retry_achievement_popup_cb(retro_task_t* task,
      void* task_data, void* user_data, const char* error)
{
   struct rcheevos_retry_achievement_info_t* info =
      (struct rcheevos_retry_achievement_info_t*)user_data;
   const rc_client_achievement_t* cheevo;

   (void)task_data;
   (void)error;

   if (!info)
      return;

   /* achievement gone means the game was unloaded: no popup */
   if ((cheevo = rc_client_get_achievement_info(rcheevos_locals.client,
         info->achievement_id)))
      rcheevos_show_achievement_popup(cheevo, info->rarity);

   task->user_data = NULL;
   free(info);
}

static void rcheevos_retry_achievement_popup(retro_task_t* task)
{
   struct rcheevos_retry_achievement_info_t* info = (struct rcheevos_retry_achievement_info_t*)task->user_data;

   int retry = task_get_progress(task);

   if (retry <= 4 && !path_is_valid(info->badge_fullpath))
   {
      /* second retry in 200ms, third is 400ms, fourth in 800ms. if not available after 1500ms
       * (100+200+400+800), then the callback shows the placeholder. */
      retry <<= 1;
      task_set_progress(task, (int8_t)retry);
      task->when = cpu_features_get_time_usec() + 100000 * retry; /* first retry in 100ms */
      return;
   }

   /* badge is available now, or we've reached the retry limit: finish,
    * and the callback shows the popup on the main thread. */
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

#endif /* HAVE_GFX_WIDGETS */

static void rcheevos_award_achievement(const rc_client_achievement_t* cheevo)
{
   const settings_t* settings = config_get_ptr();

   if (!cheevo)
      return;

   /* Show the on screen message. */
   if (settings->bools.cheevos_visibility_unlock)
   {
#if defined(HAVE_GFX_WIDGETS)
      if (gfx_widgets_ready())
      {
         float rarity = rc_client_get_hardcore_enabled(rcheevos_locals.client) ?
            cheevo->rarity_hardcore : cheevo->rarity;

         if (rcheevos_locals.badges_loaded || rcheevos_is_badge_available(cheevo->badge_name, false))
         {
            rcheevos_show_achievement_popup(cheevo, rarity);
         }
         else
         {
            retro_task_t* task;
            rcheevos_client_download_badge_from_url(cheevo->badge_url, cheevo->badge_name);

            task = task_init();
            if (!task)
            {
               rcheevos_show_achievement_popup(cheevo, rarity);
            }
            else
            {
               struct rcheevos_retry_achievement_info_t* info;
               /* NULL-check before dereferencing.  The previous code
                * wrote info->achievement_id / info->rarity on the
                * next two lines regardless, which would segfault on
                * OOM.  Falling back to the immediate popup path
                * matches the '!task' branch above, and we have to
                * release the task we just allocated or we leak it. */
               if (!(info = (struct rcheevos_retry_achievement_info_t*)malloc(sizeof(*info))))
               {
                  free(task);
                  rcheevos_show_achievement_popup(cheevo, rarity);
               }
               else
               {
                  char badge_file[24];

                  info->achievement_id = cheevo->id;
                  info->rarity = rarity;
                  rcheevos_get_local_badge_filename(badge_file,
                        sizeof(badge_file), cheevo->badge_name, false);
                  fill_pathname_application_special(info->badge_fullpath,
                        sizeof(info->badge_fullpath),
                        APPLICATION_SPECIAL_DIRECTORY_THUMBNAILS_CHEEVOS_BADGES);
                  fill_pathname_join(info->badge_fullpath,
                        info->badge_fullpath, badge_file,
                        sizeof(info->badge_fullpath));

                  task->handler = rcheevos_retry_achievement_popup;
                  task->callback = rcheevos_retry_achievement_popup_cb;
                  task->user_data = info;
                  task->progress = 1;
                  task->when = cpu_features_get_time_usec() + 100000; /* first retry in 100ms */

                  task_queue_push(task);
               }
            }
         }
      }
      else
#endif
      {
         char buffer[256];
         size_t _len = strlcpy(buffer, msg_hash_to_str(MSG_ACHIEVEMENT_UNLOCKED),
               sizeof(buffer));
         _len += strlcpy_lit(buffer + _len, ": ", sizeof(buffer) - _len);
         _len += strlcpy(buffer + _len, cheevo->title, sizeof(buffer) - _len);
         runloop_msg_queue_push(buffer, _len, 0, 2 * 60, false, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
         runloop_msg_queue_push(cheevo->description, strlen(cheevo->description), 0, 3 * 60, false, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
      }
   }

#ifdef HAVE_AUDIOMIXER
   /* Play the unlock sound */
   if (settings->bools.cheevos_unlock_sound_enable)
      audio_driver_mixer_play_menu_sound(
         AUDIO_MIXER_SYSTEM_SLOT_ACHIEVEMENT_UNLOCK);
#endif

#ifdef HAVE_SCREENSHOTS
   /* Take a screenshot of the achievement. */
   if (settings->bools.cheevos_auto_screenshot)
   {
      size_t shotname_len = sizeof(char) * 8192;
      char* shotname = (char*)malloc(shotname_len);

      if (shotname)
      {
         const char *path_directory_screenshot = settings->paths.directory_screenshot;
         snprintf(shotname, shotname_len, "%s/%s-cheevo-%u",
            path_directory_screenshot,
            path_basename(path_get(RARCH_PATH_BASENAME)),
            (unsigned)cheevo->id);
         shotname[shotname_len - 1] = '\0';

         if (take_screenshot(path_directory_screenshot,
            shotname,
            true,
            video_driver_cached_frame_is_hw_render(),
            false,
            true))
            CHEEVOS_LOG(RCHEEVOS_TAG
               "Captured screenshot for achievement %u\n",
               cheevo->id);
         else
            CHEEVOS_LOG(RCHEEVOS_TAG
               "Failed to capture screenshot for achievement %u\n",
               cheevo->id);

         free(shotname);
      }
   }
#endif
}

static void rcheevos_lboard_submitted(const rc_client_leaderboard_t* lboard,
      const rc_client_leaderboard_scoreboard_t* scoreboard)
{
   const settings_t* settings = config_get_ptr();
   if (lboard && settings->bools.cheevos_visibility_lboard_submit)
   {
      size_t _len;
      char buffer[256];
      if (scoreboard)
      {
         _len = snprintf(buffer, sizeof(buffer), msg_hash_to_str(MSG_LEADERBOARD_SUBMISSION),
            scoreboard->submitted_score, lboard->title);
         /* The title is the server's, and may fill the buffer */
         if (_len < sizeof(buffer) - 4)
         {
            buffer[_len++] = ' ';
            buffer[_len++] = '(';
            if (strcmp(scoreboard->best_score, scoreboard->submitted_score) == 0)
               _len += snprintf(buffer + _len, sizeof(buffer) - _len,
                     msg_hash_to_str(MSG_LEADERBOARD_RANK), scoreboard->new_rank);
            else
               _len += snprintf(buffer + _len, sizeof(buffer) - _len,
                     msg_hash_to_str(MSG_LEADERBOARD_BEST), scoreboard->best_score);
            if (_len < sizeof(buffer) - 1)
            {
               buffer[_len++] = ')';
               buffer[_len]   = '\0';
            }
         }
      }
      else
         _len = snprintf(buffer, sizeof(buffer), msg_hash_to_str(MSG_LEADERBOARD_SUBMISSION),
            lboard->tracker_value, lboard->title);
      runloop_msg_queue_push(buffer, _len, 0, 2 * 60, false, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
   }
}

static void rcheevos_lboard_canceled(const rc_client_leaderboard_t* lboard)
{
   const settings_t* settings            = config_get_ptr();
   bool cheevos_visibility_lboard_cancel = settings->bools.cheevos_visibility_lboard_cancel;
   if (cheevos_visibility_lboard_cancel)
   {
      char buffer[256];
      size_t _len = strlcpy(buffer, msg_hash_to_str(MSG_LEADERBOARD_FAILED), sizeof(buffer));
      _len += strlcpy_lit(buffer + _len, ": ", sizeof(buffer) - _len);
      _len += strlcpy(buffer + _len, lboard->title, sizeof(buffer) - _len);
      runloop_msg_queue_push(buffer, _len, 0, 2 * 60, false, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
   }
}

static void rcheevos_lboard_started(const rc_client_leaderboard_t* lboard)
{
   const settings_t *settings           = config_get_ptr();
   bool cheevos_visibility_lboard_start = settings->bools.cheevos_visibility_lboard_start;
   if (cheevos_visibility_lboard_start)
   {
      char buffer[256];
      size_t _len = strlcpy(buffer, msg_hash_to_str(MSG_LEADERBOARD_STARTED),
            sizeof(buffer));
      _len += strlcpy_lit(buffer + _len, ": ", sizeof(buffer) - _len);
      _len += strlcpy(buffer + _len, lboard->title, sizeof(buffer) - _len);
      if (lboard->description && *lboard->description && _len < sizeof(buffer))
         _len += snprintf(buffer + _len, sizeof(buffer) - _len, "- %s",
            lboard->description);

      runloop_msg_queue_push(buffer, _len, 0, 2 * 60, false, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
   }
}

#if defined(HAVE_GFX_WIDGETS)
static void rcheevos_lboard_update_tracker(const rc_client_leaderboard_tracker_t* tracker)
{
   const settings_t* settings = config_get_ptr();
   if (tracker && gfx_widgets_ready() && settings->bools.cheevos_visibility_lboard_trackers)
      gfx_widgets_set_leaderboard_display(tracker->id, tracker->display);
}

static void rcheevos_lboard_hide_tracker(const rc_client_leaderboard_tracker_t* tracker)
{
   const settings_t* settings = config_get_ptr();
   if (tracker && gfx_widgets_ready() && settings->bools.cheevos_visibility_lboard_trackers)
      gfx_widgets_set_leaderboard_display(tracker->id, NULL);
}

static void rcheevos_challenge_started(const rc_client_achievement_t* cheevo)
{
   settings_t* settings = config_get_ptr();
   if (cheevo && gfx_widgets_ready() && settings->bools.cheevos_challenge_indicators)
      gfx_widgets_set_challenge_display(cheevo->id, cheevo->badge_name);
}

static void rcheevos_challenge_ended(const rc_client_achievement_t* cheevo)
{
   if (cheevo && gfx_widgets_ready())
      gfx_widgets_set_challenge_display(cheevo->id, NULL);
}

static void rcheevos_progress_updated(rcheevos_locals_t* locals,
   const rc_client_achievement_t* cheevo)
{
   settings_t* settings = config_get_ptr();
   if (     cheevo
         && gfx_widgets_ready()
         && settings->bools.cheevos_visibility_progress_tracker)
      gfx_widget_set_achievement_progress(cheevo->badge_name, cheevo->measured_progress);
}

static void rcheevos_progress_hide(rcheevos_locals_t* locals)
{
   settings_t* settings = config_get_ptr();
   if (gfx_widgets_ready() && settings->bools.cheevos_visibility_progress_tracker)
      gfx_widget_set_achievement_progress(NULL, NULL);
}

#endif

static void rcheevos_client_log_message(const char* message, const rc_client_t* client)
{
   CHEEVOS_LOG(RCHEEVOS_TAG "%s\n", message);
}

static void rcheevos_server_error(const char* api_name, const char* message)
{
   char buffer[256];
   size_t _len = strlcpy(buffer, api_name, sizeof(buffer));
   _len += strlcpy_lit(buffer + _len, " failed: ", sizeof(buffer) - _len);
   _len += strlcpy(buffer + _len, message, sizeof(buffer) - _len);
   runloop_msg_queue_push(buffer, _len, 0, 4 * 60, false, NULL,
      MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
}

static void rcheevos_server_disconnected(void)
{
   CHEEVOS_LOG(RCHEEVOS_TAG "Unable to communicate with RetroAchievements server\n");

   /* always show message - even with widget. it helps the user understand what the widget is for */
   {
      const char *_msg = msg_hash_to_str(MENU_ENUM_LABEL_CHEEVOS_SERVER_DISCONNECTED);
      runloop_msg_queue_push(_msg, strlen(_msg), 0, 3 * 60, false, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_WARNING);
   }

#if defined(HAVE_GFX_WIDGETS)
   if (gfx_widgets_ready())
      gfx_widget_set_cheevos_disconnect(true);
#endif
}

static void rcheevos_server_reconnected(void)
{
   CHEEVOS_LOG(RCHEEVOS_TAG "All pending requests synced to RetroAchievements server\n");

   {
      const char *_msg = msg_hash_to_str(MENU_ENUM_LABEL_CHEEVOS_SERVER_RECONNECTED);
      runloop_msg_queue_push(_msg, strlen(_msg), 0, 3 * 60, false, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_SUCCESS);
   }

#if defined(HAVE_GFX_WIDGETS)
   if (gfx_widgets_ready())
      gfx_widget_set_cheevos_disconnect(false);
#endif
}

static void rcheevos_client_event_handler(const rc_client_event_t* event, rc_client_t* client)
{
   switch (event->type)
   {
#ifdef HAVE_GFX_WIDGETS
   case RC_CLIENT_EVENT_LEADERBOARD_TRACKER_UPDATE:
      rcheevos_lboard_update_tracker(event->leaderboard_tracker);
      break;
   case RC_CLIENT_EVENT_ACHIEVEMENT_CHALLENGE_INDICATOR_SHOW:
      rcheevos_challenge_started(event->achievement);
      break;
   case RC_CLIENT_EVENT_ACHIEVEMENT_CHALLENGE_INDICATOR_HIDE:
      rcheevos_challenge_ended(event->achievement);
      break;
   case RC_CLIENT_EVENT_ACHIEVEMENT_PROGRESS_INDICATOR_SHOW:
      rcheevos_progress_updated(&rcheevos_locals, event->achievement);
      break;
   case RC_CLIENT_EVENT_ACHIEVEMENT_PROGRESS_INDICATOR_UPDATE:
      rcheevos_progress_updated(&rcheevos_locals, event->achievement);
      break;
   case RC_CLIENT_EVENT_ACHIEVEMENT_PROGRESS_INDICATOR_HIDE:
      rcheevos_progress_hide(&rcheevos_locals);
      break;
   case RC_CLIENT_EVENT_LEADERBOARD_TRACKER_SHOW:
      rcheevos_lboard_update_tracker(event->leaderboard_tracker);
      break;
   case RC_CLIENT_EVENT_LEADERBOARD_TRACKER_HIDE:
      rcheevos_lboard_hide_tracker(event->leaderboard_tracker);
      break;
#endif
   case RC_CLIENT_EVENT_ACHIEVEMENT_TRIGGERED:
      rcheevos_award_achievement(event->achievement);
      break;
   case RC_CLIENT_EVENT_LEADERBOARD_STARTED:
      rcheevos_lboard_started(event->leaderboard);
      break;
   case RC_CLIENT_EVENT_LEADERBOARD_FAILED:
      rcheevos_lboard_canceled(event->leaderboard);
      break;
   case RC_CLIENT_EVENT_LEADERBOARD_SUBMITTED:
      /* don't notify on submission - report new rank/best score after submission via SCOREBOARD event */
      break;
   case RC_CLIENT_EVENT_LEADERBOARD_SCOREBOARD:
      rcheevos_lboard_submitted(event->leaderboard, event->leaderboard_scoreboard);
      break;
   case RC_CLIENT_EVENT_RESET:
      command_event(CMD_EVENT_RESET, NULL); /* reset the game */
      break;
   case RC_CLIENT_EVENT_GAME_COMPLETED:
      rcheevos_show_mastery_placard();
      break;
   case RC_CLIENT_EVENT_SUBSET_COMPLETED:
      rcheevos_show_subset_completion_placard(event->subset);
      break;
   case RC_CLIENT_EVENT_SERVER_ERROR:
      rcheevos_server_error(event->server_error->api, event->server_error->error_message);
      break;
   case RC_CLIENT_EVENT_DISCONNECTED:
      rcheevos_server_disconnected();
      break;
   case RC_CLIENT_EVENT_RECONNECTED:
      rcheevos_server_reconnected();
      break;
   default:
#ifndef NDEBUG
      CHEEVOS_LOG(RCHEEVOS_TAG "Unsupported rc_client event %u\n", event->type);
#endif
      break;
   }
}

int rcheevos_get_richpresence(char* s, size_t len)
{
   if (!rcheevos_is_player_active())
   {
      if (!rcheevos_is_game_loaded())
         return 0;

      return snprintf(s, len, msg_hash_to_str(MSG_CHEEVOS_RICH_PRESENCE_SPECTATING),
                      rc_client_get_game_info(rcheevos_locals.client)->title);
   }

   return (int)rc_client_get_rich_presence_message(rcheevos_locals.client, s, (size_t)len);
}

int rcheevos_get_game_badge_url(char* s, size_t len)
{
   const rc_client_game_t* game = rc_client_get_game_info(rcheevos_locals.client);
   if (!game || !game->id || !game->badge_name || !game->badge_name[0])
      return 0;

   return (rc_client_game_get_image_url(game, s, len) == RC_OK);
}

#ifdef HAVE_GFX_WIDGETS

static void rcheevos_hide_widgets(bool widgets_ready)
{
   /* Hide any visible trackers */
   if (widgets_ready)
   {
      gfx_widgets_clear_leaderboard_displays();
      gfx_widgets_clear_challenge_displays();
      gfx_widget_set_achievement_progress(NULL, NULL);
   }
}

#endif

void rcheevos_reset_game(bool widgets_ready)
{
#if defined(HAVE_GFX_WIDGETS)
   /* Hide any visible trackers */
   rcheevos_hide_widgets(widgets_ready);
#endif

   rc_client_reset(rcheevos_locals.client);

   /* Some cores reallocate memory on reset,
    * make sure we update our pointers */
   if (rcheevos_locals.memory.total_size > 0)
      rcheevos_init_memory(&rcheevos_locals);
}

void rcheevos_refresh_memory(void)
{
   if (rcheevos_locals.memory.total_size > 0)
      rcheevos_init_memory(&rcheevos_locals);
}

bool rcheevos_hardcore_active(void)
{
   /* normal hardcore check */
   if (rcheevos_locals.client && rc_client_get_hardcore_enabled(rcheevos_locals.client))
      return true;

   /* if we're trying to enable hardcore, pretend it's on so the caller can decide to disable
    * it (by calling rcheevos_pause_hardcore) before we actually turn it on. */
   return rcheevos_locals.hardcore_being_enabled;
}

bool rcheevos_hardcore_in_game(void)
{
   return rcheevos_hardcore_active() && rcheevos_is_game_loaded();
}

void rcheevos_pause_hardcore(void)
{
   rcheevos_locals.hardcore_allowed = false;

   if (rcheevos_hardcore_active())
      rcheevos_toggle_hardcore_paused();
}

static bool rcheevos_hash_in_flight(void)
{
#ifdef HAVE_THREADS
   return retro_atomic_load_acquire_int(&rcheevos_locals.hash_done_generation)
       != retro_atomic_load_acquire_int(&rcheevos_locals.load_generation);
#else
   return rcheevos_locals.hash_pending;
#endif
}

/* Once the load callback has run, or the client dropped the load */
static void rcheevos_hash_data_release(void)
{
   if (rcheevos_locals.hash_lend)
      content_lend_return(rcheevos_locals.hash_lend);
   else if (rcheevos_locals.hash_data_owned)
      free(rcheevos_locals.hash_data);
   rcheevos_locals.hash_data       = NULL;
   rcheevos_locals.hash_lend       = NULL;
   rcheevos_locals.hash_data_owned = false;
}

bool rcheevos_hash_data_take(void* data, struct content_lend* lend)
{
   if (     !data
         || data != rcheevos_locals.hash_data
         || rcheevos_locals.hash_data_owned
         || !rcheevos_hash_in_flight())
      return false;
   rcheevos_locals.hash_lend       = lend;
   rcheevos_locals.hash_data_owned = true;
   return true;
}

bool rcheevos_unload(void)
{
   const bool was_loaded = rcheevos_is_game_loaded();

   runloop_frame_work_set(RUNLOOP_WORK_CHEEVOS, false);

#ifdef HAVE_THREADS
   /* Bump the load generation FIRST, before any other state
    * mutation. Any background load callback already in flight
    * captured the previous generation at submit time; bumping
    * here makes its eventual generation check fail, so it
    * silently drops without writing FINALIZE_LOAD into
    * queued_command. The atomic store synchronizes with the
    * acquire-load on the bg thread. */
   retro_atomic_inc_int(&rcheevos_locals.load_generation);
#endif

#ifdef HAVE_GFX_WIDGETS
   rcheevos_hide_widgets(gfx_widgets_ready());
   gfx_widget_set_cheevos_set_loading(false);
#endif

   rc_client_unload_game(rcheevos_locals.client);
#ifdef HAVE_THREADS
   /* the load callback unloads from a worker: main thread frees */
   if (task_is_on_main_thread())
#endif
      rcheevos_hash_data_release();

#ifdef HAVE_THREADS
   retro_atomic_store_release_int(&rcheevos_locals.queued_command,
         CMD_EVENT_NONE);
#endif

   if (rcheevos_locals.memory.count > 0)
      rc_libretro_memory_destroy(&rcheevos_locals.memory);

   if (was_loaded)
   {
      rcheevos_locals.badges_loaded = rcheevos_locals.badges_loading = false;

#ifdef HAVE_MENU
      rcheevos_menu_reset_badges();

      if (rcheevos_locals.menuitems)
      {
         CHEEVOS_FREE(rcheevos_locals.menuitems);
         rcheevos_locals.menuitems              = NULL;
         rcheevos_locals.menuitem_capacity      =
            rcheevos_locals.menuitem_count      = 0;
      }
#endif
   }

#ifdef HAVE_THREADS
   retro_atomic_store_release_int(&rcheevos_locals.queued_command,
         CMD_EVENT_NONE);
#endif

   if (!config_get_ptr()->arrays.cheevos_token[0])
   {
      /* If the config-level token has been cleared, we need to re-login on
       * loading the next game. Easiest way to do that is to destroy the client */
      rc_client_t* client = rcheevos_locals.client;
      rcheevos_locals.client = NULL;

      rc_client_destroy(client);
   }

   return true;
}

void rcheevos_leaderboard_trackers_visibility_changed(void)
{
#if defined(HAVE_GFX_WIDGETS)
   bool cheevos_visibility_lboard_trackers = config_get_ptr()->bools.cheevos_visibility_lboard_trackers;
   /* Hide any visible trackers */
   if (!cheevos_visibility_lboard_trackers)
      gfx_widgets_clear_leaderboard_displays();
#endif
}

/* Disable slowdown, and what a command left playing */
static void rcheevos_enforce_hardcore_settings(void)
{
   runloop_state_get_ptr()->flags &= ~RUNLOOP_FLAG_SLOWMOTION;
#ifdef HAVE_COMMAND
   command_hardcore_entered();
#endif
}

static void rcheevos_toggle_hardcore_active(rcheevos_locals_t* locals)
{
   settings_t* settings                  = config_get_ptr();
   bool rewind_enable                    = settings->bools.rewind_enable;
   const bool was_enabled                = rcheevos_hardcore_active();
   bool notification_show_cheats_applied =
      settings->bools.notification_show_cheats_applied;

   if (!was_enabled)
   {
      locals->hardcore_being_enabled = true;
      locals->hardcore_allowed = true;

      /* If one or more invalid settings is enabled, abort*/
      rcheevos_validate_config_settings();
      if (!locals->hardcore_allowed)
      {
         locals->hardcore_being_enabled = false;
         return;
      }

#ifdef HAVE_CHEATS
      /* If one or more emulator managed cheats is active, abort */
      cheat_manager_apply_cheats(notification_show_cheats_applied);
      if (!locals->hardcore_allowed)
      {
         locals->hardcore_being_enabled = false;
         return;
      }
#endif

      if (rcheevos_is_game_loaded())
      {
         const char *_msg = msg_hash_to_str(
               MSG_CHEEVOS_HARDCORE_MODE_ENABLE);
         CHEEVOS_LOG("%s\n", _msg);
         runloop_msg_queue_push(_msg, strlen(_msg), 0, 3 * 60, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);

         rcheevos_enforce_hardcore_settings();
      }

      /* deinit rewind */
      if (rewind_enable)
      {
#ifdef HAVE_THREADS
         if (!task_is_on_main_thread())
         {
            /* have to "schedule" this.
             * CMD_EVENT_REWIND_DEINIT should
             * only be called on the main thread */
            retro_atomic_store_release_int(&rcheevos_locals.queued_command,
                  CMD_EVENT_REWIND_DEINIT);
         }
         else
#endif
            command_event(CMD_EVENT_REWIND_DEINIT, NULL);
      }

      locals->hardcore_being_enabled = false;
      rc_client_set_hardcore_enabled(locals->client, 1);
   }
   else
   {
      /* pause hardcore */
      rc_client_set_hardcore_enabled(locals->client, 0);

      /* re-init rewind */
      if (rewind_enable)
      {
#ifdef HAVE_THREADS
         if (!task_is_on_main_thread())
         {
            /* have to "schedule" this.
             * CMD_EVENT_REWIND_INIT should
             * only be called on the main thread */
            retro_atomic_store_release_int(&rcheevos_locals.queued_command,
                  CMD_EVENT_REWIND_INIT);
         }
         else
#endif
            command_event(CMD_EVENT_REWIND_INIT, NULL);
      }
   }

#ifdef HAVE_NETWORKING
   /* force sending a savestate to clients so they'll drop out of hardcore too */
   netplay_force_send_savestate();
#endif
}

void rcheevos_toggle_hardcore_paused(void)
{
   /* if hardcore mode is not enabled, we can't toggle whether its active */
   if (config_get_ptr()->bools.cheevos_hardcore_mode_enable)
      rcheevos_toggle_hardcore_active(&rcheevos_locals);
}

void rcheevos_hardcore_enabled_changed(void)
{
   /* called whenever a setting that could potentially affect hardcore enabledness changes
    * (i.e. cheevos_enable, hardcore_mode_enable) to synchronize the internal state to the configs.
    * also called when a game is first loaded to synchronize the internal state to the configs. */
   const settings_t* settings = config_get_ptr();
   const bool enabled         = settings
      && settings->bools.cheevos_enable
      && settings->bools.cheevos_hardcore_mode_enable;
   const bool was_enabled = rcheevos_hardcore_active();

   if (enabled != was_enabled)
   {
      rcheevos_toggle_hardcore_active(&rcheevos_locals);
   }
   else if (was_enabled && rcheevos_is_game_loaded())
   {
      /* hardcore enabledness didn't change, but hardcore is active, so make
       * sure to enforce the restrictions. */
      rcheevos_enforce_hardcore_settings();
   }
}

void rcheevos_validate_config_settings(void)
{
   int i;
   unsigned console_id;
   const rc_disallowed_setting_t
      *disallowed_settings           = NULL;
   core_option_manager_t* coreopts   = NULL;
   struct retro_system_info *sysinfo =
      &runloop_state_get_ptr()->system.info;
   const settings_t* settings = config_get_ptr();

   if (!rcheevos_hardcore_active())
      return;

   if (core_session_pending())
   {
      const char* error = msg_hash_to_str(
            MSG_CHEEVOS_HARDCORE_PAUSED_SESSION);
      CHEEVOS_LOG(RCHEEVOS_TAG "%s\n",
            msg_hash_to_str_us(MSG_CHEEVOS_HARDCORE_PAUSED_SESSION));
      rcheevos_locals.hardcore_requires_reload = true;
      rcheevos_pause_hardcore();

      runloop_msg_queue_push(error, strlen(error), 0, 4 * 60, false, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_WARNING);
      return;
   }

   /* this adds a sleep to every frame. if the value is high enough that a
    * single frame takes more than 1/60th of a second to evaluate, render,
    * and sleep, then the real framerate is less than 60fps. with vsync on,
    * it'll wait for the next vsync event, effectively halfing the fps. the
    * auto setting should achieve the most accurate frame rate anyway, so
    * disallow any manual values */
   if (    !settings->bools.video_frame_delay_auto
         && settings->uints.video_frame_delay != 0)
   {
      const char* error = msg_hash_to_str(
            MSG_CHEEVOS_HARDCORE_PAUSED_MANUAL_FRAME_DELAY);
      CHEEVOS_LOG(RCHEEVOS_TAG "%s\n",
            msg_hash_to_str_us(MSG_CHEEVOS_HARDCORE_PAUSED_MANUAL_FRAME_DELAY));
      rcheevos_pause_hardcore();

      runloop_msg_queue_push(error, strlen(error), 0, 4 * 60, false, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_WARNING);
      return;
   }

   /* this specifies how many vsync events should occur for each rendered
    * frame. if vsync is on for a 60Hz monitor and swap_interval is 2 (only
    * update every other vsync), only 30fps will be generated. for a 144Hz
    * monitor, a value of 2 will generate 72fps, which is still faster than
    * the expected 60fps, so the user should really be using auto (0).
    * allow 1 even though that could be potentially abused on monitors
    * running at less than 60Hz because 1 is the default value - many users
    * wouldn't know how to change it to auto. */
   if (settings->uints.video_swap_interval > 1)
   {
      const char* error = msg_hash_to_str(
            MSG_CHEEVOS_HARDCORE_PAUSED_VSYNC_SWAP_INTERVAL);
      CHEEVOS_LOG(RCHEEVOS_TAG "%s\n",
            msg_hash_to_str_us(MSG_CHEEVOS_HARDCORE_PAUSED_VSYNC_SWAP_INTERVAL));
      rcheevos_pause_hardcore();

      runloop_msg_queue_push(error, strlen(error), 0, 4 * 60, false, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_WARNING);
      return;
   }

   /* this causes N blank frames to be rendered between real frames, thus
    * can slow down the actual number of rendered frames per second. */
   if (settings->uints.video_black_frame_insertion > 0)
   {
      const char* error = msg_hash_to_str(
            MSG_CHEEVOS_HARDCORE_PAUSED_BLACK_FRAME_INSERTION);
      CHEEVOS_LOG(RCHEEVOS_TAG "%s\n",
            msg_hash_to_str_us(MSG_CHEEVOS_HARDCORE_PAUSED_BLACK_FRAME_INSERTION));
      rcheevos_pause_hardcore();

      runloop_msg_queue_push(error, strlen(error), 0, 4 * 60, false, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_WARNING);
      return;
   }

   if (!sysinfo->library_name)
      return;

   disallowed_settings = rc_libretro_get_disallowed_settings(sysinfo->library_name);
   if (     disallowed_settings
         && retroarch_ctl(RARCH_CTL_CORE_OPTIONS_LIST_GET, &coreopts))
   {
      for (i = 0; i < (int)coreopts->size; i++)
      {
         const char* key = coreopts->opts[i].key;
         const char* val = core_option_manager_get_val(coreopts, i);
         if (!rc_libretro_is_setting_allowed(disallowed_settings, key, val))
         {
            size_t _len;
            char buffer[128];
            snprintf(buffer, sizeof(buffer),
                     msg_hash_to_str_us(MSG_CHEEVOS_HARDCORE_PAUSED_SETTING_NOT_ALLOWED), key, val);
            CHEEVOS_LOG(RCHEEVOS_TAG "%s\n", buffer);
            _len = snprintf(buffer, sizeof(buffer),
                     msg_hash_to_str(MSG_CHEEVOS_HARDCORE_PAUSED_SETTING_NOT_ALLOWED), key, val);
            rcheevos_locals.hardcore_requires_reload = true;
            rcheevos_pause_hardcore();

            runloop_msg_queue_push(buffer, _len, 0, 4 * 60, false, NULL,
               MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_WARNING);
            return;
         }
      }
   }

   {
      const rc_client_game_t* game = rc_client_get_game_info(rcheevos_locals.client);
      console_id = game ? game->console_id : 0;
   }

   if (      console_id
         && !rc_libretro_is_system_allowed(sysinfo->library_name, console_id))
   {
      char buffer[256];
      size_t _len = snprintf(buffer, sizeof(buffer),
            msg_hash_to_str(MSG_CHEEVOS_HARDCORE_PAUSED_SYSTEM_NOT_FOR_CORE),
            rc_console_name(console_id), sysinfo->library_name);
      CHEEVOS_LOG(RCHEEVOS_TAG "%s\n", buffer);
      rcheevos_pause_hardcore();

      runloop_msg_queue_push(buffer, _len, 0, 4 * 60, false, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_WARNING);
      return;
   }
}

/*****************************************************************************
Test all the achievements (call once per frame).
*****************************************************************************/
void rcheevos_test(void)
{
#ifdef HAVE_THREADS
   /* Snapshot the queued command once with an acquire-load. The
    * matching release-stores are at the writer sites in this file
    * (rcheevos_unload, the rewind toggles, and the bg-thread
    * finalize at the bottom of rcheevos_client_load_game_callback).
    * Without the snapshot the three reads at the previous
    * !=NONE / ==FINALIZE / dispatch sites could each see a
    * different value if a writer fires between them. */
   int cmd = retro_atomic_load_acquire_int(&rcheevos_locals.queued_command);
   if (cmd != CMD_EVENT_NONE)
   {
      if (cmd == CMD_CHEEVOS_FINALIZE_LOAD)
         rcheevos_finalize_game_load_on_ui_thread();
      else
         command_event((enum event_command)cmd, NULL);

      retro_atomic_store_release_int(&rcheevos_locals.queued_command,
            CMD_EVENT_NONE);
   }
#endif

   if (rcheevos_locals.hash_data_owned && !rcheevos_hash_in_flight())
      rcheevos_hash_data_release();

   if (rcheevos_locals.memory.count != 0)
      rc_client_do_frame(rcheevos_locals.client);
   else
      rc_client_idle(rcheevos_locals.client);
}

void rcheevos_idle(void)
{
   if (rcheevos_locals.hash_data_owned && !rcheevos_hash_in_flight())
      rcheevos_hash_data_release();

   rc_client_idle(rcheevos_locals.client);
}

size_t rcheevos_get_serialize_size(void)
{
   return rc_client_progress_size(rcheevos_locals.client);
}

bool rcheevos_get_serialized_data(void* buffer)
{
   return (rc_client_serialize_progress(rcheevos_locals.client, (uint8_t*)buffer) == RC_OK);
}

bool rcheevos_set_serialized_data(const void* buffer, size_t size)
{
   if (rcheevos_is_game_loaded() && buffer)
   {
      const int result = rc_client_deserialize_progress_sized(
         rcheevos_locals.client, (const uint8_t*)buffer, size);

      return (result == RC_OK);
   }

   return false;
}

void rcheevos_set_support_cheevos(bool state)
{
   rcheevos_locals.core_supports = state;
}

bool rcheevos_get_support_cheevos(void)
{
   return rcheevos_locals.core_supports;
}

const char* rcheevos_get_hash(void)
{
   const rc_client_game_t* game = rc_client_get_game_info(rcheevos_locals.client);
   if (game)
      return game->hash;

   if (rcheevos_locals.hash_error)
      return rcheevos_locals.hash_error;

   return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NOT_AVAILABLE);
}

/* hooks for rc_hash library */

static void* rc_hash_handle_file_open(const char* path)
{
   return intfstream_open_file(path,
         RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
}

static void rc_hash_handle_file_seek(
      void* file_handle, int64_t offset, int origin)
{
   intfstream_seek((intfstream_t*)file_handle, offset, origin);
}

static int64_t rc_hash_handle_file_tell(void* file_handle)
{
   return intfstream_tell((intfstream_t*)file_handle);
}

static size_t rc_hash_handle_file_read(
      void* file_handle, void* buffer, size_t requested_bytes)
{
   return intfstream_read((intfstream_t*)file_handle,
         buffer, requested_bytes);
}

static void rc_hash_handle_file_close(void* file_handle)
{
   intfstream_close((intfstream_t*)file_handle);
   CHEEVOS_FREE(file_handle);
}

#ifdef HAVE_CHD
static void* rc_hash_handle_chd_open_track(
      const char* path, uint32_t track)
{
   cdfs_track_t* cdfs_track;

   switch (track)
   {
      case RC_HASH_CDTRACK_FIRST_DATA:
         cdfs_track = cdfs_open_data_track(path);
         break;

      case RC_HASH_CDTRACK_LAST:
         cdfs_track = cdfs_open_track(path, CHDSTREAM_TRACK_LAST);
         break;

      case RC_HASH_CDTRACK_LARGEST:
         cdfs_track = cdfs_open_track(path, CHDSTREAM_TRACK_PRIMARY);
         break;

      default:
         cdfs_track = cdfs_open_track(path, track);
         break;
   }

   if (cdfs_track)
   {
      cdfs_file_t* file = (cdfs_file_t*)malloc(sizeof(cdfs_file_t));
      if (cdfs_open_file(file, cdfs_track, NULL))
         return file; /* ASSERT: file owns cdfs_track now */

      CHEEVOS_FREE(file);
      cdfs_close_track(cdfs_track); /* ASSERT: this free()s cdfs_track */
   }
   else
   {
      rcheevos_locals.hash_error = "Could not open CHD file";
   }

   return NULL;
}

static size_t rc_hash_handle_chd_read_sector(
      void* track_handle, uint32_t sector,
      void* buffer, size_t requested_bytes)
{
   cdfs_file_t* file = (cdfs_file_t*)track_handle;
   uint32_t track_sectors = cdfs_get_num_sectors(file);
   int64_t got;

   sector -= cdfs_get_first_sector(file);
   if (sector >= track_sectors)
      return 0;

   cdfs_seek_sector(file, sector);
   got = cdfs_read_file(file, buffer, requested_bytes);
   return got > 0 ? (size_t)got : 0;
}

static uint32_t rc_hash_handle_chd_first_track_sector(
   void* track_handle)
{
   cdfs_file_t* file = (cdfs_file_t*)track_handle;
   return cdfs_get_first_sector(file);
}

static void rc_hash_handle_chd_close_track(void* track_handle)
{
   cdfs_file_t* file = (cdfs_file_t*)track_handle;
   if (file)
   {
      cdfs_close_track(file->track);
      cdfs_close_file(file); /* ASSERT: this does not free() file */
      CHEEVOS_FREE(file);
   }
}

#endif

static void* rc_hash_handle_cd_open_track(
      const char* path, uint32_t track, const rc_hash_iterator_t* iterator)
{
   rc_hash_callbacks_t* callbacks = (rc_hash_callbacks_t*)&iterator->callbacks;
   callbacks->filereader.open = rc_hash_handle_file_open;
   callbacks->filereader.seek = rc_hash_handle_file_seek;
   callbacks->filereader.tell = rc_hash_handle_file_tell;
   callbacks->filereader.read = rc_hash_handle_file_read;
   callbacks->filereader.close = rc_hash_handle_file_close;

   if (string_is_equal_noncase(path_get_extension(path), "chd"))
   {
#ifdef HAVE_CHD
      /* special handlers for CHD file */
      callbacks->cdreader.open_track_iterator = rc_hash_handle_cd_open_track;
      callbacks->cdreader.read_sector = rc_hash_handle_chd_read_sector;
      callbacks->cdreader.close_track = rc_hash_handle_chd_close_track;
      callbacks->cdreader.first_track_sector = rc_hash_handle_chd_first_track_sector;

      return rc_hash_handle_chd_open_track(path, track);
#else
      rcheevos_locals.hash_error = "No CHD support";
      CHEEVOS_LOG(RCHEEVOS_TAG "Cannot generate hash from CHD without HAVE_CHD compile flag\n");
      return NULL;
#endif
   }
   else
   {
      /* not a CHD file, use the default handlers */
      struct rc_hash_cdreader cdreader;
      rc_hash_get_default_cdreader(&cdreader);
      return cdreader.open_track_iterator(path, track, iterator);
   }
}

#ifdef CHEEVOS_RVZ_READER
/* rc_hash reads an RVZ file through these as the disc image it stands
 * for. formats/rvz does no file I/O: what it asks for of the file is
 * read here, through the VFS, straight to where it asks. */
typedef struct
{
   rvz_t  *rvz;
   RFILE  *file;
   int64_t pos;
} rcheevos_rvz_t;

/* Runs an operation's step until it is done, reading what it asks */
static int rcheevos_rvz_pump(rcheevos_rvz_t* handle, bool opening)
{
   for (;;)
   {
      rvz_request_t req;
      int64_t       got = 0;
      int           err = opening
            ? rvz_open_step(handle->rvz, &req)
            : rvz_read_step(handle->rvz, &req);

      if (err != RVZ_PENDING)
         return err;
      /* At the offset in one call; seek and read where there is none */
      if ((got = filestream_read_at(handle->file, req.dst,
                  (int64_t)req.length, (int64_t)req.offset)) < 0
            && filestream_seek(handle->file, (int64_t)req.offset,
               RETRO_VFS_SEEK_POSITION_START) == 0)
         got = filestream_read(handle->file, req.dst, (int64_t)req.length);
      rvz_feed(handle->rvz, got > 0 ? (size_t)got : 0);
   }
}

static void RC_CCONV rcheevos_rvz_close(void* file_handle)
{
   rcheevos_rvz_t* handle = (rcheevos_rvz_t*)file_handle;

   if (handle)
   {
      rvz_free(handle->rvz);
      if (handle->file)
         filestream_close(handle->file);
      free(handle);
   }
}

static void* RC_CCONV rcheevos_rvz_open(const char* path)
{
   rcheevos_rvz_t* handle = (rcheevos_rvz_t*)calloc(1, sizeof(*handle));

   if (!handle)
      return NULL;
   if (     !(handle->file = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ,
               RETRO_VFS_FILE_ACCESS_HINT_NONE))
         || !(handle->rvz  = rvz_new())
         || rcheevos_rvz_pump(handle, true) != RVZ_OK)
   {
      rcheevos_rvz_close(handle);
      return NULL;
   }
   return handle;
}

static void RC_CCONV rcheevos_rvz_seek(void* file_handle, int64_t offset, int origin)
{
   rcheevos_rvz_t* handle = (rcheevos_rvz_t*)file_handle;

   switch (origin)
   {
      case SEEK_SET:
         handle->pos = offset;
         break;
      case SEEK_CUR:
         handle->pos += offset;
         break;
      case SEEK_END:
         handle->pos = (int64_t)rvz_disc_size(handle->rvz) + offset;
         break;
   }
   if (handle->pos < 0)
      handle->pos = 0;
}

static int64_t RC_CCONV rcheevos_rvz_tell(void* file_handle)
{
   return ((rcheevos_rvz_t*)file_handle)->pos;
}

static size_t RC_CCONV rcheevos_rvz_read(void* file_handle, void* buffer, size_t requested_bytes)
{
   rcheevos_rvz_t* handle = (rcheevos_rvz_t*)file_handle;
   size_t          got;

   if (rvz_read_begin(handle->rvz, (uint64_t)handle->pos,
            buffer, requested_bytes) != RVZ_OK)
      return 0;
   rcheevos_rvz_pump(handle, false);
   /* what came before a failure is still read */
   got          = rvz_read_progress(handle->rvz);
   handle->pos += (int64_t)got;
   return got;
}

/* A Wii or GameCube disc as its header's magic words say, or
 * RC_CONSOLE_UNKNOWN for a file the reader does not take */
static uint32_t rcheevos_rvz_get_console_id(const char* path)
{
   uint8_t         magic[8];
   uint32_t        console_id = RC_CONSOLE_UNKNOWN;
   rcheevos_rvz_t* handle     = (rcheevos_rvz_t*)rcheevos_rvz_open(path);

   if (!handle)
      return console_id;
   rcheevos_rvz_seek(handle, 0x18, SEEK_SET);
   if (rcheevos_rvz_read(handle, magic, sizeof(magic)) == sizeof(magic))
   {
      if (     magic[0] == 0x5D && magic[1] == 0x1C
            && magic[2] == 0x9E && magic[3] == 0xA3)
         console_id = RC_CONSOLE_WII;
      else if (magic[4] == 0xC2 && magic[5] == 0x33
            && magic[6] == 0x9F && magic[7] == 0x3D)
         console_id = RC_CONSOLE_GAMECUBE;
   }
   rcheevos_rvz_close(handle);
   return console_id;
}
#endif

static void rc_hash_reset_cdreader_hooks(void)
{
   struct rc_hash_cdreader cdreader;
   rc_hash_get_default_cdreader(&cdreader);
   cdreader.open_track_iterator = rc_hash_handle_cd_open_track;
   rc_hash_init_custom_cdreader(&cdreader);
}

/* end hooks */

static void rcheevos_show_game_placard(void)
{
   size_t _len;
   char msg[256];
   rc_client_user_game_summary_t summary;
   const settings_t* settings          = config_get_ptr();
   unsigned cheevos_visibility_summary = settings->uints.cheevos_visibility_summary;
   const rc_client_game_t* game = rc_client_get_game_info(rcheevos_locals.client);
   if (!game) /* Make sure there's actually a game loaded */
      return;

   rc_client_get_user_game_summary(rcheevos_locals.client, &summary);

   if (summary.num_core_achievements == 0)
   {
      if (summary.num_unofficial_achievements == 0)
         _len = strlcpy(msg, msg_hash_to_str(MSG_CHEEVOS_GAME_HAS_NO_ACHIEVEMENTS),
               sizeof(msg));
      else
         _len = snprintf(msg, sizeof(msg),
                        msg_hash_to_str(MSG_CHEEVOS_UNOFFICIAL_ACHIEVEMENTS_ACTIVATED),
                        (int)summary.num_unofficial_achievements);
   }
   else if (rc_client_get_encore_mode_enabled(rcheevos_locals.client))
      _len = snprintf(msg, sizeof(msg),
                     msg_hash_to_str(MSG_CHEEVOS_ALL_ACHIEVEMENTS_ACTIVATED),
                     (int)summary.num_core_achievements);
   else
      _len = snprintf(msg, sizeof(msg),
                     msg_hash_to_str(MSG_CHEEVOS_NUMBER_ACHIEVEMENTS_UNLOCKED),
                     (int)summary.num_unlocked_achievements,
                     (int)summary.num_core_achievements);

   if (summary.num_unsupported_achievements)
   {
      rcheevos_locals.has_unsupported_achievements = true;

      if (_len < sizeof(msg) - 4)
      {
         msg[_len++] = ' ';
         msg[_len++] = '(';

         _len       += snprintf(&msg[_len], sizeof(msg) - _len,
               msg_hash_to_str(MSG_CHEEVOS_UNSUPPORTED_COUNT),
               (int)summary.num_unsupported_achievements);

         if (_len < sizeof(msg) - 1)
         {
            msg[_len++] = ')';
            msg[_len]   = '\0';
         }
      }
   }

   msg[sizeof(msg) - 1] = 0;
   CHEEVOS_LOG(RCHEEVOS_TAG "%s\n", msg);

   if (   cheevos_visibility_summary == RCHEEVOS_SUMMARY_ALLGAMES
      || (cheevos_visibility_summary == RCHEEVOS_SUMMARY_HASCHEEVOS
      && (summary.num_core_achievements || summary.num_unofficial_achievements)))
   {
#if defined (HAVE_GFX_WIDGETS)
      if (gfx_widgets_ready())
      {
         char badge_name[32];
         badge_name[0] = 'i';
         strlcpy(&badge_name[1], game->badge_name, sizeof(badge_name) - 1);
         gfx_widgets_push_achievement(game->title, msg, badge_name);
      }
      else
#endif
         runloop_msg_queue_push(msg, _len, 0, 3 * 60, false, NULL,
               MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
   }

   if (summary.num_unsupported_achievements)
   {
      const char* warning = msg_hash_to_str(MSG_CHEEVOS_UNSUPPORTED_WARNING);
      runloop_msg_queue_push(warning, strlen(warning), 0, 3 * 60, false, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_WARNING);
   }
}

static uint32_t rcheevos_client_read_memory(uint32_t address,
   uint8_t* buffer, uint32_t num_bytes, rc_client_t* client)
{
   return rc_libretro_memory_read(&rcheevos_locals.memory, address, buffer, num_bytes);
}

static uint32_t rcheevos_client_read_memory_dummy(uint32_t address,
   uint8_t* buffer, uint32_t num_bytes, rc_client_t* client)
{
   /* pretend the memory exists */
   memset(buffer, 0, num_bytes);
   return num_bytes;
}

static uint32_t rcheevos_client_read_memory_unavailable(uint32_t address,
   uint8_t* buffer, uint32_t num_bytes, rc_client_t* client)
{
   return 0;
}

static uint32_t rcheevos_client_read_memory_uninitialized(uint32_t address,
   uint8_t* buffer, uint32_t num_bytes, rc_client_t* client)
{
   /* we can't initialize the memory until we know which console the game
    * is associated to. This happens internally to the load game sequence,
    * so we have to intercept the first attempt to read memory.
    */
   if (rcheevos_init_memory(&rcheevos_locals))
   {
      rc_client_set_read_memory_function(client, rcheevos_client_read_memory);
      return rcheevos_client_read_memory(address, buffer, num_bytes, client);
   }

   /* some cores (like Mupen64-Plus) don't expose the memory until the
    * first call to retro_run. in that case, there will be a total_size
    * of memory reported by the core, but init will return false, as all
    * of the pointers were null. if we're still loading the game, return
    * dummy memory and we'll re-evaluate in rcheevos_client_load_game_callback().
    */
   if (!rcheevos_is_game_loaded())
   {
      rc_client_set_read_memory_function(client, rcheevos_client_read_memory_dummy);
      return rcheevos_client_read_memory_dummy(address, buffer, num_bytes, client);
   }

   /* game loaded, but no memory available */
   rc_client_set_read_memory_function(client, rcheevos_client_read_memory_unavailable);
   return rcheevos_client_read_memory_unavailable(address, buffer, num_bytes, client);
}

static void rcheevos_client_login_callback(int result,
   const char* error_message, rc_client_t* client, void* userdata)
{
   const rc_client_user_t* user;

   if (result != RC_OK)
   {
      settings_t* settings = config_get_ptr();
      char msg[256];
      size_t _len = strlcpy_lit(msg, "RetroAchievements login failed: ",
            sizeof(msg));
      _len += strlcpy(msg + _len, error_message, sizeof(msg) - _len);
      CHEEVOS_LOG(RCHEEVOS_TAG "%s\n", msg);

      if (result == RC_EXPIRED_TOKEN || /* token expired */
          (result == RC_INVALID_CREDENTIALS && settings->arrays.cheevos_token[0])) /* token invalid */
      {
         /* expired token, clear it out */
         settings->arrays.cheevos_token[0] = '\0';

         /* the server message says to log in again. RetroArch doesn't really
            have a login form, so use a custom message (that's translated) to
            tell them to re-enter their password and restart the game. */
         _len = strlcpy(msg, msg_hash_to_str(MSG_CHEEVOS_LOGIN_TOKEN_EXPIRED),
               sizeof(msg));
      }

      runloop_msg_queue_push(msg, _len, 0, 2 * 60, false, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
      return;
   }

   user = rc_client_get_user_info(client);
   if (!user)
   {
      CHEEVOS_LOG(RCHEEVOS_TAG "Login failed without error\n");
   }
   else
   {
      settings_t* settings = config_get_ptr();
      if (user->token[0])
      {
         /* store the token, clear the password */
         strlcpy(settings->arrays.cheevos_token, user->token,
            sizeof(settings->arrays.cheevos_token));
         settings->arrays.cheevos_password[0] = '\0';
      }
      else
      {
         CHEEVOS_LOG(RCHEEVOS_TAG "Login did not return token\n");
      }

#ifdef HAVE_MENU
      {
         char badge_name[32];
         snprintf(badge_name, sizeof(badge_name), "u%u", rc_djb2(user->username));
         rcheevos_client_expire_badge(badge_name, user->avatar_last_updated);
      }
#endif

      /* show notification (if enabled) */
      if (settings->bools.cheevos_visibility_account)
      {
         char msg[128];
         size_t _len = snprintf(msg, sizeof(msg), msg_hash_to_str(MSG_CHEEVOS_LOGGED_IN_AS_USER),
            user->display_name);
         runloop_msg_queue_push(msg, _len, 0, 2 * 60, false, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
      }
   }
}

#ifdef HAVE_THREADS

void rcheevos_download_next_badge(retro_task_t* task)
{
   /* progress: 0 = unlocked images for achievements player hasn't earned
    *           1 = locked images for achievements player hasn't earned
    *           2 = unlocked images for achievements player has earned
    */
   const int pass   = task_get_progress(task);
   const int bucket = (pass == 2) ? RC_CLIENT_ACHIEVEMENT_BUCKET_UNLOCKED : RC_CLIENT_ACHIEVEMENT_BUCKET_LOCKED;
   const rc_client_achievement_t* first_locked_achievement =
      rc_client_get_next_achievement_info(rcheevos_locals.client,
      (const rc_client_achievement_t*)task->user_data, bucket);
   unsigned examined = 0;

   while (first_locked_achievement)
   {
      bool result;
      task->user_data = (void*)first_locked_achievement;

      if (pass == 1)
      {
         char locked_name[24];
         snprintf(locked_name, sizeof(locked_name), "%s_lock", first_locked_achievement->badge_name);
         result = rcheevos_client_download_badge_from_url(first_locked_achievement->badge_locked_url, locked_name);
      }
      else
      {
         result = rcheevos_client_download_badge_from_url(first_locked_achievement->badge_url, first_locked_achievement->badge_name);
      }

      if (result)
         break;

      /* Resume cached-file traversal on a later owner-thread tick. */
      if (++examined == 16)
      {
         task->when = cpu_features_get_time_usec() + 1000;
         return;
      }

      first_locked_achievement =
         rc_client_get_next_achievement_info(rcheevos_locals.client, first_locked_achievement, bucket);
   }

   if (!first_locked_achievement)
   {
      if (pass == 2 || !rcheevos_is_game_loaded())
      {
         /* mark task as complete so it will get cleaned up */
         task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
         return;
      }

      task->user_data = NULL; /* restart list */
      task_set_progress(task, (int8_t)(pass + 1));
   }

   /* wait 10 seconds, then download the next badge */
   task->user_data = (void*)first_locked_achievement;
   task->when = cpu_features_get_time_usec() + 10 * 1000000;
}

#endif

static void rcheevos_finalize_game_load(rc_client_t* client)
{
   settings_t* settings = config_get_ptr();
   bool want_badges     = settings->bools.cheevos_badges_enable;
#if !defined(HAVE_GFX_WIDGETS)
   /* Then badges are only needed for xmb, ozone, and rgui menus */
   want_badges          = want_badges &&
      (        string_is_equal(settings->arrays.menu_driver, "xmb")
            || string_is_equal(settings->arrays.menu_driver, "ozone")
            || string_is_equal(settings->arrays.menu_driver, "rgui"));
#endif
   if (want_badges) /* prefetch the game badge */
   {
      const rc_client_achievement_t* first_locked_achievement = NULL;
      const rc_client_game_t* game = rc_client_get_game_info(client);
      char badge[32];
#ifdef HAVE_THREADS
      retro_task_t* task;
#endif

      badge[0] = 'i';
      strlcpy(&badge[1], game->badge_name, sizeof(badge) - 1);
      rcheevos_client_download_badge_from_url(game->badge_url, badge);

      /* predownload the first badge the player hasn't earned, assuming it will be the next to unlock */
      first_locked_achievement = rc_client_get_next_achievement_info(client, NULL, RC_CLIENT_ACHIEVEMENT_BUCKET_LOCKED);
      if (first_locked_achievement)
         rcheevos_client_download_badge_from_url(first_locked_achievement->badge_url, first_locked_achievement->badge_name);

#ifdef HAVE_THREADS
      task = task_init();
      if (task)
      {
         /* The iterator reads owner-thread client state. */
         task->flags |= RETRO_TASK_FLG_MAIN_THREAD;
         task->handler = rcheevos_download_next_badge;
         task->user_data = (void*)first_locked_achievement;
         task->when = cpu_features_get_time_usec() + 5*60*1000000; /* five minutes */
         task_queue_push(task);
      }
#endif
   }

   if (!rc_client_is_processing_required(client))
   {
      CHEEVOS_LOG(RCHEEVOS_TAG "No runtime logic for game, pausing hardcore\n");
      rcheevos_pause_hardcore();
   }
}

static void rcheevos_finalize_game_load_on_ui_thread(void)
{
   rcheevos_show_game_placard();

#if HAVE_REWIND
   if (!rcheevos_hardcore_active())
   {
      /* Re-enable rewind. Additional space will be
       * allocated for the achievement state data */
      if (config_get_ptr()->bools.rewind_enable && !core_session_linked())
         command_event(CMD_EVENT_REWIND_REINIT, NULL);
   }
#endif

#ifdef HAVE_NETWORKING
   netplay_reinit_serialization();
#endif
}

static void rcheevos_client_load_game_callback(int result,
   const char* error_message, rc_client_t* client, void* userdata)
{
   char msg[256];
   const settings_t *settings   = config_get_ptr();
   const rc_client_game_t *game = rc_client_get_game_info(client);

   /* the hasher is done with the lent content data */
#ifdef HAVE_THREADS
   if ((int)(intptr_t)userdata == retro_atomic_load_acquire_int(
            &rcheevos_locals.load_generation))
      retro_atomic_store_release_int(&rcheevos_locals.hash_done_generation,
            (int)(intptr_t)userdata);
#else
   rcheevos_locals.hash_pending = false;
#endif

#ifdef HAVE_THREADS
   /* Stale-load filter. The userdata is the load_generation
    * captured at rc_client_begin_identify_and_load_game time;
    * if it no longer matches, the user has unloaded or started
    * a new load while this one was in flight, and any further
    * mutation of rcheevos_locals here would target the new
    * session's state.
    *
    * The check is HAVE_THREADS-gated because only the threaded
    * code path captures a real generation as userdata; the
    * single-threaded build passes NULL (which would compare
    * against the initial generation 0 and either match-or-miss
    * unpredictably as the counter wraps). */
   if (!task_is_on_main_thread())
   {
      intptr_t captured_gen = (intptr_t)userdata;
      int      current_gen  = retro_atomic_load_acquire_int(
            &rcheevos_locals.load_generation);
      if ((intptr_t)current_gen != captured_gen)
         return;
   }
#endif

#if defined(HAVE_GFX_WIDGETS)
   gfx_widget_set_cheevos_set_loading(false);
#endif

   if (result != RC_OK || !game)
   {
      size_t _len;
      if (result == RC_NO_GAME_LOADED)
      {
         CHEEVOS_LOG(RCHEEVOS_TAG "Game not recognized, pausing hardcore\n");
         rcheevos_pause_hardcore();
         rcheevos_locals.hash_error = "Unrecognized";

         if (!settings->bools.cheevos_verbose_enable)
            return;

         _len = strlcpy(msg, msg_hash_to_str(MSG_CHEEVOS_GAME_NOT_IDENTIFIED), sizeof(msg));

         runloop_msg_queue_push(msg, _len, 0, 2 * 60, false, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
      }
      else
      {
         if (!error_message)
            error_message = "Unknown error";

         CHEEVOS_LOG(RCHEEVOS_TAG "Game load failed: %s\n", error_message);

         if (rcheevos_locals.hash_error)
            error_message = rcheevos_locals.hash_error;
         else
            rcheevos_locals.hash_error = rc_error_str(result);

         if (result == RC_LOGIN_REQUIRED)
         {
            /* assume error already reported by rcheevos_client_login_callback */
         }
         else
         {
            _len = snprintf(msg, sizeof(msg), msg_hash_to_str(MSG_CHEEVOS_GAME_LOAD_FAILED), error_message);
            runloop_msg_queue_push(msg, _len, 0, 2 * 60, false, NULL,
               MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
         }
      }

      return;
   }

   if (rcheevos_locals.memory.total_size == 0)
   {
      /* make one last attempt to initialize memory */
      if (!rcheevos_init_memory(&rcheevos_locals))
      {
         rcheevos_locals.core_supports = false;

         CHEEVOS_ERR(RCHEEVOS_TAG "No memory exposed by core\n");

         if (settings && settings->bools.cheevos_verbose_enable)
         {
            const char *_msg = msg_hash_to_str(
                  MENU_ENUM_LABEL_VALUE_CANNOT_ACTIVATE_ACHIEVEMENTS_WITH_THIS_CORE);
            runloop_msg_queue_push(_msg, strlen(_msg),
                  0, 4 * 60, false, NULL,
                  MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_WARNING);
         }

         rcheevos_unload();
         rcheevos_pause_hardcore();
         return;
      }

      /* have valid memory now. use the real read function */
      rc_client_set_read_memory_function(client, rcheevos_client_read_memory);
   }

   rcheevos_finalize_game_load(client);

   /* Hardcore is active. we're going to start processing
    * achievements. make sure restrictions are enforced */
   if (rcheevos_hardcore_active())
   {
      rcheevos_validate_config_settings();
      rcheevos_enforce_hardcore_settings();
   }

   rcheevos_spectating_changed(); /* synchronize spectating state */

#ifdef HAVE_THREADS
   /* Have to "schedule" this. Game image should not be
    * loaded into memory on background thread */
   if (!task_is_on_main_thread())
   {
      /* Re-check the generation just before publishing.
       * Between the entry check and here we ran a long
       * sequence of work (potentially seconds with slow
       * network or disk); the user may have unloaded or
       * started a new load in that window. The captured
       * generation is in userdata. */
      intptr_t captured_gen = (intptr_t)userdata;
      int      current_gen  = retro_atomic_load_acquire_int(
            &rcheevos_locals.load_generation);
      if ((intptr_t)current_gen != captured_gen)
         return;

      retro_atomic_store_release_int(&rcheevos_locals.queued_command,
            CMD_CHEEVOS_FINALIZE_LOAD);
   }
   else
#endif
      rcheevos_finalize_game_load_on_ui_thread();
}

static rc_clock_t rcheevos_client_get_time_millisecs(const rc_client_t* client)
{
   return cpu_features_get_time_usec() / 1000;
}

bool rcheevos_load(const void *data)
{
   const struct retro_game_info *info = (const struct retro_game_info*)data;
   settings_t *settings               = config_get_ptr();
   bool cheevos_enable                = settings
      && settings->bools.cheevos_enable;

#ifdef HAVE_THREADS
   /* Bump the load generation. Any background callback from a
    * prior rc_client_begin_identify_and_load_game whose
    * userdata-captured generation no longer matches will drop
    * silently rather than writing FINALIZE_LOAD into
    * queued_command and causing a stale finalize to be applied
    * to the new game's state. See the matching comment in
    * cheevos_locals.h. */
   retro_atomic_inc_int(&rcheevos_locals.load_generation);
   retro_atomic_store_release_int(&rcheevos_locals.queued_command,
         CMD_EVENT_NONE);
#endif
   /* a lend not taken was the caller's, and may be freed by now */
   if (!rcheevos_locals.hash_data_owned)
      rcheevos_locals.hash_data = NULL;

   /* If achievements are not enabled, or the core doesn't
    * support achievements, disable hardcore and bail */
   if (!cheevos_enable || !rcheevos_locals.core_supports || !data)
   {
      rcheevos_pause_hardcore();
      return false;
   }

   if (!*settings->arrays.cheevos_username)
   {
      CHEEVOS_LOG(RCHEEVOS_TAG "Cannot login (no username)\n");
      runloop_msg_queue_push(
            "Missing RetroAchievements account information.",
            STRLEN_CONST("Missing RetroAchievements account information."),
            0, 5 * 60, false, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
      rcheevos_pause_hardcore();
      return false;
   }

   /* Refresh the user agent in case it's not set or has changed */
   rcheevos_get_user_agent(&rcheevos_locals,
      rcheevos_locals.user_agent_core,
      sizeof(rcheevos_locals.user_agent_core));

   /* From here the client is live for this content: the iterate
    * ticks rcheevos_test() until rcheevos_unload() drops the bit. */
   runloop_frame_work_set(RUNLOOP_WORK_CHEEVOS, true);

   if (rcheevos_locals.client)
   {
      rc_client_unload_game(rcheevos_locals.client);
      rcheevos_hash_data_release();
   }
   else
   {
      rcheevos_locals.client = rc_client_create(rcheevos_client_read_memory, rcheevos_client_server_call);
      rc_client_enable_logging(rcheevos_locals.client, RC_CLIENT_LOG_LEVEL_VERBOSE, rcheevos_client_log_message);
      rc_client_set_event_handler(rcheevos_locals.client, rcheevos_client_event_handler);
      rc_client_set_get_time_millisecs_function(rcheevos_locals.client, rcheevos_client_get_time_millisecs);

      {
         const char* host = settings->arrays.cheevos_custom_host;
         if (!host[0])
         {
#ifdef HAVE_SSL
            host = "https://retroachievements.org";
#else
            host = "http://retroachievements.org";
#endif
         }

         rc_client_set_host(rcheevos_locals.client, host);
      }

      rcheevos_client_download_placeholder_badge();
   }

   rcheevos_locals.has_unsupported_achievements = false;
   rcheevos_locals.hash_error = NULL;
   rc_client_set_hardcore_enabled(rcheevos_locals.client, settings->bools.cheevos_hardcore_mode_enable);
   rc_client_set_unofficial_enabled(rcheevos_locals.client, settings->bools.cheevos_test_unofficial);
   rc_client_set_encore_mode_enabled(rcheevos_locals.client, settings->bools.cheevos_start_active);
   rc_client_set_spectator_mode_enabled(rcheevos_locals.client, !rcheevos_is_player_active());
   rc_client_set_read_memory_function(rcheevos_locals.client, rcheevos_client_read_memory_uninitialized);

   rcheevos_locals.hardcore_requires_reload = false;
   rcheevos_validate_config_settings();

   CHEEVOS_LOG(RCHEEVOS_TAG "Load started, hardcore %sactive\n", rcheevos_hardcore_active() ? "" : "not ");

   if (!rc_client_get_user_info(rcheevos_locals.client))
   {
      /* user not logged in, do so now */
      if (settings->arrays.cheevos_token[0])
         rc_client_begin_login_with_token(rcheevos_locals.client,
            settings->arrays.cheevos_username, settings->arrays.cheevos_token,
            rcheevos_client_login_callback, NULL);
      else
         rc_client_begin_login_with_password(rcheevos_locals.client,
            settings->arrays.cheevos_username, settings->arrays.cheevos_password,
            rcheevos_client_login_callback, NULL);
   }

   if (rcheevos_hardcore_active())
      rcheevos_enforce_hardcore_settings();

   /* provide hooks for reading files */
   rc_hash_reset_cdreader_hooks();

#if defined(HAVE_GFX_WIDGETS)
   if (settings->bools.cheevos_verbose_enable)
      gfx_widget_set_cheevos_set_loading(true);
#endif

   /* Detect RVZ files and determine console type (GameCube or Wii) */
   {
      uint32_t console_id = RC_CONSOLE_UNKNOWN;

#ifdef CHEEVOS_RVZ_READER
      /* The file reader is kept from one load to the next, so it is
       * set for every load: the RVZ or CISO one for a file it reads,
       * the default for anything else. */
      const char* ext = path_get_extension(info->path);
      if (     (string_is_equal_noncase(ext, "rvz") || string_is_equal_noncase(ext, "wia"))
            && (console_id = rcheevos_rvz_get_console_id(info->path))
               != RC_CONSOLE_UNKNOWN)
      {
         struct rc_hash_filereader filereader;

         filereader.open  = rcheevos_rvz_open;
         filereader.seek  = rcheevos_rvz_seek;
         filereader.tell  = rcheevos_rvz_tell;
         filereader.read  = rcheevos_rvz_read;
         filereader.close = rcheevos_rvz_close;
         rc_hash_init_custom_filereader(&filereader);
      }
      else
#endif
      if (     string_is_equal_noncase(path_get_extension(info->path), "ciso")
            && (console_id = rcheevos_ciso_get_console_id(info->path))
               != RC_CONSOLE_UNKNOWN)
         rcheevos_ciso_filereader_init();
      else
         rc_hash_init_custom_filereader(NULL);

      {
#ifdef HAVE_THREADS
         intptr_t gen;
#endif
         const uint8_t* data = (const uint8_t*)info->data;
         size_t data_size = info->size;

         if (data) {
            const char* ext = path_get_extension(info->path);
            if (string_is_equal_noncase(ext, "m3u") || string_is_equal_noncase(ext, "cue")) {
               /* If the core doesn't specify needs_fullpath, the file will be loaded into
                * memory. For m3u and cue files, we want to call the version of the hasher
                * that reads files from disk, so pretend the data isn't loaded in memory. */
               data = NULL;
               data_size = 0;
            }
         }

         if (data)
         {
            rcheevos_locals.hash_data = (void*)data;
#ifndef HAVE_THREADS
            rcheevos_locals.hash_pending = true;
#endif
         }

#ifdef HAVE_THREADS
         /* Capture the current load generation; the callback
          * compares this against the live value to detect a
          * stale completion (i.e. the user closed/changed
          * content while the load was in flight). The cast
          * loses information only if HAVE_THREADS is enabled
          * and a generation counter overflows intptr_t, which
          * would require ~2^31 (or ~2^63) load events. */
         gen = (intptr_t)retro_atomic_load_acquire_int(
               &rcheevos_locals.load_generation);
         rc_client_begin_identify_and_load_game(rcheevos_locals.client, console_id,
            info->path, data, data_size, rcheevos_client_load_game_callback, (void*)gen);
#else
         rc_client_begin_identify_and_load_game(rcheevos_locals.client, console_id,
            info->path, data, data_size, rcheevos_client_load_game_callback, NULL);
#endif
      }
   }

   return true;
}

static void rcheevos_client_change_media_callback(int result,
   const char* error_message, rc_client_t* client, void* userdata)
{
   size_t _len;
   char msg[256];

   if (result == RC_OK || result == RC_NO_GAME_LOADED)
      return;

   if (result == RC_HARDCORE_DISABLED)
   {
      _len = strlcpy(msg, error_message, sizeof(msg));
      rcheevos_hardcore_enabled_changed();
   }
   else
   {
      if (!error_message)
         error_message = "Unknown error";

      _len = snprintf(msg, sizeof(msg), msg_hash_to_str(MSG_CHEEVOS_CHANGE_MEDIA_FAILED), error_message);
      CHEEVOS_LOG(RCHEEVOS_TAG "Change media failed: %s\n", error_message);
   }

   runloop_msg_queue_push(msg, _len, 0, 2 * 60, false, NULL,
      MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
}

void rcheevos_change_disc(const char* new_disc_path, bool initial_disc)
{
   if (rcheevos_locals.client)
   {
      rc_client_begin_identify_and_change_media(rcheevos_locals.client, new_disc_path,
         NULL, 0, rcheevos_client_change_media_callback, NULL);
   }
}
