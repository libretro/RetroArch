/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2011-2017 - Higor Euripedes
 *  Copyright (C) 2011-2017 - Daniel De Matteis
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
#ifndef TASKS_HANDLER_INTERNAL_H
#define TASKS_HANDLER_INTERNAL_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_miscellaneous.h>
/* task_image_detach_video_stream takes enum image_type_enum: the enum
 * must be a complete type here or a TU that includes this header first
 * (griffin concatenates via runloop.h) declares it with prototype
 * scope and the definition in task_image.c then conflicts. */
#include <formats/image.h>

#include <queues/task_queue.h>
#include <gfx/scaler/scaler.h>

#ifdef HAVE_CONFIG_H
#include "../config.h"
#endif

#if defined(HAVE_NETWORKING)
#include "../core_updater_list.h"
#endif

#include "../playlist.h"

/* Required for task_push_core_backup() */
#include "../core_backup.h"

#if defined(HAVE_OVERLAY)
#include "../input/input_overlay.h"
#endif

RETRO_BEGIN_DECLS

#ifdef HAVE_BLUETOOTH
bool task_push_bluetooth_scan(retro_task_callback_t cb);
#endif


typedef struct nbio_buf
{
   void *buf;
   char *path;
   unsigned bufsize;
} nbio_buf_t;

/* Shared per-frame I/O window (implementation and rationale in
 * task_file_transfer.c).  A handler that performs bounded work per
 * gather claims a share with task_nbio_slice_open(), consults
 * task_nbio_slice_within_budget() between work items, and charges
 * back what it actually spent with task_nbio_slice_close().  The
 * window is shared by every participating task in a gather - file
 * transfers, the content scanner - rather than handed to each one
 * separately, because a per-task slice multiplies with the task
 * count.  Every open grants a floor of one work item so a queue
 * whose window is already spent still makes progress.  Under a
 * threaded task queue each task simply gets a whole slice: there is
 * no frame to protect there, and a shared static across threads
 * would be a race for no benefit. */
typedef struct
{
   retro_time_t start;       /* when this task's work began       */
   retro_time_t allowance;   /* usec this task may spend in it    */
   uint8_t      floor;       /* the guaranteed first work item    */
} nbio_budget_t;

void task_nbio_slice_open(nbio_budget_t *b);
void task_nbio_slice_close(nbio_budget_t *b);
/* Signature matches data_transfer's within-budget callback; the
 * @avail / @len arguments are unused. */
bool task_nbio_slice_within_budget(void *ud, size_t avail, size_t len);

/* Generic progress_cb that forwards a task's progress (0-100) to the
 * platform's window/taskbar progress indicator (e.g. ITaskbarList3 on
 * Win32). Set this on any task whose progress should be reflected on
 * the taskbar -- aggregating tasks (e.g. the Core Updater's outer
 * task) need to do this manually because their inner http transfers
 * run muted and so their own progress callbacks never fire.
 *
 * Available regardless of HAVE_NETWORKING: implementation lives in
 * task_file_transfer.c so non-network long-running tasks (manual
 * content scan, core backup, ...) can use it too. */
void task_window_progress_cb(retro_task_t *task);

#ifdef HAVE_NETWORKING
#include <net/net_http.h>
typedef struct
{
   char *data;
   /* Response headers, one block of NUL-terminated "Name: value"
    * lines ending in an empty line; walk with net_http_header_next().
    * Owned here, freed with free(). */
   char *headers;
   size_t len;
   int status;
} http_transfer_data_t;

void *task_push_http_transfer(const char *url, bool mute, const char *type,
      retro_task_callback_t cb, void *userdata);

/* Like task_push_http_transfer, with request body and extra headers;
 * a 3xx reply is returned to @cb as-is rather than followed. */
void *task_push_http_transfer_no_redirect(const char *url,
      const char *method, const char *data, const char *headers, bool mute,
      retro_task_callback_t cb, void *userdata);

void *task_push_http_transfer_with_user_agent(const char *url, bool mute, const char *type,
      const char *user_agent, retro_task_callback_t cb, void *userdata);

void *task_push_http_transfer_with_headers(const char *url, bool mute, const char *type,
   const char *headers, retro_task_callback_t cb, void *user_data);

void *task_push_http_post_transfer(const char *url, const char *post_data, bool mute, const char *type,
      retro_task_callback_t cb, void *userdata);

void *task_push_http_post_transfer_with_user_agent(const char *url, const char *post_data, bool mute,
   const char *type, const char *user_agent, retro_task_callback_t cb, void *user_data);

