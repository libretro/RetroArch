/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *  Copyright (C) 2016-2019 - Brad Parker
 *  Copyright (C) 2016-2019 - Andrés Suárez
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
#include <stdlib.h>
#include <ctype.h>

#include <compat/strl.h>
#include <file/file_path.h>
#include <retro_dirent.h>
#include <string/stdstring.h>
#include <lrc_hash.h>
#include <retro_atomic.h>
#include <file/config_file.h>
#include <streams/file_stream.h>

#include "../command.h"
#include "../configuration.h"
#include "../file_path_special.h"
#include "../list_special.h"
#include "../verbosity.h"
#include "../input/input_driver.h"
#include "../input/input_remapping.h"
#include "../input/input_pad_tag.h"
#include "../input/input_gamepad_db.h"

#include "tasks_internal.h"
#ifdef HAVE_HID
#include "../input/connect/joypad_connection.h"
#endif
#ifdef ANDROID
#include "../input/drivers/android_input.h"
#endif
#include "../input/drivers_hid/winusb_bind.h"
#ifdef HAVE_BLISSBOX
#include "../input/include/blissbox.h"
#endif

#ifdef HAVE_MENU
#include "../menu/menu_driver.h"
#include "../msg_hash_lbl_str.h"
#endif

#include "../retroarch.h"
#include "../runloop.h"

/* Both queued operations begin with their immutable port and sequence. */
typedef struct
{
   unsigned port;
   unsigned seq;
} autoconfig_port_event_t;

typedef struct
{
   autoconfig_port_event_t event;
   bool notify;
   /* The saved display name follows the header in the same allocation. */
} autoconfig_disconnect_t;

typedef struct
{
   int64_t total;
   int64_t newest;
   int64_t self;
   int count;
} autoconfig_fingerprint_t;

typedef struct
{
   autoconfig_fingerprint_t fingerprint;
   struct RDIR *dir;
   config_file_t *config;
   /* Borrowed from config until the ranking pass completes. */
   struct config_entry_list *entry;
   int file_count;
   int best_file;
   unsigned best_affinity;
} autoconfig_index_lookup_t;

typedef struct
{
   autoconfig_port_event_t event;
   /* User base, user driver subdirectory, optional read-only AppDir. */
   const char *scan_dirs[3];
   const char *gamepad_db_dir;
   config_file_t *autoconfig_file;
   /* External scan, carried between ticks.  The directory listing is
    * walked a slice at a time rather than in one go: on a cold cache
    * the eight hundred odd profiles that ship take tens of
    * milliseconds here and far longer on the slow storage a handheld
    * has, and this task runs on the main loop. */
   struct RDIR   *scan_rdir;
   config_file_t *scan_best;
   /* Verified-hint index (see input_autoconfigure_index_try):
    * index_build accumulates identity tuples for the directory
    * currently being scanned so the index can be (re)written when
    * the walk completes; index_build_count numbers its entries. */
   config_file_t *index_build;
   unsigned       index_build_count;
   autoconfig_index_lookup_t lookup;
   unsigned       scan_max_affinity;
   unsigned       scan_dir_idx;
   uint32_t       name_hash;
   input_device_info_t device_info; /* unsigned alignment */
   uint8_t flags;
   uint8_t scan_done;
   enum input_autoconfig_layout layout;
#ifdef ANDROID
   bool android_gamepad_fallback;
#endif
   /* A tuple did not fit its index value buffer, so this
    * directory's index would be incomplete: abandon the build (see
    * input_autoconfigure_index_collect). */
   uint8_t index_build_abandoned;
   /* The current directory's index was fresh (valid header, file
    * count matches) but ranked no candidate at or above the match
    * bar.  If the full walk then agrees that nothing matches, the
    * index was simply right, and rewriting an identical one on
    * every connect of an unrecognised device would be waste. */
   uint8_t index_fresh_no_candidate;
} autoconfig_handle_t;

/* Every connect and disconnect queued for a port takes the next
 * number in that port's sequence.  A connect scan takes as many
 * passes as the profile directory needs, so a disconnect or a second
 * connect queued behind it on the same port can finish first; only
 * the operation holding the port's newest number writes the port's
 * state when it completes, and anything older stands down.  Bumped
 * from whichever thread the driver reports a hotplug on, read on the
 * main thread by the callbacks. */
static retro_atomic_int_t autoconfig_port_seq[MAX_INPUT_DEVICES];

/* The number of the last reconnect on each port that a driver's report
 * of the same device replaced; that report shows the toast instead.
 * Read by the connect scan. */
static retro_atomic_int_t autoconfig_port_replaced[MAX_INPUT_DEVICES];

/* What is still pending on one port, as seen by
 * autoconfigure_port_finder: the newest queued connect or disconnect
 * and, for a connect, the device it names. */
typedef struct
{
   unsigned port;
   unsigned seq;
   unsigned vid;
   unsigned pid;
   uint32_t name_hash;
   uint8_t  found;
   uint8_t  is_connect;
   uint8_t  reconnect;
} autoconfig_port_pending_t;

/* Whether the operation is still the newest on its port. */
static bool autoconfig_handle_is_current(
      const autoconfig_port_event_t *event)
{
   return event->seq == (unsigned)retro_atomic_load_acquire_int(
         &autoconfig_port_seq[event->port]);
}

/*********************/
/* Utility functions */
/*********************/

static void input_autoconfigure_free(retro_task_t *task)
{
   autoconfig_handle_t *autoconfig_handle = (autoconfig_handle_t*)task->state;

   if (autoconfig_handle->lookup.dir)
      retro_closedir(autoconfig_handle->lookup.dir);
   if (autoconfig_handle->lookup.config)
      config_file_free(autoconfig_handle->lookup.config);

   if (autoconfig_handle->index_build)
   {
      config_file_free(autoconfig_handle->index_build);
      autoconfig_handle->index_build = NULL;
   }

   /* A scan may be part way through a directory. */
   if (autoconfig_handle->scan_rdir)
   {
      retro_closedir(autoconfig_handle->scan_rdir);
      autoconfig_handle->scan_rdir = NULL;
   }

   if (autoconfig_handle->scan_best)
   {
      config_file_free(autoconfig_handle->scan_best);
      autoconfig_handle->scan_best = NULL;
   }

   if (autoconfig_handle->autoconfig_file)
   {
      config_file_free(autoconfig_handle->autoconfig_file);
      autoconfig_handle->autoconfig_file = NULL;
   }
}

/******************************/
/* Autoconfig 'File' Handling */
/******************************/

/* Returns a value corresponding to the
 * 'affinity' between the connected input
 * device and the specified config file
 * > 0: No match
 * > 20-29: Device name matches
 * > 30-39: VID+PID match
 * > 50-59: Both device name and VID+PID match
 * > A physical port match adds 10, a physical port mismatch subtracts 10. */
/* Affinity of one identity tuple (one of a profile's main entry or
 * its up-to-9 alternatives) against the connected device.  Single
 * source of truth: both the per-file computation below and the
 * in-memory index matcher rank with this exact function, so the
 * index can never order candidates differently than a real scan
 * would. */
static unsigned input_autoconfigure_tuple_affinity(
      autoconfig_handle_t *autoconfig_handle,
      uint16_t config_vid, uint16_t config_pid,
      bool name_match, const char *config_phys, int alt)
{
   unsigned affinity = 0;

   /* Check for matching VID+PID */
#ifdef HAVE_BLISSBOX
   /* > Bliss-Box shenanigans: its adapters report the wrapped
    * pad's ids at a fixed pid, so profiles are matched on vid
    * alone with the pid treated as the Bliss-Box constant. */
   if (autoconfig_handle->device_info.vid == BLISSBOX_VID)
      config_pid = BLISSBOX_PID;

   if (     (autoconfig_handle->device_info.vid == config_vid)
         && (autoconfig_handle->device_info.pid == config_pid)
         && (config_vid != 0)
         && (config_pid != 0)
         && (autoconfig_handle->device_info.vid != BLISSBOX_VID)
         && (autoconfig_handle->device_info.pid != BLISSBOX_PID))
      affinity += 30;
#else
   if (     (autoconfig_handle->device_info.vid == config_vid)
         && (autoconfig_handle->device_info.pid == config_pid)
         && (config_vid != 0)
         && (config_pid != 0))
      affinity += 30;
#endif

   /* Check for matching device name */
   if (name_match)
      affinity += 20;

   /* Check for matching physical location */
   if (     affinity >= 20
         && config_phys
         && *config_phys)
   {
      if (strstr(autoconfig_handle->device_info.phys, config_phys))
         affinity += 10;
      else
         affinity -= 10;
   }

   /* Store the selected alternative as last digit of affinity. */
   if (affinity > 0)
      affinity += alt;

   return affinity;
}

static void input_autoconfigure_index_collect(
      autoconfig_handle_t *autoconfig_handle,
      uint16_t config_vid, uint16_t config_pid,
      const char *config_device, const char *config_phys, int i);

/* A literal _altN must occur in the source for that slot to have a key.
 * Values and comments can only enable extra probes. Directives may pull
 * in another file; keep the full lookup there and on large inputs. */
static unsigned input_autoconfigure_profile_slots(const char *buf, int64_t len)
{
   unsigned slots = 1;
   if (len > 4096 || strchr(buf, '#'))
      return 0x3ff;
   while ((buf = strstr(buf, "_alt")) != NULL)
   {
      buf += 4;
      if (*buf >= '1' && *buf <= '9')
         slots |= 1u << (*buf - '0');
   }
   return slots;
}

static unsigned input_autoconfigure_get_config_file_affinity(
      autoconfig_handle_t *autoconfig_handle,
      config_file_t *config, const char *match_name, bool collect,
      unsigned slots)
{
#define AUTOCONFIG_PROFILE_KEYS(suffix) { "input_vendor_id" suffix, \
      "input_product_id" suffix, "input_device" suffix, "input_phys" suffix }
   static const struct
   {
      char vid[sizeof("input_vendor_id_alt9")];
      char pid[sizeof("input_product_id_alt9")];
      char device[sizeof("input_device_alt9")];
      char phys[sizeof("input_phys_alt9")];
   } keys[] = {
      AUTOCONFIG_PROFILE_KEYS(""),
      AUTOCONFIG_PROFILE_KEYS("_alt1"),
      AUTOCONFIG_PROFILE_KEYS("_alt2"),
      AUTOCONFIG_PROFILE_KEYS("_alt3"),
      AUTOCONFIG_PROFILE_KEYS("_alt4"),
      AUTOCONFIG_PROFILE_KEYS("_alt5"),
      AUTOCONFIG_PROFILE_KEYS("_alt6"),
      AUTOCONFIG_PROFILE_KEYS("_alt7"),
      AUTOCONFIG_PROFILE_KEYS("_alt8"),
      AUTOCONFIG_PROFILE_KEYS("_alt9")
   };
