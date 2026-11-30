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

#ifndef __RARCH_CHEEVOS_LOCALS_H
#define __RARCH_CHEEVOS_LOCALS_H

#include "../deps/rcheevos/include/rc_client.h"
#include "../deps/rcheevos/include/rc_runtime.h"
#include "../deps/rcheevos/src/rc_libretro.h"

#include <boolean.h>
#include <queues/task_queue.h>

#ifdef HAVE_THREADS
#include <rthreads/rthreads.h>
#include <retro_atomic.h>
#endif

#include <retro_common_api.h>

#include "../command.h"
#include "../verbosity.h"

RETRO_BEGIN_DECLS

/************************************************************************
 * Logging                                                              *
 ************************************************************************/

/* Define this macro to get extra-verbose log for cheevos. */
#define CHEEVOS_VERBOSE

#define RCHEEVOS_TAG "[RCHEEVOS] "
#define CHEEVOS_FREE(p) do { void* q = (void*)p; if (q) free(q); } while (0)
#define CMD_CHEEVOS_FINALIZE_LOAD -1

#ifdef CHEEVOS_VERBOSE
 #define CHEEVOS_LOG RARCH_LOG
 #define CHEEVOS_ERR RARCH_ERR
#else
 void rcheevos_log(const char *fmt, ...);
 #define CHEEVOS_LOG rcheevos_log
 #define CHEEVOS_ERR RARCH_ERR
#endif

/************************************************************************
 * State                                                                *
 ************************************************************************/

enum rcheevos_summary_notif
{
   RCHEEVOS_SUMMARY_ALLGAMES = 0,
   RCHEEVOS_SUMMARY_HASCHEEVOS,
   RCHEEVOS_SUMMARY_OFF,
   RCHEEVOS_SUMMARY_LAST
};

#ifdef HAVE_MENU

typedef struct rcheevos_menuitem_t
{
   union rcheevos_menuitem_source_t {
      struct rcheevos_menuitem_text_t {
         const char* label;
         const char* sublabel;
      } text;
      struct rcheevos_menuitem_achievement_t {
         const rc_client_achievement_t* achievement;
      } achievement;
      struct rcheevos_menuitem_action_t {
         int type; /* enum msg_hash_enums */
         int label; /* enum msg_hash_enums */
         int sublabel; /* enum msg_hash_enums */
         int action; /* enum menu_settings_type */
      } action;
   } source;
   struct gfx_surface *menu_badge; /* draw GFX_SURFACE_HANDLE of it */
   uint32_t subset_id;
   int state_label_idx; /* enum msg_hash_enums */
   uint8_t menu_badge_grayscale;
   uint8_t type;
} rcheevos_menuitem_t;

#endif

typedef struct rcheevos_locals_t
{
   rc_client_t* client;               /* rcheevos client state */
   rc_libretro_memory_regions_t memory;/* achievement addresses to core memory mappings */

#ifdef HAVE_THREADS
   /* Action queued by a background thread (e.g. the rcheevos
    * client's HTTP completion thread) to be dispatched on the
    * main thread by rcheevos_test. Atomic because writers can
    * be on a worker thread while the main-thread reader is
    * polling per frame; plain enum access would be a data race
    * with no memory barrier. */
   retro_atomic_int_t queued_command;

   /* Bumped on every load lifecycle reset (rcheevos_load and
    * rcheevos_unload). Captured at rc_client_begin_identify_and_load_game
    * time and passed through the callback's userdata; the
    * background callback compares its captured value against the
    * current value at completion and drops stale completions
    * whose target rcheevos_locals state has been reset out from
    * under them. Without this, a load for game A that completes
    * after the user has closed content and started loading game B
    * would write FINALIZE_LOAD into queued_command and cause the
    * main thread to apply game A's finalization to game B's
    * memory map. */
   retro_atomic_int_t load_generation;
   /* The load_generation whose load callback has run. */
   retro_atomic_int_t hash_done_generation;
#endif
   /* Content data lent to the hasher, which may hash it again after
    * a server reply. Main thread only; owned once content hands it
    * over with rcheevos_hash_data_take(). */
   void* hash_data;
   struct content_lend* hash_lend;    /* hash_data's, returned in place of a free */

   char user_agent_prefix[128];       /* RetroArch/OS version information */
   char user_agent_core[256];         /* RetroArch/OS/Core version information */

#ifdef HAVE_MENU
   rcheevos_menuitem_t* menuitems;    /* array of items for the achievements quick menu */
   unsigned menuitem_capacity;        /* maximum number of items in the menuitems array */
   unsigned menuitem_count;           /* current number of items in the menuitems array */
   uint32_t menuitem_info_type;       /* current submenu */
   uint32_t menuitem_submenu_type;    /* current submenu */
   uint32_t menuitem_submenu_id;      /* current submenu */
#endif

   const char* hash_error;            /* message to display if an error occurred identifying the game */

   bool hardcore_allowed;             /* prevents enabling hardcore if illegal settings detected */
   bool hardcore_requires_reload;     /* prevents enabling hardcore until the core is reloaded */
   bool hardcore_being_enabled;       /* allows callers to detect hardcore mode while it's being enabled */

   bool core_supports;                /* false if core explicitly disables achievements */
   bool hash_data_owned;              /* hash_data is ours to free */
#ifndef HAVE_THREADS
   bool hash_pending;                 /* the load callback has not run yet */
#endif
   bool has_unsupported_achievements; /* true if unsupported achievements were detected */
   bool badges_loaded;                /* true once all badges have been loaded */
   bool badges_loading;               /* true if the download queue is running */
} rcheevos_locals_t;

rcheevos_locals_t* get_rcheevos_locals(void);

RETRO_END_DECLS

#endif /* __RARCH_CHEEVOS_LOCALS_H */