void *task_push_http_post_transfer_with_headers(const char *url, const char *post_data, bool mute,
   const char *type, const char *headers, retro_task_callback_t cb, void *user_data);

void *task_push_http_transfer_with_content(const char *url, const char *method,
   const void *content, size_t content_len, const char *content_type, bool mute,
   bool headers_accept_err, const char *headers,
   retro_task_callback_t cb, void *user_data);

/* The same with a body of @len bytes pulled from @source as the socket
 * takes them, so the body is never held whole in memory. @rewind
 * restarts it for a replay on a fresh connection; NULL means the
 * request is never replayed. */
void *task_push_http_transfer_with_source(const char *url, const char *method,
   net_http_source_t source, net_http_source_rewind_t rewind,
   void *source_data, size_t len, const char *content_type, bool mute,
   bool headers_accept_err, const char *headers,
   retro_task_callback_t cb, void *user_data);

void *task_push_webdav_stat(const char *url, bool mute, const char *headers,
      retro_task_callback_t cb, void *userdata);
void *task_push_webdav_mkdir(const char *url, bool mute, const char *headers,
      retro_task_callback_t cb, void *userdata);
void *task_push_webdav_propfind(const char *url, bool mute, const char *headers,
      retro_task_callback_t cb, void *userdata);
/* PUT a body of @len bytes pulled from @source as the socket takes
 * them, holding one send buffer rather than the whole file. @rewind
 * restarts the body for a replay on a fresh connection; NULL means the
 * request is never replayed. */
void *task_push_webdav_put_stream(const char *url, net_http_source_t source,
      net_http_source_rewind_t rewind, void *source_data, size_t len, bool mute,
      const char *headers, retro_task_callback_t cb, void *user_data);
void *task_push_webdav_delete(const char *url, bool mute, const char *headers,
      retro_task_callback_t cb, void *userdata);
void *task_push_webdav_move(const char *url, const char *dest, bool mute, const char *headers,
      retro_task_callback_t cb, void *userdata);
void *task_push_webdav_copy(const char *url, const char *dest, bool mute, const char *headers,
      retro_task_callback_t cb, void *userdata);

bool task_push_wifi_scan(retro_task_callback_t cb);
bool task_push_wifi_enable(retro_task_callback_t cb);
bool task_push_wifi_disable(retro_task_callback_t cb);
bool task_push_wifi_disconnect(retro_task_callback_t cb);
bool task_push_wifi_connect(retro_task_callback_t cb, void*);

bool task_push_netplay_lan_scan(void (*cb)(const void*), unsigned timeout);

bool task_push_netplay_crc_scan(uint32_t crc, const char *content,
      const char *subsystem, const char *core, const char *hostname);
bool task_push_netplay_content_reload(const char *hostname);

bool task_push_netplay_nat_traversal(void *data, uint16_t port);
bool task_push_netplay_nat_close(void *data);

/* Core updater tasks */

void *task_push_get_core_updater_list(
      core_updater_list_t* core_list, bool mute, bool refresh_menu);

/* NOTE: If CRC is set to 0, CRC of local core file
 * will be calculated automatically */
void *task_push_core_updater_download(
      core_updater_list_t* core_list,
      const char *filename, uint32_t crc, bool mute,
      bool auto_backup, size_t auto_backup_history_size,
      const char *path_dir_libretro,
      const char *path_dir_core_assets);
void task_push_update_installed_cores(
      bool auto_backup, size_t auto_backup_history_size,
      const char *path_dir_libretro,
      const char *path_dir_core_assets);
#if defined(ANDROID)
void *task_push_play_feature_delivery_core_install(
      core_updater_list_t* core_list,
      const char *filename,
      bool mute);
void task_push_play_feature_delivery_switch_installed_cores(
      const char *path_dir_libretro,
      const char *path_libretro_info);
#endif

bool task_push_pl_entry_thumbnail_download(
      const char *system,
      playlist_t *playlist,
      unsigned idx,
      bool overwrite,
      bool mute);

#ifdef HAVE_MENU
bool task_push_pl_thumbnail_download(
      const char *system,
      const playlist_config_t *playlist_config,
      const char *dir_thumbnails);
#endif

#endif

#if defined(HAVE_KEYCHAIN) && defined(HAVE_CRYPTO) && defined(HAVE_CONFIGFILE)
/* Unlocks a keychain moved from another machine with @passphrase, or
 * sets it as the keychain's passphrase; empty removes the passphrase.
 * The key derivation runs as a task, the result is a notification. */
bool task_push_keychain_passphrase(const char *passphrase);
#endif