#undef AUTOCONFIG_PROFILE_KEYS
   unsigned i;
   unsigned max_affinity = 0;

   for (i = 0; slots; i++, slots >>= 1)
   {
      struct config_entry_list *entry = NULL;
      uint16_t config_vid = 0;
      uint16_t config_pid = 0;
      int tmp_int         = 0;
      unsigned affinity   = 0;
      const char *config_device = "";
      const char *config_phys   = "";

      if (!(slots & 1))
         continue;
      if (config_get_int(config, keys[i].vid, &tmp_int))
         config_vid = (uint16_t)tmp_int;
      if (config_get_int(config, keys[i].pid, &tmp_int))
         config_pid = (uint16_t)tmp_int;
      if ((entry = config_get_entry(config, keys[i].device)) && entry->value)
         config_device = entry->value;
      /* An alternate without an identity cannot match or enter the index. */
      if (i && !config_vid && !config_pid && !*config_device)
         continue;
      if ((entry = config_get_entry(config, keys[i].phys)) && entry->value)
         config_phys = entry->value;

      if (collect && autoconfig_handle->index_build)
         input_autoconfigure_index_collect(autoconfig_handle,
               config_vid, config_pid, config_device, config_phys, i);

      affinity = input_autoconfigure_tuple_affinity(
            autoconfig_handle, config_vid, config_pid,
            *config_device && string_is_equal(config_device, match_name),
            config_phys, i);

      if (max_affinity < affinity)
         max_affinity = affinity;
   }

   if (collect && autoconfig_handle->index_build)
      autoconfig_handle->index_build_count++;
   return max_affinity;
}

/* 'Attaches' specified autoconfig file to autoconfig
 * handle, parsing required device info metadata */
static void input_autoconfigure_set_config_file(
      autoconfig_handle_t *autoconfig_handle,
      config_file_t *config, unsigned alternative)
{
   size_t _len;
   char config_key[32];
   struct config_entry_list *entry    = NULL;

   /* Attach config file */
   autoconfig_handle->autoconfig_file = config;

   /* > Extract config file path + name */
   if ((config->path && *config->path))
   {
      const char *config_file_name = path_basename_nocompression(config->path);
      if (config_file_name && *config_file_name)
         strlcpy(autoconfig_handle->device_info.config_name,
               config_file_name,
               sizeof(autoconfig_handle->device_info.config_name));
   }

   /* Parse config file */
   _len  = strlcpy_lit(config_key, "input_device_display_name",
            sizeof(config_key));
   /* Read device display name */
   if (alternative > 0)
      snprintf(config_key + _len, sizeof(config_key) - _len,
               "_alt%d",alternative);

   if (  (entry = config_get_entry(config, config_key))
         && (entry->value && *entry->value))
      strlcpy(autoconfig_handle->device_info.display_name,
            entry->value,
            sizeof(autoconfig_handle->device_info.display_name));

   /* The controller's own deadzones, if the profile has them: the
    * same keys as the global settings */
   {
      static const char *const dz_keys[2] = {
         "input_analog_deadzone", "input_analog_trigger_deadzone" };
      unsigned k;
      for (k = 0; k < 2; k++)
      {
         float v;
         autoconfig_handle->device_info.deadzone[k] = 0;
         if (config_get_float(config, dz_keys[k], &v) && v >= 0.0f)
            autoconfig_handle->device_info.deadzone[k] =
               (uint8_t)((v > 0.95f ? 0.95f : v) * 100.0f + 0.5f) + 1;
      }
   }

   /* Set auto-configured status to 'true' */
   autoconfig_handle->device_info.autoconfigured = true;
}

/* Attempts to find an 'external' autoconfig file
 * (in the autoconfig directory) matching the connected
 * input device
 * > Returns 'true' if successful */

/*******************************/
/* Verified-hint profile index */
/*******************************/

/* A per-directory index of profile identity tuples, so that a device
 * connect can rank every profile with two file operations (read the
 * index, open the winner) instead of one open per profile - the
 * historical slowness of this task is exactly that per-file open
 * latency on cold or slow storage.
 *
 * The index is a hint, never an authority:
 *  - the ranking uses input_autoconfigure_tuple_affinity, the same
 *    function the real scan uses, over tuples recorded verbatim;
 *  - the winning candidate is opened and re-scored against its real
 *    file contents, and accepted only if the real affinity is at
 *    least what the index claimed;
 *  - anything else - no index, unparseable index, stale file count,
 *    winner unreadable, size drift, verify shortfall, or no
 *    candidate reaching the same >= 20 bar a scan match needs -
 *    falls back to the full directory scan, which also rebuilds the
 *    index from data it necessarily reads anyway.
 * A stale index can therefore cost one wasted open, but can never
 * select a profile the full scan would not have selected.
 *
 * The file lives beside the profiles it describes (no .cfg extension,
 * so the scan's extension filter never sees it).  If the directory is
 * not writable the write fails silently and every connect simply
 * performs the full scan, exactly as before this mechanism existed.
 * Freshness is keyed on a fingerprint of the directory's *.cfg
 * entries - their count, their total size and their newest
 * modification time - taken from the directory walk itself, so it
 * still costs no per-file opens.  Additions, removals and in-place
 * edits all change it, which is what the count alone could not do:
 * the count is blind to an edit, and re-scoring only the winner
 * cannot see one either, because an entry that a stale index
 * *understates* never becomes the winner to be re-scored.  That was
 * a real mis-selection, not a wasted open - a device whose true
 * profile had been edited to match would be configured from a rival
 * whose own claim was honest and therefore verified (see
 * https://github.com/libretro/RetroArch/issues/19540).
 *
 * A renamed or deleted winner is still caught by the failed open and
 * an edited winner by the re-score; both stay as cheap second lines
 * of defence.  Where the entry metadata is unavailable - a VFS
 * without dirent stat, or a frontend older than VFS API v5 - no
 * index is written and none is trusted, so those platforms simply
 * scan in full as they did before this mechanism existed. */

#define AUTOCONFIG_INDEX_NAME    ".autoconfig_index"
/* v1 indices are keyed on the *.cfg count alone and cannot be trusted
 * (see above); bumping the version discards them on sight. */
#define AUTOCONFIG_INDEX_VERSION 2

/* Both reader and writer use the same filter. An unavailable profile
 * stat makes the whole fingerprint unusable. */
static bool input_autoconfigure_fingerprint_entry(struct RDIR *dir,
      autoconfig_fingerprint_t *fp)
{
   const char *name = retro_dirent_get_name(dir);
   int64_t size = 0;
   int64_t mtime = 0;
   if (!name || !*name)
      return true;
   if (string_is_equal(name, AUTOCONFIG_INDEX_NAME))
   {
      if (retro_dirent_stat(dir, NULL, &mtime))
         fp->self = mtime;
      return true;
   }
   if (!string_is_equal_noncase(path_get_extension(name), "cfg"))
      return true;
   if (!retro_dirent_stat(dir, &size, &mtime))
      return false;
   fp->count++;
   fp->total += size;
   if (mtime > fp->newest)
      fp->newest = mtime;
   return true;
}

static bool input_autoconfigure_index_begin(
      autoconfig_handle_t *autoconfig_handle,
      const char *entry_name, int64_t f_size)
{
   char index_key[32];
   char index_val[32];
   unsigned file_idx = autoconfig_handle->index_build_count;

   if (autoconfig_handle->index_build_abandoned)
      return false;

   if (!autoconfig_handle->index_build)
   {
      if (!(autoconfig_handle->index_build = config_file_new_alloc()))
         return false;
      autoconfig_handle->index_build->flags |=
            CONF_FILE_FLG_GUARANTEED_NO_DUPLICATES | CONF_FILE_FLG_POOL_STRINGS;
   }

   snprintf(index_key, sizeof(index_key), "f%u", file_idx);
   config_set_string(autoconfig_handle->index_build, index_key,
         entry_name);
   index_key[0] = 's';
   /* Written as int to stay symmetric with the config_get_int the
    * verify step reads it back with; a profile anywhere near that
    * bound is not a profile.  Oversized files record 0, which the
    * size-drift check treats as 'unknown' and skips. */
   snprintf(index_val, sizeof(index_val), "%d",
         (f_size > 0 && f_size <= 0x7fffffff) ? (int)f_size : 0);
   config_set_string(autoconfig_handle->index_build, index_key,
         index_val);

   return true;
}

/* Borrow the profile strings only until config_set_string copies the tuple. */
static void input_autoconfigure_index_collect(
      autoconfig_handle_t *autoconfig_handle,
      uint16_t config_vid, uint16_t config_pid,
      const char *config_device, const char *config_phys, int i)
{
   char index_key[32];
   char index_val[NAME_MAX_LENGTH + 128];
   unsigned file_idx = autoconfig_handle->index_build_count;

   snprintf(index_key, sizeof(index_key), "i%u_%d", file_idx, i);
   /* Device names and physical locations come from the file and
    * are not length-bounded, so the composed tuple can overflow
    * this buffer.  A truncated tuple must never be stored: the
    * verify step only catches an index that *overstates* a
    * candidate (real < claimed), and truncation can just as
    * easily understate one - a clipped physical location can
    * drop the +10 phys bonus, and a clipped separator makes the
    * parser skip the tuple entirely, hiding the profile from
    * ranking.  Either way the index could rank the true winner
    * below a rival whose own claim is honest, so the rival would
    * verify successfully and be selected where a full scan would
    * not have chosen it.  Abandon the whole index for this
    * directory instead; connects then scan in full, exactly as
    * they did before this mechanism existed. */
   if ((size_t)snprintf(index_val, sizeof(index_val),
            "%u\t%u\t%s\t%s",
            (unsigned)config_vid, (unsigned)config_pid,
            config_device, config_phys) >= sizeof(index_val))
   {
      autoconfig_handle->index_build_abandoned = 1;
      config_file_free(autoconfig_handle->index_build);
      autoconfig_handle->index_build           = NULL;
      autoconfig_handle->index_build_count     = 0;
      return;
   }
   config_set_string(autoconfig_handle->index_build, index_key,
         index_val);
}

/* Write the accumulated index beside the profiles.  Failure (read
 * only directory, out of space) is ignored: the index is an
 * optimisation, and without one every connect scans as before. */
static bool input_autoconfigure_index_write(
      autoconfig_handle_t *autoconfig_handle, const char *dir,
      char *index_path, size_t path_size)
{
   char index_val[32];
   config_file_t *index_build = autoconfig_handle->index_build;
   /* Lookup is over before collection starts. Reuse its cursor and
    * accumulator, both owned by the task until completion or cleanup. */
   autoconfig_index_lookup_t *lookup = &autoconfig_handle->lookup;
   autoconfig_fingerprint_t *fp = &lookup->fingerprint;
   unsigned budget = 256;

   if (!index_build)
      return true;
   if (!lookup->dir)
   {
      memset(fp, 0, sizeof(*fp));
      if (!(lookup->dir = retro_opendir(dir)))
         goto done;
   }
   while (budget && retro_readdir(lookup->dir))
   {
      budget--;
      if (!input_autoconfigure_fingerprint_entry(lookup->dir, fp))
         goto done;
   }
   if (!budget)
      return false;
   /* The reader would reject a partial index or a changed count. */
   if (fp->count != (int)autoconfig_handle->index_build_count)
      goto done;

   snprintf(index_val, sizeof(index_val), "%d",
         AUTOCONFIG_INDEX_VERSION);
   config_set_string(index_build, "__version", index_val);
   snprintf(index_val, sizeof(index_val), "%u",
         autoconfig_handle->index_build_count);
   config_set_string(index_build, "__file_count", index_val);
   snprintf(index_val, sizeof(index_val), "%d", fp->count);
   config_set_string(index_build, "__dir_count", index_val);
   snprintf(index_val, sizeof(index_val), "%lld",
         (long long)fp->total);
   config_set_string(index_build, "__total_size", index_val);
   snprintf(index_val, sizeof(index_val), "%lld",
         (long long)fp->newest);
   config_set_string(index_build, "__newest_mtime", index_val);

   fill_pathname_join_special(index_path, dir,
         AUTOCONFIG_INDEX_NAME, path_size);
   index_build->flags |= CONF_FILE_FLG_MODIFIED;
   /* Not fatal - a missing index just means the next connect does
    * the full directory scan - but silently rebuilding it on every
    * boot is worth a line in the log. */
   if (!config_file_write(index_build, index_path, false))
      RARCH_WARN("[Autoconf] Failed to write controller profile index to \"%s\".\n",
            index_path);

done:
   if (lookup->dir)
   {
      retro_closedir(lookup->dir);
      lookup->dir = NULL;
   }
   config_file_free(index_build);
   autoconfig_handle->index_build       = NULL;
   autoconfig_handle->index_build_count = 0;
   return true;
}

