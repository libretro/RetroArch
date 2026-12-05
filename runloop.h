/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2021 - Daniel De Matteis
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

#ifndef __RUNLOOP_H
#define __RUNLOOP_H

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>

#include <boolean.h>
#include <retro_inline.h>
#include <retro_common_api.h>
#include "subsystem_paths.h"
#include <libretro.h>
#include <dynamic/dylib.h>
#include <queues/message_queue.h>
#include <queues/mpsc_stack.h>

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#ifdef HAVE_THREADS
#include <rthreads/rthreads.h>
#endif

#include "dynamic.h"
#include "configuration.h"
#include "core_option_manager.h"
#include "performance_counters.h"
#include "state_manager.h"
#ifdef HAVE_RUNAHEAD
#include "runahead.h"
#endif
#include "tasks/tasks_internal.h"

/* Arbitrary twenty subsystems limit */
#define SUBSYSTEM_MAX_SUBSYSTEMS 20

/* Arbitrary 10 roms for each subsystem limit */
#define SUBSYSTEM_MAX_SUBSYSTEM_ROMS 10

/* The message queue and core_status_msg belong to the main thread:
 * every push, pull and decay runs there. A producer on any other
 * thread hands its message to msg_queue_deferred (a lock-free MPSC
 * stack) and the main thread replays it at the top of the next
 * iterate - runloop_msg_queue_push and the SET_MESSAGE_EXT STATUS
 * path both defer themselves. There is no lock, because there is
 * nothing left for one to serialize. */

#ifdef HAVE_BSV_MOVIE
#define BSV_MOVIE_IS_EOF() || (((input_st->bsv_movie_state.flags & BSV_FLAG_MOVIE_END) && (input_st->bsv_movie_state.flags & BSV_FLAG_MOVIE_EOF_EXIT)))
#else
#define BSV_MOVIE_IS_EOF()
#endif

/* Time to exit out of the main loop?
 * Reasons for exiting:
 * a) Shutdown environment callback was invoked.
 * b) Quit key was pressed.
 * c) Frame count exceeds or equals maximum amount of frames to run.
 * d) Video driver no longer alive.
 * e) End of BSV movie and BSV EOF exit is true. (TODO/FIXME - explain better)
 */
#define RUNLOOP_TIME_TO_EXIT(quit_key_pressed) ((runloop_state.flags & RUNLOOP_FLAG_SHUTDOWN_INITIATED) || quit_key_pressed || !is_alive BSV_MOVIE_IS_EOF() || ((runloop_state.max_frames != 0) && (frame_count >= runloop_state.max_frames)) || runloop_exec)

enum runloop_state_enum
{
   RUNLOOP_STATE_ITERATE = 0,
   RUNLOOP_STATE_POLLED_AND_SLEEP,
   /* A one-shot menu action was performed and the next iteration should
    * start clean. Not idle: returns to the caller immediately, without
    * the idle sleep POLLED_AND_SLEEP takes. */
   RUNLOOP_STATE_POLLED_AND_CONTINUE,
   RUNLOOP_STATE_PAUSE,
   RUNLOOP_STATE_MENU,
   RUNLOOP_STATE_QUIT
};

enum poll_type_override_t
{
   POLL_TYPE_OVERRIDE_DONTCARE = 0,
   POLL_TYPE_OVERRIDE_EARLY,
   POLL_TYPE_OVERRIDE_NORMAL,
   POLL_TYPE_OVERRIDE_LATE
};

/* What a content's save load waits for (runloop_state.save_load_hold). */
enum save_load_hold_flags
{
   SAVE_LOAD_HOLD_CLOUD_SYNC = (1 << 0),
   SAVE_LOAD_HOLD_DISCOVERY  = (1 << 1),
   /* Use This Save: no frame and no save write until its relaunch */
   SAVE_LOAD_HOLD_REPLACED   = (1 << 2),
   /* A load waiting for a Use This Save job still writing its file */
   SAVE_LOAD_HOLD_USE_JOB    = (1 << 3),
   /* Set with the first hold; cleared when the saves load or the content
    * unloads, so a close while held loads and writes none of them. */
   SAVE_LOAD_HOLD_PENDING    = (1 << 7)
};

enum runloop_flags
{
   RUNLOOP_FLAG_MAX_FRAMES_SCREENSHOT             = (1 << 0),
   RUNLOOP_FLAG_HAS_SET_CORE                      = (1 << 1),
   RUNLOOP_FLAG_CORE_SET_SHARED_CONTEXT           = (1 << 2),
   RUNLOOP_FLAG_IGNORE_ENVIRONMENT_CB             = (1 << 3),
   RUNLOOP_FLAG_IS_SRAM_LOAD_DISABLED             = (1 << 4),
   RUNLOOP_FLAG_IS_SRAM_SAVE_DISABLED             = (1 << 5),
   RUNLOOP_FLAG_USE_SRAM                          = (1 << 6),
   RUNLOOP_FLAG_PATCH_BLOCKED                     = (1 << 7),
   RUNLOOP_FLAG_REQUEST_SPECIAL_SAVESTATE         = (1 << 8),
   RUNLOOP_FLAG_OVERRIDES_ACTIVE                  = (1 << 9),
   RUNLOOP_FLAG_GAME_OPTIONS_ACTIVE               = (1 << 10),
   RUNLOOP_FLAG_FOLDER_OPTIONS_ACTIVE             = (1 << 11),
   RUNLOOP_FLAG_REMAPS_CORE_ACTIVE                = (1 << 12),
   RUNLOOP_FLAG_REMAPS_GAME_ACTIVE                = (1 << 13),
   RUNLOOP_FLAG_REMAPS_CONTENT_DIR_ACTIVE         = (1 << 14),
   RUNLOOP_FLAG_SHUTDOWN_INITIATED                = (1 << 15),
   RUNLOOP_FLAG_CORE_SHUTDOWN_INITIATED           = (1 << 16),
   RUNLOOP_FLAG_CORE_RUNNING                      = (1 << 17),
   RUNLOOP_FLAG_AUTOSAVE                          = (1 << 18),
   RUNLOOP_FLAG_HAS_VARIABLE_UPDATE               = (1 << 19),
   RUNLOOP_FLAG_INPUT_IS_DIRTY                    = (1 << 20),
   RUNLOOP_FLAG_RUNAHEAD_SAVE_STATE_SIZE_KNOWN    = (1 << 21),
   RUNLOOP_FLAG_RUNAHEAD_AVAILABLE                = (1 << 22),
   RUNLOOP_FLAG_RUNAHEAD_SECONDARY_CORE_AVAILABLE = (1 << 23),
   RUNLOOP_FLAG_RUNAHEAD_FORCE_INPUT_DIRTY        = (1 << 24),
   RUNLOOP_FLAG_SLOWMOTION                        = (1 << 25),
   RUNLOOP_FLAG_FASTMOTION                        = (1 << 26),
   RUNLOOP_FLAG_PAUSED                            = (1 << 27),
   RUNLOOP_FLAG_IDLE                              = (1 << 28),
   RUNLOOP_FLAG_FOCUSED                           = (1 << 29),
   RUNLOOP_FLAG_FORCE_NONBLOCK                    = (1 << 30)
   /* (1 << 31) was RUNLOOP_FLAG_IS_INITED.  Moved out of this word into
    * an atomic behind the runloop_is_inited_* accessors: it is the only
    * bit here read off the main thread (the AppIntents entity query runs
    * on a GCD worker), and the main thread's non-atomic read-modify-
    * writes of this word would race that read.  Bit left reserved. */
};

/* runloop_state_t::consoles_wrapped: why calls into a console go through
 * core_session_console_enter and leave; none on a normal launch */
enum runloop_consoles_wrapped
{
   RUNLOOP_CONSOLES_SESSION = (1 << 0), /* a session pending */
   RUNLOOP_CONSOLES_LINK    = (1 << 1)  /* its link alive */
};

/* Whether retroarch_main_init() has completed.  Written on the main
 * thread, readable from any thread. */
void runloop_is_inited_set(void);

void runloop_core_options_save(void);
void runloop_is_inited_clear(void);
bool runloop_is_inited(void);

/* Appends ": <date>", the slot's save state modification time, or
 * nothing for an empty slot. Main thread. */
size_t runloop_state_slot_append_date(
      char *s, size_t len, const char *name_savestate, int state_slot,
      const settings_t *settings);

/* Writes ": <date>", the modification time of the state at @path, at
 * @s; nothing and 0 when there is no file. Not kept: for a list. */
size_t runloop_state_path_append_date(char *s, size_t len,
      const char *path, const settings_t *settings);

/* The same for a modification time already read, e.g. by
 * command_event_savestate_slot_mtimes(). */
size_t runloop_state_mtime_append_date(char *s, size_t len,
      int64_t mtime, const settings_t *settings);

/* Every slot's modification time, -1 (Auto) to @count - 1, at
 * [slot + 1], 0 for an empty slot; @found is how many have a file.
 * Lent, not copied: valid until the next call. The state folder is
 * walked again only after a state was written or deleted, the state
 * name changed or more slots are asked for. Main thread. */
const int64_t *runloop_state_slot_mtimes(const char *name_savestate,
      int count, size_t *found);