/* Core backup/restore tasks */

/* NOTE 1: If CRC is set to 0, CRC of core_path file will
 * be calculated automatically
 * NOTE 2: If core_display_name is set to NULL, display
 * name will be determined automatically
 * > core_display_name *must* be set to a non-empty
 *   string if task_push_core_backup() is *not* called
 *   on the main thread
 * NOTE 3: @cb, if set, is called with @user_data when the
 * task retires, on the thread that retires the queue, once
 * for every task this returns */
void *task_push_core_backup(
      const char *core_path, const char *core_display_name,
      uint32_t crc, enum core_backup_mode backup_mode,
      size_t auto_backup_history_size,
      const char *dir_core_assets, bool mute,
      retro_task_callback_t cb, void *user_data);

/* An automatic backup that also installs a new core: @staged_path,
 * extracted on the same volume as @core_path, replaces @core_path,
 * and the core it replaces is moved into the backups as it is rather
 * than compressed into them; where it cannot be moved it is copied as
 * task_push_core_backup() would.  @cb gets an error exactly when the
 * new core could not be installed. */
void *task_push_core_backup_install(
      const char *core_path, const char *staged_path,
      const char *core_display_name, uint32_t crc,
      size_t auto_backup_history_size,
      const char *dir_core_assets, bool mute,
      retro_task_callback_t cb, void *user_data);

struct core_check;

/* NOTE: If 'core_loaded' is true, menu stack should be
 * flushed if task_push_core_restore() returns true.
 * own_backup: from RetroArch's own backup list, so it may be an older
 * build. warned: Install and Trust's check, which the core installed
 * must still match; NULL otherwise. */
bool task_push_core_restore(const char *backup_path,
      const char *dir_libretro,
      bool *core_loaded, bool own_backup,
      const struct core_check *warned);

bool task_push_pl_manager_reset_cores(const playlist_config_t *playlist_config);
bool task_push_pl_manager_clean_playlist(const playlist_config_t *playlist_config);

/* Matches the playlist's entries to the thumbnails on disk, once a
 * session, through <playlist>.lpl.thumbs. Main thread. @playlist is the
 * caller's loaded copy, or NULL; history and favourites read core info
 * from it for entries without a db_name. Nothing of it is kept. */
bool task_push_pl_thumbnail_match(const playlist_config_t *playlist_config,
      playlist_t *playlist, const char *dir_thumbnails,
      const char *dir_database, bool allow_non_png, bool other_regions);
/* An on-demand download saved under another name than the label:
 * shown for the entry only if it matches it under @other_regions,
 * while the store still matches under that rule. Main thread. */
/* @types is a bit per artwork folder. Returns true if any was noted. */
bool task_pl_thumbnail_match_note_downloads(const char *playlist_path,
      const char *content_path, const char *label, const char *system,
      unsigned types, const char *file_name, bool allow_non_png,
      bool other_regions);

/* downscale_cap: if non-zero, the decoded image is capped to this many
 * pixels on its longest side before upload, preserving aspect ratio.
 * The sidebar thumbnail and the fullscreen view share one texture -
 * going fullscreen only raises a flag, it never re-requests the image
 * - so the cap has to be what the larger view can use, i.e. the
 * display size.  0 disables it, for callers whose image is already
 * display-sized (wallpaper) or drawn at a fixed small size (icons). */
bool task_push_image_load(const char *fullpath,
      bool supports_rgba, unsigned upscale_threshold,
      unsigned downscale_cap,
      retro_task_callback_t cb, void *userdata);

enum task_image_load_flags
{
   /* Decode in R,G,B,A memory order rather than ARGB words */
   TASK_IMAGE_LOAD_RGBA = (1 << 0),
   /* The caller uploads the image and takes RGBA half floats - linear
    * scRGB, ->fp16 set - which an HDR video still is then decoded as
    * wherever the driver offers IMAGE_PIXFMT_FP16. Such a still
    * is never resampled: upscale_threshold and downscale_cap pass it
    * by. Without the flag no load returns half floats. */
   TASK_IMAGE_LOAD_HDR  = (1 << 1),
   /* Keep each string valid until its completion callback.
    * For sets the array may go away as soon as the push returns. */
   TASK_IMAGE_LOAD_BORROW_PATHS = (1 << 2)
};

/* task_push_image_load with its options as TASK_IMAGE_LOAD_* bits. */
bool task_push_image_load_ex(const char *fullpath, unsigned load_flags,
      unsigned upscale_threshold, unsigned downscale_cap,
      retro_task_callback_t cb, void *userdata);