/* Try to resolve the connect from the directory's index.  On a
 * verified hit, returns the winning profile's parsed config with
 * *affinity set to its (re-verified) affinity.  Returns NULL on any
 * yield or miss; lookup.config stays live only across a yield. */
static config_file_t *input_autoconfigure_index_try(
      autoconfig_handle_t *autoconfig_handle, const char *dir,
      unsigned *affinity, char *path, size_t path_size)
{
   autoconfig_index_lookup_t *lookup = &autoconfig_handle->lookup;
   autoconfig_fingerprint_t *fp = &lookup->fingerprint;
   config_file_t *index_conf = lookup->config;
   config_file_t *winner = NULL;
   struct config_entry_list *fp_entry;
   struct config_entry_list *entry;
   size_t name_len;
   /* Charge a metadata read as eight in-memory entries. A large
    * directory yields after 256 stats, while cheap tuple ranking can
    * use the rest of the slice without adding a tick per 256 keys. */
   unsigned budget = 2048;

   if (!index_conf)
   {
      int version = 0;
      int dir_count = 0;
      memset(lookup, 0, sizeof(*lookup));
      lookup->best_file = -1;
      fill_pathname_join_special(path, dir, AUTOCONFIG_INDEX_NAME, path_size);
      if (!(index_conf = config_file_new(path)))
         return NULL;
      if (!config_get_int(index_conf, "__version", &version)
            || version != AUTOCONFIG_INDEX_VERSION
            || !config_get_int(index_conf, "__file_count", &lookup->file_count)
            || lookup->file_count <= 0
            || !config_get_int(index_conf, "__dir_count", &dir_count)
            || dir_count != lookup->file_count
            || !(lookup->dir = retro_opendir(dir)))
         goto miss;
      lookup->config = index_conf;
   }

   if (lookup->dir)
   {
      while (budget && retro_readdir(lookup->dir))
      {
         budget -= 8;
         if (!input_autoconfigure_fingerprint_entry(lookup->dir, fp))
            goto miss;
      }
      if (!budget)
         return NULL;
      retro_closedir(lookup->dir);
      lookup->dir = NULL;

      /* A size-preserving edit in the index's second is ambiguous. */
      if (fp->count != lookup->file_count || fp->self <= 0
            || fp->newest >= fp->self
            || !(fp_entry = config_get_entry(index_conf, "__total_size"))
            || !fp_entry->value || strtoll(fp_entry->value, NULL, 10) != fp->total
            || !(fp_entry = config_get_entry(index_conf, "__newest_mtime"))
            || !fp_entry->value || strtoll(fp_entry->value, NULL, 10) != fp->newest)
         goto miss;
      lookup->entry = index_conf->entries;
   }

   /* Walk the recorded identities directly. Many profiles have only
    * a primary identity, and alternate slots need not be contiguous. */
   name_len = strlen(autoconfig_handle->device_info.name);
   while (budget && (entry = lookup->entry))
   {
      const char *key = entry->key;
      const char *p;
      const char *tab;
      const char *config_phys;
      char *end;
      char *endp;
      unsigned long fi;
      unsigned config_vid, config_pid, a;
      size_t device_len;

      lookup->entry = entry->next;
      budget--;

      /* Accept exactly the writer's i<file>_<slot> spelling. */
      if (!key || key[0] != 'i' || key[1] < '0' || key[1] > '9'
            || (key[1] == '0' && key[2] != '_') || !entry->value)
         continue;
      fi = strtoul(key + 1, &end, 10);
      if (fi >= (unsigned)lookup->file_count || end[0] != '_'
            || end[1] < '0' || end[1] > '9' || end[2])
         continue;

      /* vid \t pid \t device \t phys */
      p          = entry->value;
      config_vid = (unsigned)strtoul(p, &endp, 10);
      if (*endp != '\t')
         continue;
      p          = endp + 1;
      config_pid = (unsigned)strtoul(p, &endp, 10);
      if (*endp != '\t')
         continue;
      p          = endp + 1;
      if (!(tab = strchr(p, '\t')))
         continue;
      device_len = (size_t)(tab - p);
      /* Preserve the old name limit while borrowing the index field. */
      if (device_len >= NAME_MAX_LENGTH)
         device_len = NAME_MAX_LENGTH - 1;
      config_phys = tab + 1;

      a = input_autoconfigure_tuple_affinity(autoconfig_handle,
            (uint16_t)config_vid, (uint16_t)config_pid,
            name_len && device_len == name_len &&
            !memcmp(p, autoconfig_handle->device_info.name, name_len),
            config_phys, end[1] - '0');
      /* The old numbered walk preferred the lowest file on a tie.
       * For duplicate keys, only the config reader's winner counts. */
      if (a && (a > lookup->best_affinity ||
               (a == lookup->best_affinity && (int)fi < lookup->best_file))
            && config_get_entry_len(index_conf, key, (size_t)(end - key) + 2) == entry)
      {
         lookup->best_affinity = a;
         lookup->best_file     = (int)fi;
      }
   }

   if (lookup->entry)
      return NULL;
   lookup->config = NULL;

   /* The same bar a scan match needs; below it, scan in full (this
    * is also what finds a profile hand-edited to newly match).
    * The header was valid and current, so flag it: if the scan
    * agrees nothing matches, the index needs no rewrite. */
   if ((lookup->best_affinity < 20) || (lookup->best_file < 0))
   {
      autoconfig_handle->index_fresh_no_candidate = 1;
      config_file_free(index_conf);
      return NULL;
   }

   /* Open only the winner and verify the claim against the file */
   {
      char index_key[32];
      struct config_entry_list *entry;
      int64_t f_size    = 0;
      int64_t f_len     = 0;
      char *f_buf       = NULL;
      unsigned real_affinity;
      unsigned slots;

      snprintf(index_key, sizeof(index_key), "f%d", lookup->best_file);
      if (     !(entry = config_get_entry(index_conf, index_key))
            || !entry->value
            || !*entry->value)
      {
         config_file_free(index_conf);
         return NULL;
      }
      fill_pathname_join_special(path, dir, entry->value,
            path_size);

      index_key[0] = 's';
      {
         int tmp_int = 0;
         if (config_get_int(index_conf, index_key, &tmp_int))
            f_size = (int64_t)tmp_int;
      }
      config_file_free(index_conf);

      if (     !filestream_read_file(path,
                  (void**)&f_buf, &f_len)
            || !f_buf)
         return NULL;

      /* Size drift: the file changed since indexing */
      if ((f_size > 0) && (f_len != f_size))
      {
         free(f_buf);
         return NULL;
      }

      slots = input_autoconfigure_profile_slots(f_buf, f_len);
      if (!(winner = config_file_new_take_string(f_buf, (size_t)f_len,
            path)))
         return NULL;

      real_affinity = input_autoconfigure_get_config_file_affinity(
            autoconfig_handle, winner,
            autoconfig_handle->device_info.name, false, slots);
      if (real_affinity < lookup->best_affinity)
      {
         /* The index lied (in-place edit): scan in full instead */
         config_file_free(winner);
         return NULL;
      }

      *affinity = real_affinity;
      return winner;
   }
miss:
   if (lookup->dir)
      retro_closedir(lookup->dir);
   lookup->dir = NULL;
   lookup->config = NULL;
   config_file_free(index_conf);
   return NULL;
}

/* How many directory entries one tick will look at.
 *
 * Each is an open, a read and a close - cheap warm, and the dominant
 * cost cold or on slow storage, where it is per-file rather than per
 * byte.  This task runs on the main loop, so the whole listing is not
 * walked in one go. */
#define AUTOCONFIG_SCAN_ENTRIES_PER_TICK 48

static void input_autoconfigure_read_gamepad_db(autoconfig_handle_t *handle);

/* Advance the external scan by one slice.
 *
 * Returns false while there is more to do, in which case the caller
 * returns and is called again on the next tick.  Returns true when the
 * scan is finished, with autoconfig_handle->scan_best holding the best
 * profile found, if any. */