/* Whether the last folder walk of runloop_state_slot_mtimes() saw
 * @state_slot's thumbnail, in *@present; false when that walk is no
 * longer current for this state name or did not cover the slot, so
 * only the disk can say. No disk access. Main thread. */
bool runloop_state_slot_thumbnail_known(const char *name_savestate,
      int state_slot, bool *present);

/* A save state file was written or deleted: the dates
 * runloop_state_slot_append_date() keeps are read again. Any thread. */
void runloop_savestate_files_changed(void);

/* Contains the current retro_fastforwarding_override
 * parameters along with any pending updates triggered
 * by RETRO_ENVIRONMENT_SET_FASTFORWARDING_OVERRIDE */
typedef struct fastmotion_overrides
{
   struct retro_fastforwarding_override current;
   struct retro_fastforwarding_override next;
   bool pending;
} fastmotion_overrides_t;

typedef struct
{
   unsigned priority;
   float duration;
   char str[128];
   uint8_t len; /* Stored bytes, zero when inactive */
} runloop_core_status_msg_t;

/* Contains all callbacks associated with
 * core options.
 * > At present there is only a single
 *   callback, 'update_display' - but we
 *   may wish to add more in the future
 *   (e.g. for directly informing a core of
 *   core option value changes, or getting/
 *   setting extended/non-standard option
 *   value data types) */
typedef struct core_options_callbacks
{
   retro_core_options_update_display_callback_t update_display;
} core_options_callbacks_t;

/* Records for a session's consoles. Record 0 holds only what every
 * console has; console 0's other state is runloop_state's own. A zeroed
 * record is an unloaded console. */
#define RUNLOOP_CONSOLES 4

/* A console's memory type, as the save list has it and core_get_memory()
 * takes it. Console 0's is the core's own type, so code that knows only
 * plain types never takes another console's memory for it. */
#define RUNLOOP_CONSOLE_MEMORY(console, type) (((console) << 28) | (type))
#define RUNLOOP_MEMORY_CONSOLE(id) ((unsigned)(id) >> 28)
#define RUNLOOP_MEMORY_TYPE(id) ((unsigned)(id) & 0xFFFFFFF)

typedef struct runloop_console
{
   struct retro_core_t core;                     /* uint64_t alignment */
   uint64_t serialization_quirks;
   struct retro_system_av_info av_info;          /* double alignment */
   struct retro_frame_time_callback frame_time;  /* int64_t alignment */
   struct retro_callbacks callbacks;             /* ptr alignment */
   rarch_system_info_t system;                   /* ptr alignment */
   struct retro_audio_buffer_status_callback audio_buffer_status;
   struct retro_netpacket_callback netpacket;
   core_option_manager_t *core_options;
   core_options_callbacks_t core_options_callback;
   content_file_list_t *content;
   char *library_path;
   char *savefile;
   char *savefile_dir;
   dylib_t lib_handle;
   retro_keyboard_event_t key_event;
   unsigned port_base;
   unsigned port_count;
   bool has_netpacket;
   bool failed;
} runloop_console_t;

/* A console's .srm, its GET_SAVE_DIRECTORY answer and the root they
 * were made from */
typedef struct runloop_console_save
{
   char savefile[PATH_MAX_LENGTH];
   char savefile_dir[DIR_MAX_LENGTH];
   char save_root[DIR_MAX_LENGTH];
} runloop_console_save_t;

/* The legacy OSD shows 255 bytes; promotion to a widget accepts 1023. */
#define RUNLOOP_NOTICE_CAPACITY 8
struct runloop_notice
{
   char msg[1024];
   size_t len;
   unsigned duration;
   unsigned priority;
   enum message_queue_category category;
};

struct runloop_notices
{
   struct runloop_notice *entries;
   /* Active indices form a max-heap. The unused tail holds free indices. */
   uint8_t order[RUNLOOP_NOTICE_CAPACITY];
   unsigned count;
};

struct runloop
{
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
   rarch_timer_t shader_delay_timer;            /* int64_t alignment */
#endif
   /* The iteration's one cpu_features_get_time_usec() reading, taken as
    * runloop_iterate() starts, and its CPU_FEATURES_MARK_WITH(): every
    * later "now" of the iteration is RUNLOOP_NOW() of them */
   retro_time_t      iter_time;
   retro_perf_tick_t iter_mark;
   retro_time_t core_runtime_last;
   retro_time_t core_runtime_credit;
   retro_time_t core_runtime_usec;
   retro_time_t core_run_time;
   /* GPU device-loss recovery: when the driver may next be rebuilt,
    * and how many losses have come in quick succession. A loss long
    * after the previous one starts the count over. */
   retro_time_t gpu_lost_retry_at;
   retro_time_t gpu_lost_last;
   unsigned     gpu_lost_count;
   retro_time_t frame_limit_minimum_time;
   /* The same period and anchor in nanoseconds, for the gap limiter's
    * schedule: a period rounded to whole microseconds is 21 ppm off
    * at 59.94 Hz, which the schedule would carry into every frame. */
   int64_t      frame_limit_minimum_time_ns;
   int64_t      frame_limit_anchor_ns;
   /* When the core running behind the menu at Menu Frame Rate
    * 'Display Rate' is next due a frame, on the content's own clock;
    * 0 = not running it on that clock. */
   int64_t      menu_core_due_ns;
   /* How early the gap limiter's sleep is asked to return, so the
    * remainder can be spun to the deadline: the sleep's observed
    * overshoot, tracked by runloop_pace_margin_update(). */
   retro_time_t frame_limit_margin;
   /* When the previous iteration reached the pacing block, and the
    * smoothed interval between iterations. The pace bits say who
    * claims to be holding the loop; this says how fast it is actually
    * going, which is the other half of the same question - a source
    * that claims the loop while the loop runs at three times the
    * content rate is not holding anything. */
   retro_time_t pace_iter_last;
   retro_time_t pace_period_usec;
   /* The frame the low-latency backend last released, for its input
    * and simulation markers; 0 while it is not releasing. Identities
    * come from driver_pacing_next_id and only ever grow. */
   uint64_t     driver_pacing_frame_id;
   uint64_t     driver_pacing_next_id;
   unsigned     pace;                           /* enum runloop_pace_source bits */
   /* Optional products with a per-frame hook in runloop_iterate().
    * Each bit is raised when its product comes up and dropped when it
    * goes down, so a build that has the product compiled in but not
    * in use pays one bit test on this hot word - not a call into the
    * product's own translation unit to find out it is idle. */
   unsigned     frame_work;                     /* RUNLOOP_WORK_* bits */
   /* Frames the core has run, for the autosave; wraps */
   unsigned     core_frames;
   retro_usec_t frame_time_last;                /* int64_t alignment */

   /* Per-frame scalar state. Kept adjacent to the timing block above so the
    * whole set the frame loop evaluates every iteration lands in the first
    * cache lines of the struct, rather than ~348 lines further in behind the
    * content/system/subsystem blocks. Declaration order only; every access is
    * by member name. */
   fastmotion_overrides_t fastmotion_override;  /* float alignment */

   enum rarch_core_type current_core_type;
   enum rarch_core_type explicit_current_core_type;
   enum poll_type_override_t core_poll_type_override;
#if defined(HAVE_RUNAHEAD)
   enum rarch_core_type last_core_type;
#endif

   uint32_t flags;
   int16_t entry_state_slot;
   uint8_t pending_disk_control_insert;
   int8_t run_frames_and_pause;

   struct retro_core_t        current_core;     /* uint64_t alignment */
#if defined(HAVE_RUNAHEAD)
   uint64_t runahead_last_frame_count;          /* uint64_t alignment */
#if defined(HAVE_DYNAMIC) || defined(HAVE_DYLIB)
   struct retro_core_t secondary_core;          /* uint64_t alignment */
   runloop_console_t consoles[RUNLOOP_CONSOLES]; /* uint64_t alignment */
   /* What console 0's frame-time callback got this iteration, which the
    * other consoles get too */
   retro_usec_t consoles_frame_time;             /* int64_t alignment */
#endif
   const struct retro_game_info *secondary_game_info;
   bool secondary_load_with_info;
#if defined(HAVE_DYNAMIC) || defined(HAVE_DYLIB)
   char    *secondary_library_path;
#endif
   /* Embedded directly: was previously a my_list wrapper holding a
    * single retro_ctx_serialize_info_t* in data[0].  The list machinery
    * was overkill for one pointer — two extra mallocs at init (the
    * my_list struct + its 16-slot data array), one extra indirection
    * per access, and a constructor/destructor function-pointer pair
    * for what amounts to alloc/free of a data buffer. */
   retro_ctx_serialize_info_t runahead_savestate_info;
   preempt_t *preempt_data;
#endif

#ifdef HAVE_REWIND
   struct state_manager_rewind_state rewind_st;
#endif
   struct retro_perf_counter *perf_counters_libretro[MAX_COUNTERS];
   bool    *load_no_content_hook;
   struct subsystem_paths *subsystem_fullpaths;
   struct retro_subsystem_info subsystem_data[SUBSYSTEM_MAX_SUBSYSTEMS];
   struct retro_callbacks retro_ctx;                     /* ptr alignment */
   struct runloop_notices notices;
   /* Messages pushed off the main thread wait here until the main
    * thread's iterate drains them: the push itself renders widgets and
    * reads settings, which are the main thread's. A lock-free stack -
    * a worker's push never touches the message queue lock, and the
    * per-iterate emptiness probe is an acquire load. */
   mpsc_stack_t msg_queue_deferred;                      /* ptr alignment */
   retro_input_poll_t input_poll_callback_original;      /* ptr alignment */
   retro_input_state_t input_state_callback_original;    /* ptr alignment */
#ifdef HAVE_RUNAHEAD
   function_t retro_reset_callback_original;             /* ptr alignment */
   function_t original_retro_deinit;                     /* ptr alignment */
   function_t original_retro_unload;                     /* ptr alignment */
   runahead_load_state_function
      retro_unserialize_callback_original;               /* ptr alignment */
#if defined(HAVE_DYNAMIC) || defined(HAVE_DYLIB)
   struct retro_callbacks secondary_callbacks;           /* ptr alignment */
#endif
#endif