/* For an image-load task whose file is a video (WEBM/MP4): take
 * ownership of the decoder stream the still-frame decode left open,
 * positioned just past the first displayed frame, together with the
 * data_transfer whose buffer the stream borrows (its fill may still
 * be in flight; the adopter pumps it on).  Only valid during the
 * task's completion callback (the task owns both until then and frees
 * them right after).  On success the caller must eventually close the
 * stream with image_transfer_anim_stream_free(*stream, *type) and then
 * release the buffer with data_transfer_free(*xfer_owner), in that
 * order.  Returns false (and takes nothing) for non-image tasks,
 * non-video images, or when no stream is held. */
struct data_transfer;
size_t task_image_source_size(retro_task_t *task);
bool task_image_detach_video_stream(retro_task_t *task,
      void **stream, enum image_type_enum *type,
      struct data_transfer **xfer_owner, void **buf, size_t *len);

/* What the image task learned about a PNG from the buffer it read:
 * 1 the file is an APNG, 0 conclusively a still PNG, -1 unknown
 * (not an image task, not a PNG, or the read did not complete).
 * Same validity window as the detach above: the task's completion
 * callback, while the task still owns its buffer.  Lets the caller
 * skip re-opening the file to answer a question the task's bytes
 * already answer. */
int task_image_png_probe(retro_task_t *task);

/* A set of stills decoded together, across the cores at once: @n
 * whole files at @paths, decoded and resampled as
 * task_push_image_load_ex does each. On the main thread @cb is then
 * called once per file, in order, with the image (NULL when the file
 * could not be decoded or the set was cancelled; the caller's to free
 * otherwise), the PNG verdict task_image_png_probe would give, and
 * that file's @item_uds entry. @tag is the caller's, for
 * task_image_set_tag. Video files take task_push_image_load_ex: a set
 * has no decoder stream to hand over. The set decodes in one go on the
 * task worker, so it is for a threaded task queue only; without one it
 * would hold the main thread for all of it. */
typedef void (*task_image_set_cb_t)(struct texture_image *img,
      int png_probe, void *item_ud);
bool task_push_image_load_set(const char *const *paths,
      void *const *item_uds, unsigned n, unsigned load_flags,
      unsigned upscale_threshold, unsigned downscale_cap,
      task_image_set_cb_t cb, uint64_t tag);

/* The @tag an image set task was pushed with; false for any other
 * task. Safe from a task_queue_find predicate. */
bool task_image_set_tag(retro_task_t *task, uint64_t *tag);

/* A content scan's outcome, handed to its callback as task_data and
 * valid only during the call.  Counts cover every playlist the scan
 * writes; errors are files it could not read. */
typedef struct
{
   unsigned added;
   unsigned duplicates;
   unsigned unmatched;
   unsigned errors;
   bool     failed;
} task_dbscan_result_t;

#ifdef HAVE_LIBRETRODB
/* Scans @fullpath, a directory or a single file, against the content
 * databases; the database and playlist directories come from the
 * settings.  @cb gets @user_data.  False while a chain runs. */
bool task_push_dbscan(const char *fullpath, retro_task_callback_t cb,
      void *user_data);

/* As task_push_dbscan(), for a @fullpath known to be a folder
 * (@is_dir) or a file. */
bool task_push_dbscan_known(const char *fullpath, bool is_dir,
      retro_task_callback_t cb, void *user_data);
#endif

struct manual_content_scan_overrides;

enum task_dbscan_item_kind
{
   TASK_DBSCAN_ITEM_PATH = 0,     /* --scan */
   TASK_DBSCAN_ITEM_REFRESH,      /* --scan-refresh */
   TASK_DBSCAN_ITEM_REFRESH_ALL   /* --scan-refresh-all, Refresh All */
};

typedef struct
{
   char *arg;  /* as typed; NULL for REFRESH_ALL */
   struct manual_content_scan_overrides *overrides; /* NULL: none */
   enum task_dbscan_item_kind kind;
} task_dbscan_item_t;

enum task_dbscan_outcome
{
   TASK_DBSCAN_RAN = 0,   /* res holds the counts */
   TASK_DBSCAN_FAILED,
   TASK_DBSCAN_SKIPPED
};

typedef struct
{
   /* Each --scan and each playlist; a group counts all its members. */
   unsigned ran;     /* ran and did not fail */
   unsigned added;   /* of those, the ones that added an entry */
   unsigned failed;
   unsigned skipped;
   bool     cancelled;
} task_dbscan_chain_result_t;