static bool input_autoconfigure_scan_config_files_external(
      autoconfig_handle_t *autoconfig_handle)
{
   unsigned budget = AUTOCONFIG_SCAN_ENTRIES_PER_TICK;
   const unsigned num_dirs = autoconfig_handle->scan_dirs[2] ? 3 : 2;

   while (budget > 0 && autoconfig_handle->scan_dir_idx < num_dirs)
   {
      const char *dir = autoconfig_handle->scan_dirs[autoconfig_handle->scan_dir_idx];
      const char *entry_name;
      /* Index and profile loads each keep their own path. */
      char        config_file_path[PATH_MAX_LENGTH];
      config_file_t *config = NULL;
      unsigned    affinity  = 0;

      if (!autoconfig_handle->scan_rdir && !autoconfig_handle->index_build)
      {
         if (!dir || !*dir || (!autoconfig_handle->lookup.config
                  && !path_is_directory(dir)))
         {
            autoconfig_handle->scan_dir_idx++;
            continue;
         }

         /* Entering a new directory: try its index first.  A
          * verified hit answers the connect with two file
          * operations instead of one open per profile.  Any miss
          * or doubt falls through to the full walk below, which
          * rebuilds the index as it goes. */
         budget--;
         autoconfig_handle->index_fresh_no_candidate = 0;
         autoconfig_handle->index_build_abandoned    = 0;
         if ((config = input_autoconfigure_index_try(
               autoconfig_handle, dir, &affinity, config_file_path,
               sizeof(config_file_path))))
         {
            if (autoconfig_handle->scan_best)
               config_file_free(autoconfig_handle->scan_best);
            autoconfig_handle->scan_best         = config;
            autoconfig_handle->scan_max_affinity = affinity;
            /* Same policy as a scan match: a directory that
             * produced one ends the search. */
            autoconfig_handle->scan_dir_idx      = num_dirs;
            break;
         }

         if (autoconfig_handle->lookup.config)
            return false; /* Resume the open index on the next tick. */
         if (!(autoconfig_handle->scan_rdir = retro_opendir(dir)))
         {
            autoconfig_handle->scan_dir_idx++;
            continue;
         }
      }

      if (!autoconfig_handle->scan_rdir || !retro_readdir(autoconfig_handle->scan_rdir))
      {
         if (autoconfig_handle->scan_rdir)
         {
            retro_closedir(autoconfig_handle->scan_rdir);
            autoconfig_handle->scan_rdir = NULL;
         }
         if (!input_autoconfigure_index_write(autoconfig_handle, dir,
                  config_file_path, sizeof(config_file_path)))
            return false;
         autoconfig_handle->scan_dir_idx++;
         /* A directory that produced a match ends the search; the
          * later directory is only a fallback. */
         if (!autoconfig_handle->scan_best && autoconfig_handle->gamepad_db_dir)
         {
            /* A local database miss must still allow the AppImage fallback. */
            input_autoconfigure_read_gamepad_db(autoconfig_handle);
            autoconfig_handle->gamepad_db_dir = NULL;
         }
         if (autoconfig_handle->scan_best)
            autoconfig_handle->scan_dir_idx = num_dirs;
         continue;
      }

      budget--;

      entry_name = retro_dirent_get_name(autoconfig_handle->scan_rdir);
      /* Only probe databases in the active driver's own directory. */
      if (autoconfig_handle->scan_dir_idx > 0 && entry_name &&
            string_is_equal(entry_name, GAMEPAD_DB_FILE))
      {
         autoconfig_handle->gamepad_db_dir = dir;
         continue;
      }
      if (     (!entry_name || !*entry_name)
            || !string_is_equal_noncase(
                  path_get_extension(entry_name), "cfg"))
         continue;

      fill_pathname_join_special(config_file_path,
            dir, entry_name,
            sizeof(config_file_path));

      /* Read and parse every profile.  An earlier revision skipped
       * parsing files a raw-buffer prefilter rejected; the index
       * rebuild needs every file's identity tuples regardless, the
       * bytes are already in memory either way, and a parse costs
       * microseconds against the milliseconds the read itself costs
       * cold.  Ranking parsed values also retires the prefilter's
       * substring heuristics, which were a standing source of
       * false-negative encodings. */
      {
         bool     collect;
         unsigned slots;
         int64_t  buf_len = 0;
         char    *buf     = NULL;

         if (!filestream_read_file(config_file_path,
                  (void**)&buf, &buf_len) || !buf)
            continue;

         slots = input_autoconfigure_profile_slots(buf, buf_len);
         if (!(config = config_file_new_take_string(buf, (size_t)buf_len,
               config_file_path)))
            continue;

         collect = autoconfig_handle->scan_dir_idx != 2
               && !autoconfig_handle->index_fresh_no_candidate
               && input_autoconfigure_index_begin(autoconfig_handle,
               entry_name, buf_len);
         affinity = input_autoconfigure_get_config_file_affinity(
               autoconfig_handle, config, autoconfig_handle->device_info.name,
               collect, slots);
      }

      if (affinity > autoconfig_handle->scan_max_affinity)
      {
         if (autoconfig_handle->scan_best)
            config_file_free(autoconfig_handle->scan_best);

         autoconfig_handle->scan_best         = config;
         config                               = NULL;
         autoconfig_handle->scan_max_affinity = affinity;

         /* A vendor, product and physical location match is as good
          * as it gets; nothing later can beat it.  The partial
          * tuple collection is discarded rather than written - a
          * device this profile fits will hit the >= 60 early exit
          * with or without an index, so rebuilding is left to a
          * connect that walks the whole directory. */
         if (affinity >= 60)
         {
            retro_closedir(autoconfig_handle->scan_rdir);
            autoconfig_handle->scan_rdir    = NULL;
            if (autoconfig_handle->index_build)
            {
               config_file_free(autoconfig_handle->index_build);
               autoconfig_handle->index_build       = NULL;
               autoconfig_handle->index_build_count = 0;
            }
            autoconfig_handle->scan_dir_idx = num_dirs;
            break;
         }
         if (autoconfig_handle->index_fresh_no_candidate && affinity >= 20)
         {
            /* Restart collection at the first contradiction. Retain the
             * winner on ties and finish the original walk if reopen fails. */
            struct RDIR *restart = retro_opendir(dir);
            if (restart)
            {
               retro_closedir(autoconfig_handle->scan_rdir);
               autoconfig_handle->scan_rdir = restart;
               autoconfig_handle->index_fresh_no_candidate = 0;
            }
         }
      }
      else
      {
         config_file_free(config);
         config = NULL;
      }
   }

   if (autoconfig_handle->scan_dir_idx < num_dirs)
      return false;                        /* resume on the next tick */

   if (autoconfig_handle->scan_best)
   {
      /* Not a bare assignment: this attaches the file, records its
       * name, and reads the display name for whichever alternative
       * matched - which is the digit the affinity carries in its
       * units place. */
      input_autoconfigure_set_config_file(autoconfig_handle,
            autoconfig_handle->scan_best,
            autoconfig_handle->scan_max_affinity % 10);
      autoconfig_handle->scan_best = NULL;
   }

   RARCH_DBG("[Autoconf] Config files scanned: driver \"%s\", name \"%s\" (%04x/%04x), phys \"%s\", affinity %d.\n",
         autoconfig_handle->device_info.joypad_driver,
         autoconfig_handle->device_info.name,
         autoconfig_handle->device_info.vid,
         autoconfig_handle->device_info.pid,
         autoconfig_handle->device_info.phys,
         autoconfig_handle->scan_max_affinity);

   return true;
}

static void input_autoconfigure_visit_gamepad(void *userdata,
      char *record, size_t size)
{
   autoconfig_handle_t *handle = (autoconfig_handle_t*)userdata;
   char *sep = (char*)memchr(record, '\0', size);
   config_file_t *config;
   unsigned affinity;
   if (!sep || sep == record || sep + 1 >= record + size)
      return;
   if (!(config = config_file_new_from_string(sep + 1, record)))
      return;
   affinity = input_autoconfigure_get_config_file_affinity(handle, config,
         handle->device_info.name, false, 0x3ff);
   if (affinity > handle->scan_max_affinity)
   {
      if (handle->scan_best)
         config_file_free(handle->scan_best);
      handle->scan_best         = config;
      handle->scan_max_affinity = affinity;
   }
   else
      config_file_free(config);
}

static void input_autoconfigure_read_gamepad_db(autoconfig_handle_t *handle)
{
   char path[PATH_MAX_LENGTH];
   RFILE *file;
   int64_t len;
   uint8_t *data;

   fill_pathname_join_special(path, handle->gamepad_db_dir,
         GAMEPAD_DB_FILE, sizeof(path));
   file = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
   if (!file)
      return;
   len = filestream_get_size(file);
   if (len >= 8 && len <= GAMEPAD_DB_LIMIT && (data = (uint8_t*)malloc((size_t)len)))
   {
      if (filestream_read(file, data, len) == len &&
            !gamepad_db_visit(data, (size_t)len, handle->device_info.name,
               handle->device_info.vid, handle->device_info.pid,
               input_autoconfigure_visit_gamepad, handle))
      {
         /* A truncated database must not leave a partial winner. */
         if (handle->scan_best)
            config_file_free(handle->scan_best);
         handle->scan_best = NULL;
         handle->scan_max_affinity = 0;
      }
      free(data);
   }
   filestream_close(file);
}

static void input_autoconfigure_scan_gamepad_profiles(autoconfig_handle_t *handle)
{
   if (handle->autoconfig_file)
      return;
#ifdef ANDROID
   if (!handle->scan_best && string_is_equal(
            handle->device_info.joypad_driver, "android"))
      android_input_gamepad_profiles(handle->device_info.name,
            handle->device_info.vid, handle->device_info.pid,
            input_autoconfigure_visit_gamepad, handle);
#endif
   if (handle->scan_best)
   {
      input_autoconfigure_set_config_file(handle, handle->scan_best,
            handle->scan_max_affinity % 10);
      handle->scan_best = NULL;
   }
}

static bool input_autoconfigure_scan_config_files_internal(
      autoconfig_handle_t *autoconfig_handle, const char *match_name)
{
   const struct input_builtin_autoconf *profile;

   /* Built-ins match a verified driver layout or a single device identity.
    * The definition supplies both the lookup fields and the config text. */
   for (profile = input_builtin_autoconfs; profile->text; profile++)
   {
      config_file_t *config;
      char *buf;
      if (profile->layout != INPUT_LAYOUT_NONE)
      {
         if (profile->layout != autoconfig_handle->layout)
            continue;
      }
      else if (!input_autoconfigure_tuple_affinity(autoconfig_handle,
               profile->vid, profile->pid,
               profile->name && string_is_equal(profile->name, match_name),
               NULL, 0))
         continue;

      /* The parser mutates and adopts this copy. */
      if (!(buf = (char*)malloc(profile->size)))
         continue;
      memcpy(buf, profile->text, profile->size);
      if (!(config = config_file_new_take_string(buf, profile->size - 1, NULL)))
         continue;
#ifdef ANDROID
      autoconfig_handle->android_gamepad_fallback = profile->name
            && string_is_equal(profile->name, "Android Gamepad")
            && string_is_equal(autoconfig_handle->device_info.joypad_driver, "android");
#endif
      input_autoconfigure_set_config_file(autoconfig_handle, config, 0);
      return true;
   }
   return false;
}

/* Reallocate the automatically assigned player <-> port mapping if needed.
 * Objectives:
 * - if there is reservation for the device, assign it to the reserved player
 * - when assigning a new device to a reserved port, move the previous entry
 *      to first free slot if it was occupied
 * - use first free player port by default for new entries (overriding saved
 *      input_joypad_index, as it can
 *      get quite messy if reservations are done, due to the swaps above)
 * - do not consider "reserved" ports free
 * - if there is no reservation, do not change anything
 *      (not even the assignment to first free player port)
 */