   content_state_t            content_st;                /* ptr alignment */
   struct retro_subsystem_rom_info
      subsystem_data_roms[SUBSYSTEM_MAX_SUBSYSTEMS]
      [SUBSYSTEM_MAX_SUBSYSTEM_ROMS];             /* ptr alignment */
   core_option_manager_t *core_options;
   core_options_callbacks_t core_options_callback;/* ptr alignment */

   retro_keyboard_event_t key_event;             /* ptr alignment */
   retro_keyboard_event_t frontend_key_event;    /* ptr alignment */
   /* Run-ahead's second instance's keyboard callback: an event bound
    * for the core goes to both instances */
   retro_keyboard_event_t secondary_key_event;   /* ptr alignment */

   rarch_system_info_t system;                   /* ptr alignment */
   struct retro_frame_time_callback frame_time;  /* ptr alignment */
   struct retro_audio_buffer_status_callback audio_buffer_status; /* ptr alignment */
#ifdef HAVE_DYNAMIC
   dylib_t lib_handle;                                   /* ptr alignment */
#endif
#if defined(HAVE_RUNAHEAD)
#if defined(HAVE_DYNAMIC) || defined(HAVE_DYLIB)
   dylib_t secondary_lib_handle;                         /* ptr alignment */
#endif
#endif
   /* The thread runloop_msg_queue_init() ran on: everything else is a
    * worker to the message push. */
   uintptr_t msg_queue_main_id;

#if defined(HAVE_RUNAHEAD)
#if defined(HAVE_DYNAMIC) || defined(HAVE_DYLIB)
   int port_map[MAX_USERS];
#endif
#endif

   runloop_core_status_msg_t core_status_msg;

   unsigned msg_queue_delay;
   unsigned pending_windowed_scale;
   unsigned max_frames;
   unsigned audio_latency;
   unsigned perf_ptr_libretro;
   unsigned subsystem_current_count;
   unsigned video_swap_interval_auto;
   retro_bits_t has_set_libretro_device;        /* uint32_t alignment */

   char runtime_content_path_basename[PATH_MAX_LENGTH];
#ifdef HAVE_SCREENSHOTS
   char max_frames_screenshot_path[PATH_MAX_LENGTH];
#endif
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
   char runtime_shader_preset_path[PATH_MAX_LENGTH];
#endif
   char runtime_content_path[PATH_MAX_LENGTH];
   char runtime_core_path[PATH_MAX_LENGTH];
   char savefile_dir[DIR_MAX_LENGTH];
   char savestate_dir[DIR_MAX_LENGTH];
   char current_library_name[NAME_MAX_LENGTH];
   char current_valid_extensions[256];
   char subsystem_path[256];
   char current_library_version[64];
   uint8_t perf_slot_libretro[MAX_COUNTERS];

   struct
   {
      /* TODO/FIXME: Same type for all */
      char *remapfile;
      char label    [PATH_MAX_LENGTH];
      char savefile [PATH_MAX_LENGTH];
      char savestate[PATH_MAX_LENGTH];
      char replay   [PATH_MAX_LENGTH];
      char cheatfile[PATH_MAX_LENGTH];
      char ups      [PATH_MAX_LENGTH];
      char bps      [PATH_MAX_LENGTH];
      char ips      [PATH_MAX_LENGTH];
      char xdelta   [PATH_MAX_LENGTH];
   } name;

   /* Main-thread state for deferred automatic state loading. */
   bool auto_state_load_pending;
   bool auto_state_load_attempted;
   bool auto_state_load_ready;
   bool auto_state_load_core_ran;
   /* Frames the deferred auto-load waited for items' fills */
   uint8_t auto_state_load_waits;
   /* The auto state was asked for by name (Load State > Auto), so it
    * loads whatever Auto Load State says. */
   bool auto_state_load_asked;
#ifdef HAVE_RUNAHEAD
   bool runahead_state_owned;
#if defined(HAVE_DYNAMIC) || defined(HAVE_DYLIB)
   /* consoles_frame_time is this iteration's */
   bool consoles_frame_timed;
   uint8_t consoles_wrapped;
#endif
#endif
   /* The auto-load ran or was skipped: automatic state saves may
    * write the .auto */
   bool auto_state_save_ready;
   /* The .auto is this session's: loaded, or moved to the backups */
   bool auto_state_owned;
   /* The .auto from before is in the backups: moved there by a save to
    * the Auto slot, or copied before the session's first automatic save
    * over it */
   bool auto_state_kept;
   /* At the auto-load: Auto Load State or asked, and the savestate
    * bypass.  The close goes by these: an override may be gone. */
   bool auto_state_wanted;
   bool auto_state_bypass;
   /* The interval auto save has started counting for this content */
   bool auto_state_interval_started;

   bool perfcnt_enable;
   bool paused_hotkey;
   /* The save list has entries of a session's consoles 1+: without them
    * every memory type is the core's own, however large */
   bool savefile_consoles;
   /* runloop_sync_vsync_outruns(), as the rates were last set */
   bool vsync_outruns;

   /* content_closing: true while the core is being torn down, from
    * the first step of closing until the last.
    *
    * content_switching: true while content is being replaced in
    * stages from the frame loop (tasks/task_content.c): the old core
    * is closed with the drivers left up, the new one is brought up
    * behind them, and one driver reinit follows.  Core deinit keeps
    * the drivers and a reinit the core asks for defers to that stage
    * while this is set, and the frame loop presents instead of
    * running a core.
    *
    * Plain bools rather than RUNLOOP_FLAG bits: bits 0-30 of that
    * word are taken and bit 31 was deliberately vacated to avoid a
    * cross-thread race.  Both are main-thread only. */
   bool content_closing;
   bool content_switching;
   /* Main thread: the core is running a frame (core_run(), run-ahead).
    * A platform callback reached from there must not read core memory;
    * it asks with runloop_request_save_files(). */
   bool in_core_frame;
   /* enum save_load_hold_flags. While set, the core does not run and
    * nothing loads or writes its saves. Main-thread only. */
   uint8_t save_load_hold;
   /* A frame passed with the core held (save_load_hold), and it has not
    * run since: a recording asked for opens after its next run, which
    * sets the layout and size it opens with. Main-thread only. */
   bool core_run_held;
   /* Bumped at each event_init_content(): the load a task's result is
    * for. Main-thread only. */
   unsigned save_load_gen;
   /* The content's lent bytes and its CRC, for discovery until it
    * starts (runloop_save_find_start()). Main thread only. */
   struct content_lend *save_find_lend;
   uint32_t save_find_crc;
   bool save_find_has_crc;
   /* Discovery waits for the cloud sync's hold (core_run()). Main
    * thread only. */
   bool save_find_due;
   /* The remembered state slot, read while the saves were held and
    * checked against the state folder once they load; -1 for none.
    * Main thread only. */
   int16_t runtime_log_slot;
   /* The state and replay slots the content load set while its saves
    * are held; one changed while held was picked, and is kept when
    * they load. Main thread only. */
   int held_state_slot;
   int held_replay_slot;
   /* The hold may add states or replays (a startup sync's downloads):
    * the slots follow the folders again once the saves load. Main
    * thread only. */
   bool save_load_rescan;
   /* quit_pending: a quit from the frame loop is waiting for a state
    * task to finish writing (retroarch_main_quit_staged()).  The loop
    * presents the last frame and runs nothing else until it is through.
    * Main-thread only. */
   bool quit_pending;
   /* The core running behind the menu did not advance this iteration:
    * not due a frame (see menu_core_due_ns) or core_run() ran nothing,
    * so nothing that counts the core's frames - achievements - steps
    * either. Main thread only. */
   bool menu_core_skipped;
   /* The core uses a tracking headset: a tracked map was accepted or it
    * asked for a pose. It is sampled before each run until it unloads. */
#ifdef HAVE_OPENXR
   bool core_vr_content;
#endif
};

/* Frame pacing sources.
 *
 * The loop is held to a rate by whichever of these block on a given
 * frame. They are not exclusive and they are not prioritised: VSync
 * blocks in the video driver's present, audio backpressure blocks in
 * audio_driver_write(), Scanline Sync waits in
 * video_driver_scanline_after_frame(), and the frame-limit timer sleeps
 * at the end of runloop_iterate(). Any combination can be live on the
 * same frame, which is why VSync together with audio_sync stutters -
 * two hardware clocks holding the same loop - and why the comment at
 * the RUNLOOP_STATE_MENU throttle special-cases audio backpressure
 * against the timer.
 *
 * runloop_state_t::pace records the composition for the current
 * frame, computed once in runloop_pace_compute() from the same
 * conditions each mechanism already tests. It does not yet choose
 * between them: this is the composition made explicit, so that a
 * priority can be decided in one place later rather than by adding a
 * fourth special case in a third file. A bitmask rather than an enum
 * for exactly that reason - a single value would assert a choice the
 * loop does not currently make. */