typedef void (*task_dbscan_item_cb_t)(const char *name,
      enum task_dbscan_outcome outcome,
      const task_dbscan_result_t *res, void *user_data);
typedef void (*task_dbscan_chain_cb_t)(
      const task_dbscan_chain_result_t *res, void *user_data);

/* Runs @items in order, one task at a time: each step is pushed from
 * the last one's callback, and a cancelled task ends the run.  The
 * chain owns @items from the call, whatever it returns.  @item_cb: once
 * per scan, failed item or skipped playlist; @done_cb: once at the end,
 * from a task callback.  @res is valid during the call only.  False,
 * calling neither, if out of memory or while a chain or a manual scan
 * runs.  Main thread only. */
bool task_push_dbscan_chain(task_dbscan_item_t *items, size_t count,
      task_dbscan_item_cb_t item_cb, task_dbscan_chain_cb_t done_cb,
      void *user_data);

/* Main thread only. */
bool task_dbscan_chain_is_running(void);

/* False while task_push_dbscan_chain() would refuse: a chain or a
 * manual scan runs.  Main thread only. */
bool task_dbscan_chain_can_start(void);
/* A scan asked for while a chain runs would use the settings the chain
 * last loaded: true, with the message shown, when it must be refused. */
bool task_dbscan_chain_refuse(void);
/* The same for a new chain, which also waits for a running scan. */
bool task_dbscan_chain_refuse_start(void);

bool task_push_manual_content_scan(
      bool do_menu_refresh,
      retro_task_callback_t user_cb, void *user_data);

#ifdef HAVE_LIBRETRODB
/* One scan of the manual scan settings' folder for the playlists named
 * in @group, each named after an installed database: only those
 * databases are matched, each match goes to its database's playlist,
 * and every member is cleared when overwriting, validated and given
 * the settings, new entries or not.  False unless the settings are a
 * strict database scan.  @group is copied; @cli_name labels the --scan
 * lines, NULL for the folder.  @user_cb gets the whole group's counts.
 * Main thread only. */
struct scan_paths;
bool task_push_manual_content_scan_group(const struct scan_paths *group,
      const char *cli_name, retro_task_callback_t user_cb, void *user_data);
#endif

#ifdef HAVE_OVERLAY
/* flags: OVERLAY_LOADER_IS_OSK, OVERLAY_LOADER_NO_ANIM */
bool task_push_overlay_load_default(
      retro_task_callback_t cb,
      const char *overlay_path,
      unsigned flags,
      void *user_data);
#endif

/* Open a streaming applier for the patch a load would apply, resolved
 * with patch_content's own selection rules.  NULL means "no streamable
 * patch": load and call patch_content as before.  See task_patch.c. */
struct patch_stream;
struct patch_stream *patch_content_stream_open(
      bool is_ips_pref,
      bool is_bps_pref,
      bool is_ups_pref,
      bool is_xdelta_pref,
      const char *name_ips,
      const char *name_bps,
      const char *name_ups,
      const char *name_xdelta,
      size_t src_len,
      void **patch_data,
      const char **patch_path);

bool patch_content(
      bool is_ips_pref,
      bool is_bps_pref,
      bool is_ups_pref,
      bool is_xdelta_pref,
      const char *name_ips,
      const char *name_bps,
      const char *name_ups,
      const char *name_xdelta,
      uint8_t **buf,
      void *data);

bool task_check_decompress(const char *source_file);

void *task_push_decompress(
      const char *source_file,
      const char *target_dir,
      const char *target_file,
      const char *subdir,
      const char *valid_ext,
      retro_task_callback_t cb,
      void *user_data,
      void *frontend_userdata,
      bool mute);

/* As task_push_decompress(), and members whose file is unchanged since
 * the last extraction of this archive into @target_dir are not rewritten.
 * Only for a .zip or .apk: any other source is extracted in full. */
void *task_push_decompress_skip_unchanged(
      const char *source_file,
      const char *target_dir,
      const char *target_file,
      const char *subdir,
      const char *valid_ext,
      retro_task_callback_t cb,
      void *user_data,
      void *frontend_userdata,
      bool mute);

typedef struct decompress_manifest decompress_manifest_t;

/* Only builds the path "<target_dir>/.<basename of archive_path>.crc": no I/O.
 * NULL on an empty argument or no memory. */
decompress_manifest_t *decompress_manifest_new(const char *target_dir,
      const char *archive_path);
/* NULL is fine; writes nothing */
void decompress_manifest_free(decompress_manifest_t *m);