static void reallocate_leading_ports(
      const uint8_t *leader,
      unsigned detected_port,
      unsigned int vendor_id,
      unsigned int product_id,
      const char *device_name,
      const char *device_display_name)
{
   int player;
   unsigned prev_assigned_player_slots[MAX_USERS];
   unsigned holder;
   unsigned first_free_player_slot        = MAX_USERS + 1;
   bool device_has_reserved_slot          = false;
   bool no_reservation_at_all             = true;
   settings_t *settings                   = config_get_ptr();

   if (detected_port >= MAX_USERS)
      return;

   /* MAX_USERS marks a pad index that no player is mapped to. Zero
    * initialising this would instead claim such pads for player 1,
    * making the reassignment below write to an unrelated slot. */
   for (player = 0; player < MAX_USERS; player++)
      prev_assigned_player_slots[player] = MAX_USERS;

   for (player = 0; player < MAX_USERS; player++)
   {
      /* a port sharing a lower port's pad goes where that one goes */
      if (leader[player] != player)
         continue;
      if (     first_free_player_slot > MAX_USERS
            && (detected_port == settings->uints.input_joypad_index[player]
            || !input_config_get_device_name(settings->uints.input_joypad_index[player]))
            && settings->uints.input_device_reservation_type[player]
            != INPUT_DEVICE_RESERVATION_RESERVED)
      {
         first_free_player_slot = player;
         RARCH_DBG("[Autoconf] First unconfigured / unreserved player is %d.\n",
                   player+1);
      }
      prev_assigned_player_slots[settings->uints.input_joypad_index[player]] = player;
      if (settings->uints.input_device_reservation_type[player] != INPUT_DEVICE_RESERVATION_NONE)
         no_reservation_at_all = false;
   }
   /* 'input_max_users' is a count, so a slot index equal to it is
    * already out of range; assigning a pad there leaves the device
    * mapped to a disabled player and silently unusable. */
   if (first_free_player_slot >= settings->uints.input_max_users)
   {
      RARCH_ERR("[Autoconf] No free and unreserved player slots found for adding new device"
            " \"%s\"! Detected port %d, max_users: %d, first free slot %d.\n",
            device_name, detected_port,
            settings->uints.input_max_users,
            first_free_player_slot+1);
      if (prev_assigned_player_slots[detected_port] < MAX_USERS)
         RARCH_WARN("[Autoconf] Leaving detected player slot in place: %d.\n",
               prev_assigned_player_slots[detected_port]);
      return;
   }

   /* With ports sharing a pad, a pad can arrive where no port is.
    * Then nobody is displaced: the port taking it just takes it. */
   holder = prev_assigned_player_slots[detected_port];

   for (player = 0; player < MAX_USERS; player++)
   {
      const char *settings_value = settings->arrays.input_reserved_devices[player];

      if (     leader[player] == player
            && settings->uints.input_device_reservation_type[player] != INPUT_DEVICE_RESERVATION_NONE
            && *settings_value)
      {
         unsigned long parsed_vid;
         unsigned long parsed_pid;
         bool by_id;

         RARCH_DBG("[Autoconf] Examining reserved device for player %d "
                   "type %d: \"%s\" against \"%04x:%04x\".\n",
                   player+1,
                   settings->uints.input_device_reservation_type[player],
                   settings_value, vendor_id, product_id);

         by_id = input_config_parse_vid_pid(settings_value,
               &parsed_vid, &parsed_pid, NULL);
         if (by_id)
            device_has_reserved_slot = vendor_id == parsed_vid
                                    && product_id == parsed_pid;
         else
            device_has_reserved_slot =
                  string_is_equal(device_name, settings_value)
               || string_is_equal(device_display_name, settings_value);

         if (device_has_reserved_slot)
         {
            unsigned prev_assigned_port = settings->uints.input_joypad_index[player];
            const char *a = input_config_get_device_name(prev_assigned_port);
            if (     detected_port != prev_assigned_port
                  && a && *a
                  && (by_id
                     ? (   parsed_vid == input_config_get_device_vid(prev_assigned_port)
                        && parsed_pid == input_config_get_device_pid(prev_assigned_port))
                     : string_is_equal(a, settings_value)))
            {
               RARCH_DBG("[Autoconf] Same type of device already took this slot, continuing search...\n");
               device_has_reserved_slot = false;
            }
            else
            {
               RARCH_DBG("[Autoconf] Reserved device matched.\n");
               break;
            }
         }
      }
   }

   if (device_has_reserved_slot)
   {
      unsigned prev_assigned_port = settings->uints.input_joypad_index[player];
      if (detected_port != prev_assigned_port)
      {
         RARCH_LOG("[Autoconf] Device \"%s\" (%x:%x) is reserved "
                   "for player %d, updating.\n",
                   device_name, vendor_id, product_id, player+1);

         /* todo: fix the pushed info message */
         settings->uints.input_joypad_index[player] = detected_port;

         if (holder < MAX_USERS)
         {
            RARCH_LOG("[Autoconf] Preferred slot was taken earlier by "
                      "\"%s\", reassigning that to %d.\n",
                       input_config_get_device_name(prev_assigned_port),
                       holder+1);
            settings->uints.input_joypad_index[holder] = prev_assigned_port;
            if (input_config_get_device_name(prev_assigned_port))
            {
               unsigned prev_assigned_port_l2 = settings->uints.input_joypad_index[first_free_player_slot];

               RARCH_LOG("[Autoconf] 2nd level reassignment, moving "
                         "previously assigned port %d to first free player %d.\n",
                         prev_assigned_port_l2, first_free_player_slot+1);
               settings->uints.input_joypad_index[holder]                 = prev_assigned_port_l2;
               settings->uints.input_joypad_index[first_free_player_slot] = prev_assigned_port;
            }
         }
      }
      else
      {
         RARCH_DBG("[Autoconf] Device \"%s\" (%x:%x) is reserved for "
                   "player %d, same as default assignment.\n",
                   device_name, vendor_id, product_id, player+1);
      }
   }
   else
   {
      unsigned prev_assigned_port;

      RARCH_DBG("[Autoconf] Device \"%s\" (%x:%x) is not reserved for "
            "any player slot.\n",
            device_name, vendor_id, product_id);
      if (   no_reservation_at_all
            || holder == first_free_player_slot)
         return;

      prev_assigned_port = settings->uints.input_joypad_index[first_free_player_slot];
      settings->uints.input_joypad_index[first_free_player_slot] = detected_port;
      if (holder < MAX_USERS)
         settings->uints.input_joypad_index[holder] = prev_assigned_port;
      RARCH_DBG("[Autoconf] Earlier free player slot found, "
            "reassigning to player %d.\n",
            first_free_player_slot+1);
   }
}

static void reallocate_port_if_needed(
      unsigned detected_port,
      unsigned int vendor_id,
      unsigned int product_id,
      const char *device_name,
      const char *device_display_name,
      bool connect)
{
   uint8_t leader[MAX_USERS];
   bool runtime;

   if (detected_port >= MAX_USERS)
      return;
   input_config_sanitize_joypad_indices();
   /* placed by Plays As, else as the reservations place it */
   if (input_config_plays_as_place(detected_port, connect))
      return;
   runtime = input_driver_ports_runtime();
   input_config_shared_ports(leader);
   reallocate_leading_ports(leader, detected_port, vendor_id, product_id,
         device_name, device_display_name);
   input_config_follow_shared_ports(leader);
   /* placed over runtime moves, the reservation's are runtime too */
   if (runtime)
      input_driver_ports_runtime_moved();
}

/* Only what a Player, Max Users or override change moves is placed
 * again, as its connect placed it: no other controller moves into a
 * port emptied since. No driver restarts; the headset's hands follow
 * on the next poll. */
static void input_autoconfigure_place_again(const uint8_t *again)
{
   unsigned s;
   for (s = 0; s < MAX_USERS; s++)
   {
      const char *name = input_config_get_device_name(s);
      if (!again[s] || !name)
         continue;
      reallocate_port_if_needed(s,
            input_config_get_device_vid(s),
            input_config_get_device_pid(s),
            name,
            input_config_get_device_display_name(s), false);
   }
   /* the ports may have changed controllers: their deadzones with them,
    * and the hotkeys a sharer reads by its controller */
   input_driver_deadzones_refresh();
   input_config_binds_changed();
}

void input_autoconfigure_reallocate_ports(unsigned slot)
{
   uint8_t again[MAX_USERS];

   if (slot < MAX_USERS)
   {
      memset(again, 0, sizeof(again));
      again[slot] = 1;
   }
   else
      input_config_plays_as_max_users_changed(again);
   input_autoconfigure_place_again(again);
}

void input_autoconfigure_plays_as_reread(const uint8_t *before)
{
   uint8_t again[MAX_USERS];
   input_config_plays_as_reread(before, again);
   input_autoconfigure_place_again(again);
}

#ifdef HAVE_MENU
/* Settings > Input > Controllers, Port N Controls > Controllers and the
 * Quick Menu's Port N Controls have rows for controllers: if shown,
 * the list is made again. */
static void input_autoconfigure_refresh_controllers(void)
{
   const char *menu_label = NULL;
   menu_entries_get_last_stack(NULL, &menu_label, NULL, NULL, NULL);
   if (     string_is_equal(menu_label,
               MENU_ENUM_LABEL_DEFERRED_INPUT_CONTROLLERS_LIST_STR)
         || string_is_equal(menu_label,
               MENU_ENUM_LABEL_DEFERRED_INPUT_PORT_CONTROLLERS_LIST_STR)
         || string_is_equal(menu_label,
               MENU_ENUM_LABEL_DEFERRED_REMAPPINGS_PORT_LIST_STR))
      menu_state_get_ptr()->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                                   | MENU_ST_FLAG_PREVENT_POPULATE;
}
#endif

/*************************/
/* Autoconfigure Connect */
/*************************/

static void cb_input_autoconfigure_connect(
      retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   unsigned port;
   autoconfig_handle_t *autoconfig_handle = NULL;

   if (!task)
      return;

   if (!(autoconfig_handle = (autoconfig_handle_t*)task->state))
      return;

   /* A newer connect or disconnect was queued for this port while
    * this one ran; that one owns the port's state */
   if (!autoconfig_handle_is_current(&autoconfig_handle->event))
      return;

   /* Use local copy of port index for brevity... */
   port = autoconfig_handle->event.port;

   /* We perform the actual 'connect' in this
    * callback, to ensure it occurs on the main
    * thread */

   /* Copy task handle parameters into global
    * state objects:
    * > Name */
   if (*autoconfig_handle->device_info.name)
      input_config_set_device_name(port,
            autoconfig_handle->device_info.name);
   else
      input_config_clear_device_name(port);

   /* > Display name */
   if (*autoconfig_handle->device_info.display_name)
      input_config_set_device_display_name(port,
            autoconfig_handle->device_info.display_name);
   else if (*autoconfig_handle->device_info.name)
      input_config_set_device_display_name(port,
            autoconfig_handle->device_info.name);
   else
      input_config_clear_device_display_name(port);

   /* > Driver */
   if (*autoconfig_handle->device_info.joypad_driver)
      input_config_set_device_joypad_driver(port,
            autoconfig_handle->device_info.joypad_driver);
   else
      input_config_clear_device_joypad_driver(port);

   /* > Physical location
    * Retained so that a later reconnect can offer it to the profile
    * scan again; drivers that report none clear it. */
   input_config_set_device_phys(port,
         autoconfig_handle->device_info.phys);
   input_config_set_device_ident(port, autoconfig_handle->device_info.ident,
         autoconfig_handle->device_info.tag);

   /* > VID/PID */
   input_config_set_device_vid(port, autoconfig_handle->device_info.vid);
   input_config_set_device_pid(port, autoconfig_handle->device_info.pid);

   /* > The controller's own deadzones: none where its profile has none */
   input_config_set_device_deadzones(port,
         autoconfig_handle->device_info.deadzone[0]
            ? (float)(autoconfig_handle->device_info.deadzone[0] - 1) * 0.01f : -1.0f,
         autoconfig_handle->device_info.deadzone[1]
            ? (float)(autoconfig_handle->device_info.deadzone[1] - 1) * 0.01f : -1.0f);

   if (*autoconfig_handle->device_info.config_name)
      input_config_set_device_config_name(port,
            autoconfig_handle->device_info.config_name);
   else
      input_config_set_device_config_name(port,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NOT_AVAILABLE));

   /* > Auto-configured state */
   input_config_set_device_autoconfigured(port,
         autoconfig_handle->device_info.autoconfigured);

   /* Reset any existing binds */
   input_config_reset_autoconfig_binds(port);

   /* If an autoconfig file is available, load its
    * bind mappings */
   if (autoconfig_handle->device_info.autoconfigured)
   {
#ifdef ANDROID
      if (autoconfig_handle->android_gamepad_fallback)
         android_input_configure_gamepad(port, autoconfig_handle->autoconfig_file);
#endif
      input_config_set_autoconfig_binds(port,
            autoconfig_handle->autoconfig_file);
   }