enum runloop_pace_source
{
   RUNLOOP_PACE_NONE     = 0,
   RUNLOOP_PACE_VSYNC    = (1 << 0), /* display: present blocks          */
   RUNLOOP_PACE_AUDIO    = (1 << 1), /* audio crystal: write blocks      */
   RUNLOOP_PACE_SCANLINE = (1 << 2), /* display: vblank-locked wait      */
   RUNLOOP_PACE_TIMER    = (1 << 3), /* CPU counter: frame-limit sleep   */
   RUNLOOP_PACE_NOWINDOW = (1 << 4), /* nothing to present to: wait      */
   /* (1 << 5) was RUNLOOP_PACE_EXTERNAL, a host clock driving
    * runloop_iterate() from a Win32 modal loop; that pump was removed
    * in 7fbc868499 and nothing else ever set it. Left vacant. */
   /* Threaded video's display pacing: the frame handover holds this
    * thread until the core's next run is due, from the presenter's
    * next vblank and the measured core and render times. It is the
    * loop's pace whenever it is on, and it needs the gap limiter to
    * stay out: a timer anchored on the last frame fires first, the
    * core then runs on the timer's schedule, the handover measures a
    * full period of "core time", reserves all of it, and holds for
    * nothing - which is what happened, and read as "Pacing: Timer" with
    * display pacing on. With RUNLOOP_PACE_DRIVER beside it the release
    * is the driver's sleep, at the content's period, and the hold only
    * places the frame on the display's vblank where it has one. */
   RUNLOOP_PACE_DISPLAY  = (1 << 6),
   /* The video driver's low-latency backend (NVIDIA Reflex through
    * VK_NV_low_latency2) owns the release of the next frame: the loop
    * holds on the driver's own signal, before input is sampled, and
    * the frame delay and the gap limiter's sleep stand aside for it.
    * The timer's period, when the timer would otherwise hold, is
    * handed to the backend as the minimum present interval instead of
    * being slept here, so there is still one clock; with nothing else
    * holding the loop, the content's period is, so the release keeps
    * the content's rate (runloop_pace_driver_interval). */
   RUNLOOP_PACE_DRIVER   = (1 << 7)
};

/* The pacing decisions the runloop makes every iteration, here
 * rather than in runloop.c so samples/runloop/pacing can run the
 * shipping versions instead of a copy that drifts from them. Each is
 * pure: no state, no clock, nothing to mock. */

/* One frame of the content's own time, in microseconds. Bounded either
 * way: a core is free to report a nonsense rate, and neither a busy
 * loop nor a ten-second stall is a reasonable reading of one frame.
 * A rate of zero means "unknown", which is taken as 60 Hz. */
static INLINE retro_time_t runloop_content_frame_time_us(float core_hz)
{
   retro_time_t period = (core_hz > 0.0f)
         ? (retro_time_t)(1000000.0f / core_hz) : 16667;
   if (period < 1000)
      return 1000;
   if (period > 100000)
      return 100000;
   return period;
}

/* Whether the video driver presents with vsync blocking. Scanline
 * Sync does its own waiting on the beam and runs the swap unsynced, so
 * it and vsync never block together; a content rate vsync cannot hold
 * (force_nonblock) and fast-forward (nonblocking) run unsynced too.
 * Every place that hands the driver its blocking state asks this. */
static INLINE bool runloop_vsync_blocks(bool vsync, bool scanline_sync,
      bool force_nonblock, bool nonblocking)
{
   return vsync && !scanline_sync && !force_nonblock && !nonblocking;
}

/* One step of fast-forward's frameskip: whether the frame begun
 * delta_us after the last one is presented, against a target period of
 * presents. The first frame of a fast-forward only starts the clock, and
 * a host that cannot keep up resets the backlog rather than carry it. */
static INLINE bool runloop_ff_frameskip_step(int32_t *accumulator,
      int8_t *active, uint16_t delta_us, uint16_t target_us)
{
   int32_t prev = *accumulator;
   if (!*active)
      *active = -1;
   else if (*active < 0)
      *active = 1;
   if (*active > 0)
      *accumulator += delta_us;
   if (*accumulator < target_us)
      return false;
   *accumulator -= target_us;
   /* Prevent external frame limiters from
    * pushing fast forward ratio down to 1x */
   if (prev - *accumulator >= delta_us)
      *accumulator -= delta_us;
   if (*accumulator < 0)
      *accumulator = 0;
   if (*accumulator > target_us)
      *accumulator = 0;
   return true;
}

/* Whether the core is asked not to render the frame: fast-forward drops
 * it, and no real frame is owed from a turn that went to a dupe. */
static INLINE bool runloop_ff_skips_render(bool skip, bool owed)
{
   return skip && !owed;
}

/* Whether the frame limiter should hold the loop to the display rate
 * because nothing else is: an empty pace record means no vsync, no
 * audio, no scanline lock, and no fast-forward limit to fall back on.
 * With audio rate control, whose resampler follows the loop so the
 * loop can follow the display; or with Scanline Sync enabled, whose
 * record bit clears while it recalibrates and which is aiming at the
 * display rate anyway, so the timer bridges the recalibration rather
 * than fighting it. Otherwise the content rate is what Sync to Exact
 * Content Framerate is for, and the loop runs unlimited as
 * configured. Never under fast-forward, where running unthrottled is
 * the point. The low-latency backend is not a clock: when it owns the
 * release the timer's period goes to it as the minimum present
 * interval, so it engages exactly as it would without it. */
static INLINE bool runloop_pace_gap_engages(unsigned pace,
      bool nonblocking, bool fastmotion, bool scanline_sync,
      bool rate_control)
{
   return ((pace & ~RUNLOOP_PACE_DRIVER) == RUNLOOP_PACE_NONE)
      && !nonblocking && !fastmotion && (scanline_sync || rate_control);
}

/* One frame of the content's own time, in nanoseconds, with the same
 * bounds as runloop_content_frame_time_us(). */
static INLINE int64_t runloop_content_frame_time_ns(float core_hz)
{
   int64_t period = (core_hz > 0.0f)
         ? (int64_t)(1000000000.0 / (double)core_hz) : 16666667;
   if (period < 1000000)
      return 1000000;
   if (period > 100000000)
      return 100000000;
   return period;
}

/* One period on for a schedule kept in microseconds: the whole
 * microseconds of @period_ns, and one more whenever the parts under a
 * microsecond, carried in @carry_ns, add up to one. The steps then sum
 * to the period exactly over any span - 16666 us a frame for a 60 fps
 * core is 40 parts in a million fast, which nothing but the audio's
 * queue takes up. */
static INLINE retro_time_t runloop_content_step_us(int64_t period_ns,
      unsigned *carry_ns)
{
   retro_time_t step = (retro_time_t)(period_ns / 1000);
   *carry_ns        += (unsigned)(period_ns % 1000);
   if (*carry_ns >= 1000)
   {
      *carry_ns -= 1000;
      step++;
   }
   return step;
}

/* The gap limiter's schedule, in nanoseconds so that a period that is
 * not a whole number of microseconds - 16683.35 us at 59.94 Hz - is
 * kept exactly over any span. @anchor_ns is where the last frame was
 * due; the next is due a period after it. Returns the microseconds
 * until then, rounded up, or 0 when it has passed, and moves
 * @anchor_ns to the slot the frame is taken as filling: the due time
 * when on time or late by less than a period, so the lateness is caught
 * up on the next frame rather than kept; now when late by a period or
 * more, a stall, from which the schedule restarts rather than chases.
 * The caller spins to @anchor_ns / 1000 after the sleep. */
static INLINE retro_time_t runloop_pace_schedule(int64_t *anchor_ns,
      int64_t period_ns, retro_time_t now_us)
{
   int64_t now = (int64_t)now_us * 1000;
   int64_t due = *anchor_ns + period_ns;
   if (now < due)
   {
      *anchor_ns = due;
      return (retro_time_t)((due - now + 999) / 1000);
   }
   if (now - due < period_ns)
   {
      *anchor_ns = due;
      return 0;
   }
   *anchor_ns = now;
   return 0;
}

/* The longest sleep overshoot the margin follows whatever the period:
 * the coarsest timer a supported OS sleeps on, with headroom. */
#define RUNLOOP_PACE_MARGIN_FLOOR_US 2000

/* The gap limiter's sleep margin: how early the sleep is asked to
 * return, so the remainder can be spun to the deadline. It tracks the
 * sleep's observed overshoot - up at once, since one late sleep is a
 * frame late; down by a sixteenth a frame, so a single quiet sleep does
 * not unwind it. It is held to a quarter of the period, so the spin
 * stays a fraction of the frame, except that it may follow the timer
 * up to RUNLOOP_PACE_MARGIN_FLOOR_US, and at most a whole period: a
 * period shorter than the OS can sleep - fast-forward at high ratios -
 * is spun rather than slept past. */