/* True when a line has @name, @size and @crc and path_get_mtime(@path)
 * now returns the line's mtime, or a value 1 second either side of it. */
bool decompress_manifest_unchanged(decompress_manifest_t *m, const char *name,
      const char *path, uint64_t size, uint32_t crc);
/* The member now being written to @path; it has no line yet. */
void decompress_manifest_begin(decompress_manifest_t *m, const char *name,
      const char *path, uint64_t size, uint32_t crc);
/* The walk stopped on a member that failed after it started: that
 * member gets no line, and a later save is not clean. */
void decompress_manifest_abort(decompress_manifest_t *m);
/* @clean: the walk reached its end without an error.  False only when
 * a write was needed and failed. */
bool decompress_manifest_save(decompress_manifest_t *m, bool clean);

void task_file_load_handler(retro_task_t *task);

#if defined(HAVE_SCREENSHOTS) && defined(HAVE_RPNG)
void screenshot_png_cache_free(void);
#endif

bool take_screenshot(
      const char *screenshot_dir,
      const char *path, bool silence,
      bool has_valid_framebuffer, bool fullpath, bool use_thread);

/* Cancels the screenshots of @path running or held; what one already
 * wrote is deleted. Frame thread only. */
void take_screenshot_cancel(const char *path);

/* What take_screenshot_notify()'s callback is told, as its task_data */
struct screenshot_result
{
   const char *path;
   /* The PNG, base64, read back on the task's thread once written; NULL
    * past SCREENSHOT_IMAGE_MAX, for another format, or written without a
    * task */
   const char *png_base64;
   size_t      png_base64_len;
   /* the picture's size */
   unsigned    width;
   unsigned    height;
};

/* The largest PNG handed back to the callback */
#define SCREENSHOT_IMAGE_MAX (4 * 1024 * 1024)

/* @cb, when it returns true, is told once the screenshot is written:
 * task_data is a struct screenshot_result, and error is set if it could
 * not be. Without @use_thread that is before this returns, with no task
 * and no image. Set @want_image only for callbacks that need the PNG. */
bool take_screenshot_notify(
      const char *screenshot_dir,
      const char *path, bool silence,
      bool has_valid_framebuffer, bool fullpath, bool use_thread,
      bool want_image, retro_task_callback_t cb, void *user_data);

/* The frame on screen, scaled to fit @max_width by @max_height and never
 * up, as a PNG for @cb alone: struct screenshot_result's png_base64,
 * with an empty path. Nothing is written and nothing shown; always a
 * task, so @cb runs on a later frame. */
bool take_frame_notify(unsigned max_width, unsigned max_height,
      retro_task_callback_t cb, void *user_data);

/* What wrote this session's saves, for their records */
struct save_records_session
{
   const char *core_name;    /* system.info.library_name */
   const char *core_version; /* system.info.library_version */
   const char *system;       /* core info systemname, NULL when none */
   const char *content_path; /* path_get(RARCH_PATH_CONTENT) */
   int64_t content_size;     /* -1 when unknown */
   uint32_t crc;             /* the content's, with has_crc */
   bool has_crc;
   bool off;                 /* no records this session */
};

/* Main thread, at each content load before event_load_save_files():
 * the facts this session's records carry. Copied. */
void event_save_records_session(const struct save_records_session *s);

struct content_lend;

/* Takes @lend; CRCs it (CONTENT_LEND_STEP per call on an unthreaded
 * queue) and hands the CRC to event_save_records_crc(). False: @lend
 * returned. */
bool task_push_save_crc(struct content_lend *lend, unsigned gen);
/* Main thread: the session's content CRC, for load @gen only */
void event_save_records_crc(uint32_t crc, unsigned gen);

struct save_record_declined;
/* Main thread: adds @d (each replacing an entry of the same path) to
 * session file @expected's record, republished and due as
 * event_save_records_crc() does; false when @expected is no session
 * file or has no record */
bool event_save_records_decline(const char *expected,
      const struct save_record_declined *d, size_t num);

struct save_find_input;
/* Main thread: @in's files, one per save file this session uses; false
 * when there is none */
bool event_save_find_files(struct save_find_input *in);
/* All 0x00 or all 0xFF */
bool save_image_blank(const void *data, size_t len);
/* @path holds @data, compressed or not */
bool save_file_matches(const char *path, const void *data, size_t len);
/* Two names of one save file, as the platform compares them */
bool save_files_path_equal(const char *a, const char *b);

/* Once a content load, it first sweeps leftover temps of each save
 * and item file, and of their copies. */
bool event_load_save_files(bool is_sram_load_disabled);