#ifdef HAVE_CONFIGFILE
   /* 'Sort Remaps by Gamepad' must reload remaps after
    * controller detection, because controller name
    * does not exist yet at core init when launched from CLI */
   if (!retroarch_ctl(RARCH_CTL_IS_DUMMY_CORE, NULL))
   {
      settings_t *settings = config_get_ptr();

      if (     settings->bools.auto_remaps_enable
            && settings->bools.input_remap_sort_by_controller_enable)
      {
         runloop_state_t *runloop_st = runloop_state_get_ptr();
         unsigned devices[MAX_USERS];
         unsigned ports[MAX_USERS];

         memcpy(devices, settings->uints.input_libretro_device, sizeof(devices));
         memcpy(ports,   settings->uints.input_remap_ports,     sizeof(ports));

         /* The core was told the device types before this remap was
          * found: tell it again if the remap has changed them */
         if (     config_load_remap(settings->paths.directory_input_remapping, &runloop_st->system)
               && (   memcmp(devices, settings->uints.input_libretro_device, sizeof(devices))
                   || memcmp(ports,   settings->uints.input_remap_ports,     sizeof(ports))))
            command_event(CMD_EVENT_CONTROLLER_INIT, NULL);
      }
   }
#endif

   reallocate_port_if_needed(port,autoconfig_handle->device_info.vid,
         autoconfig_handle->device_info.pid,
         autoconfig_handle->device_info.name,
         autoconfig_handle->device_info.display_name,
         !(autoconfig_handle->flags & AUTOCONF_FLAG_RECONNECT));
   /* the ports may have changed controllers: their deadzones with them */
   input_driver_deadzones_refresh();

   /* The registry learns of the controller here, where the connect
    * is applied, so it changes with the device table and on the main
    * thread. */
   input_driver_registry_connect(port,
         autoconfig_handle->device_info.joypad_driver,
         autoconfig_handle->device_info.name,
         autoconfig_handle->device_info.phys,
         autoconfig_handle->device_info.vid,
         autoconfig_handle->device_info.pid);
#ifdef HAVE_MENU
   input_autoconfigure_refresh_controllers();
#endif
}

static void input_autoconfigure_connect_handler(retro_task_t *task)
{
   char task_title[NAME_MAX_LENGTH + 16];
   autoconfig_handle_t *autoconfig_handle = NULL;
   bool match_found                       = false;
   const char *device_display_name        = NULL;

   task_title[0] = '\0';

   if (!task)
      return;

   autoconfig_handle = (autoconfig_handle_t*)task->state;

   if (   !autoconfig_handle
       || !*autoconfig_handle->device_info.name
       || !(autoconfig_handle->flags & AUTOCONF_FLAG_AUTOCONFIG_ENABLED))
   {
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
      return;
   }

   /* Finish the sliced external scan first. User profiles take
    * precedence over packaged mappings and generic fallbacks. */
   if (!autoconfig_handle->scan_done)
   {
      if (!input_autoconfigure_scan_config_files_external(autoconfig_handle))
         return;
      input_autoconfigure_scan_gamepad_profiles(autoconfig_handle);
      autoconfig_handle->scan_done = 1;
   }

   if (!(match_found = (autoconfig_handle->autoconfig_file != NULL)))
      match_found = input_autoconfigure_scan_config_files_internal(
            autoconfig_handle, autoconfig_handle->device_info.name);

   /* If no match was found, attempt to use
    * fallback mapping
    * > Only enabled for certain drivers */
   if (!match_found)
   {
      const char *fallback_device_name = NULL;

      /* Preset fallback device names - must match
       * those set in 'input_autodetect_builtin.c' */
      if (string_is_equal(autoconfig_handle->device_info.joypad_driver,
            "android"))
         fallback_device_name = "Android Gamepad";
      else if (string_is_equal(autoconfig_handle->device_info.joypad_driver,
            "xinput"))
         fallback_device_name = "XInput Controller";
      else if (string_is_equal(autoconfig_handle->device_info.joypad_driver,
            "sdl2"))
         fallback_device_name = "Standard Gamepad";
      else if (string_is_equal(autoconfig_handle->device_info.joypad_driver,
            "sdl3"))
      {
         /* a PS3 controller: the same, and its pressure axes */
         if (     autoconfig_handle->device_info.vid == 0x054c
               && autoconfig_handle->device_info.pid == 0x0268)
            fallback_device_name = "SDL3 PS3 Gamepad";
         else
            fallback_device_name = "Gamepad";
      }
#ifdef HAVE_TEST_DRIVERS
      else if (string_is_equal(autoconfig_handle->device_info.joypad_driver,
            "test"))
         fallback_device_name = "Test Gamepad";
#endif
      if (   (fallback_device_name && *fallback_device_name)
          && !string_is_equal(autoconfig_handle->device_info.name,
               fallback_device_name))
      {
         bool fallback_matched = input_autoconfigure_scan_config_files_internal(
               autoconfig_handle, fallback_device_name);

         if (fallback_matched && (autoconfig_handle->flags & AUTOCONF_FLAG_HAS_STANDARD_MAPPING))
            match_found = true;
      }
   }

   /* Get display name for task status message */
   device_display_name = autoconfig_handle->device_info.display_name;
   if (!device_display_name || !*device_display_name)
      device_display_name = autoconfig_handle->device_info.name;
   if (!device_display_name || !*device_display_name)
      device_display_name = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NOT_AVAILABLE);

   /* Generate task status message
    * > Note that 'connection successful' messages
    *   may be suppressed, but error messages are
    *   always shown */
   task->style = TASK_STYLE_NEGATIVE;
   if (autoconfig_handle->device_info.autoconfigured)
   {
      /* Successful addition style */
      task->style = TASK_STYLE_POSITIVE;

      if (match_found)
      {
         /* A valid autoconfig was applied */
         if (!(autoconfig_handle->flags & AUTOCONF_FLAG_SUPPRESS_NOTIFICATIONS))
            snprintf(task_title, sizeof(task_title),
                  msg_hash_to_str(MSG_DEVICE_CONFIGURED_IN_PORT_NR),
                  device_display_name,
                  autoconfig_handle->event.port + 1);
      }
      /* Device is autoconfigured, but a (most likely
       * incorrect) fallback definition was used... */
      else if (!(autoconfig_handle->flags & AUTOCONF_FLAG_SUPPRESS_FAILURE_NOTIF))
         snprintf(task_title, sizeof(task_title),
                  msg_hash_to_str(MSG_DEVICE_NOT_CONFIGURED_FALLBACK_NR),
                  device_display_name,
                  autoconfig_handle->device_info.vid,
                  autoconfig_handle->device_info.pid);
   }
   /* Autoconfig failed */
   else if (!(autoconfig_handle->flags & AUTOCONF_FLAG_SUPPRESS_FAILURE_NOTIF))
         snprintf(task_title, sizeof(task_title),
                  msg_hash_to_str(MSG_DEVICE_NOT_CONFIGURED_NR),
                  device_display_name,
                  autoconfig_handle->device_info.vid,
                  autoconfig_handle->device_info.pid);

#ifdef HAVE_WINUSB_BIND
   /* A DualShock 3 that Windows' own driver has: it cannot be started
    * there, whatever its profile says, until it is moved to WinUSB */
   if (     winusb_bind_is_ds3(autoconfig_handle->device_info.vid,
               autoconfig_handle->device_info.pid)
         && !string_is_equal(autoconfig_handle->device_info.joypad_driver,
               "hid"))
   {
      task->style = TASK_STYLE_NEGATIVE;
      snprintf(task_title, sizeof(task_title),
            msg_hash_to_str(MSG_INPUT_DS3_NEEDS_ENABLING),
            device_display_name, autoconfig_handle->event.port + 1);
   }
#endif

   /* Update task title, unless a driver's report replaced this
    * reconnect: that one shows its own */
   task_free_title(task);
   if (     *task_title
         && autoconfig_handle->event.seq != (unsigned)retro_atomic_load_acquire_int(
               &autoconfig_port_replaced[autoconfig_handle->event.port]))
   {
      task_set_title(task, strdup(task_title));
      RARCH_LOG("[Autoconf] %s.\n", task_title);
   }

   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

/* A connect or disconnect reported on another thread, copied for the
 * main thread.  There the queue is searched exactly, which another
 * thread's task_queue_find() is not, and settings and the port's
 * state are read where they are written. */
typedef struct
{
   char    *name;
   char    *display_name;
   char    *phys;
   char    *driver;
   unsigned port;
   unsigned vid;
   unsigned pid;
   uint32_t name_hash;
   uint32_t ident;
   char     tag[INPUT_PAD_TAG_LEN + 1];
   uint8_t  flags;
   uint8_t  is_connect;
} autoconfig_handoff_t;

/* input_device_info_t's tag holds a whole one: fails to compile if not */
typedef char input_device_info_tag_fits[
   (sizeof(((input_device_info_t*)0)->tag) == INPUT_PAD_TAG_LEN + 1) ? 1 : -1];

static bool input_autoconfigure_connect_main(const char *name, uint32_t name_hash,
      const char *display_name, const char *phys, const char *driver,
      unsigned port, unsigned vid, unsigned pid, uint8_t flags,
      uint32_t ident, const char *tag);
static bool input_autoconfigure_disconnect_main(unsigned port,
      const char *name);