static INLINE retro_time_t runloop_pace_margin_update(retro_time_t margin,
      retro_time_t overshoot, retro_time_t period)
{
   retro_time_t cap = period / 4;
   if (cap < RUNLOOP_PACE_MARGIN_FLOOR_US)
      cap = (period < RUNLOOP_PACE_MARGIN_FLOOR_US)
         ? period : RUNLOOP_PACE_MARGIN_FLOOR_US;
   if (overshoot < 0)
      overshoot = 0;
   if (overshoot > margin)
      margin = overshoot;
   else
      margin -= (margin - overshoot) / 16;
   if (margin > cap)
      margin = cap;
   return margin;
}

/* Whether an interval between iterations is worth averaging into the
 * measured loop rate. Anything past a quarter second is a stall - a
 * state load, a shader rebuild - not pacing, and one of them drags an
 * eight-sample average far enough to misreport for several frames.
 * Nothing that genuinely holds the loop runs slower than 4 Hz. */
static INLINE bool runloop_pace_sample_usable(retro_time_t delta_us)
{
   return delta_us > 0 && delta_us < 250000;
}

/* A core running faster than real time must count only real time.
 * Up to four frames of wall time bank in @credit, so frames that come
 * unevenly but keep up - two at a time under audio sync - count in full. */
static INLINE retro_time_t runloop_core_runtime_step(retro_time_t frame,
      retro_time_t since, retro_time_t *credit)
{
   retro_time_t cap = 4 * frame;
   retro_time_t tick;
   if (since < 0)
      since = 0;
   *credit += since;
   if (*credit > cap)
      *credit = cap;
   tick     = (frame < *credit) ? frame : *credit;
   *credit -= tick;
   return tick;
}

/* The swap interval 'Auto' derives for a display/content pair: the
 * number of display frames one content frame is held for. Meaningful
 * only as the whole multiple the display rate actually is of the
 * content rate, within @max_timing_skew, and only up to @ceiling, which
 * the display drivers present a frame that many times to honour.
 *
 * 1 for everything else, so vsync paces at the display rate and rate
 * control absorbs the difference. A multiple that is short of the true
 * one is worse than none: it holds each content frame for fewer display
 * frames than the rate calls for and paces the loop fast, so a ratio
 * past @ceiling falls back rather than clamping into range. */
static INLINE unsigned runloop_video_swap_interval_for(float timing_fps,
      float input_fps, float max_timing_skew, unsigned ceiling)
{
   float    swap_ratio;
   float    timing_skew;
   unsigned swap_integer;

   if (     (input_fps  <= 0.0f)
         || (timing_fps <= 0.0f)
         || (input_fps   > timing_fps))
      return 1;

   swap_ratio   = timing_fps / input_fps;
   swap_integer = (unsigned)(swap_ratio + 0.5f);

   if ((swap_integer < 1) || (swap_integer > ceiling))
      return 1;

   timing_skew  = 1.0f - input_fps / (timing_fps / (float)swap_integer);
   if (timing_skew < 0.0f)
      timing_skew = -timing_skew;

   return (timing_skew <= max_timing_skew) ? swap_integer : 1;
}

/* How a display/content pair is synced, decided whenever the rates are
 * set. VSYNC_HOLDS: vsync can pace the content without the loop being
 * forced nonblocking. EXACT_RATE: the content runs at its own rate, so
 * audio takes the core's sample rate unskewed. WITHIN_SKEW: the content
 * rate is within @max_timing_skew of the rate the display presents it
 * at.
 *
 * @multiple is how many display frames one content frame occupies -
 * black frame insertion, swap interval and shader subframes multiplied
 * - and applies only when the display is near a whole multiple of the
 * content rate, as the audio skew does.
 *
 * With Sync to Exact Content Framerate (@vrr) the content keeps its own
 * rate while the display can present it. Past that but within the skew
 * tolerance - a 60.0988 Hz core at swap interval 2 on a 120 Hz panel -
 * vsync paces it and audio is skewed as it is without VRR: dropping
 * vsync over a fraction of a percent tears, and where a driver emulates
 * the interval by presenting a frame again, presents unpaced. Only a
 * content rate beyond the tolerance keeps its own rate with vsync off. */
enum runloop_sync_plan
{
   RUNLOOP_SYNC_VSYNC_HOLDS = (1 << 0),
   RUNLOOP_SYNC_EXACT_RATE  = (1 << 1),
   RUNLOOP_SYNC_WITHIN_SKEW = (1 << 2)
};

static INLINE unsigned runloop_sync_plan_for(float display_hz,
      float input_fps, float multiple, float max_timing_skew, bool vrr)
{
   float    target = display_hz;
   float    timing_skew;
   unsigned plan   = 0;

   if ((input_fps <= 0.0f) || (display_hz <= 0.0f) || (multiple <= 0.0f))
      return RUNLOOP_SYNC_VSYNC_HOLDS | (vrr ? RUNLOOP_SYNC_EXACT_RATE : 0);

   if ((unsigned)(display_hz / input_fps + 0.5f) > 1)
      target /= multiple;

   timing_skew = 1.0f - input_fps / target;
   if (timing_skew < 0.0f)
      timing_skew = -timing_skew;
   if (timing_skew <= max_timing_skew)
      plan |= RUNLOOP_SYNC_WITHIN_SKEW;

   if (input_fps <= target)
      plan |= RUNLOOP_SYNC_VSYNC_HOLDS
            | (vrr ? RUNLOOP_SYNC_EXACT_RATE : 0);
   else if (plan & RUNLOOP_SYNC_WITHIN_SKEW)
      plan |= RUNLOOP_SYNC_VSYNC_HOLDS;
   else if (vrr)
      plan |= RUNLOOP_SYNC_EXACT_RATE;

   return plan;
}

/* Whether audio takes the core's own sample rate, unskewed: the content
 * runs at its own rate rather than the display's.
 *
 * Under the threaded video wrapper with Display Pacing (@hold) the core
 * is released on the clock at the content's own period, whatever the
 * display's rate, so it keeps that rate wherever the display does not
 * hold it back: under what the display presents, or with @vsync off,
 * where a frame too many replaces the one before it and nothing waits. A
 * rate skewed to the display there is a rate the core never runs at,
 * and the difference - a part in a thousand for 119.88 fps content on
 * a 120 Hz panel - comes out of the audio as gaps. */
static INLINE bool runloop_sync_audio_exact(float display_hz,
      float input_fps, float multiple, float max_timing_skew, bool vrr,
      bool hold, bool vsync)
{
   if (runloop_sync_plan_for(display_hz, input_fps, multiple,
            max_timing_skew, vrr) & RUNLOOP_SYNC_EXACT_RATE)
      return true;
   if (!hold)
      return false;
   return   !vsync
         || (runloop_sync_plan_for(display_hz, input_fps, multiple,
                  max_timing_skew, true) & RUNLOOP_SYNC_EXACT_RATE) != 0;
}

/* Whether vsync is kept but cannot hold the content to its rate: the
 * display presents faster than the content runs, by more than the skew
 * audio follows - 59.73 fps on a 144 Hz panel. Each present returns
 * within a refresh, so a blocking audio write is all that holds the
 * core, and it lets go a device period at a time. */
static INLINE bool runloop_sync_vsync_outruns(float display_hz,
      float input_fps, float multiple, float max_timing_skew, bool vrr)
{
   if ((input_fps <= 0.0f) || (display_hz <= 0.0f) || (multiple <= 0.0f))
      return false;
   return runloop_sync_plan_for(display_hz, input_fps, multiple,
         max_timing_skew, vrr) == RUNLOOP_SYNC_VSYNC_HOLDS;
}

/* Everything the pace decision reads, gathered once per iteration into
 * one word. Each bit is one fact about this iteration, named for what
 * it means rather than where it lives: fast-forward is NONBLOCKING
 * (the input flag the drivers follow) and FASTMOTION (the runloop's
 * own flag) because the two differ for a few frames while fast-forward
 * engages, and the sources test different ones. */
enum runloop_pace_fact
{
   PACE_FACT_VSYNC           = (1 << 0),  /* the vsync setting */
   PACE_FACT_NONBLOCKING     = (1 << 1),  /* INP_FLAG_NONBLOCKING */
   PACE_FACT_FORCE_NONBLOCK  = (1 << 2),  /* RUNLOOP_FLAG_FORCE_NONBLOCK */
   PACE_FACT_FASTMOTION      = (1 << 3),  /* RUNLOOP_FLAG_FASTMOTION */
   PACE_FACT_PAUSED          = (1 << 4),  /* RUNLOOP_FLAG_PAUSED */
   PACE_FACT_FOCUSED         = (1 << 5),  /* RUNLOOP_FLAG_FOCUSED */
   PACE_FACT_MENU_ALIVE      = (1 << 6),
   PACE_FACT_MENU_CONTENT_RATE = (1 << 7),/* the menu is up over a paused
                                             core with content loaded, at
                                             Menu Frame Rate 'Content Rate' */
   PACE_FACT_VRR             = (1 << 8),  /* Sync to Exact Content Framerate */
   PACE_FACT_WRAPPER         = (1 << 9),  /* threaded video wrapper installed */
   PACE_FACT_DISPLAY_PACING  = (1 << 10), /* Threaded Video Display Pacing */
   PACE_FACT_AUDIO_HOLDING   = (1 << 11), /* audio active, blocking, and
                                             wrote this iteration */
   PACE_FACT_SCANLINE_SYNC   = (1 << 12), /* the setting */
   PACE_FACT_SCANLINE_LOCKED = (1 << 13), /* a target scanline exists */
   PACE_FACT_RATE_CONTROL    = (1 << 14), /* audio rate control */
   PACE_FACT_PRESENTABLE     = (1 << 15), /* the context has a surface */
   PACE_FACT_MENU_DISPLAY_RATE = (1 << 16),/* the menu is up at Menu Frame
                                             Rate 'Display Rate' */
   PACE_FACT_FRAME_LIMIT     = (1 << 17), /* frame_limit_minimum_time != 0 */
   PACE_FACT_DRIVER_PACING   = (1 << 18), /* the driver's low-latency backend
                                             is up and took the mode */
   PACE_FACT_CORE_RAN        = (1 << 19), /* this iteration ran the core */
   PACE_FACT_DRIVER_PACING_MISSING = (1 << 20),/* Driver Pacing is on, but
                                             the driver has no backend
                                             that took it */
   PACE_FACT_DUPE_SKIP       = (1 << 21), /* Skip Duplicate Frames is
                                             leaving the core's repeats
                                             unpresented */
   PACE_FACT_VSYNC_OUTRUNS   = (1 << 22)  /* runloop_sync_vsync_outruns(),
                                             with audio that blocks */
};