/* When this process first loaded content (seconds, as path_get_mtime());
 * a temp older is no writer's of this session. */
int64_t event_save_session_start(void);

bool content_savefile_is_live(const char *path);

/* @path (NULL: none) is a Use This Save job's: live until its callback */
void content_savefile_set_replacing(const char *path);

/* Main thread: a Use This Save write in place failed, so what is at
 * @path now is no other program's; autosave writes the save again */
void content_savefile_cut(const char *path);

/* Changes whenever content is loaded or unloaded, so a check made
 * across a gap can tell that ownership may have changed meanwhile. */
unsigned content_savefile_lifetime(void);

bool event_save_files(bool sram_used, unsigned compression, bool sync,
      bool copy, const char *path_cheat_database,
      const char *path_cheat_user);

/* Writes each save file whose memory changed since it was last
 * written, ahead of anything that changes it: with an autosave worker
 * the main thread only copies the memory and the worker writes it
 * before any later image; without one, or for memory that changed size
 * under one, it is written here, not synced, after the copies the file
 * owes. An image that cannot be written goes to a recovery file. Then
 * each save RAM file owes @owed (1 << enum save_backup_reason each; 0
 * for none). Never waits. */
void event_flush_save_files(bool sram_used, unsigned compression,
      int owed);

/* As event_flush_save_files() for the save items alone, before a state
 * load that puts save RAM back */
void event_flush_save_items(bool sram_used, unsigned compression,
      int owed);

/* A user's state load puts back each frontend-owned item of a shared
 * scope, and with @game per-game and unstated ones too: armed before
 * its flush, which takes their images, taken after it, put back after
 * retro_unserialize() with each item told, or freed when it failed
 * (@loaded false). Never for run-ahead, rewind or netplay. */
void event_save_items_back_begin(bool game);
void event_save_items_back_take(void);
void event_save_items_back_put(bool loaded);

/* As event_flush_save_files() with nothing owed, for memory that stays
 * as it is (the game stopped running): an image that cannot be written
 * is left to the next write rather than recovered, and with a worker a
 * newer one replaces it if it has not been taken yet. With no worker it
 * is written here synced, so this can wait on the disk. */
void event_flush_kept_save_files(bool sram_used, unsigned compression);

/* Main thread, once autosave_quiet() and before the saves are let go:
 * each file holds what the last event_flush_kept_save_files() found in
 * memory, so not while the game saves an item its file does not hold */
bool event_save_files_landed(void);

/* A change of Save File Compression to @compression, an enum
 * retro_save_compression: autosave starts again in it, and the core is
 * told, each unless it has that mode already. Between frames, never
 * inside a save callback. */
void event_save_files_compression(unsigned compression);

/* Saving is off for want of a folder: save RAM goes to recovery files
 * outside it (save_backups_recover_away()), when it changed since the
 * first frame, where event_seed_recovered_save_files() takes it. */
void event_recover_save_files(bool sync);
void event_seed_recovered_save_files(void);

/* A recovery file holds the save RAM event_recover_save_files() saw */
bool event_save_files_recovered(void);

/* The last event_save_files() failed a copy and kept that save's image
 * in a recovery file */
bool event_save_files_held(void);

/* The last event_save_files() left a save's image only in memory */
bool event_save_files_in_memory(void);

/* After each registration of save items, and a refused one that ended
 * the set before */
void event_save_items_registered(void);

/* At each frame start: items added or grown since are filled. True
 * when a fill wrote into an item. */
bool event_save_items_fill(bool is_sram_load_disabled);

/* An item waits for that fill */
bool event_save_items_fill_pending(void);

/* The content load filled the core's save items; a LOAD_FILES later
 * does not fill them again. */
bool event_save_items_loaded(void);

/* After each frame the core ran */
void event_save_items_ran(void);

/* Just before retro_unload_game() */
void event_save_items_unloading(bool is_sram_used, bool saves_off);

/* After retro_unload_game(), before event_save_items_deinit() */
void event_save_items_final(bool is_sram_used, unsigned compression,
      bool saves_off);

/* At content unload, before the set is cleared */
void event_save_items_deinit(void);

void path_init_savefile_rtc(const char *savefile_path);

void path_init_savefile_new(void);

/* Autoconfigure tasks */

/**
 * Flags controlling how a device is autoconfigured.
 *
 * @see input_autoconfigure_connect_ex()
 */