static void input_autoconfigure_handoff_handler(retro_task_t *task)
{
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

/* In the callback, not the handler: the unthreaded queue's find does
 * not see the tasks its gather has taken off to run.  A main-thread
 * task's callbacks come in push order. */
static void cb_input_autoconfigure_handoff(retro_task_t *task,
      void *task_data, void *user_data, const char *err)
{
   autoconfig_handoff_t *handoff = (autoconfig_handoff_t*)task->state;

   if (!handoff || (task_get_flags(task) & RETRO_TASK_FLG_CANCELLED))
      return;
   if (handoff->is_connect)
      input_autoconfigure_connect_main(handoff->name, handoff->name_hash,
            handoff->display_name, handoff->phys, handoff->driver,
            handoff->port, handoff->vid, handoff->pid, handoff->flags,
            handoff->ident, handoff->tag);
   else
      input_autoconfigure_disconnect_main(handoff->port, handoff->name);
}

static bool autoconfig_handoff_measure(const char *s, size_t capacity, size_t *len,
      size_t *total)
{
   *len = (s && *s) ? strlen(s) + 1 : 0;
   if (*len > capacity)
      *len = capacity;
   if (*len > (size_t)-1 - *total)
      return false;
   *total += *len;
   return true;
}

static char *autoconfig_handoff_store(char **next, const char *s, size_t len)
{
   char *dst = *next;
   if (!len)
      return NULL;
   memcpy(dst, s, len - 1);
   dst[len - 1] = '\0';
   *next += len;
   return dst;
}

/* True once queued; the main thread decides what it does. */
static bool input_autoconfigure_handoff(bool is_connect, uint32_t name_hash,
      const char *name, const char *display_name, const char *phys,
      const char *driver, unsigned port, unsigned vid, unsigned pid,
      uint8_t flags, uint32_t ident, const char *tag)
{
   retro_task_t *task;
   autoconfig_handoff_t *handoff;
   size_t total = sizeof(*handoff);
   size_t name_len, display_len, phys_len, driver_len;
   char *next;

   /* The hash covers the full connect name; its stored prefix is enough for the remaining consumers. */
   if (   !autoconfig_handoff_measure(name,
               sizeof(((input_device_info_t*)0)->name),
               &name_len, &total)
       || !autoconfig_handoff_measure(display_name,
               sizeof(((input_device_info_t*)0)->display_name), &display_len, &total)
       || !autoconfig_handoff_measure(phys,
               sizeof(((input_device_info_t*)0)->phys), &phys_len, &total)
       || !autoconfig_handoff_measure(driver,
               sizeof(((input_device_info_t*)0)->joypad_driver), &driver_len, &total))
      return false;
   if (!(task = task_init_with_state(total)))
      return false;
   handoff = (autoconfig_handoff_t*)task->state;

   /* Driver strings can expire before the callback. Keep them in the tail. */
   next = (char*)(handoff + 1);
   handoff->name = autoconfig_handoff_store(&next, name, name_len);
   handoff->display_name = autoconfig_handoff_store(&next, display_name,
         display_len);
   handoff->phys = autoconfig_handoff_store(&next, phys, phys_len);
   handoff->driver = autoconfig_handoff_store(&next, driver, driver_len);
   handoff->port       = port;
   handoff->vid        = vid;
   handoff->pid        = pid;
   handoff->ident      = ident;
   handoff->name_hash  = name_hash;
   handoff->flags      = flags;
   strlcpy(handoff->tag, tag ? tag : "", sizeof(handoff->tag));
   handoff->is_connect = is_connect ? 1 : 0;

   task->handler  = input_autoconfigure_handoff_handler;
   task->callback = cb_input_autoconfigure_handoff;
   task_set_flags(task, RETRO_TASK_FLG_MAIN_THREAD, true);
   task_queue_push(task);
   return true;
}

static void input_autoconfigure_disconnect_handler(retro_task_t *task);

/* Records the newest connect or disconnect still queued for a port.
 * Never reports a match, so task_queue_find() walks every task; the
 * fields it reads are all fixed before the task is queued. */
static bool autoconfigure_port_finder(retro_task_t *task, void *user_data)
{
   const autoconfig_port_event_t *event;
   autoconfig_port_pending_t *pending     = (autoconfig_port_pending_t*)user_data;
   bool is_connect;

   if (!task || !pending)
      return false;

   is_connect = (task->handler == input_autoconfigure_connect_handler);
   if (!is_connect && task->handler != input_autoconfigure_disconnect_handler)
      return false;

   if (!(event = (const autoconfig_port_event_t*)task->state))
      return false;

   if (event->port != pending->port)
      return false;

   if (pending->found && event->seq <= pending->seq)
      return false;

   pending->found      = 1;
   pending->is_connect = is_connect ? 1 : 0;
   pending->seq        = event->seq;
   if (is_connect)
   {
      const autoconfig_handle_t *handle = (const autoconfig_handle_t*)task->state;
      pending->reconnect = (handle->flags & AUTOCONF_FLAG_RECONNECT) ? 1 : 0;
      pending->vid       = handle->device_info.vid;
      pending->pid       = handle->device_info.pid;
      pending->name_hash = handle->name_hash;
   }
   return false;
}

#if defined(HAVE_TEST_DRIVERS) || defined(HAVE_OPENXR)
static bool autoconfigure_any_finder(retro_task_t *task, void *user_data)
{
   return task
      && (   task->handler == input_autoconfigure_connect_handler
          || task->handler == input_autoconfigure_disconnect_handler
          || task->handler == input_autoconfigure_handoff_handler);
}

/* Whether a connect or disconnect on any port has yet to be applied.
 * task_queue_find() reports a task until its callback has run, so
 * 'false' means every port's device table is what the driver last
 * reported.  For the test joypad driver, whose scripted steps run on
 * a frame count that the task queue does not follow, and the headset's
 * controllers, which take a slot no driver has reported. */
bool input_autoconfigure_pending(void)
{
   task_finder_data_t find_data;
   find_data.func     = autoconfigure_any_finder;
   find_data.userdata = NULL;
   return task_queue_find(&find_data);
}
#endif

static bool input_autoconfigure_connect_id(
      const char *name,
      const char *display_name,
      const char *phys,
      const char *driver,
      unsigned port,
      unsigned vid,
      unsigned pid,
      uint8_t flags,
      uint32_t ident,
      const char *tag)
{
   uint32_t name_hash;

   if (port >= MAX_INPUT_DEVICES)
      return false;
   name_hash = djb2_calculate(name ? name : "");
   /* Reported on a driver's own thread. */
   if (!task_is_on_main_thread())
      return input_autoconfigure_handoff(true, name_hash, name, display_name, phys,
            driver, port, vid, pid, flags, ident, tag);
   return input_autoconfigure_connect_main(name, name_hash, display_name, phys,
         driver, port, vid, pid, flags, ident, tag);
}

bool input_autoconfigure_connect(
      const char *name,
      const char *display_name,
      const char *phys,
      const char *driver,
      unsigned port,
      unsigned vid,
      unsigned pid)
{
   return input_autoconfigure_connect_ex(name, display_name, phys,
         driver, port, vid, pid, 0);
}

bool input_autoconfigure_connect_uniq(
      const char *name,
      const char *display_name,
      const char *phys,
      const char *uniq,
      const char *driver,
      unsigned port,
      unsigned vid,
      unsigned pid)
{
   char tag[INPUT_PAD_TAG_LEN + 1];
   uint32_t ident = input_pad_tag_ident(vid, pid, uniq, phys);
   return input_autoconfigure_connect_id(name, display_name, phys,
         driver, port, vid, pid, 0, ident,
         input_pad_tag_text(ident, tag));
}

/**
 * Queues an asynchronous task to autoconfigure a newly connected device.
 *
 * @param name Device name reported by the driver, used for name-based profile matching. May be NULL.
 * @param display_name Human-readable name, or NULL to use the matched profile.
 * @param phys Physical location string (e.g. USB path), or NULL.
 * @param driver Joypad driver identifier (e.g. "sdl3", "udev").
 * @param port Input port to configure (0 .. MAX_INPUT_DEVICES-1).
 * @param vid USB vendor ID, or 0 if unknown.
 * @param pid USB product ID, or 0 if unknown.
 * @param flags An enum autoconfig_handle_flags bitmask seeding the initial state.
 *
 * @return true if the autoconfigure task was queued, false otherwise.
 * @see input_autoconfigure_connect()
 */
bool input_autoconfigure_connect_ex(
      const char *name,
      const char *display_name,
      const char *phys,
      const char *driver,
      unsigned port,
      unsigned vid,
      unsigned pid,
      uint8_t flags)
{
   return input_autoconfigure_connect_id(name, display_name, phys,
         driver, port, vid, pid, flags, 0, NULL);
}

static bool input_autoconfigure_connect_main(
      const char *name, uint32_t name_hash,
      const char *display_name,
      const char *phys,
      const char *driver,
      unsigned port,
      unsigned vid,
      unsigned pid,
      uint8_t flags,
      uint32_t ident,
      const char *tag)
{
   task_finder_data_t find_data;
   autoconfig_port_pending_t pending;
   retro_task_t *task                     = NULL;
   autoconfig_handle_t *autoconfig_handle = NULL;
   size_t base_size                       = 0;
   size_t driver_size                     = 0;
   size_t bundle_size                     = 0;
#if defined(__linux__) && !defined(ANDROID)
   const char *appdir                     = getenv("APPDIR");
#endif
   enum input_autoconfig_layout layout    = INPUT_LAYOUT_NONE;
   bool replaces                          = false;
   settings_t *settings                   = config_get_ptr();
   bool autoconfig_enabled                = settings ?
         settings->bools.input_autodetect_enable : false;
   const char *dir_autoconfig             = settings ?
         settings->paths.directory_autoconfig : NULL;
   bool notification_show_autoconfig      = settings ?
         settings->bools.notification_show_autoconfig : true;
   bool notification_show_autoconfig_fails = settings ?
         settings->bools.notification_show_autoconfig_fails : true;

   if (port >= MAX_INPUT_DEVICES)
      return false;

   /* The same device reported again while its connect is still the
    * newest thing queued for the port changes nothing.  Anything
    * else is queued behind what is pending - a different device, or
    * this one again after a disconnect - and wins when it completes,
    * however long the earlier scan takes. A driver's report is not
    * dropped behind a reconnect either: the reconnect takes no Plays
    * As entry, and a joypad driver restart's report must. */
   memset(&pending, 0, sizeof(pending));
   pending.port       = port;
   find_data.func     = autoconfigure_port_finder;
   find_data.userdata = (void*)&pending;
   task_queue_find(&find_data);

   if (     pending.found
         && pending.is_connect
         && pending.vid       == vid
         && pending.pid       == pid
         && pending.name_hash == name_hash)
   {
      if (!pending.reconnect || (flags & AUTOCONF_FLAG_RECONNECT))
         return false;
      replaces = true;
   }

   if (autoconfig_enabled)
   {
      flags |= AUTOCONF_FLAG_AUTOCONFIG_ENABLED;
      if (driver && string_is_equal(driver, "xinput"))
         flags |= AUTOCONF_FLAG_HAS_STANDARD_MAPPING;
#ifdef HAVE_HID
      if (driver && string_is_equal(driver, "hid"))
         layout = pad_connection_layout(vid, pid, name);
#endif
#ifdef HAVE_DINPUT
      if (driver && string_is_equal(driver, "dinput")
            && dinput_joypad_is_xpad(port))
         layout = INPUT_LAYOUT_DINPUT_XPAD;
#endif
#if defined(__linux__) && !defined(ANDROID)
      if (driver && string_is_equal(driver, "linuxraw") &&
          linuxraw_joypad_is_xpad(port))
         layout = INPUT_LAYOUT_LINUXRAW_XPAD;
#ifdef HAVE_UDEV
      if (driver && string_is_equal(driver, "udev") &&
          udev_joypad_is_xpad(port))
         layout = INPUT_LAYOUT_UDEV_XPAD;
#endif
#endif
   }

   /* Snapshot paths in the handle for the entire asynchronous scan. */
   if (     (flags & AUTOCONF_FLAG_AUTOCONFIG_ENABLED)
         && dir_autoconfig && *dir_autoconfig)
   {
      base_size = strlen(dir_autoconfig) + 1;
      if (driver && *driver)
      {
         /* The base terminator leaves room for the separator. */
         driver_size = base_size + sizeof(autoconfig_handle->device_info.joypad_driver);
         if (driver_size > DIR_MAX_LENGTH)
            driver_size = DIR_MAX_LENGTH;
      }
   }

#if defined(__linux__) && !defined(ANDROID)
   /* AppImage mounts are read-only. Keep profile saves in the configured
    * directory and only consult the bundle after local overrides. */
   if (autoconfig_enabled && appdir && appdir[0] == '/' && driver && *driver)
   {
      bundle_size = strlen(appdir) + sizeof("/usr/share/libretro/autoconfig/")
                  + sizeof(autoconfig_handle->device_info.joypad_driver);
      if (bundle_size > DIR_MAX_LENGTH)
         bundle_size = 0;
   }
#endif
   if (!(task = task_init_with_state(sizeof(*autoconfig_handle)
               + base_size + driver_size + bundle_size)))
      return false;
   autoconfig_handle = (autoconfig_handle_t*)task->state;
   memset(autoconfig_handle, 0, sizeof(*autoconfig_handle));

   autoconfig_handle->event.port                         = port;
   autoconfig_handle->name_hash                    = name_hash;
   autoconfig_handle->device_info.vid              = vid;
   autoconfig_handle->device_info.pid              = pid;
   autoconfig_handle->device_info.name[0]          = '\0';
   autoconfig_handle->device_info.display_name[0]  = '\0';
   autoconfig_handle->device_info.phys[0]          = '\0';
   autoconfig_handle->device_info.config_name[0]   = '\0';
   autoconfig_handle->device_info.joypad_driver[0] = '\0';
   autoconfig_handle->device_info.autoconfigured   = false;
   autoconfig_handle->device_info.name_index       = 0;
   autoconfig_handle->device_info.ident            = ident;
   strlcpy(autoconfig_handle->device_info.tag, tag ? tag : "",
         sizeof(autoconfig_handle->device_info.tag));
   autoconfig_handle->layout                       = layout;
   autoconfig_handle->flags                        = flags;
   if (!notification_show_autoconfig)
      autoconfig_handle->flags |= AUTOCONF_FLAG_SUPPRESS_NOTIFICATIONS;
   if (!notification_show_autoconfig_fails)
      autoconfig_handle->flags |= AUTOCONF_FLAG_SUPPRESS_FAILURE_NOTIF;
   autoconfig_handle->autoconfig_file              = NULL;

   if (name && *name)
      strlcpy(autoconfig_handle->device_info.name, name,
            sizeof(autoconfig_handle->device_info.name));

   if (display_name && *display_name)
      strlcpy(autoconfig_handle->device_info.display_name, display_name,
            sizeof(autoconfig_handle->device_info.display_name));

   if (phys && *phys)
       strlcpy(autoconfig_handle->device_info.phys, phys,
             sizeof(autoconfig_handle->device_info.phys));

   if (driver && *driver)
      strlcpy(autoconfig_handle->device_info.joypad_driver,
            driver, sizeof(autoconfig_handle->device_info.joypad_driver));

   if (base_size)
   {
      char *base = (char*)(autoconfig_handle + 1);
      memcpy(base, dir_autoconfig, base_size);
      autoconfig_handle->scan_dirs[0] = base;
      if (driver_size)
      {
         char *joined = base + base_size;
         fill_pathname_join_special(joined, base,
               autoconfig_handle->device_info.joypad_driver, driver_size);
         autoconfig_handle->scan_dirs[1] = joined;
      }
   }
#if defined(__linux__) && !defined(ANDROID)
   if (bundle_size)
   {
      char *bundle = (char*)(autoconfig_handle + 1) + base_size + driver_size;
      snprintf(bundle, bundle_size, "%s/usr/share/libretro/autoconfig/%s",
            appdir, autoconfig_handle->device_info.joypad_driver);
      autoconfig_handle->scan_dirs[2] = bundle;
   }
#endif

#ifdef HAVE_BLISSBOX
   /* Bliss-Box shenanigans... */
   if (autoconfig_handle->device_info.vid == BLISSBOX_VID)
      input_autoconfigure_blissbox_override_handler(
            (int)autoconfig_handle->device_info.vid,
            (int)autoconfig_handle->device_info.pid,
            autoconfig_handle->device_info.name,
            sizeof(autoconfig_handle->device_info.name));
#endif

   /* If we are reconnecting a device that is already
    * connected and autoconfigured, then there is no need
    * to generate additional 'connection successful'
    * task status messages
    * > Can skip this check if autoconfig notifications
    *   have been disabled by the user */
   if (   !(autoconfig_handle->flags & AUTOCONF_FLAG_SUPPRESS_NOTIFICATIONS)
       && (*autoconfig_handle->device_info.name))
   {
      const char *last_device_name = input_config_get_device_name(port);
      uint16_t last_vid            = input_config_get_device_vid(port);
      uint16_t last_pid            = input_config_get_device_pid(port);
      bool last_autoconfigured     = input_config_get_device_autoconfigured(port);

      if (  (last_device_name && *last_device_name)
          && string_is_equal(autoconfig_handle->device_info.name,
               last_device_name)
          && (autoconfig_handle->device_info.vid == last_vid)
          && (autoconfig_handle->device_info.pid == last_pid)
          && last_autoconfigured)
         autoconfig_handle->flags |= AUTOCONF_FLAG_SUPPRESS_NOTIFICATIONS;
   }

   /* Configure task */
   task->handler  = input_autoconfigure_connect_handler;
   task->title    = NULL;
   task->callback = cb_input_autoconfigure_connect;
   task->cleanup  = input_autoconfigure_free;
   task->flags   &= ~RETRO_TASK_FLG_MUTE;

   if (replaces)
      retro_atomic_store_release_int(&autoconfig_port_replaced[port],
            (int)pending.seq);
   autoconfig_handle->event.seq = (unsigned)retro_atomic_fetch_add_int(
         &autoconfig_port_seq[port], 1) + 1;
   task_queue_push(task);

   return true;
}

/**
 * Re-runs autoconfiguration for a port that already holds a device,
 * using the identity retained for it by the last connect.
 *
 * Profiles are consumed at connect time, so this is what makes a
 * changed profile directory take effect on devices that are already
 * present, without disturbing any driver.
 *
 * The display name is deliberately not carried over: the retained one
 * may have come from the profile that is being replaced, and the
 * hotplug path does not supply one either, so the newly matched
 * profile gets to name the device.
 *
 * @param port Input port to reconfigure (0 .. MAX_INPUT_DEVICES-1).
 *
 * @return true if an autoconfigure task was queued, false otherwise.
 * @see input_autoconfigure_connect()
 */
bool input_autoconfigure_reconnect(unsigned port)
{
   const char *name = input_config_get_device_name(port);

   if (!name || !*name)
      return false;

   return input_autoconfigure_connect_id(
         name,
         NULL,
         input_config_get_device_phys(port),
         input_config_get_device_joypad_driver(port),
         port,
         input_config_get_device_vid(port),
         input_config_get_device_pid(port),
         AUTOCONF_FLAG_RECONNECT,
         input_config_get_device_ident(port),
         input_config_get_device_ident_tag(port));
}

/****************************/
/* Autoconfigure Disconnect */
/****************************/

static void cb_input_autoconfigure_disconnect(
      retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   unsigned port;
   autoconfig_disconnect_t *disconnect = NULL;

   if (!task)
      return;

   if (!(disconnect = (autoconfig_disconnect_t*)task->state))
      return;

   /* A newer connect or disconnect was queued for this port while
    * this one waited; that one owns the port's state */
   if (!autoconfig_handle_is_current(&disconnect->event))
      return;

   /* Use local copy of port index for brevity... */
   port = disconnect->event.port;

   /* We perform the actual 'disconnect' in this
    * callback, to ensure it occurs on the main thread */
   input_config_clear_device_name(port);
   input_config_clear_device_display_name(port);
   input_config_set_device_deadzones(port, -1.0f, -1.0f);
   input_config_clear_device_config_name(port);
   input_config_clear_device_joypad_driver(port);
   input_config_set_device_phys(port, NULL);
   input_config_set_device_ident(port, 0, NULL);
   input_config_set_device_vid(port, 0);
   input_config_set_device_pid(port, 0);
   input_config_set_device_autoconfigured(port, false);
   input_config_reset_autoconfig_binds(port);
   input_config_plays_as_release(port);

   input_driver_registry_disconnect(port);
#ifdef HAVE_MENU
   input_autoconfigure_refresh_controllers();
#endif
}

static void input_autoconfigure_disconnect_handler(retro_task_t *task)
{
   autoconfig_disconnect_t *disconnect = NULL;

   if (!task)
      return;

   if ((disconnect = (autoconfig_disconnect_t*)task->state))
   {
      char task_title[NAME_MAX_LENGTH + 16];
      const char *device_display_name = NULL;
      /* Removal style */
      task->style = TASK_STYLE_NEGATIVE;

      /* Get display name for task status message */
      device_display_name = (const char*)(disconnect + 1);
      if (!*device_display_name)
         device_display_name = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NOT_AVAILABLE);

      /* Set task title */
      snprintf(task_title, sizeof(task_title),
            msg_hash_to_str(MSG_DEVICE_DISCONNECTED_FROM_PORT_NR),
            device_display_name,
            disconnect->event.port + 1);

      task_free_title(task);
      if (disconnect->notify)
         task_set_title(task, strdup(task_title));
      if (*task_title)
         RARCH_LOG("[Autoconf] %s.\n", task_title);
   }

   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

/* Note: There is no real need for autoconfigure
 * 'disconnect' to be a task - we are merely setting
 * a handful of variables. However:
 * - Making it a task means we can call
 *   input_autoconfigure_disconnect() on any thread
 *   thread, and defer the global state changes until
 *   the task queue is handled on the *main* thread
 * - By using a task for both 'connect' and 'disconnect',
 *   we ensure uniformity of OSD status messages */
bool input_autoconfigure_disconnect(unsigned port, const char *name)
{
   if (port >= MAX_INPUT_DEVICES)
      return false;
   if (!task_is_on_main_thread())
      return input_autoconfigure_handoff(false, 0, name, NULL, NULL, NULL,
            port, 0, 0, 0, 0, NULL);
   return input_autoconfigure_disconnect_main(port, name);
}

static bool input_autoconfigure_disconnect_main(unsigned port,
      const char *name)
{
   task_finder_data_t find_data;
   autoconfig_port_pending_t pending;
   retro_task_t *task                     = NULL;
   autoconfig_disconnect_t *disconnect = NULL;
   const char *display_name;
   size_t name_len;
   char *saved_name;
   settings_t *settings                   = config_get_ptr();
   bool notification_show_autoconfig      = settings ? settings->bools.notification_show_autoconfig : true;
   bool pause_on_disconnect               = settings ? settings->bools.pause_on_disconnect : true;
   bool menu_pause_libretro               = settings ? settings->bools.menu_pause_libretro : false;
   bool core_is_running                   = (runloop_state_get_ptr()->flags & RUNLOOP_FLAG_CORE_RUNNING) ? true : false;

   if (port >= MAX_INPUT_DEVICES)
      return false;

   /* A disconnect that is already the newest thing queued for the
    * port changes nothing.  One behind a pending connect is queued,
    * and wins when it completes. */
   memset(&pending, 0, sizeof(pending));
   pending.port       = port;
   find_data.func     = autoconfigure_port_finder;
   find_data.userdata = (void*)&pending;
   task_queue_find(&find_data);

   if (pending.found && !pending.is_connect)
      return false;

   display_name = input_config_get_device_display_name(port);
   if (!display_name)
      display_name = name ? name : "";
   name_len = strlen(display_name);
   if (name_len >= sizeof(((input_device_info_t*)0)->name))
      name_len = sizeof(((input_device_info_t*)0)->name) - 1;

   if (!(task = task_init_with_state(sizeof(*disconnect) + name_len + 1)))
      return false;
   disconnect = (autoconfig_disconnect_t*)task->state;
   disconnect->event.port = port;
   disconnect->notify = notification_show_autoconfig;
   saved_name = (char*)(disconnect + 1);
   memcpy(saved_name, display_name, name_len);
   saved_name[name_len] = '\0';

   /* Configure task */
   task->handler  = input_autoconfigure_disconnect_handler;
   task->title    = NULL;
   task->callback = cb_input_autoconfigure_disconnect;

   disconnect->event.seq = (unsigned)retro_atomic_fetch_add_int(
         &autoconfig_port_seq[port], 1) + 1;
   task_queue_push(task);

   if (pause_on_disconnect && core_is_running)
   {
#ifdef HAVE_MENU
      bool menu_is_alive = (menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE)
         ? true : false;
      if (menu_pause_libretro)
      {
         if (!menu_is_alive)
            command_event(CMD_EVENT_MENU_TOGGLE, NULL);
      }
      else
         command_event(CMD_EVENT_PAUSE, NULL);
#else
      command_event(CMD_EVENT_PAUSE, NULL);
#endif
   }

   return true;
}