typedef unsigned runloop_pace_facts_t;

/* The pace decision as one pure function of those facts: which sources
 * hold the loop this iteration, as RUNLOOP_PACE_* bits. It reproduces,
 * bit for bit, what runloop_iterate() decides across its paths, so
 * that the decision can be
 * tested as a table (samples/runloop/pacing) and, once the paths defer
 * to it, made in one place. Until then runloop_iterate() computes
 * both and asserts they agree in debug builds. */
/* The sources: everything but the no-window wait and the gap limiter,
 * which the caller applies after, because each has an effect beyond
 * the bits - the wait ends the iteration, the gap limiter sets the
 * period the timer sleeps to. */
/* Whether the low-latency backend releases this iteration's successor:
 * only a content frame the core produced, at normal speed, with the
 * window focused and the menu down. Pause, the menu and fast-forward
 * keep their existing pacing: a cached frame presented for them is
 * not a frame the core made, and a sleep for it would be one too
 * many. Under the threaded wrapper with display pacing on, the
 * driver's sleep is the hold's release: the content's period, which
 * the hold kept, goes to the driver as its minimum interval - one
 * owner, one cadence - and the hold, standing aside otherwise, still
 * places the frame on the display's vblank where it knows one. Scanline Sync paces the present to a
 * scanline, a release of its own. Vsync and audio may still hold
 * inside their own subsystems; the backend schedules the start of
 * the frame, not its presentation. */
static INLINE bool runloop_pace_driver_owns(runloop_pace_facts_t f,
      unsigned pace)
{
   return    (f & PACE_FACT_DRIVER_PACING)
          && (f & PACE_FACT_CORE_RAN)
          && !(f & PACE_FACT_DUPE_SKIP)
          && (f & PACE_FACT_FOCUSED)
          && !(f & PACE_FACT_NONBLOCKING)
          && !(f & PACE_FACT_FASTMOTION)
          && !(f & PACE_FACT_PAUSED)
          && !(f & PACE_FACT_MENU_ALIVE)
          && !(pace & RUNLOOP_PACE_SCANLINE);
}

/* The minimum interval handed to the low-latency backend with a release
 * it owns: the timer's period where the timer would hold; the
 * content's under display pacing, whose hold kept it, and where
 * nothing else holds the loop, which would otherwise run unthrottled;
 * none where vsync, audio or a scanline already hold it. */
static INLINE unsigned runloop_pace_driver_interval(unsigned pace,
      retro_time_t timer_period, retro_time_t content_period)
{
   if (pace & RUNLOOP_PACE_TIMER)
      return (unsigned)timer_period;
   if (     !(pace & RUNLOOP_PACE_DISPLAY)
         &&  (pace & (RUNLOOP_PACE_VSYNC | RUNLOOP_PACE_AUDIO
                    | RUNLOOP_PACE_SCANLINE)))
      return 0;
   return (unsigned)content_period;
}

/* Driver Pacing on a driver with no backend for it (gl, glcore, a GPU
 * without the extension): where the backend would have owned the
 * release with nothing else holding the loop, the timer holds it to
 * the content's period, the interval the backend would have kept. */
static INLINE bool runloop_pace_driver_fallback(runloop_pace_facts_t f,
      unsigned pace)
{
   return    (f & PACE_FACT_DRIVER_PACING_MISSING)
          && pace == RUNLOOP_PACE_NONE
          && runloop_pace_driver_owns(f | PACE_FACT_DRIVER_PACING, pace);
}

/* A repeat left unpresented by Skip Duplicate Frames reaches no present,
 * so neither VSync nor the threaded hold can keep the loop on it, and the
 * presents between repeats come at the content's rate, which a swapchain
 * queues without blocking. Where audio, a scanline or the timer do not
 * already hold the loop, the timer holds it to the content's period for
 * as long as repeats are being skipped. The driver's release waits on a
 * present, so it stands aside for that time (runloop_pace_driver_owns). */
static INLINE bool runloop_pace_dupe_skip_engages(runloop_pace_facts_t f,
      unsigned pace)
{
   return    (f & PACE_FACT_DUPE_SKIP)
          && !(f & PACE_FACT_NONBLOCKING)
          && !(f & PACE_FACT_FASTMOTION)
          && !(pace & (RUNLOOP_PACE_AUDIO | RUNLOOP_PACE_SCANLINE
                     | RUNLOOP_PACE_TIMER | RUNLOOP_PACE_NOWINDOW));
}

/* VSync on a display that outruns the content holds nothing, and the
 * audio write that does lets the core go a device period at a time - a
 * frame's worth at a 64 ms latency - so frames reach the display
 * unevenly. The timer holds the content's period there and rate
 * control keeps the fill off the write; without rate control the timer
 * and the device would be two clocks, and audio is left to hold. */
static INLINE bool runloop_pace_outrun_engages(runloop_pace_facts_t f,
      unsigned pace)
{
   return    (f & PACE_FACT_VSYNC_OUTRUNS)
          && (f & PACE_FACT_RATE_CONTROL)
          && (f & PACE_FACT_CORE_RAN)
          && !(f & PACE_FACT_FASTMOTION)
          && !(f & PACE_FACT_PAUSED)
          && !(f & PACE_FACT_MENU_ALIVE)
          && !(f & PACE_FACT_SCANLINE_SYNC)
          && !(f & PACE_FACT_DRIVER_PACING)
          && (pace & ~RUNLOOP_PACE_AUDIO) == RUNLOOP_PACE_VSYNC;
}

static INLINE unsigned runloop_pace_sources(runloop_pace_facts_t f)
{
   unsigned pace = RUNLOOP_PACE_NONE;
   bool vsync_holds =    (f & PACE_FACT_VSYNC)
                      && !(f & PACE_FACT_NONBLOCKING)
                      && !(f & PACE_FACT_FORCE_NONBLOCK);

   if (vsync_holds)
      pace |= RUNLOOP_PACE_VSYNC;
   if ((f & PACE_FACT_WRAPPER) && (f & PACE_FACT_DISPLAY_PACING)
         && !(f & PACE_FACT_NONBLOCKING) && !(f & PACE_FACT_FASTMOTION))
      pace |= RUNLOOP_PACE_DISPLAY;
   if (f & PACE_FACT_AUDIO_HOLDING)
      pace |= RUNLOOP_PACE_AUDIO;
   if (     (f & PACE_FACT_SCANLINE_SYNC) && (f & PACE_FACT_SCANLINE_LOCKED)
         && !(f & PACE_FACT_NONBLOCKING))
      pace |= RUNLOOP_PACE_SCANLINE;
   {
      bool display_paces = (pace & RUNLOOP_PACE_DISPLAY) != 0;
      /* The menu at the content's rate is held there by audio when
       * audio blocks, by the display pacing hold - which then keeps the
       * content's period - when that holds, and by the timer at the
       * content's period when neither does; never by two of them, which
       * would be two clocks beating. At the
       * display's rate behind the threaded video wrapper, vsync blocks
       * the video thread and not this one, so without the display
       * pacing hold the timer holds the menu to the display's period. */
      bool menu_content  = (f & PACE_FACT_MENU_CONTENT_RATE) != 0;
      if ((f & PACE_FACT_FRAME_LIMIT)
            && (   ((f & PACE_FACT_VRR)
                     && !(f & PACE_FACT_MENU_DISPLAY_RATE))
                || (f & PACE_FACT_FASTMOTION)
                || (menu_content && !(pace & RUNLOOP_PACE_AUDIO)
                    && !display_paces)
                || (!display_paces && !menu_content
                    && (f & PACE_FACT_MENU_ALIVE)
                    && (   !(f & (PACE_FACT_VSYNC | PACE_FACT_SCANLINE_SYNC))
                        || !(f & PACE_FACT_FOCUSED)
                        || (   (f & PACE_FACT_MENU_DISPLAY_RATE)
                            && (f & PACE_FACT_WRAPPER))))
                || (!display_paces && (f & PACE_FACT_PAUSED))))
         pace |= RUNLOOP_PACE_TIMER;
   }
   if (runloop_pace_driver_owns(f, pace))
      pace |= RUNLOOP_PACE_DRIVER;
   return pace;
}