enum autoconfig_handle_flags
{
   AUTOCONF_FLAG_AUTOCONFIG_ENABLED     = (1 << 0),
   AUTOCONF_FLAG_SUPPRESS_NOTIFICATIONS = (1 << 1),
   AUTOCONF_FLAG_SUPPRESS_FAILURE_NOTIF = (1 << 2),
   /**
    * Device has a known, authoritative mapping, so fallback profiles are treated as matches.
    *
    * This is used in the SDL3 driver, for instance, where mappings are provided directly.
    */
   AUTOCONF_FLAG_HAS_STANDARD_MAPPING = (1 << 3),
   /**
    * Device reported again while it stays connected: it keeps the Plays As
    * entry it holds, or none, and takes no other.
    *
    * @see input_autoconfigure_reconnect()
    */
   AUTOCONF_FLAG_RECONNECT = (1 << 4)
};

void input_autoconfigure_blissbox_override_handler(
      int vid, int pid, char *device_name, size_t len);
/* From a thread other than the main one, a connect or disconnect is
 * handed to the main thread and returns true once it is queued; what
 * it does is decided there. */
bool input_autoconfigure_connect(
      const char *name,
      const char *display_name,
      const char *phys,
      const char *driver,
      unsigned port,
      unsigned vid,
      unsigned pid);
bool input_autoconfigure_connect_ex(
      const char *name,
      const char *display_name,
      const char *phys,
      const char *driver,
      unsigned port,
      unsigned vid,
      unsigned pid,
      uint8_t flags);
/* As input_autoconfigure_connect(), from a driver that tells apart
 * controllers of one model: @uniq is the controller's own serial or
 * Bluetooth address, "" when it has none and @phys, where it is
 * plugged in, tells it apart instead. */
bool input_autoconfigure_connect_uniq(
      const char *name,
      const char *display_name,
      const char *phys,
      const char *uniq,
      const char *driver,
      unsigned port,
      unsigned vid,
      unsigned pid);
bool input_autoconfigure_disconnect(
      unsigned port, const char *name);
bool input_autoconfigure_reconnect(unsigned port);
/* The controller in @slot placed again as its connect placed it, with
 * any it pushes off a port; @slot MAX_USERS: those a change of Max
 * Users moves. No driver restarted. Main thread. */
void input_autoconfigure_reallocate_ports(unsigned slot);
/* An override was loaded or unloaded from the menu: the controllers
 * the reload moved are placed again at once, @before from
 * input_config_plays_as_players() taken before it. Main thread. */
void input_autoconfigure_plays_as_reread(const uint8_t *before);
#if defined(HAVE_TEST_DRIVERS) || defined(HAVE_OPENXR)
bool input_autoconfigure_pending(void);
#endif

void set_save_state_in_background(bool state);
void set_save_state_disable_undo(bool disable);

#ifdef HAVE_CDROM
void task_push_cdrom_dump(const char *drive);
#endif

/* Menu explore tasks */
#if defined(HAVE_MENU) && defined(HAVE_LIBRETRODB)
bool task_push_menu_explore_init(const char *directory_playlist,
      const char *directory_database);
bool menu_explore_init_in_progress(void *data);
void menu_explore_cancel_init_task(void);

/* Menu database info tasks
 * (cache accessors with database types live in database_info.h) */
void menu_dbinfo_cache_free(void);
bool menu_dbinfo_load_in_progress(void *data);
void menu_dbinfo_cancel_task(void);
bool task_push_dbinfo_load(const char *path, const char *query);
#endif

struct input_builtin_autoconf
{
   const char *text;
   const char *name;
   size_t size; /* includes the terminator */
   uint16_t vid, pid;
};
extern const struct input_builtin_autoconf input_builtin_autoconfs[];

/* cloud sync tasks */
void task_push_cloud_sync_update_driver(void);
/* The cb parameter is the callback that's called when the sync is done.
 * Its error argument is non-NULL when the sync failed or finished with
 * failures or conflicts. Returns false if no sync was queued. */
bool task_push_cloud_sync(retro_task_callback_t cb, void *user_data);
/* No sync runs while set: a main config save or state folder is
 * missing. */
void task_cloud_sync_set_paused(bool paused);
/* A sync was pushed and has not called back yet. Main thread. */
bool task_cloud_sync_in_progress(void);
/* The files the last sync to write its roots file kept on the server,
 * in this session or an earlier one. Main thread. */
unsigned task_cloud_sync_held(void);
void task_push_cloud_sync_resolve_keep_local(void);
void task_push_cloud_sync_resolve_keep_server(void);
void task_push_cloud_sync_upload_all(void);
void task_push_cloud_sync_delete_missing(void);

RETRO_END_DECLS

#endif