/* Whether nothing display-side can hold the loop because there is
 * nothing to present to; the caller waits a frame and returns. */
static INLINE bool runloop_pace_no_window(unsigned sources,
      runloop_pace_facts_t f)
{
   return   !(sources & (RUNLOOP_PACE_VSYNC | RUNLOOP_PACE_AUDIO
                       | RUNLOOP_PACE_SCANLINE | RUNLOOP_PACE_TIMER))
         && !(f & PACE_FACT_NONBLOCKING) && !(f & PACE_FACT_PRESENTABLE);
}

/* The whole decision, for the table and for anything that only needs
 * the bits. */
static INLINE unsigned runloop_pace_decide(runloop_pace_facts_t f)
{
   unsigned pace = runloop_pace_sources(f);
   if (runloop_pace_no_window(pace, f))
      return pace | RUNLOOP_PACE_NOWINDOW;
   if (runloop_pace_gap_engages(pace,
            (f & PACE_FACT_NONBLOCKING)   != 0,
            (f & PACE_FACT_FASTMOTION)    != 0,
            (f & PACE_FACT_SCANLINE_SYNC) != 0,
            (f & PACE_FACT_RATE_CONTROL)  != 0))
      pace |= RUNLOOP_PACE_TIMER;
   else if (runloop_pace_driver_fallback(f, pace))
      pace |= RUNLOOP_PACE_TIMER;
   else if (runloop_pace_dupe_skip_engages(f, pace))
      pace |= RUNLOOP_PACE_TIMER;
   else if (runloop_pace_outrun_engages(f, pace))
      pace |= RUNLOOP_PACE_TIMER;
   return pace;
}


/* An instant on cpu_features_get_time_usec()'s clock: the iteration's
 * own reading moved on to @mark, a CPU_FEATURES_MARK() - no clock read
 * where the perf counter is cheap */
#define RUNLOOP_NOW(st, mark) ((st)->iter_time \
      + CPU_FEATURES_MARK_TO_USEC((mark) - (st)->iter_mark))

typedef struct runloop runloop_state_t;

/* runloop_state_t::frame_work bits */
enum runloop_frame_work
{
   RUNLOOP_WORK_DISCORD  = (1 << 0),  /* Discord RPC is up: pump it */
   RUNLOOP_WORK_PRESENCE = (1 << 1),  /* a rich-presence sink is up */
   RUNLOOP_WORK_CHEATS   = (1 << 2),  /* a cheat list is loaded */
   RUNLOOP_WORK_CAMERA   = (1 << 3),  /* the core started the camera */
   RUNLOOP_WORK_CHEEVOS  = (1 << 4),  /* achievements attached to content */
   RUNLOOP_WORK_RUN_FRAMES = (1 << 5), /* RUN_FRAMES is advancing frames */
   RUNLOOP_WORK_PAUSE_LOADED = (1 << 6), /* pause once the content has run */
   RUNLOOP_WORK_FREE_FRAME = (1 << 7), /* a frame with no job to tell of */
   RUNLOOP_WORK_CORE_PARK  = (1 << 8)  /* a core load the check parked */
};

/* Raise or drop one frame_work bit from the product that owns it.
 * MAIN THREAD ONLY: frame_work is a plain word read by the iterate
 * with no acquire; every caller runs on the thread that runs
 * runloop_iterate() (init/deinit, a command, a setting handler, a
 * task's *main-thread* callback). A worker thread must not call
 * this - post a command or a main-thread callback instead. */
void runloop_frame_work_set(unsigned bit, bool on);

/* Runs deferred off-main message pushes; the main thread, once per
 * iterate. */
void runloop_msg_queue_drain_deferred(void);

/* A refused save setup, or the left-out save item @name */
void runloop_save_items_notice(const char *name);

RETRO_BEGIN_DECLS

bool runloop_notices_init(struct runloop_notices *notices);
void runloop_notices_deinit(struct runloop_notices *notices);
/* Borrowed until the next push or teardown. A frame consumes one unit
 * of duration; a widget takes the whole notice in a single call. */
const struct runloop_notice *runloop_notice_take(struct runloop_notices *notices,
      bool whole);
const char *runloop_notice_frame(struct runloop_notices *notices);


void runloop_path_fill_names(void);

/**
 * runloop_environment_cb:
 * @cmd                          : Identifier of command.
 * @data                         : Pointer to data.
 *
 * Environment callback function implementation.
 *
 * Returns: true (1) if environment callback command could
 * be performed, otherwise false (0).
 **/
bool runloop_environment_cb(unsigned cmd, void *data);
/* For the instance in @slot (core_instance.h); runloop_environment_cb
 * is slot 0's. */
bool runloop_environment_inst(unsigned slot, unsigned cmd, void *data);
/* SET_SYSTEM_AV_INFO's body: takes @info into the driver's av_info,
 * reinitialising what it has to. */
bool runloop_set_system_av_info(const struct retro_system_av_info *info);

void runloop_msg_queue_push(const char *msg, size_t len,
      unsigned prio, unsigned duration,
      bool flush,
      char *title,
      enum message_queue_icon icon,
      enum message_queue_category category);

void runloop_set_current_core_type(
      enum rarch_core_type type, bool explicitly_set);

/**
 * runloop_iterate:
 *
 * Run Libretro core in RetroArch for one frame.
 *
 * Returns: 0 on successful run,
 * Returns 1 if we have to wait until button input in order
 * to wake up the loop.
 * Returns -1 if we forcibly quit out of the
 * RetroArch iteration loop.
 **/
int runloop_iterate(void);

void runloop_system_info_free(void);

/**
 * libretro_get_system_info:
 * @path                         : Path to libretro library.
 * @info                         : Pointer to system info information.
 * @load_no_content              : If true, core should be able to auto-start
 *                                 without any content loaded.
 *
 * Gets system info from an arbitrary lib.
 * The struct returned must be freed as strings are allocated dynamically.
 *
 * Returns: true (1) if successful, otherwise false (0).
 **/
bool libretro_get_system_info(
      const char *path,
      struct retro_system_info *info,
      bool *load_no_content);

/* A staged load opens the core's library on the task worker once the
 * previous core is closed; the core stage then takes the handle.
 * begin returns false when there is no worker to open it on (the core
 * stage opens it itself), ready is true once no open is in flight,
 * cancel drops an untaken handle. With a trust store the stage is the
 * core's check, worker or not (core_load_check_stage_begin). */
bool runloop_core_preload_begin(void);
bool runloop_core_preload_ready(void);
void runloop_core_preload_cancel(void);

#ifdef HAVE_DYNAMIC
/* dylib_load() for a core; on Android only from the app's own folders.
 * Main thread only: the load check comes first. */
dylib_t runloop_core_dylib_load(const char *path, bool quiet);
/* As above, unchecked, on any thread.
 * @quiet: a worker's open, whose refusal the main thread's open logs */
dylib_t runloop_core_dylib_open(const char *path, bool quiet);

/* Frees the records libretro_get_system_info() keeps of the cores it
 * has asked; the next question reads them back from disk. */
void runloop_core_probe_cache_free(void);

/* Whether the core at @core_path takes content of extension @ext as a
 * path, by its own declaration when last asked - need_fullpath, and
 * the content info overrides it made then.  False if that core has not
 * been asked this session, or its overrides are not known. */
bool runloop_core_probe_need_fullpath(const char *core_path,
      const char *ext, bool *need_fullpath);

/* Whether the last libretro_get_system_info() asked the running core:
 * its load_no_content is read back from the running state */
bool runloop_core_probe_live(void);
#endif

void runloop_performance_counter_register(
      struct retro_perf_counter *perf);

/* Drops what the instance in @slot registered: its perf counters and,
 * on iOS, its EXEC_MEM blocks. Call it after that instance's deinit
 * and before its library is closed. */
void runloop_instance_release(unsigned slot);

#if defined(HAVE_RUNAHEAD) && (defined(HAVE_DYNAMIC) || defined(HAVE_DYLIB))
/* Each console's input callbacks, by console. */
extern const retro_input_state_t core_input_state_console[RUNLOOP_CONSOLES];
extern const retro_input_poll_t core_input_poll_console[RUNLOOP_CONSOLES];

/* Gives console 0 the input_state and input_poll for its port layout:
 * the session's while consoles[0].port_count is set, else the plain
 * ones. */
void runloop_session_input_state(void);

/* A console's options, @defs as SET_* command @kind carries them, read
 * from instance 0's option files. Never written: free it with
 * core_option_manager_free. */
core_option_manager_t *runloop_core_options_new(const void *defs,
      unsigned kind);

/* Console @console's save names as a single game of @content_path would
 * have them from @save_root (NULL: the content's folder); a name console 0
 * or a lower console has takes the console's suffix. Reads no settings.
 * With no root to save in no folder is made, and the names are the root's.
 * False when the console's own folder cannot be made in one, or the
 * suffixed name is taken too. */
bool runloop_path_console_save(unsigned console, const char *content_path,
      const char *save_root, bool sort_by_content, bool sort_by_core,
      runloop_console_save_t *out);
#endif

void runloop_runtime_log_save_state_slot(runloop_state_t *runloop_st,
      settings_t *settings);

int runloop_runtime_log_state_slot(settings_t *settings,
      const char *content_path, const char *core_path,
      const char *name_savestate);

void runloop_runtime_log_deinit(
      runloop_state_t *runloop_st,
      bool content_runtime_log,
      bool content_runtime_log_aggregate,
      const char *dir_runtime_log,
      const char *dir_playlist);

void runloop_event_deinit_core(void);

bool runloop_event_init_core(
      settings_t *settings,
      void *input_data,
      enum rarch_core_type type,
      const char *old_savefile_dir,
      const char *old_savestate_dir
      );

void runloop_pause_checks(void);

/* The game stopped running: its saves are written now if they changed,
 * by the autosave worker where one runs. */
void runloop_flush_save_files(void);

/* Saving is off for want of a save folder: the content's save RAM goes
 * to recovery files outside it. */
void runloop_recover_save_files(bool sync);

/* Saving is off for want of a save folder, and a recovery file holds
 * the content's save RAM. */
bool runloop_save_files_recovered(void);

/* Saving is off for want of a save folder */
bool runloop_save_files_off(void);

/* Any thread: the main thread does runloop_flush_save_files() at its
 * next frame. */
void runloop_request_save_files(void);

/* The sources that held the loop on the last iteration, as the
 * statistics overlay names them - "VSync+Display", "Timer", "None" -
 * and, when a rate has been measured, " (59.9 fps)" after it. One
 * string for the overlay and for System Information, so the menu can
 * say what paces it where the overlay does not draw. */
size_t runloop_pace_string(char *s, size_t len);

/* The low-latency release's requested mode and why it is or is not in
 * effect, for the statistics overlay and System Information. */
size_t runloop_driver_pacing_string(char *s, size_t len);

void runloop_set_frame_limit(
      const struct retro_system_av_info *av_info,
      float fastforward_ratio);

/* Whether the menu is up at Menu Frame Rate 'Display Rate', where a
 * core running behind it keeps its own clock rather than setting the
 * menu's. */
bool runloop_menu_display_rate(void);

/* Whether the menu is up at Menu Frame Rate 'Content Rate', held to the
 * content's period over a stopped core. */
bool runloop_menu_content_rate(void);

float runloop_get_fastforward_ratio(
      settings_t *settings,
      struct retro_fastforwarding_override *fastmotion_override);

void runloop_set_video_swap_interval(
      settings_t *settings);

unsigned runloop_get_video_swap_interval(
      unsigned swap_interval_config);

void runloop_task_msg_queue_push(
      retro_task_t *task, const char *msg,
      unsigned prio, unsigned duration,
      bool flush);

/* Status of the asynchronous secondary-core binary copy. Only
 * RUNAHEAD_COPY_READY means the secondary instance exists and its
 * function pointers are safe to call; PENDING means it cannot be
 * made yet, with the copy task running or no core up (callers
 * should skip quietly and retry later, NOT tear the secondary
 * state down). */
enum runahead_copy_status
{
   RUNAHEAD_COPY_UNAVAILABLE = 0,
   RUNAHEAD_COPY_PENDING,
   RUNAHEAD_COPY_READY
};

enum runahead_copy_status secondary_core_ensure_exists(void *data,
      settings_t *settings);

/* A session console's core for slot (2 and up), on the copy task with
 * a result per slot: the first call pushes the task, PENDING until it
 * lands. READY hands over the opened library and the copy's path (NULL
 * for an instance of the core's own file); UNAVAILABLE sets
 * *gnu_unique when the core was refused for a GNU-unique symbol. */
enum runahead_copy_status runahead_console_load(unsigned slot,
      const char *core_path, const char *dir_libretro,
      function_t primary_run, char **out_path, dylib_t *out_lib,
      bool *gnu_unique);
/* Drops slot's result, deleting its copy, and makes one still loading
 * drop itself */
void runahead_console_load_cancel(unsigned slot);

void runloop_log_counters(
      struct retro_perf_counter **counters, unsigned num);

void runloop_msg_queue_deinit(void);

void runloop_msg_queue_init(void);

void runloop_path_set_basename(const char *path);

#ifdef HAVE_COMPRESSION
/* The name @path, a file inside an archive, has when its folders in there
 * are part of it: without its extension, in the archive's folder, never
 * outside it. */
void runloop_archive_kept_name(char *s, size_t len, const char *path);
#endif

void runloop_path_set_names(void);

uint32_t runloop_get_flags(void);

bool runloop_set_fastmotion(bool enabled);

bool runloop_set_slowmotion(bool enabled);

/* The platform has taken the application away, or given it back:
 * paused and idle while it is away. */
void runloop_set_platform_paused(bool paused);

/* Whether a core has content loaded. */
bool runloop_content_loaded(void);

/* Whether the keyboard callback in place is the frontend's own, which
 * is the one a replay feeds its recorded keys to. */
bool runloop_key_event_is_frontend(void);

bool runloop_get_entry_state_path(char *path, size_t len, int slot);

bool runloop_get_current_savestate_path(char *path, size_t len);

bool runloop_get_savestate_path(char *path, size_t len, int slot);

bool runloop_savestate_exists(int slot);

bool runloop_savestate_name_exists(const char *name_savestate, int slot);

size_t runloop_savestate_name_slot_path(char *s, size_t len,
      const char *name_savestate, int state_slot);

/* Where @content_path's states would be named, as a load resolves
 * it with core @core; changes no state and creates nothing. The
 * folder listings a load also makes (an old layout's folder, an
 * archive member's kept name) are left out. */
void runloop_savestate_name_for_content(settings_t *settings,
      const char *content_path, const char *core, char *s, size_t len);

/* The same for @basename, a content path without its extension as
 * runloop_path_set_basename() makes it; @s is not @basename. */
void runloop_savestate_name_for_basename(settings_t *settings,
      const char *basename, const char *core, char *s, size_t len);

bool runloop_get_replay_path(char *path, size_t len, int slot);

void runloop_state_free(runloop_state_t *runloop_st);

void runloop_path_set_redirect(settings_t *settings, const char *a, const char *b);

enum runloop_save_root
{
   RUNLOOP_SAVE_ROOT_CONFIGURED = 0,
   RUNLOOP_SAVE_ROOT_FALLBACK,
   RUNLOOP_SAVE_ROOT_NONE
};

/* The folder to save in for a configured save or state root ("" is
 * the default @def): the configured one, made when only it is missing;
 * else @def for this session; NONE when neither can be used. */
enum runloop_save_root runloop_save_root_check(char *s, size_t len,
      const char *configured, const char *def);

/* A relative save or state folder in @s is under the folder of the
 * main config file last loaded, not the working directory; as written
 * when that does not fit in @len. */
void runloop_save_root_resolve(char *s, size_t len);

/* Called at each main config load */
void runloop_save_root_set_config(const char *path);

/* A folder name the save root keeps for itself, in any letter case:
 * no content or core folder right under a root takes one */
bool runloop_save_dir_name_reserved(const char *name);

/* A save or state folder under @root, joined as the save redirect
 * does: root[/content dir][/core]. @content_dir_name is not checked
 * with runloop_save_dir_name_reserved(). */
size_t runloop_save_layout_dir(char *s, size_t len, const char *root,
      const char *content_dir_name, const char *core,
      bool by_content, bool by_core);

#ifdef HAVE_CLOUDSYNC
/* Cloud sync, which walks only the main config's save and state
 * folders, is paused while one is set but is not a directory. */
void runloop_save_base_check(void);
#endif

void runloop_path_set_special(const char *const *argv, unsigned num_content);

void runloop_path_set_session_names(const char *const *roms,
      unsigned count);

void runloop_path_deinit_subsystem(void);

/**
 * init_libretro_symbols:
 * @type                        : Type of core to be loaded.
 *                                If CORE_TYPE_DUMMY, will
 *                                load dummy symbols.
 *
 * Setup libretro callback symbols.
 *
 * @return true on success, or false if symbols could not be loaded.
 **/
bool runloop_init_libretro_symbols(
      enum rarch_core_type type,
      struct retro_core_t *inst,
      const char *lib_path);

runloop_state_t *runloop_state_get_ptr(void);

/**
 * runloop_is_content_closing:
 *
 * True while content is being closed, i.e. while the core is being
 * torn down.
 */
bool runloop_is_content_closing(void);

/**
 * runloop_is_content_switching:
 *
 * True while a staged content load is in flight, from the close of
 * the old core to the driver reinit that follows the new one.
 */
bool runloop_is_content_switching(void);

/**
 * runloop_save_load_hold:
 *
 * Holds the save load of the content being loaded on @bit, one of
 * enum save_load_hold_flags. Main thread, before event_init_content()
 * returns.
 */
void runloop_save_load_hold(uint8_t bit);

/**
 * runloop_save_load_release:
 *
 * Clears @bit. Once no bit is left, the next frame the content may run
 * loads its saves instead. Main thread; nothing when @bit is not held.
 */
void runloop_save_load_release(uint8_t bit);

/* Tries @dir as an extra root (rows 1-2's layouts, the same names and
 * matching) for the files missing at this load, even if written since;
 * results are appended to Found Elsewhere, offer-only. Main thread.
 * False when nothing is missing or the push failed. */
bool runloop_save_find_extra(const char *dir);

RETRO_END_DECLS

#endif
