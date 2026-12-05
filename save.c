/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *  Copyright (C) 2016-2019 - Brad Parker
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
#include <stdint.h>
#include <stdlib.h>
#include <sys/types.h>
#include <string.h>
#include <time.h>

#include <lists/string_list.h>
#include <streams/interface_stream.h>
#include <streams/file_stream.h>
#include <streams/rzip_stream.h>
#include <rthreads/rthreads.h>
#include <encodings/crc32.h>
#ifdef HAVE_THREADS
#include <features/features_cpu.h>
#include <rthreads/retro_eventcount.h>
#endif
#include <retro_atomic.h>
#include <file/file_path.h>
#include <string/stdstring.h>
#ifdef __MACH__
#include <TargetConditionals.h>
#endif

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "autosave.h"
#include "content.h"
#include "core.h"
#include "core_info.h"
#include "msg_hash.h"
#include "runloop.h"
#include "save_backups.h"
#include "save_find.h"
#include "save_items.h"
#include "verbosity.h"
#include "gfx/video_driver.h"
#ifdef HAVE_CHEATS
#include "cheat_manager.h"
#include <compat/strl.h>
#endif

struct ram_type
{
   const char *path;
   int type;
};

static struct string_list *task_save_files = NULL;
/* An unsynced write may have left bytes the disk does not hold yet: a
 * synced request writes them again even when they match. */
static bool save_files_unsynced = false;
/* The last event_save_files() put an image whose copy failed in the
 * held file, or kept one only in memory */
static bool save_files_held      = false;
static bool save_files_in_memory = false;
/* Since the last kept flush: an image it took, or a writer that ended,
 * did not reach its file */
static bool save_files_missed    = false;
/* The last item write left its image in its file, synced */
static bool content_save_synced  = false;

typedef struct autosave autosave_t;

#ifdef HAVE_THREADS
/* Autosave support. */
struct autosave_st
{
   autosave_t **list;
   /* Item writers that left their item, until their workers end; room
    * for each live one is kept from its start */
   autosave_t **retired;
   unsigned num;
   unsigned num_retired;
   unsigned retired_cap;
   unsigned depth;
   /* The retired writer whose last image a load callback reads: not
    * freed before that returns */
   autosave_t *lent;
   /* For the autosave_start() after autosave_deinit_carry(): per slot,
    * its joined worker's last write was not its memory. */
   bool *carry;
   unsigned carry_num;
   /* That start is from off after the load's own start: memory may
    * have changed meanwhile, so each file is written once. */
   bool every;
   bool load_started;
   /* autosave_start()'s; 0 while autosave is off */
   unsigned interval;
   /* autosave_start()'s, an enum retro_save_compression */
   unsigned compression;
   /* autosave_restart()'s, while it waits for the writers */
   unsigned restart_compression;
   unsigned restart_interval;
   /* Slot i has no worker yet: 1, given back later, starts then; 2,
    * its memory had no size, is looked at when unsized_retry is due */
   unsigned char *waits;
   retro_time_t unsized_retry;
   bool restart;
   /* Counts the kept flushes */
   unsigned kept_flushes;
};

enum autosave_copy_result
{
   AUTOSAVE_COPY_UNATTEMPTED,
   AUTOSAVE_COPY_FAILED,
   AUTOSAVE_COPY_DURABLE
};

struct autosave
{
   void *buffer;
   void *snapshot;
   /* Copies the main thread made for flushes, written in turn before
    * any later image; flush_owed[i] is owed once flush_buf[i] is
    * written. Slot i is the main thread's while flush[i] is 0. */
   void *flush_buf[2];
   int flush_owed[2];
   /* main_gen when flush_buf[i] and the snapshot were filled */
   int flush_gen[2];
   int snapshot_gen;
   /* save_file_era() when flush_buf[i] and the snapshot were filled */
   int flush_era[2];
   int snapshot_era;
   /* The core's frame count and rate when the snapshot was filled, or
    * an item's check answered */
   double snapshot_fps;
   unsigned snapshot_frames;
   /* Worker only: main_gen of the last image written here */
   int put_gen;
   char *path;
   /* The target and its autosave_tmp_suffix(), then the target:
    * content_write_target() */
   char *tmp_path;
   const char *target;
   /* Its file's session state; outlives the handle */
   struct save_file *file;
   /* Retired handles whose workers may not have ended yet */
   autosave_t *prev;
   sthread_t *thread;
   /* The buffer's bytes; all of a slot's images have this size */
   size_t bufsize;
   size_t buffer_cap;
   /* An item's images vary: each has its own size */
   size_t snapshot_size;
   size_t snapshot_cap;
   size_t flush_size[2];
   size_t flush_cap[2];
   /* An EXACT_SIZE item's end, past each image's own bytes: dropped
    * once its file is copied for the cut */
   size_t snapshot_drop;
   size_t flush_drop[2];
   size_t final_drop;
   /* An item writer's last image, written after its flushes once it
    * quits; its room is kept from its start, so a SET never
    * allocates. */
   void *final;
   size_t final_size;
   size_t final_cap;
   /* final was taken while can_snapshot() said true; set with it */
   bool final_settled;
   /* Each slot's image on disk while a copy comes before its write:
    * deleted once written, else kept as its recovery file */
   char *flush_rec[2];
   char *final_rec;
   /* Main thread: the slot's image was filled with its lent file */
   bool flush_lent[2];
   /* Main thread: the lent file for the slot autosave_fill() fills */
   char *lend;
   /* A copy job's image of an item that left, its orphan's: copied for
    * copy_reason, never written to the file; copy_owed is owed once
    * copied. Main thread's while COPY_ONLY is clear. */
   void *copy;
   size_t copy_size;
   int copy_owed;
   /* A copy job's state load image a busy final could not take,
    * written after it (AUTOSAVE_FLUSH_LATER); later_owed is owed once
    * it is. Main thread's while LATER and LATER_OUT are clear. */
   void *later;
   size_t later_size;
   size_t later_drop;
   int later_owed;
   int later_era;
   bool later_settled;
   bool later_kept;
   /* A state load's torn image whose place a settled one kept, set
    * aside once that is written (AUTOSAVE_FLUSH_ASIDE), and its lent
    * file if any. Main thread's while no slot has the bit. */
   void *aside;
   size_t aside_size;
   char *aside_rec;
   /* Main thread, items: the generation of the last snapshot and of
    * the last check, and the frame can_snapshot() began to say false */
   uint64_t generation;
   uint64_t check_generation;
   unsigned refused_at;
   /* AUTOSAVE_ASK_*: set with each request */
   unsigned ask;
   /* Main thread: autosave_state.kept_flushes when it last took a kept
    * image */
   unsigned kept_flush;
   /* The item's index; SAVE_ITEMS_NONE for a slot */
   unsigned item;
   /* An item's writer or copy job, not a slot's: what the worker reads,
    * as @item moves with each registration */
   bool for_item;
   /* Main thread only: retired, when to try a replacement again */
   retro_time_t retry_time;
   /* Worker only: when it last wrote the file */
   retro_time_t last_write;
   /* What the worker sleeps on: the copy it asked for, the end of its
    * interval, or quit. */
   retro_eventcount_t ec;
   unsigned interval;
   unsigned type;
   unsigned flush_fill; /* Main thread only: the slot filled next */
   unsigned flush_take; /* Worker only: the slot written next */
   /* Only the main thread reads live SRAM. The worker requests a copy
    * and waits until autosave_check() has made it and cleared this. */
   retro_atomic_int_t snapshot_requested;
   /* AUTOSAVE_FLUSH_FULL, plus what flushes that came while both were
    * set owe after it */
   retro_atomic_int_t flush[2];
   /* Counts the main thread's own writes of the file: an image taken
    * before the last one is older than the file. */
   retro_atomic_int_t main_gen;
   /* Set by the worker from its last check of main_gen until its
    * write is done. */
   retro_atomic_int_t committing;
   /* The stat of each temporary the worker renames over the file, set
    * before the rename (autosave_file_changed()); own_seq counts them */
   retro_atomic_int_t own_stat;
   retro_atomic_int_t own_seq;
   /* FULL while final waits, with what is owed once it is written; OUT
    * while the worker writes it, NEWEST while the main thread replaces
    * it, CLOSED once the worker writes no more */
   retro_atomic_int_t final_state;
   /* This fresh item's predecessor images must land before its writes. */
   retro_atomic_int_t copy_pending;
   /* Published with the borrowed copy, read before its acknowledgement. */
   bool copy_more;
   bool copy_check; /* Main thread: look for predecessor images. */
   /* Main thread, once it has ended: what its file owes, and that the
    * file's held image is the item's */
   int exit_owed;
   bool hand_held;
   retro_atomic_int_t quit;
   /* The worker's last store: the handle is the main thread's after it */
   retro_atomic_int_t exited;
   bool compress;
   /* Set with flush_buf[i], final and later: each image's own
    * encoding, as a writer may be handed another item's image */
   bool flush_compress[2];
   bool final_compress;
   bool later_compress;
   bool ec_inited;
   /* A copy job: no snapshots, its last image only (autosave_start_job()) */
   bool job;
   /* The loan's enum save_backup_reason and acknowledgement. A failed
    * type copy owns one type_images count until it is protected. */
   int copy_reason;
   enum autosave_copy_result copy_result;
   /* A copy job's last image whose copy failed, later's when
    * held_later: written by the job before it closes, read by the main
    * thread after */
   bool job_held;
   bool held_later;
   /* Main thread: that image is still in its item's memory (not a
    * state load's flush): only there when no held file takes it */
   bool final_kept;
   /* Main thread: a put-back holds final or later too, an orphan
    * copy; the last to let go frees it (autosave_job_unlend()) */
   bool final_lent;
   bool later_lent;
   bool copy_lent;
   /* save_file_era() when final was filled */
   int final_era;
   /* buffer is not on disk: written at the next copy whatever it
    * holds. Set before the worker starts, then the worker's; the main
    * thread reads it only while the worker waits for a copy or has
    * ended. */
   bool unwritten;
   /* The last copy changed and waits to settle before it is written;
    * read as unwritten is */
   bool pending;
   /* Main thread, items */
   bool has_generation;
   bool refusing;
   /* Set with the answer: a check by generation, not a copy, and
    * whether the item was unchanged and could be copied */
   bool checked;
   bool check_quiet;
   /* The last snapshot was taken while can_snapshot() said true */
   bool settled;
   /* flush_buf[i] was taken while can_snapshot() said true */
   bool flush_settled[2];
   /* Each slot's image stays in its item's memory: held when its copy
    * fails, as the main thread's save holds it */
   bool flush_hold[2];
   /* Main thread: flush_hold of the slot autosave_fill() fills */
   bool fill_hold;
   /* Main thread, items: no flush handed since the snapshot */
   bool snapshot_last;
   /* Main thread, items: the newest image it was handed, copied or
    * written beside it was taken while can_snapshot() said true */
   bool newest_settled;
   /* Main thread, items: its last write of the file was taken while
    * can_snapshot() said true, and was handed back to the worker to
    * write again after an older image */
   bool wrote_settled;
   bool reissued;
   /* Cleared by the main thread's fill, set once the worker puts the
    * snapshot; read as unwritten is */
   bool snapshot_put;
   /* Set before its first copy, then the worker's until joined: the
    * last image written was taken while can_snapshot() said true */
   bool put_settled;
   /* The worker's last write: 1 failed, 0 written */
   retro_atomic_int_t failed;
};

static struct autosave_st autosave_state;

/* Worker only: autosave_settled()'s state */
struct autosave_settle
{
   /* The first check that saw the snapshot not on disk */
   retro_time_t since;
   /* Paid for settled writes, refilled with time */
   retro_time_t credit;
   retro_time_t credit_time;
   /* When a failed write is tried again */
   retro_time_t retry;
   unsigned since_frames;
   bool dirty;
};
#endif

enum save_file_flags
{
   SAVE_FILE_LOADED_NONBLANK    = (1 << 0),
   /* Warned of a failed copy; the next one made clears it */
   SAVE_FILE_COPY_WARNED        = (1 << 1),
   SAVE_FILE_BACKUP_FAILED      = (1 << 2),
   SAVE_FILE_BACKUP_NOTICED     = (1 << 3),
   SAVE_FILE_UNREADABLE_NOTICED = (1 << 4),
   /* Its other-content copy is made */
   SAVE_FILE_OTHER_COPIED       = (1 << 5),
   SAVE_FILE_WRITE_FAILED       = (1 << 6),
   SAVE_FILE_WRITE_NOTICED      = (1 << 7),
   SAVE_FILE_RECOVERY_NOTICED   = (1 << 8),
   SAVE_FILE_FLUSH_RECOVERED    = (1 << 9),
   SAVE_FILE_FLUSH_LOST         = (1 << 10),
   SAVE_FILE_CHANGED_ELSEWHERE  = (1 << 11),
   SAVE_FILE_CHANGED_NOTICED    = (1 << 12),
   SAVE_FILE_RECOVERY_MADE      = (1 << 13),
   SAVE_FILE_WRITTEN_AFTER      = (1 << 14),
   SAVE_FILE_HELD_NOTICED       = (1 << 15),
   /* With BACKUP_FAILED: its image went to the held file */
   SAVE_FILE_BACKUP_HELD        = (1 << 16),
   SAVE_FILE_CUT_COPIED         = (1 << 17),
   /* Its image is in a file another image made */
   SAVE_FILE_HELD_FOUND         = (1 << 18),
   /* Another save's recovery files go by the same name */
   SAVE_FILE_NAME_SHARED        = (1 << 19),
   /* Its last write was of an image taken while can_snapshot() said
    * false, and no true answer since was for that image */
   SAVE_FILE_HOLDS_TORN         = (1 << 20),
   /* A failed write of its record was logged */
   SAVE_FILE_RECORD_WARNED      = (1 << 21),
   SAVE_FILE_OTHER_NOTICED      = (1 << 22),
   /* Unpaid core-changed copies: its record's, a type change's. A copy
    * of the file pays both; an image copy only the type's. */
   SAVE_FILE_RECORD_OWES        = (1 << 23),
   SAVE_FILE_TYPE_OWES          = (1 << 24),
   /* The primary still needs its own copy after a type image recovered. */
   SAVE_FILE_RECOVERED_TYPE_OWES = (1 << 25),
   /* Its worker set a state load's torn image aside */
   SAVE_FILE_ASIDE_MADE         = (1 << 26),
   /* Longer than the memory it was loaded into, not written since */
   SAVE_FILE_LARGER             = (1 << 27)
};

#define SAVE_FILE_PRIMARY_TYPE_OWES \
   (SAVE_FILE_RECORD_OWES | SAVE_FILE_RECOVERED_TYPE_OWES)

/* Saving off for want of a folder: main thread only */
enum save_file_rec_flags
{
   SAVE_FILE_REC_RAN            = (1 << 0), /* a frame ran */
   SAVE_FILE_REC_CRC            = (1 << 1), /* rec_crc is set */
   SAVE_FILE_REC_KEPT           = (1 << 2), /* a recovery file holds it */
   SAVE_FILE_REC_UNSYNCED       = (1 << 3),
   SAVE_FILE_REC_SLOT           = (1 << 4), /* rec_slot_crc is set */
   SAVE_FILE_REC_SLOT_UNSYNCED  = (1 << 5)
};

/* save_file.held: the session's one recovery file while a copy fails */
enum save_file_held
{
   SAVE_FILE_HELD_NONE = 0,
   SAVE_FILE_HELD_BUSY,         /* a thread makes or replaces it */
   SAVE_FILE_HELD_MADE
};

/* A writer's two flush slots, its last image and the lent file
 * autosave_fill() gives a slot: one writer per file */
#define SAVE_FILE_LENT_MAX 4
/* save_file.lent while the main thread makes a lent file */
#define SAVE_FILE_LENT_MAKING -1
/* Recovery files a save file keeps the names of: more are never pruned */
#define SAVE_FILE_SESSION_RECS 1024

/* save_file.record_due */
enum save_record_due
{
   SAVE_RECORD_DUE     = (1 << 0), /* a record the close owes */
   SAVE_RECORD_WRITING = (1 << 1), /* claimed by the thread writing it */
   SAVE_RECORD_WRITTEN = (1 << 2), /* written this session */
   SAVE_RECORD_AGAIN   = (1 << 3)  /* rewrite once more */
};

/* A record a file's next record write writes; once replaced, kept on
 * its file's record_old until every writer has stopped */
struct save_file_record
{
   struct save_record record;
   struct save_file_record *old;
};

/* One per save file, found by path, for the session. Workers read and
 * raise these; the main thread makes them, frees them and turns the
 * raised flags into notices. */
struct save_file
{
   retro_atomic_size_t loaded; /* bytes read at load */
   retro_atomic_int_t owed;    /* 1 << enum save_backup_reason */
   retro_atomic_int_t flags;   /* enum save_file_flags */
   retro_atomic_int_t stat;    /* save_file_stat(), 0 until kept */
   /* The number of this session's first before-state-load copy, never
    * pruned; 0 until made */
   retro_atomic_int_t first_bsl;
   /* enum save_backups_place of the last recovery file and outside
    * change copy, for their notices */
   retro_atomic_int_t rec_place;
   retro_atomic_int_t copy_place;
   /* 1 + the place of the last core-changed copy, 0 when none */
   retro_atomic_int_t type_place;
   /* The place of the last cut copy (SAVE_FILE_CUT_COPIED) */
   retro_atomic_int_t cut_place;
   /* The place of the last other-content copy (SAVE_FILE_OTHER_COPIED) */
   retro_atomic_int_t other_place;
   /* The place of its worker's last aside (SAVE_FILE_ASIDE_MADE) */
   retro_atomic_int_t aside_place;
   /* enum save_file_held; held_path is the hold's own (BUSY), others
    * know its file by held_place and held_name, set before MADE */
   retro_atomic_int_t held;
   /* Counts the moves to another id or type, each image taken at one
    * count; held_era is the held image's */
   retro_atomic_int_t era;
   retro_atomic_int_t held_era;
   retro_atomic_int_t held_place;
   retro_atomic_int_t held_name;
   /* 1 + the place the held notice last named */
   retro_atomic_int_t held_told;
   /* save_file_held_name() of the file the last aside made: no hold
    * replaces it */
   retro_atomic_int_t aside_name;
   /* save_file_held_name() of the last recovery file it was kept in */
   retro_atomic_int_t rec_name;
   /* save_file_lent_key() of each live lent file, 0 when free: no find
    * takes one for a recovery or held file */
   retro_atomic_int_t lent[SAVE_FILE_LENT_MAX];
   /* Recovery file makers at work, each counted from before its file
    * can exist until its name is kept above: while another is, none
    * is pruned (save_file_prunable()) */
   retro_atomic_int_t rec_making;
   /* save_file_lent_key() and save_file_rec_key2() of each recovery
    * file made in a recovery folder this session, slot for slot, 0
    * when free: no other is pruned */
   retro_atomic_int_t session_recs[SAVE_FILE_SESSION_RECS];
   retro_atomic_int_t session_recs2[SAVE_FILE_SESSION_RECS];
   char *held_path;
   retro_atomic_int_t copy_failed; /* its last copy failed */
   /* Departed type images whose copy has started but is not durable. */
   retro_atomic_int_t type_images;
   /* Save RAM at the first frame or in the last recovery file */
   uint32_t rec_crc;
   /* Save RAM's own: an item at its path moves rec_crc */
   uint32_t rec_slot_crc;
   /* Main thread. A slot's memory as the content load left it, 0 bytes
    * without any, and its copy from the close, at an item's file */
   uint32_t loaded_crc;
   size_t loaded_size;
   size_t unload_size;
   void *unload;
   unsigned rec_flags;          /* enum save_file_rec_flags */
   char *path;                  /* main thread */
   struct save_file *next;      /* main thread */
   /* Main thread. The type the file holds; while type_owed, the type
    * a core-changed copy is owed for, over it. */
   save_items_held_t type_held;
   save_items_held_t type_claim;
   bool type_owed;
   /* The last claim's item is not of the newest image's type */
   bool type_newest_other;
   /* An item gave this file's memory back and may have written it:
    * autosave's first copy is written, changed or not */
   bool given_back;
   /* An item that left gave up the bytes past given_up_from; its format */
   char *given_up_tag;
   size_t given_up_from;
   /* Its record file, NULL when none is kept; set at the load before
    * any writer starts */
   char *record_path;
   /* The struct save_record the next record write writes; only the
    * main thread replaces it */
   retro_atomic_ptr_t record;
   retro_atomic_int_t record_due; /* enum save_record_due */
   struct save_file_record *record_old; /* main thread */
};

/* Every file's state, by path; each slot's, by slot */
static struct save_file *save_file_list   = NULL;
static struct save_file **save_file_slots = NULL;
static size_t save_file_slots_num         = 0;

/* While a save of the files writes: the recovery files it named, not
 * shown again by that save, and the first file whose recovery it
 * names, told once it ends, for the files after it in that folder
 * too. */
static unsigned save_files_rec_depth;
static bool save_items_rec_once;
static struct string_list *save_items_rec_shown;
static char *save_files_rec_path;
static char *save_files_rec_dir;
static bool save_files_rec_more;
static bool save_files_rec_log;

/* Kept for each item of the current set, indexed like its items, from
 * its registration to event_save_items_deinit(). Main thread. */
struct save_item_file
{
   struct save_file *file;
   /* What the item held when it was taken up with no file to read:
    * until it has a file, it is written only once it differs. */
   uint32_t initial_crc;
   size_t initial_size;
   /* The segments' size before a re-registration grew the item over
    * its tail; nonzero until the frame start fills the new bytes. */
   size_t grow_from;
   /* The tail's last bytes an EXACT_SIZE item gave up */
   size_t tail_given_up;
   bool initial;
   /* Filled from its file, or taken up as it was */
   bool taken_up;
   /* loaded() is owed */
   bool tell;
   /* Why the blob was not saved, and the legacy memory's size, were
    * logged. */
   bool blob_told;
   bool size_told;
   /* The legacy memories it names were checked at its first fill. */
   bool checked;
   /* 1 + the save file list's index of the .srm or .rtc its path is
    * another name of, 0 when none; once looked for */
   unsigned slot;
   bool slot_known;
   /* Its autosave worker, or NULL */
   autosave_t *autosave;
   /* With get_generation, the CRC32 and size of its worker's last
    * snapshot, to catch a generation that stands still */
   uint32_t copy_crc;
   size_t copy_crc_size;
   /* The generation at which its worker could not start */
   uint64_t start_generation;
   /* Empty with no get_generation: the core frame of its last try */
   unsigned start_frames;
   bool start_failed;
   /* Ran with autosave on and no writer since its fill: what it holds
    * may not be on disk */
   bool unwatched;
   bool start_empty;
   bool start_told;
   bool generation_stuck;
   /* Copied while can_snapshot() said false, and logged */
   bool cap_told;
   /* Filled from an image not on disk yet: its worker starts with it
    * unwritten. */
   bool took_image;
   /* Its writer stopped at a restart with autosave on, its file then
    * holding carry_size bytes of carry_crc (0 bytes: not known). The
    * next writer writes a first image that differs. */
   bool carried;
   uint32_t carry_crc;
   size_t carry_size;
   /* Its image just before retro_unload_game(), for the final write,
    * and whether that was taken while can_snapshot() said false */
   void *unload;
   size_t unload_size;
   bool unload_torn;
   /* The image then, when its file keeps another: set aside */
   void *aside;
   size_t aside_size;
   bool unloading;
   /* Its file holds an image taken while can_snapshot() said true, or
    * the one the item was filled with; since the last frame, kept and
    * said so */
   bool settled;
   bool kept_told;
   /* Since the last frame, an aside was told, and a lost one logged */
   bool aside_told;
   bool lost_told;
   /* The recovery file an aside last made (save_file_held_name(), 0:
    * none) and, while the close's final write may still save its
    * image, its notice */
   int aside_made;
   int aside_place;
   bool aside_owed;
   /* The worker was handed that aside's image */
   bool aside_handed;
   /* Its retired writer refused the last image: not the one it wrote */
   bool hand_refused;
   /* The recovery file of an image the worker was handed, until a later
    * write of the item lands */
   char *handed_rec;
   /* Since the last frame, a synced save set its image aside at this
    * generation */
   uint64_t aside_generation;
   bool aside_taken;
   /* A settled image not written, its stopped worker's or one its
    * retired writer refused: the next save writes it while the game
    * still saves */
   void *stopped;
   size_t stopped_size;
   /* stopped is of a size the item no longer has */
   bool stopped_old;
};

/* The last image of an item that left the set or its file, written at
 * the next save of the files. */
struct save_item_orphan
{
   struct save_file *file;
   char *path;
   void *data;
   size_t len;
   /* EXACT_SIZE: the end dropped once the file is copied */
   size_t drop;
   uint32_t initial_crc;
   size_t initial_size;
   /* The legacy memory a left-out item retired, given back once this
    * is written */
   unsigned memory;
   /* Copies the file owes once this is written (1 << enum
    * save_backup_reason each) */
   int owe_after;
   /* Why a copy-only image is copied (enum save_backup_reason) */
   int copy_reason;
   /* The item's index in the set it left */
   unsigned item;
   /* Its item's, for the encoding at its write */
   uint64_t flags;
   unsigned storage;
   bool initial;
   /* Saves off: a recovery file holds it, synced */
   bool rec_kept;
   bool rec_synced;
   /* Its write failed and the user was told */
   bool failed;
   /* Copied, never written: an item of another type took it, or a
    * newer image took its file after a fill refused it */
   bool copy_only;
   /* Owns a type_images count from an unresolved copy attempt. */
   bool copy_debt;
   /* Taken while can_snapshot() said false */
   bool torn;
   /* Another item takes its file in this registration */
   bool lands;
   /* One has had its file since: never written there, but kept in a
    * recovery file */
   bool core_took;
#ifdef HAVE_THREADS
   /* Its own copy-only job, which borrows data until it ends */
   autosave_t *job;
#endif
};

static struct save_item_files
{
   struct save_item_file *files;
   struct save_item_orphan *orphans;
   /* The blob whose own blob_load() runs: not saved if it leaves. */
   const struct save_item_file *filling;
   /* The bytes the item being filled may load, 0 for all */
   size_t fill_kept;
   unsigned num;
   unsigned num_orphans;
   unsigned registrations;
   /* Filled once a load, after retro_load_game(). */
   bool loaded;
   bool loading;                /* inside content_load_items() */
   /* An item to fill or grow at the next frame start */
   bool fill_pending;
   /* A save filled a grow since the last frame start */
   bool grow_filled;
   /* Saves off: the first frame's seed ran */
   bool rec_seeded;
} save_item_files;

/* A waiting image a load callback reads: freed only once that returns,
 * and cleared if its orphan goes meanwhile */
static const void *save_item_lent;

enum save_item_receipt
{
   SAVE_ITEM_NO_RECEIPT,
   SAVE_ITEM_PRIMARY_RECEIPT,
   SAVE_ITEM_RECOVERY_RECEIPT
};

/* An item a user's state load puts back after retro_unserialize(): its
 * image, lent or owned, taken before the load */
struct save_item_back
{
   const void *data;
   void *owned;
#ifdef HAVE_THREADS
   /* The copy job owned is lent to, which frees it once let go */
   autosave_t *job;
#endif
   size_t len;
   bool want;
};

static struct save_item_backs
{
   struct save_item_back *items;
   unsigned num;
   unsigned registrations;
   /* The flush takes the images */
   bool armed;
} save_item_backs;

/* When this process first loaded content: no writer of this session
 * made a temp older. The wall clock, as file times are. */
static int64_t save_session_start;

/* This session's record facts, until path_deinit_savefile(); without
 * them no records are kept */
static struct save_record save_records_facts;
static bool save_records_facts_set = false;

/* The file a Use This Save job writes; main thread only */
static char content_savefile_replacing[PATH_MAX_LENGTH];

/* Changes at every content load and unload, and as a session's console
 * brings its files. Main thread only. */
static unsigned content_savefile_lifetimes = 0;
static unsigned content_save_write_count   = 0;
static unsigned content_state_fetch_count  = 0;

/* Marks @slot's memory as having had a size this session: only then
 * does a drop to 0 bytes empty its save at close. */
static void content_mark_sized(unsigned slot,
      const retro_ctx_memory_info_t *mem_info)
{
   if (     mem_info->data && mem_info->size
         && task_save_files && slot < task_save_files->size
         && !task_save_files->elems[slot].userdata)
      task_save_files->elems[slot].userdata = malloc(1);
}

/* Where file systems usually ignore case, two spellings of a name are
 * one file; Windows takes either separator. */
#if defined(_WIN32)
static bool save_path_equal(const char *a, const char *b)
{
   if (!a || !b)
      return false;
   for (; *a && *b; a++, b++)
      if (     tolower((unsigned char)*a) != tolower((unsigned char)*b)
            && !(   (*a == '/' || *a == '\\')
                 && (*b == '/' || *b == '\\')))
         return false;
   return *a == *b;
}
#define SAVE_PATH_EQUAL(a, b) save_path_equal(a, b)
#elif defined(__APPLE__) && !TARGET_OS_IPHONE
#define SAVE_PATH_EQUAL(a, b) string_is_equal_noncase(a, b)
#else
#define SAVE_PATH_EQUAL(a, b) string_is_equal(a, b)
#endif

/* Case aside on every platform */
#ifdef _WIN32
#define SAVE_PATH_EQUAL_NONCASE(a, b) save_path_equal(a, b)
#else
#define SAVE_PATH_EQUAL_NONCASE(a, b) string_is_equal_noncase(a, b)
#endif

bool save_files_path_equal(const char *a, const char *b)
{
   return SAVE_PATH_EQUAL(a, b);
}

/* @f and @g, when their recovery files can go by one name */
static void save_file_share_name(struct save_file *f, struct save_file *g)
{
   if (     (   !(retro_atomic_load_acquire_int(&f->flags)
               & SAVE_FILE_NAME_SHARED)
             || !(retro_atomic_load_acquire_int(&g->flags)
               & SAVE_FILE_NAME_SHARED))
         && save_backups_recovery_alike(f->path, g->path))
   {
      retro_atomic_fetch_or_int(&g->flags, SAVE_FILE_NAME_SHARED);
      retro_atomic_fetch_or_int(&f->flags, SAVE_FILE_NAME_SHARED);
   }
}

/* Main thread: @path's state, made at its first use and kept until
 * path_deinit_savefile(); never moved, as workers hold it. */
static struct save_file *save_file_at(const char *path)
{
   unsigned i;
   struct save_file *f;
   struct save_file *g;
   if (!path)
      return NULL;
   for (f = save_file_list; f; f = f->next)
      if (SAVE_PATH_EQUAL(f->path, path))
         return f;
   if (!(f = (struct save_file*)malloc(sizeof(*f))))
      return NULL;
   if (!(f->path = strdup(path)))
   {
      free(f);
      return NULL;
   }
   retro_atomic_size_init(&f->loaded, 0);
   retro_atomic_int_init(&f->owed, 0);
   retro_atomic_int_init(&f->flags, 0);
   retro_atomic_int_init(&f->stat, 0);
   retro_atomic_int_init(&f->first_bsl, 0);
   retro_atomic_int_init(&f->rec_place, 0);
   retro_atomic_int_init(&f->copy_place, 0);
   retro_atomic_int_init(&f->type_place, 0);
   retro_atomic_int_init(&f->cut_place, 0);
   retro_atomic_int_init(&f->other_place, 0);
   retro_atomic_int_init(&f->aside_place, 0);
   retro_atomic_int_init(&f->held, SAVE_FILE_HELD_NONE);
   retro_atomic_int_init(&f->copy_failed, 0);
   retro_atomic_int_init(&f->type_images, 0);
   retro_atomic_int_init(&f->era, 0);
   retro_atomic_int_init(&f->held_era, 0);
   retro_atomic_int_init(&f->held_place, 0);
   retro_atomic_int_init(&f->held_name, 0);
   retro_atomic_int_init(&f->held_told, 0);
   retro_atomic_int_init(&f->aside_name, 0);
   retro_atomic_int_init(&f->rec_name, 0);
   retro_atomic_int_init(&f->record_due, 0);
   retro_atomic_ptr_init(&f->record, NULL);
   for (i = 0; i < SAVE_FILE_LENT_MAX; i++)
      retro_atomic_int_init(&f->lent[i], 0);
   retro_atomic_int_init(&f->rec_making, 0);
   for (i = 0; i < SAVE_FILE_SESSION_RECS; i++)
   {
      retro_atomic_int_init(&f->session_recs[i], 0);
      retro_atomic_int_init(&f->session_recs2[i], 0);
   }
   f->held_path   = NULL;
   f->rec_crc     = 0;
   f->rec_slot_crc = 0;
   f->loaded_size = 0;
   f->unload      = NULL;
   f->rec_flags   = 0;
   memset(&f->type_held, 0, sizeof(f->type_held));
   memset(&f->type_claim, 0, sizeof(f->type_claim));
   f->type_owed   = false;
   f->type_newest_other = false;
   f->given_back  = false;
   f->given_up_tag  = NULL;
   f->given_up_from = 0;
   f->record_path   = NULL;
   f->record_old    = NULL;
   for (g = save_file_list; g; g = g->next)
      save_file_share_name(f, g);
   f->next        = save_file_list;
   save_file_list = f;
   return f;
}

/* Main thread: slot @slot's file state. The list grows as a session's
 * consoles come up, and the slots with it. */
static struct save_file *save_file_get(unsigned slot)
{
   if (!task_save_files || slot >= task_save_files->size)
      return NULL;
   if (slot >= save_file_slots_num)
   {
      struct save_file **slots = (struct save_file**)realloc(
            save_file_slots, task_save_files->size * sizeof(*slots));
      if (!slots)
         return NULL;
      memset(slots + save_file_slots_num, 0,
            (task_save_files->size - save_file_slots_num) * sizeof(*slots));
      save_file_slots     = slots;
      save_file_slots_num = task_save_files->size;
   }
   if (!save_file_slots[slot])
      save_file_slots[slot] = save_file_at(
            task_save_files->elems[slot].data);
   return save_file_slots[slot];
}

/* Writes @f's record, synced, when it is owed and no other thread is
 * writing it: at the close (@at_close) what the main thread's writes
 * owe, else what any write owes. A failed write stays owed; a record
 * republished during the write is written after it. */
static void save_file_record_write(struct save_file *f, bool at_close)
{
   int due;
   bool written;
   const struct save_record *r;
   for (;;)
   {
      do
      {
         due = retro_atomic_load_acquire_int(&f->record_due);
         if (     (due & SAVE_RECORD_WRITING)
               || !(   (due & SAVE_RECORD_AGAIN)
                    || (   !(due & SAVE_RECORD_WRITTEN)
                        && (!at_close || (due & SAVE_RECORD_DUE)))))
            return;
      } while (!retro_atomic_cas_int(&f->record_due, due,
               (due | SAVE_RECORD_WRITING) & ~SAVE_RECORD_AGAIN));
      r = (const struct save_record*)retro_atomic_load_acquire_ptr(
            &f->record);
      if ((written = r && save_backups_record_write(f->record_path, r, NULL,
               true)))
         retro_atomic_fetch_or_int(&f->record_due, SAVE_RECORD_WRITTEN);
      else
      {
         retro_atomic_fetch_or_int(&f->record_due, SAVE_RECORD_AGAIN);
         if (!(retro_atomic_fetch_or_int(&f->flags, SAVE_FILE_RECORD_WARNED)
               & SAVE_FILE_RECORD_WARNED))
            RARCH_WARN("[SRAM] Could not write the save record \"%s\".\n",
                  f->record_path);
      }
      due = retro_atomic_fetch_and_int(&f->record_due, ~SAVE_RECORD_WRITING);
      if (!written || !(due & SAVE_RECORD_AGAIN))
         return;
   }
}

/* After a write of @f's file landed. A writer thread (@worker) writes
 * the record this session owes; the main thread's writes leave theirs
 * to the close. */
static void save_file_record_landed(struct save_file *f, bool worker)
{
   if (!f)
      return;
   retro_atomic_fetch_and_int(&f->flags, ~SAVE_FILE_LARGER);
   if (!f->record_path)
      return;
   if (worker)
      save_file_record_write(f, false);
   else
      retro_atomic_fetch_or_int(&f->record_due, SAVE_RECORD_DUE);
}

static bool save_file_type_owed(struct save_file *f);
static void save_file_record_type(struct save_file *f);
static autosave_t *save_file_writer(const char *path);

/* Main thread, at the close: the records only its own writes owe */
static void save_file_records_close(void)
{
   struct save_file *f;
   for (f = save_file_list; f; f = f->next)
      if (f->record_path)
      {
         /* A type change paid since its claim; a retired writer may
          * still carry its debt to the file, in neither place */
         if (!save_file_writer(f->path))
            save_file_type_owed(f);
         save_file_record_type(f);
         save_file_record_write(f, true);
      }
}

/* owed: 1 << reason while owed. The claim before its copy moves it to
 * its mark, 1 << (reason + SAVE_FILE_PAYING), until the copy ends, so
 * a debt raised meanwhile is owed after it. SAVE_FILE_OWED: owed or
 * being paid. */
#define SAVE_FILE_PAYING  16
#define SAVE_FILE_REASONS ((1 << SAVE_BACKUP_REASON_LAST) - 1)
#define SAVE_FILE_OWED    (SAVE_FILE_REASONS \
      | (SAVE_FILE_REASONS << SAVE_FILE_PAYING))

/* @bits: 1 << enum save_backup_reason each. A core-changed one is a
 * type change's: the record's is owed by save_file_record_compare(). */
static void save_file_owe_bits(struct save_file *f, int bits)
{
   if (!f || !bits)
      return;
   if (bits & (1 << SAVE_BACKUP_CORE_CHANGED))
      retro_atomic_fetch_or_int(&f->flags, SAVE_FILE_TYPE_OWES);
   retro_atomic_fetch_or_int(&f->owed, bits);
}

static void save_file_owe(struct save_file *f,
      enum save_backup_reason reason)
{
   save_file_owe_bits(f, 1 << reason);
}

static bool save_file_holds_torn(struct save_file *f)
{
   return f && (retro_atomic_load_acquire_int(&f->flags)
         & SAVE_FILE_HOLDS_TORN);
}

/* In owed, below the marks: a finished file's mid-save copy is owed or
 * made, until an image lands */
#define SAVE_FILE_OWED_TORN_SEEN (1 << 15)

/* Where an image lands, or is found already held: @torn, taken while
 * can_snapshot() said false */
static void save_file_set_torn(struct save_file *f, bool torn)
{
   if (!f)
      return;
   if (torn)
      retro_atomic_fetch_or_int(&f->flags, SAVE_FILE_HOLDS_TORN);
   else
      retro_atomic_fetch_and_int(&f->flags, ~SAVE_FILE_HOLDS_TORN);
   retro_atomic_fetch_and_int(&f->owed, ~SAVE_FILE_OWED_TORN_SEEN);
}

/* In owed above the reasons and their marks: raised in the step that
 * owes its copy, so a payer that finds one raised finds that copy owed
 * or made. */
#define SAVE_FILE_OWED_BLANKED_SEEN (1 << 29)
#define SAVE_FILE_OWED_CUT_SEEN     (1 << 30)

/* Owes @reason's copy unless @seen is raised; as save_file_owe(), a
 * copy under way then does not pay it. */
static void save_file_owe_once(struct save_file *f,
      enum save_backup_reason reason, int seen)
{
   int owed;
   do
   {
      owed = retro_atomic_load_acquire_int(&f->owed);
      if (owed & seen)
         return;
   } while (!retro_atomic_cas_int(&f->owed, owed,
            owed | seen | (1 << reason)));
}

/* Before a @torn image's write: one mid-save copy of a finished file,
 * paid by that write */
static void save_file_owe_torn(struct save_file *f, bool torn)
{
   if (torn && f && !save_file_holds_torn(f))
      save_file_owe_once(f, SAVE_BACKUP_MID_SAVE,
            SAVE_FILE_OWED_TORN_SEEN);
}

/* @path's size and mtime in one word, so either thread reads or keeps
 * it at once: never 0, and 1 when @path is missing. An unknown mtime
 * counts as 0. */
static int save_file_stat(const char *path)
{
   int64_t mtime = 0;
   int64_t size  = path_get_size(path);
   uint32_t key;
   if (size < 0)
      return 1;
   if (!path_get_mtime(path, &mtime))
      mtime = 0;
   key = ((uint32_t)size * 2654435761u ^ (uint32_t)mtime
         ^ (uint32_t)((uint64_t)mtime >> 32) * 40503u) & 0x7FFFFFFFu;
   return key > 1 ? (int)key : 2;
}

/* @written: false for what a failed write left */
static void save_file_keep(struct save_file *f, int stat, bool written)
{
   if (!f)
      return;
   retro_atomic_store_release_int(&f->stat, stat);
   if (     written
         && (retro_atomic_load_acquire_int(&f->flags)
            & SAVE_FILE_RECOVERY_MADE))
      retro_atomic_fetch_or_int(&f->flags, SAVE_FILE_WRITTEN_AFTER);
}

/* At load and after each own write: read back, not taken from the
 * clock, so coarse mtimes (FAT: 2 s) never look like a change. */
static void save_file_keep_stat(struct save_file *f, const char *path)
{
   if (f)
      save_file_keep(f, save_file_stat(path), true);
}

/* Another program wrote @path since it was loaded or last written
 * here. Not when it is gone: nothing to keep. */
static bool save_file_differs(struct save_file *f, const char *path)
{
   int stat, now;
   return   f
         && (stat = retro_atomic_load_acquire_int(&f->stat))
         && (now = save_file_stat(path)) != stat
         && now != 1;
}

/* @seq for save_backups_copy_file_at() of @f's file for @r: the session's
 * first state-load copy is kept and recorded. NULL when there is none
 * to keep nor to record. */
static unsigned *save_file_seq(struct save_file *f, unsigned r,
      unsigned *seq)
{
   if (!f)
      return NULL;
   *seq = (unsigned)retro_atomic_load_acquire_int(&f->first_bsl);
   return (*seq || r == SAVE_BACKUP_BEFORE_STATE_LOAD) ? seq : NULL;
}

/* After a copy for @r made with save_file_seq() */
static void save_file_seq_made(struct save_file *f, unsigned r,
      unsigned seq)
{
   if (f && seq && r == SAVE_BACKUP_BEFORE_STATE_LOAD)
      (void)retro_atomic_cas_int(&f->first_bsl, 0, (int)seq);
}

bool save_image_blank(const void *data, size_t len)
{
   size_t i;
   const unsigned char *p = (const unsigned char*)data;
   if (!len || (p[0] != 0x00 && p[0] != 0xFF))
      return false;
   for (i = 1; i < len; i++)
      if (p[i] != p[0])
         return false;
   return true;
}

/* Any thread: the outcome of a copy of @f's file */
static void save_file_copied(struct save_file *f,
      enum save_backup_result res)
{
   if (f)
      retro_atomic_store_release_int(&f->copy_failed,
            res == SAVE_BACKUP_FAILED);
}

static int save_file_era(struct save_file *f)
{
   return f ? retro_atomic_load_acquire_int(&f->era) : 0;
}

/* Equal for two spellings of one file, as save_file_same_path() */
static int save_file_held_name(const char *path)
{
   uint32_t hash = 5381;
   for (; *path; path++)
      hash = hash * 33
         + (unsigned char)(*path == '\\' ? '/' : TOLOWER(*path));
   return (int)(hash & 0x7fffffff);
}

/* @f made recovery file @rec */
static bool save_file_made(const char *rec, void *data)
{
   struct save_file *f = (struct save_file*)data;
   int name            = save_file_held_name(rec);
   return   name == retro_atomic_load_acquire_int(&f->rec_name)
         || name == retro_atomic_load_acquire_int(&f->held_name)
         || name == retro_atomic_load_acquire_int(&f->aside_name);
}

/* Recovery file @rec, found holding @f's image, stays as it is: @f made
 * it, or no other save goes by its name. */
static bool save_file_found_safe(struct save_file *f, const char *rec)
{
   return   !(retro_atomic_load_acquire_int(&f->flags) & SAVE_FILE_NAME_SHARED)
         || save_file_made(rec, f);
}

/* Never 0 or SAVE_FILE_LENT_MAKING */
static int save_file_lent_key(const char *rec)
{
   return save_file_held_name(rec) | 1;
}

/* FNV-1a over what save_file_held_name() hashes; never 0 */
static int save_file_rec_key2(const char *rec)
{
   uint32_t hash = 2166136261U;
   for (; *rec; rec++)
   {
      hash ^= (unsigned char)(*rec == '\\' ? '/' : TOLOWER(*rec));
      hash *= 16777619U;
   }
   return (int)(hash & 0x7fffffff) | 1;
}

/* save_backups_mine_t, any thread: @rec is no live lent file of save
 * file @data, nor may be one being made. A lent file is marked before
 * it exists and unmarked once deleted or adopted. */
static bool save_file_not_lent(const char *rec, void *data)
{
   unsigned i;
   int key;
   struct save_file *f = (struct save_file*)data;
   if (!f)
      return true;
   key = save_file_lent_key(rec);
   for (i = 0; i < SAVE_FILE_LENT_MAX; i++)
   {
      int v = retro_atomic_load_acquire_int(&f->lent[i]);
      if (v == key || v == SAVE_FILE_LENT_MAKING)
         return false;
   }
   return true;
}

/* save_backups_mine_t: a recovery file save file @data may take, of
 * its own when another save's may be replaced */
static bool save_file_mine(const char *rec, void *data)
{
   struct save_file *f = (struct save_file*)data;
   return   save_file_not_lent(rec, f)
         && (  !(retro_atomic_load_acquire_int(&f->flags)
                  & SAVE_FILE_NAME_SHARED)
            || save_file_made(rec, f));
}

/* Slot @i of @f's made-list holds both keys. A slot is taken key 1
 * first and freed key 2 first, so a pair torn by either reads as not
 * made. */
static bool save_file_session_is(struct save_file *f, unsigned i,
      int key, int key2)
{
   return   retro_atomic_load_acquire_int(&f->session_recs[i]) == key
         && retro_atomic_load_acquire_int(&f->session_recs2[i]) == key2;
}

/* Recovery file @rec of @f was made this session, by a maker counted */
static void save_file_session_add(struct save_file *f, const char *rec)
{
   unsigned i;
   int key  = save_file_lent_key(rec);
   int key2 = save_file_rec_key2(rec);
   if (!f)
      return;
   for (i = 0; i < SAVE_FILE_SESSION_RECS; i++)
      if (save_file_session_is(f, i, key, key2))
         return;
   for (i = 0; i < SAVE_FILE_SESSION_RECS; i++)
      if (retro_atomic_cas_int(&f->session_recs[i], 0, key))
      {
         retro_atomic_store_release_int(&f->session_recs2[i], key2);
         return;
      }
}

/* Recovery file @rec of @f is gone */
static void save_file_session_drop(struct save_file *f, const char *rec)
{
   unsigned i;
   int key, key2;
   if (!f || !rec)
      return;
   key  = save_file_lent_key(rec);
   key2 = save_file_rec_key2(rec);
   for (i = 0; i < SAVE_FILE_SESSION_RECS; i++)
      if (save_file_session_is(f, i, key, key2))
      {
         retro_atomic_store_release_int(&f->session_recs2[i], 0);
         (void)retro_atomic_cas_int(&f->session_recs[i], key, 0);
         return;
      }
}

static bool save_file_of_session(struct save_file *f, const char *rec)
{
   unsigned i;
   int key  = save_file_lent_key(rec);
   int key2 = save_file_rec_key2(rec);
   for (i = 0; i < SAVE_FILE_SESSION_RECS; i++)
      if (save_file_session_is(f, i, key, key2))
         return true;
   return false;
}

/* save_backups_told_t of save file @data */
static void save_file_told(const char *rec, bool made, void *data)
{
   if (made)
      save_file_session_add((struct save_file*)data, rec);
   else
      save_file_session_drop((struct save_file*)data, rec);
}

/* A maker of @f's recovery files starts (1) or ends (-1) */
static void save_file_making(struct save_file *f, int n)
{
   if (f)
      retro_atomic_fetch_add_int(&f->rec_making, n);
}

/* save_backups_mine_t, any thread, read once the folder is listed, by
 * a maker counted once: whether recovery file @rec of save file @data
 * may be pruned. Only one it made this session; not while another
 * maker is counted, nor a file it lent, holds, set aside or was kept
 * in, nor any when another save goes by its name. */
static bool save_file_prunable(const char *rec, void *data)
{
   struct save_file *f = (struct save_file*)data;
   return   f
         && retro_atomic_load_acquire_int(&f->rec_making) <= 1
         && !(retro_atomic_load_acquire_int(&f->flags)
            & SAVE_FILE_NAME_SHARED)
         && save_file_of_session(f, rec)
         && save_file_not_lent(rec, f)
         && !save_file_made(rec, f);
}

/* Lent file @rec of @f is not lent now: deleted, or adopted */
static void save_file_lent_end(struct save_file *f, const char *rec)
{
   unsigned i;
   int key = rec ? save_file_lent_key(rec) : 0;
   for (i = 0; f && key && i < SAVE_FILE_LENT_MAX; i++)
      if (retro_atomic_cas_int(&f->lent[i], key, 0))
         return;
}

/* save_backups_recover_new(), or lent file *@lent, which then is it */
static size_t save_file_recover_new(struct save_file *f, char *s,
      size_t len, const char *path, const void *data, size_t data_len,
      bool sync, char **lent)
{
   if (!lent || !*lent)
   {
      size_t made = save_backups_recover_new(s, len, path, data, data_len,
            sync);
      if (made)
         save_file_session_add(f, s);
      return made;
   }
   strlcpy(s, *lent, len);
   free(*lent);
   *lent = NULL;
   save_file_lent_end(f, s);
   return strlen(s);
}

/* save_backups_recover_found() past live lent files; a new file is
 * lent file *@lent if any */
static size_t save_file_recover_found(struct save_file *f, char *s,
      size_t len, const char *path, const void *data, size_t data_len,
      bool sync, bool *existing, char **lent)
{
   if (!lent || !*lent)
      return save_backups_recover_found(s, len, path, data, data_len,
            sync, existing, save_file_not_lent, f, save_file_prunable,
            save_file_told, f);
   if ((*existing = save_backups_recovered(s, len, path, data, data_len,
               sync, false, save_file_not_lent, f)))
      return strlen(s);
   return save_file_recover_new(f, s, len, path, data, data_len, sync,
         lent);
}

/* save_backups_recover(), or with @away save_backups_recover_away(),
 * past @f's live lent files, in a file of @f's own when another save's
 * may be replaced. Without @timeline it stands in for a copy retention
 * never prunes: no file made this session, so never pruned either. */
static size_t save_file_recover_own_in(struct save_file *f, char *rec,
      size_t rec_len, const char *path, const void *data, size_t len,
      bool sync, bool away, bool timeline)
{
   size_t made;
   save_file_making(f, 1);
   if (f)
      made = save_backups_recover_mine(rec, rec_len, path, data, len, sync,
            !away, save_file_mine, f, save_file_prunable, save_file_told,
            f);
   else if (away)
      made = save_backups_recover_away(rec, rec_len, path, data, len, sync);
   else
      made = save_backups_recover(rec, rec_len, path, data, len, sync);
   if (made && f)
   {
      retro_atomic_store_release_int(&f->rec_name,
            save_file_held_name(rec));
      if (!timeline)
         save_file_session_drop(f, rec);
   }
   save_file_making(f, -1);
   return made;
}

static size_t save_file_recover_own(struct save_file *f, char *rec,
      size_t rec_len, const char *path, const void *data, size_t len,
      bool sync, bool away)
{
   return save_file_recover_own_in(f, rec, rec_len, path, data, len, sync,
         away, true);
}

/* The newest recovery file of @f's for @path, which @rec then names
 * ("" for none), holds @data */
static bool save_file_aside_held(struct save_file *f, char *rec,
      const char *path, const void *data, size_t len)
{
   return   save_backups_find_mine(rec, PATH_MAX_LENGTH, path, INT64_MIN,
               save_file_not_lent, f)
         && filestream_matches_buf(rec, data, len)
         && (!f || save_file_found_safe(f, rec));
}

/* @data in a new recovery file of @f's for @path, synced, or in lent
 * file *@lent of it if any, which @rec then names; @rec may be *@lent.
 * Changed no later than @limit, unless 0: newer than the save then, or
 * the next load misses it (FAT: 2 s), and than the newest one, which
 * @rec named before. */
static bool save_file_aside_new(struct save_file *f, char *rec,
      const char *path, const void *data, size_t len, int64_t limit,
      char **lent)
{
   int64_t saved  = 0;
   int64_t made   = 0;
   int64_t newest = 0;
   if (*rec && !(lent && rec == *lent))
      path_get_mtime(rec, &newest);
   if (lent && *lent)
   {
      if (rec != *lent)
      {
         strlcpy(rec, *lent, PATH_MAX_LENGTH);
         free(*lent);
      }
      *lent = NULL;
      save_file_making(f, 1);
      /* Maybe lent unsynced; kept if the sync fails */
      save_backups_recovery_settle(rec, true, false);
      retro_atomic_store_release_int(&f->rec_name,
            save_file_held_name(rec));
      save_file_lent_end(f, rec);
      save_file_making(f, -1);
   }
   else if (     !save_file_recover_own(f, rec, PATH_MAX_LENGTH, path,
                  data, len, true, true)
            && !save_file_recover_own(f, rec, PATH_MAX_LENGTH, path,
                  data, len, true, false))
      return false;
   if (limit)
   {
      if (path_get_mtime(rec, &made) && made > limit)
         path_set_mtime(rec, limit);
      return true;
   }
   path_get_mtime(path, &saved);
   if (newest > saved)
      saved = newest;
   if (saved && path_get_mtime(rec, &made) && made <= saved)
      path_set_mtime(rec, saved + 2);
   return true;
}

/* @data in a recovery file no hold replaces, the held one being another
 * era's */
static bool save_file_hold_aside(struct save_file *f, const char *path,
      const void *data, size_t len, bool sync)
{
   bool ok       = false;
   bool existing = false;
   char *rec     = len ? (char*)malloc(PATH_MAX_LENGTH) : NULL;
   save_file_making(f, 1);
   if (     rec
         && save_file_recover_found(f, rec, PATH_MAX_LENGTH, path, data,
            len, sync, &existing, NULL)
         && (  !existing
            ||    retro_atomic_load_acquire_int(&f->aside_name)
               == save_file_held_name(rec)
            || save_file_recover_new(f, rec, PATH_MAX_LENGTH, path, data,
               len, sync, NULL)))
   {
      ok = true;
      retro_atomic_store_release_int(&f->aside_name,
            save_file_held_name(rec));
      retro_atomic_store_release_int(&f->rec_place,
            (int)save_backups_place_of(rec));
      retro_atomic_fetch_or_int(&f->flags,
            SAVE_FILE_FLUSH_RECOVERED | SAVE_FILE_RECOVERY_MADE);
   }
   save_file_making(f, -1);
   free(rec);
   return ok;
}

/* @data, taken at @era and meant for @path, in the session's one
 * recovery file while a copy @path owes fails: made once (with @make),
 * then replaced as the image changes. Never over another era's image.
 * False when no file holds it. @rec, when given, names the held file.
 * A made one is lent file *@lent, if any. */
static bool save_file_hold_named(struct save_file *f, const char *path,
      const void *data, size_t len, bool sync, bool make, int era,
      char *rec, size_t rec_len, char **lent)
{
   bool ok       = false;
   bool existing = false;
   int was;
   for (;;)
   {
      was = retro_atomic_load_acquire_int(&f->held);
      if (era != retro_atomic_load_acquire_int(&f->era))
         return save_file_hold_aside(f, path, data, len, sync);
      if (     !len || was == SAVE_FILE_HELD_BUSY
            || (was == SAVE_FILE_HELD_NONE && !make))
         return false;
      if (retro_atomic_cas_int(&f->held, was, SAVE_FILE_HELD_BUSY))
         break;
   }
   /* Not yet settled: save_file_settle_held() */
   if (     was == SAVE_FILE_HELD_MADE
         && retro_atomic_load_acquire_int(&f->held_era) != era)
   {
      retro_atomic_store_release_int(&f->held, was);
      return make && save_file_hold_aside(f, path, data, len, sync);
   }
   save_file_making(f, 1);
   /* A shorter image would cut the held one: it goes elsewhere */
   if (was == SAVE_FILE_HELD_MADE)
      ok =     path_get_size(f->held_path) <= (int64_t)len
            && (   filestream_matches_buf(f->held_path, data, len)
                || (sync
                  ? filestream_write_file_atomic_synced(f->held_path, data,
                     (int64_t)len)
                  : filestream_write_file_atomic(f->held_path, data,
                     (int64_t)len)));
   else if ((   f->held_path
             || (f->held_path = (char*)malloc(PATH_MAX_LENGTH)))
         && save_file_recover_found(f, f->held_path, PATH_MAX_LENGTH, path,
            data, len, sync, &existing, lent))
   {
      ok = true;
      if (existing && !save_file_found_safe(f, f->held_path))
      {
         existing = false;
         ok       = save_file_recover_new(f, f->held_path, PATH_MAX_LENGTH,
               path, data, len, sync, lent) != 0;
      }
      if (ok)
         retro_atomic_store_release_int(&f->held_place,
               (int)save_backups_place_of(f->held_path));
      /* Another image's file: the next image makes one of its own */
      if (ok && existing)
         retro_atomic_fetch_or_int(&f->flags, SAVE_FILE_HELD_FOUND);
      else if (ok)
      {
         was = SAVE_FILE_HELD_MADE;
         retro_atomic_store_release_int(&f->held_era, era);
         retro_atomic_store_release_int(&f->held_name,
               save_file_held_name(f->held_path));
      }
   }
   save_file_making(f, -1);
   if (ok && rec)
      strlcpy(rec, f->held_path, rec_len);
   retro_atomic_store_release_int(&f->held, was);
   return ok;
}

static bool save_file_hold(struct save_file *f, const char *path,
      const void *data, size_t len, bool sync, bool make, int era)
{
   return save_file_hold_named(f, path, data, len, sync, make, era, NULL, 0,
         NULL);
}

/* Main thread: a held image of an earlier era stays in its file */
static void save_file_settle_held(struct save_file *f)
{
   if (     f
         && retro_atomic_load_acquire_int(&f->held) == SAVE_FILE_HELD_MADE
         && retro_atomic_load_acquire_int(&f->held_era)
            != retro_atomic_load_acquire_int(&f->era))
      retro_atomic_cas_int(&f->held, SAVE_FILE_HELD_MADE,
            SAVE_FILE_HELD_NONE);
}

/* Main thread: the images @f holds or has on their way stay, each in
 * a file; later images are held in another. */
static void save_file_keep_held(struct save_file *f)
{
   if (!f)
      return;
   retro_atomic_fetch_add_int(&f->era, 1);
   save_file_settle_held(f);
}

/* @a and @b name the same file: Windows lists a folder's files with a
 * separator the made name may not have used. */
static bool save_file_same_path(const char *a, const char *b)
{
#ifdef _WIN32
   return save_path_equal(a, b);
#else
   return string_is_equal(a, b);
#endif
}

/* A flush's or close's recovery file @rec keeps its image: when it is
 * the held one (an image both held), the next hold makes another. True
 * when it was, and so already named once its notice was shown. */
static bool save_file_unhold(struct save_file *f, const char *rec)
{
   if (f)
      retro_atomic_fetch_and_int(&f->flags, ~SAVE_FILE_HELD_FOUND);
   return   f
         && retro_atomic_load_acquire_int(&f->held) == SAVE_FILE_HELD_MADE
         &&    retro_atomic_load_acquire_int(&f->held_name)
            == save_file_held_name(rec)
         && retro_atomic_cas_int(&f->held, SAVE_FILE_HELD_MADE,
            SAVE_FILE_HELD_NONE);
}

/* The held notice named the folder of @rec */
static bool save_file_held_told(struct save_file *f, const char *rec)
{
   return   (retro_atomic_load_acquire_int(&f->flags)
            & SAVE_FILE_HELD_NOTICED)
         &&    retro_atomic_load_acquire_int(&f->held_told)
            == (int)save_backups_place_of(rec) + 1;
}

/* @path holds more than @len bytes of save, compressed or not */
static bool save_file_longer_than(const char *path, size_t len)
{
#if defined(HAVE_COMPRESSION)
   int64_t size     = -1;
   rzipstream_t *in = rzipstream_open(path, RETRO_VFS_FILE_ACCESS_READ);
   if (in)
   {
      size = rzipstream_get_size(in);
      rzipstream_close(in);
   }
   if (size >= 0)
      return size > (int64_t)len;
#endif
   return path_get_size(path) > (int64_t)len;
}

/* The save at @path, compressed or not, starts with @data */
static bool save_file_starts(const char *path, const void *data, size_t len)
{
   char buf[1024];
   const char *mem    = (const char*)data;
#if defined(HAVE_COMPRESSION)
   rzipstream_t *file = rzipstream_open(path, RETRO_VFS_FILE_ACCESS_READ);
#else
   RFILE *file        = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
#endif
   if (!file)
      return false;
   while (len)
   {
      size_t n = len < sizeof(buf) ? len : sizeof(buf);
#if defined(HAVE_COMPRESSION)
      if (rzipstream_read(file, buf, n) != (int64_t)n)
         break;
#else
      if (filestream_read(file, buf, n) != (int64_t)n)
         break;
#endif
      if (memcmp(buf, mem, n))
         break;
      mem += n;
      len -= n;
   }
#if defined(HAVE_COMPRESSION)
   rzipstream_close(file);
#else
   filestream_close(file);
#endif
   return !len;
}

/* @data, a core's memory, is still what the core was given of the longer
 * save at @path: a write would only cut the file */
static bool save_file_holds_more(struct save_file *f, const char *path,
      const void *data, size_t len)
{
   return   f && len
         && (retro_atomic_load_acquire_int(&f->flags) & SAVE_FILE_LARGER)
         && save_file_longer_than(path, len)
         && save_file_starts(path, data, len);
}

/* Raises the copies a write of @data owes @f; true when it owes any,
 * or one is being made. */
static bool save_file_owes(struct save_file *f, const void *data,
      size_t len)
{
   if (!f)
      return false;
   if (     save_image_blank(data, len)
         && (retro_atomic_load_acquire_int(&f->flags)
            & SAVE_FILE_LOADED_NONBLANK))
      save_file_owe_once(f, SAVE_BACKUP_BLANKED,
            SAVE_FILE_OWED_BLANKED_SEEN);
   /* Shorter than the save as loaded: an old core's partial load, a
    * shrink or an erase. */
   if (len < (size_t)retro_atomic_load_acquire_size(&f->loaded))
      save_file_owe_once(f, SAVE_BACKUP_CUT, SAVE_FILE_OWED_CUT_SEEN);
   return (retro_atomic_load_acquire_int(&f->owed) & SAVE_FILE_OWED) != 0;
}

/* The copies @f owes, made from @path as it is: false when one failed
 * or another payer is making it, with what is unpaid in @unpaid; @data,
 * @hold, @era, @changed, @met and @skip as in save_file_pay(). */
static bool save_file_pay_owed(struct save_file *f, const char *path,
      const void *data, size_t len, bool sync, bool hold, int era,
      bool *changed, int *unpaid, bool *met, int skip)
{
   unsigned r;
   int owed = retro_atomic_load_acquire_int(&f->owed) & SAVE_FILE_OWED;
   owed     = ((owed & ~skip) | (owed >> SAVE_FILE_PAYING))
      & SAVE_FILE_REASONS;
   for (r = 0; r < SAVE_BACKUP_REASON_LAST; r++)
   {
      int now;
      int took     = 0;
      unsigned seq = 0;
      int mark     = 1 << (r + SAVE_FILE_PAYING);
      enum save_backups_place place = SAVE_BACKUPS_PLACE_COPIES;
      enum save_backup_result res;
      if (!(owed & (1 << r)))
         continue;
      /* Claimed once, so no copy is made of a file already written */
      for (;;)
      {
         now = retro_atomic_load_acquire_int(&f->owed);
         if (     !(now & (1 << r)) || (now & mark)
               || retro_atomic_cas_int(&f->owed, now,
                  (now | mark) & ~(1 << r)))
            break;
      }
      if (now & mark)
      {
         if (met)
            *met = true;
         return false;
      }
      if (!(now & (1 << r)))
         continue;
      /* One core-changed copy pays the record's and a type change's */
      if (r == SAVE_BACKUP_CORE_CHANGED)
         took = retro_atomic_fetch_and_int(&f->flags,
               ~(SAVE_FILE_PRIMARY_TYPE_OWES | SAVE_FILE_TYPE_OWES))
            & (SAVE_FILE_PRIMARY_TYPE_OWES | SAVE_FILE_TYPE_OWES);
      res = save_backups_copy_file_at(path, (enum save_backup_reason)r,
            sync, save_file_seq(f, r, &seq), &place);
      save_file_copied(f, res);
      if (res == SAVE_BACKUP_FAILED)
      {
         if (took)
            retro_atomic_fetch_or_int(&f->flags, took);
         retro_atomic_fetch_or_int(&f->owed, 1 << r);
         retro_atomic_fetch_and_int(&f->owed, ~mark);
         if (unpaid)
         {
            now     = retro_atomic_load_acquire_int(&f->owed);
            *unpaid = (now | (now >> SAVE_FILE_PAYING)) & SAVE_FILE_REASONS;
         }
         if (!hold)
         {
            if (     !unpaid
                  || !(retro_atomic_fetch_or_int(&f->flags,
                        SAVE_FILE_COPY_WARNED) & SAVE_FILE_COPY_WARNED))
               RARCH_WARN("[SRAM] Couldn't back up \"%s\" (%s) before "
                     "writing it.\n", path,
                     save_backups_reason_name((enum save_backup_reason)r));
            return false;
         }
         /* Held before the notice is raised, so it names the file */
         retro_atomic_fetch_or_int(&f->flags, SAVE_FILE_BACKUP_FAILED
               | (save_file_hold(f, path, data, len, sync, true, era)
                  ? SAVE_FILE_BACKUP_HELD : 0));
         return false;
      }
      retro_atomic_fetch_and_int(&f->flags, ~SAVE_FILE_COPY_WARNED);
      /* Once per reason a load, a state load or an outside change,
       * so a worker may log it. */
      if (res == SAVE_BACKUP_MADE)
      {
         save_file_seq_made(f, r, seq);
         RARCH_LOG("[SRAM] Backed up \"%s\" (%s) before writing it.\n",
               path, save_backups_reason_name((enum save_backup_reason)r));
      }
      if (r == SAVE_BACKUP_CHANGED_ELSEWHERE)
      {
         if (res == SAVE_BACKUP_NO_FILE)
            *changed = false;
         else
            retro_atomic_store_release_int(&f->copy_place, (int)place);
      }
      if (     (took & (SAVE_FILE_TYPE_OWES | SAVE_FILE_RECOVERED_TYPE_OWES))
            && res == SAVE_BACKUP_MADE)
         retro_atomic_store_release_int(&f->type_place, (int)place + 1);
      if (r == SAVE_BACKUP_OTHER_CONTENT && res == SAVE_BACKUP_MADE)
      {
         retro_atomic_store_release_int(&f->other_place, (int)place);
         retro_atomic_fetch_or_int(&f->flags, SAVE_FILE_OTHER_COPIED);
      }
      if (r == SAVE_BACKUP_CUT && res == SAVE_BACKUP_MADE)
      {
         retro_atomic_store_release_int(&f->cut_place, (int)place);
         retro_atomic_fetch_or_int(&f->flags, SAVE_FILE_CUT_COPIED);
      }
      retro_atomic_fetch_and_int(&f->owed, ~mark);
   }
   return true;
}

/* Makes the copies @f owes before @path is written over with @data;
 * none without @copy (a write inside a frame). False when one is still
 * owed: the file must stay as it is, and with @hold @data, taken at
 * @era, goes to save_file_hold() and the failure is raised; without it
 * the caller does both. *@unpaid: the reasons still owed; *@met: set if
 * another payer was making one; either may be NULL. *@changed: cleared
 * when the file was gone by its changed-elsewhere copy. @skip: reasons
 * left owed, unless another payer is at them. */
static bool save_file_pay(struct save_file *f, const char *path,
      const void *data, size_t len, bool copy, bool sync, bool hold,
      int era, bool *changed, int *unpaid, bool *met, int skip)
{
   /* A copy of the primary cannot pay for a departed type's image. */
   if (f && retro_atomic_load_acquire_int(&f->type_images))
   {
      if (unpaid)
         *unpaid = 1 << SAVE_BACKUP_CORE_CHANGED;
      if (copy && hold)
         retro_atomic_fetch_or_int(&f->flags, SAVE_FILE_BACKUP_FAILED
               | (save_file_hold(f, path, data, len, sync, true, era)
                  ? SAVE_FILE_BACKUP_HELD : 0));
      return false;
   }
   if (!save_file_owes(f, data, len))
      return true;
   if (!copy)
   {
      if (unpaid)
      {
         int owed = retro_atomic_load_acquire_int(&f->owed)
            & SAVE_FILE_OWED;
         *unpaid  = ((owed & ~skip) | (owed >> SAVE_FILE_PAYING))
            & SAVE_FILE_REASONS;
      }
      return false;
   }
   return save_file_pay_owed(f, path, data, len, sync, hold, era, changed,
         unpaid, met, skip);
}

/* An image of @f's file copied for @why: @f owes that copy no more,
 * except for core-changed copies owed of the primary itself. */
static void save_file_image_paid(struct save_file *f,
      enum save_backup_reason why)
{
   if (     why == SAVE_BACKUP_CORE_CHANGED
         && (retro_atomic_fetch_and_int(&f->flags, ~SAVE_FILE_TYPE_OWES)
            & SAVE_FILE_PRIMARY_TYPE_OWES))
      return;
   retro_atomic_fetch_and_int(&f->owed, ~(1 << why));
}

/* Recovery can stand in for this image, but the primary still owes
 * its own copy even if a later departing image is copied. */
static void save_file_image_recovered(struct save_file *f,
      enum save_backup_reason why, bool recovered)
{
   if (f && why == SAVE_BACKUP_CORE_CHANGED && recovered)
      retro_atomic_fetch_or_int(&f->flags, SAVE_FILE_RECOVERED_TYPE_OWES);
   save_file_owe(f, why);
}

/* @msg's text names the folder, a second %s; the others say Save
 * Backups */
static bool save_file_notice_shows_dir(enum msg_hash_enums msg)
{
   return msg == MSG_SAVE_RAM_CUT_COPIED || msg == MSG_SAVE_ITEM_TYPE_CHANGED
       || msg == MSG_STATE_WRITE_RECOVERED
       || msg == MSG_SAVE_RECOVERY_NEWER_IN
       || msg == MSG_SAVE_CHANGED_ELSEWHERE_IN;
}

/* @path is a file of a session's console 1+: Save Backups lists console
 * 0's only */
static bool save_file_not_listed(const char *path)
{
   size_t i;
   for (i = 0; task_save_files && i < task_save_files->size; i++)
      if (     RUNLOOP_MEMORY_CONSOLE(task_save_files->elems[i].attr.i)
            && string_is_equal(task_save_files->elems[i].data, path))
         return true;
   return false;
}

/* On screen with the file's name, and @dir for a second %s; with
 * @log, also in the log with its path, and @dir when the text names
 * Save Backups instead (never from autosave_check()). */
static void save_file_notice_in(enum msg_hash_enums msg, const char *path,
      const char *dir, bool log)
{
   char s[256];
   unsigned waiting = runloop_state_get_ptr()->notices.count;
   bool lost = msg == MSG_SAVE_WRITE_FAILED;
   bool dir_shown = save_file_notice_shows_dir(msg);
   int _len = snprintf(s, sizeof(s), msg_hash_to_str(msg),
         path_basename_nocompression(path), dir);
   if (_len < 0)
      return;
   if ((size_t)_len >= sizeof(s))
      _len = (int)sizeof(s) - 1;
   /* Wipes no notice that waits, unless a full queue would drop a lost
    * save's. The flush over an empty queue is for the Qt companion,
    * whose status bar drops a message without one. */
   runloop_msg_queue_push(s, (size_t)_len, lost ? 2 : 1, 180,
         !waiting || (lost && waiting == RUNLOOP_NOTICE_CAPACITY), NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_WARNING);
   if (log && *dir && !dir_shown)
      RARCH_WARN("[SRAM] %s (\"%s\" -> \"%s\")\n", s, path, dir);
   else if (log)
   {
      size_t len = 2 * PATH_MAX_LENGTH + sizeof(s);
      char *full = (char*)malloc(len);
      if (full)
      {
         snprintf(full, len, msg_hash_to_str(msg), path, dir);
         RARCH_WARN("[SRAM] %s\n", full);
         free(full);
      }
   }
}

static void save_file_notice(enum msg_hash_enums msg, const char *path,
      bool log)
{
   save_file_notice_in(msg, path, "", log);
}

/* The folder at @place (enum save_backups_place) @path's file is in,
 * in @dir when it fits; @own as in save_backups_place_dir(). No full
 * path: just the folder's name. */
static const char *save_file_place_dir(char *dir, const char *path,
      int place, bool own)
{
   if (dir && save_backups_place_dir(dir, PATH_MAX_LENGTH, path,
            (enum save_backups_place)place, own))
      return dir;
   return place == SAVE_BACKUPS_PLACE_COPIES
      ? SAVE_BACKUPS_DIR : SAVE_BACKUPS_RECOVERY_DIR;
}

/* Names the folder at @place its file is in, when the text or the log
 * reads it */
static void save_file_place_notice(enum msg_hash_enums msg,
      const char *path, int place, bool own, bool log)
{
   char *dir;
   if (save_file_not_listed(path))
   {
      if (msg == MSG_SAVE_WRITE_RECOVERED)
         msg = MSG_STATE_WRITE_RECOVERED;
      else if (msg == MSG_SAVE_RECOVERY_NEWER)
         msg = MSG_SAVE_RECOVERY_NEWER_IN;
      else if (msg == MSG_SAVE_CHANGED_ELSEWHERE)
         msg = MSG_SAVE_CHANGED_ELSEWHERE_IN;
   }
   if (!log && !save_file_notice_shows_dir(msg))
   {
      save_file_notice_in(msg, path, "", false);
      return;
   }
   dir = (char*)malloc(PATH_MAX_LENGTH);
   save_file_notice_in(msg, path,
         save_file_place_dir(dir, path, place, own), log);
   free(dir);
}

/* Once a session, after its other-content copy */
static void save_file_other_notice(struct save_file *f, const char *path,
      bool log)
{
   if (!(retro_atomic_fetch_or_int(&f->flags, SAVE_FILE_OTHER_NOTICED)
            & SAVE_FILE_OTHER_NOTICED))
      save_file_place_notice(MSG_SAVE_OTHER_CONTENT, path,
            retro_atomic_load_acquire_int(&f->other_place), true, log);
}

static void save_files_rec_begin(void)
{
   save_files_rec_depth++;
   save_items_rec_once = true;
}

static void save_files_rec_end(void)
{
   if (!save_files_rec_depth || --save_files_rec_depth)
      return;
   if (save_files_rec_path)
      save_file_notice_in(save_files_rec_more
            ? MSG_SAVES_WRITE_RECOVERED : MSG_SAVE_WRITE_RECOVERED,
            save_files_rec_path, save_files_rec_dir, save_files_rec_log);
   free(save_files_rec_path);
   free(save_files_rec_dir);
   save_files_rec_path  = NULL;
   save_files_rec_dir   = NULL;
   save_files_rec_more  = false;
   save_files_rec_log   = false;
   save_items_rec_once  = false;
   string_list_free(save_items_rec_shown);
   save_items_rec_shown = NULL;
}

/* MSG_SAVE_WRITE_RECOVERED for @path, its recovery at @place: in a save
 * of the files, one notice for the files it names in one folder, and
 * one for each file Save Backups does not list. */
static void save_file_rec_notice(const char *path, int place, bool log)
{
   char *dir = save_files_rec_depth && !save_file_not_listed(path)
      ? (char*)malloc(PATH_MAX_LENGTH) : NULL;
   if (dir)
   {
      const char *in = save_file_place_dir(dir, path, place, false);
      if (!save_files_rec_path)
      {
         if (in != dir)
            strlcpy(dir, in, PATH_MAX_LENGTH);
         if ((save_files_rec_path = strdup(path)))
         {
            save_files_rec_dir = dir;
            save_files_rec_log = log;
            return;
         }
      }
      else if (     string_is_equal(in, save_files_rec_dir)
               && !string_is_equal(path, save_files_rec_path))
      {
         save_files_rec_more = true;
         free(dir);
         return;
      }
      free(dir);
   }
   save_file_place_notice(MSG_SAVE_WRITE_RECOVERED, path, place, false,
         log);
}

/* A copy that failed: with @held (the image went to the held file)
 * the file's folder, once for each folder in turn, unless a flush's
 * image replaced it and that flush's notice names it; else, once a
 * session, that it stays in memory. */
static void save_file_backup_notice(struct save_file *f, const char *path,
      bool held, bool log)
{
   if (held)
   {
      if (     retro_atomic_load_acquire_int(&f->held) == SAVE_FILE_HELD_MADE
            || (retro_atomic_load_acquire_int(&f->flags)
               & SAVE_FILE_HELD_FOUND))
      {
         int place = retro_atomic_load_acquire_int(&f->held_place);
         if (     !(retro_atomic_fetch_or_int(&f->flags,
                     SAVE_FILE_HELD_NOTICED) & SAVE_FILE_HELD_NOTICED)
               || retro_atomic_load_acquire_int(&f->held_told) != place + 1)
         {
            retro_atomic_store_release_int(&f->held_told, place + 1);
            save_file_rec_notice(path, place, log);
         }
      }
   }
   else if (!(retro_atomic_fetch_or_int(&f->flags, SAVE_FILE_BACKUP_NOTICED)
            & SAVE_FILE_BACKUP_NOTICED))
      save_file_notice(MSG_SAVE_BACKUP_FAILED, path, log);
}

/* A netplay session's folder for files kept elsewhere is made by the
 * first write there. */
static void save_item_make_dir(const char *path)
{
   char *dir = strstr(path, ".netplay" SAVE_ITEMS_SESSION_DIR)
      ? strdup(path) : NULL;
   if (!dir)
      return;
   path_basedir(dir);
   path_mkdir(dir);
   free(dir);
}

#ifdef HAVE_THREADS
/* Set in a slot of autosave.flush while its flush waits or is being
 * written; the bits below KEPT are owed once it is written. */
#define AUTOSAVE_FLUSH_FULL (1 << 30)
/* The worker is writing the slot: its image is no longer replaced. */
#define AUTOSAVE_FLUSH_OUT  (1 << 29)
/* Memory that stays as it is: a newer flush may replace the image
 * before the worker takes it, and a failed write is left to the next
 * check, not recovered. */
#define AUTOSAVE_FLUSH_KEPT (1 << 28)
/* The main thread made the image's copies before writing the file
 * itself: the image is dropped unless already being written, and the
 * worker owes nothing for it. */
#define AUTOSAVE_FLUSH_PAID (1 << 27)
/* final_state: the main thread puts a newer image in its place. */
#define AUTOSAVE_FLUSH_NEWEST (1 << 26)
/* A state load's slot with no image: the worker writes its settled
 * snapshot first if it has not, then owes the slot's copies. */
#define AUTOSAVE_FLUSH_SNAPSHOT (1 << 25)
/* final_state: the worker writes the file no more; the main thread
 * does. */
#define AUTOSAVE_FLUSH_CLOSED (1 << 24)
/* final_state, a copy job's: its copy image waits, copied before the
 * last image is taken. */
#define AUTOSAVE_FLUSH_COPY_ONLY (1 << 23)
/* final_state, a copy job's: a state load's image waits in later,
 * written after the last image; LATER_OUT while the job writes it */
#define AUTOSAVE_FLUSH_LATER (1 << 22)
#define AUTOSAVE_FLUSH_LATER_OUT (1 << 21)
/* The torn image in aside goes to a recovery file once the slot's
 * image is written; with ASIDE_OLDER it is older memory than that
 * image */
#define AUTOSAVE_FLUSH_ASIDE (1 << 20)
#define AUTOSAVE_FLUSH_ASIDE_OLDER (1 << 19)
#define AUTOSAVE_FLUSH_BITS \
   (AUTOSAVE_FLUSH_FULL | AUTOSAVE_FLUSH_OUT | AUTOSAVE_FLUSH_KEPT \
    | AUTOSAVE_FLUSH_PAID | AUTOSAVE_FLUSH_NEWEST | AUTOSAVE_FLUSH_SNAPSHOT \
    | AUTOSAVE_FLUSH_CLOSED | AUTOSAVE_FLUSH_COPY_ONLY \
    | AUTOSAVE_FLUSH_LATER | AUTOSAVE_FLUSH_LATER_OUT \
    | AUTOSAVE_FLUSH_ASIDE | AUTOSAVE_FLUSH_ASIDE_OLDER)

/* A save that changes at every check is written at most this often. */
#ifndef AUTOSAVE_BUSY_USEC
#define AUTOSAVE_BUSY_USEC 60000000
#endif

/* Save RAM this small, with an interval this short, is checked every
 * AUTOSAVE_SETTLE_USEC and written once a game's save ends: see
 * autosave_settled(). */
#define AUTOSAVE_SETTLE_SIZE     (1 << 20)
#define AUTOSAVE_SETTLE_INTERVAL 10
#define AUTOSAVE_SETTLE_USEC     2000000
/* Frames for a core whose rate is missing or out of range */
#define AUTOSAVE_SETTLE_FRAMES   120
#define AUTOSAVE_SETTLE_FPS_MAX  1000.0
#define AUTOSAVE_SETTLE_BURST    3

/* What an item's worker asks of a check by the item's generation
 * while it settles: whether it was quiet, a copy if it still is, or a
 * copy. */
#define AUTOSAVE_ASK_CHECK 0
#define AUTOSAVE_ASK_QUIET 1
#define AUTOSAVE_ASK_COPY  2

static void autosave_items_check(void);
static void autosave_retired_reap(bool jobs);
static autosave_t *autosave_start_job(struct save_file *f,
      const char *path, void *data, size_t len, size_t drop, int owed,
      int bits, int reason, bool copy_debt, bool settled, unsigned item,
      bool compress, bool kept, bool lent, bool *lent_file);
static void autosave_job_unlend(autosave_t *h);
static void autosave_final_unlend(autosave_t *h);
static void autosave_backs_keep(autosave_t *h, const void *image);
static void autosave_items_start(bool fresh);
static void autosave_items_free(bool carry);
static bool autosave_items_writing(void);
static void autosave_item_retire(unsigned i);
static bool save_item_slot_taken(unsigned i);
static bool save_item_slot_held(unsigned i);
static autosave_t *save_file_writer(const char *path);
static void autosave_take_copy(autosave_t *save);
static bool autosave_missed(const autosave_t *h);

static bool autosave_quitting(autosave_t *save)
{
   return retro_atomic_load_acquire_int(&save->quit) != 0;
}

static bool autosave_flush_waiting(autosave_t *save)
{
   return ((retro_atomic_load_acquire_int(&save->flush[0])
         | retro_atomic_load_acquire_int(&save->flush[1]))
         & AUTOSAVE_FLUSH_FULL) != 0;
}

/* A join of @save's worker, or of one it replaced, could wait for a
 * write: the worker is not idle, waiting for the copy it asked for. */
static bool autosave_writing(autosave_t *save)
{
   return   save->prev
         || !retro_atomic_load_acquire_int(&save->snapshot_requested)
         || autosave_flush_waiting(save);
}

/* Writes @image through the worker's own temporary, or in place where
 * the file can't be renamed (filestream_atomic_in_place()). False when
 * opening, writing, syncing or renaming failed: the file keeps its old
 * contents, unless written in place. */
static bool autosave_write(autosave_t *save, const void *image,
      size_t len, bool compress)
{
   int ret;
   intfstream_t *file = NULL;
   bool written       = false;
   bool in_place      = filestream_atomic_in_place(save->path);
   const char *out    = in_place ? save->path : save->tmp_path;

   save_item_make_dir(save->path);
   if (compress)
      file = intfstream_open_rzip_file(out, RETRO_VFS_FILE_ACCESS_WRITE);
   else
      file = intfstream_open_file(out,
            RETRO_VFS_FILE_ACCESS_WRITE, RETRO_VFS_FILE_ACCESS_HINT_SEQUENTIAL_BULK);

   if (file)
   {
      written = intfstream_write(file, image, len) == (int64_t)len;
      if (intfstream_flush(file) != 0)
         written = false;
      if (intfstream_close(file) != 0)
         written = false;
      free(file);
   }

   if (in_place)
      return written;
   /* A rename keeps the size and mtime on every backend that has one */
   if (written)
   {
      retro_atomic_fetch_add_seq_cst_int(&save->own_seq, 1);
      retro_atomic_store_release_int(&save->own_stat,
            save_file_stat(save->tmp_path));
   }
   ret = filestream_finish_atomic_suffix(save->target,
         autosave_tmp_suffix(save->target), written, true);
   if (ret == 1)
      filestream_delete(save->tmp_path);
   return ret == 0;
}

/* Main thread: @data, meant for @path, in a new file of its own while a
 * copy @f owes comes before its write; NULL when none is owed or none
 * could be made. */
static char *autosave_lend(struct save_file *f, const char *path,
      const void *data, size_t len, bool sync)
{
   unsigned i;
   char *rec;
   if (     !f
         || !(retro_atomic_load_acquire_int(&f->owed) & SAVE_FILE_OWED)
         || !(rec = (char*)malloc(PATH_MAX_LENGTH)))
      return NULL;
   /* Marked before it exists: a writer's find may run meanwhile */
   save_file_making(f, 1);
   for (i = 0; i < SAVE_FILE_LENT_MAX; i++)
      if (retro_atomic_cas_int(&f->lent[i], 0, SAVE_FILE_LENT_MAKING))
         break;
   if (     i < SAVE_FILE_LENT_MAX
         && save_backups_recover_new(rec, PATH_MAX_LENGTH, path, data, len,
            sync))
   {
      save_file_session_add(f, rec);
      retro_atomic_store_release_int(&f->lent[i], save_file_lent_key(rec));
   }
   else
   {
      if (i < SAVE_FILE_LENT_MAX)
         retro_atomic_store_release_int(&f->lent[i], 0);
      free(rec);
      rec = NULL;
   }
   save_file_making(f, -1);
   return rec;
}

/* Lent file @rec's image was written, or a newer one took its place.
 * Unmarked once deleted: no find takes it meanwhile. */
static void autosave_lent_drop(struct save_file *f, char **rec)
{
   if (!rec || !*rec)
      return;
   save_file_making(f, 1);
   if (filestream_delete(*rec) == 0)
   {
      save_file_session_drop(f, *rec);
      save_backups_changed();
   }
   save_file_lent_end(f, *rec);
   save_file_making(f, -1);
   free(*rec);
   *rec = NULL;
}

/* Lent file *@lent holds just the @len bytes it stands for: lent
 * whole, it holds the end a cut image drops too */
static bool save_file_lent_fits(char **lent, size_t len)
{
   return lent && *lent && path_get_size(*lent) == (int64_t)len;
}

/* A flush's image that could not be written: no later check has it. An
 * existing recovery file holding it wins; else, when its lent file
 * *@lent holds more (the end a cut drops), a file of its own is made;
 * else the lent file, if any, is the recovery file. Any other lent file
 * goes. The main thread shows the flag; a worker neither logs nor
 * notifies. A failed copy is told only when the image is lost.
 * @timeline as save_file_recover_own_in()'s. False when no recovery
 * file holds it. */
static bool autosave_recover(autosave_t *save, char **lent,
      const void *image, size_t len, bool copy_failed, bool timeline)
{
   char *rec  = NULL;
   bool made  = false;
   bool named = false;
   if (len)
      rec = (char*)malloc(PATH_MAX_LENGTH);
   /* Named once: the held file, say, may hold it already */
   if (rec && save_file_lent_fits(lent, len))
   {
      save_file_making(save->file, 1);
      if ((made = save_backups_recovered(rec, PATH_MAX_LENGTH, save->path,
               image, len, true, true, save_file_mine, save->file)))
         retro_atomic_store_release_int(&save->file->rec_name,
               save_file_held_name(rec));
      save_file_making(save->file, -1);
   }
   else if (rec)
      made = save_file_recover_own_in(save->file, rec, PATH_MAX_LENGTH,
            save->path, image, len, true, false, timeline) != 0;
   /* With the end a cut drops too, it beats no file */
   if (!made && lent && *lent)
   {
      free(rec);
      rec   = *lent;
      *lent = NULL;
      save_file_making(save->file, 1);
      /* Maybe lent unsynced: as the file it stands in for, kept if the
       * sync fails */
      save_backups_recovery_settle(rec, true, true);
      retro_atomic_store_release_int(&save->file->rec_name,
            save_file_held_name(rec));
      save_file_lent_end(save->file, rec);
      save_file_making(save->file, -1);
      made  = true;
   }
   autosave_lent_drop(save->file, lent);
   if (made && save->file)
   {
      named =  save_file_unhold(save->file, rec)
            && save_file_held_told(save->file, rec);
      retro_atomic_store_release_int(&save->file->rec_place,
            (int)save_backups_place_of(rec));
   }
   free(rec);
   if (save->file)
      retro_atomic_fetch_or_int(&save->file->flags, made
            ? (named ? 0 : SAVE_FILE_FLUSH_RECOVERED)
              | SAVE_FILE_RECOVERY_MADE
            : SAVE_FILE_FLUSH_LOST
              | (copy_failed ? SAVE_FILE_BACKUP_FAILED : 0));
   return made;
}

/* @image, taken at @era, whose copy failed, into @h's file's held
 * file, written synced with @sync, which its lent file *@rec becomes
 * when one is made; else the lent file goes. False when that file does
 * not hold it. */
static bool autosave_hold(autosave_t *h, char **rec, const void *image,
      size_t len, int era, bool sync)
{
   struct save_file *f = h->file;
   if (!save_file_hold_named(f, h->path, image, len, sync, true, era,
            NULL, 0, rec))
      return false;
   autosave_lent_drop(f, rec);
   retro_atomic_fetch_or_int(&f->flags, SAVE_FILE_BACKUP_FAILED
         | SAVE_FILE_BACKUP_HELD);
   return true;
}

/* Copy job @h's last image whose copy failed, once the job has closed:
 * held while it is still in its item's memory (not a state load's
 * flush), as at the main thread's save. Else it is recovered, as a
 * flush's image is; or, kept with no lent file and not @closing, it
 * stays only there. */
static void autosave_job_hold(autosave_t *h, bool closing)
{
   void *image = h->held_later ? h->later : h->final;
   size_t len  = h->held_later ? h->later_size : h->final_size;
   bool kept   = h->held_later ? h->later_kept : h->final_kept;
   /* later has no lent file; final's is of an older image */
   char **rec  = h->held_later ? NULL : &h->final_rec;
   h->job_held = false;
   if (h->held_later)
      autosave_lent_drop(h->file, &h->final_rec);
   if (     kept
         && autosave_hold(h, rec, image, len,
            h->held_later ? h->later_era : h->final_era, false))
      return;
   /* A lent file is on disk: kept, it beats only memory */
   if (closing || !kept || (rec && *rec))
   {
      autosave_recover(h, rec, image, len, true, true);
      return;
   }
   retro_atomic_fetch_or_int(&h->file->flags, SAVE_FILE_BACKUP_FAILED);
}

/* Worker, its write over: keeps the stat autosave_write() took of its
 * temporary, or, once the main thread began a write since @gen, its
 * main_gen at the commit's start, reads back what is there. In place
 * it is read back too, failed or not: what a failed write left is no
 * other program's. None when the main thread wrote: it kept its own. */
static void autosave_keep_stat(autosave_t *save, int seq, int gen,
      bool written)
{
   if (retro_atomic_load_acquire_int(&save->own_seq) == seq)
   {
      if (filestream_atomic_in_place(save->path))
         save_file_keep(save->file, save_file_stat(save->path), written);
   }
   else if (!written)
      return;
   else if (retro_atomic_load_seq_cst_int(&save->main_gen) == gen)
      save_file_keep(save->file,
            retro_atomic_load_acquire_int(&save->own_stat), true);
   else
      save_file_keep_stat(save->file, save->path);
}

/* Keeps @image, which the file holds, to compare the next one against. */
static void autosave_keep_image(autosave_t *save, const void *image,
      size_t len, bool flush)
{
   /* A slot's snapshot is read again only after its next fill, so
    * it becomes the image to compare against and the old one takes
    * that fill. An item's is lent until then. */
   if (     !flush && !save->for_item
         && image == save->snapshot)
   {
      void *prev         = save->buffer;
      size_t prev_cap    = save->buffer_cap;
      save->buffer       = save->snapshot;
      save->buffer_cap   = save->snapshot_cap;
      save->snapshot     = prev;
      save->snapshot_cap = prev_cap;
   }
   else
   {
      /* With no room to compare against, it is written again. */
      if (len > save->buffer_cap)
      {
         void *grown = realloc(save->buffer, len);
         if (!grown)
            return;
         save->buffer     = grown;
         save->buffer_cap = len;
      }
      memcpy(save->buffer, image, len);
   }
   if (save->bufsize != len)
      save->bufsize = len;
   save->unwritten  = false;
}

/* Writes @image, taken at main_gen @gen, after the copies the file
 * owes, unless it is the last one written. Its last @drop bytes go once
 * the file is copied for the cut. On failure the last written image and
 * unwritten stay, so the next check writes. A @flush image not written,
 * nor backed up by the main thread, goes to a recovery file, its lent
 * file *@rec if any, or when its copy failed to the held file: with
 * @hold here, else by autosave_job_hold(). Any other image older than
 * the main thread's last write is dropped. 0 bytes empty a save, but
 * make none. @compress: rzip. */
static void autosave_put(autosave_t *save, const void *image, size_t len,
      size_t drop, int gen, int era, bool flush, bool settled, bool hold,
      char **rec, bool compress)
{
   bool changed;
   bool paid;
   bool met   = false;
   int unpaid = 0;
   bool torn  = !settled && save->for_item;
   if (     save->unwritten && !len
         && !path_is_valid(save->path))
   {
      save->unwritten = false;
      return;
   }
   /* The main thread wrote the file since: buffer is not what it holds. */
   if (retro_atomic_load_acquire_int(&save->main_gen) != save->put_gen)
      save->unwritten = true;
   if (     !save->unwritten
         && (len == save->bufsize || len - drop == save->bufsize)
         && !memcmp(save->buffer, image, save->bufsize))
   {
      /* Against autosave_main_write(), as a write */
      if (!torn)
      {
         retro_atomic_fetch_add_seq_cst_int(&save->committing, 1);
         if (retro_atomic_load_seq_cst_int(&save->main_gen) == save->put_gen)
            save_file_set_torn(save->file, false);
         retro_atomic_store_release_int(&save->committing, 0);
      }
      return;
   }
   save->unwritten = true;
   if (retro_atomic_load_acquire_int(&save->copy_pending))
   {
      if (retro_atomic_load_acquire_int(&save->final_state)
            & AUTOSAVE_FLUSH_COPY_ONLY)
      {
         if (!save->copy_more && !drop && len == save->copy_size
               && !memcmp(image, save->copy, len))
            goto pay;
         autosave_take_copy(save);
      }
      if (retro_atomic_load_acquire_int(&save->copy_pending))
         goto unprotected;
   }
pay:
   if (     !save->for_item && !drop
         && save_file_holds_more(save->file, save->path, image, len))
   {
      save->put_settled = settled;
      save->put_gen     = gen;
      retro_atomic_store_release_int(&save->failed, 0);
      autosave_keep_image(save, image, len, flush);
      return;
   }
   changed         = save_file_differs(save->file, save->path);
   /* After the stat: the main thread's own write may be the change. */
   if (retro_atomic_load_acquire_int(&save->main_gen) != gen)
   {
      if (!flush)
         return;
      changed = false;
   }
   if (changed)
      save_file_owe(save->file, SAVE_BACKUP_CHANGED_ELSEWHERE);
   if (drop && save_file_longer_than(save->path, len - drop))
      save_file_owe(save->file, SAVE_BACKUP_CUT);
   /* A slot the main thread paid is not written */
   if (     !flush
         || !(retro_atomic_load_acquire_int(&save->flush[save->flush_take])
            & AUTOSAVE_FLUSH_PAID))
      save_file_owe_torn(save->file, torn);
   if (!drop)
      paid = save_file_pay(save->file, save->path, image, len,
            true, true, !flush, era, &changed,
            flush && save->for_item ? &unpaid : NULL, &met,
            0);
   else if ((paid = save_file_pay(save->file, save->path, image,
               len - drop, true, true, false, era, &changed, &unpaid, &met,
               0)))
      len -= drop;
   else if (unpaid == (1 << SAVE_BACKUP_CUT))
   {
      retro_atomic_fetch_or_int(&save->file->flags, SAVE_FILE_BACKUP_FAILED);
      paid = true;
   }
   else if (unpaid && !flush)
      retro_atomic_fetch_or_int(&save->file->flags, SAVE_FILE_BACKUP_FAILED
            | (save_file_hold(save->file, save->path, image, len, true,
                  true, era) ? SAVE_FILE_BACKUP_HELD : 0));
   if (paid)
   {
      bool dropped;
      bool written = false;
      int own_seq, own_gen;
      /* Told once its copy is made */
      if (changed)
         retro_atomic_fetch_or_int(&save->file->flags,
               SAVE_FILE_CHANGED_ELSEWHERE);
      /* Against autosave_main_write(): it sees this write under way,
       * or this sees its count. A flush's slot is flush_take's. */
      retro_atomic_fetch_add_seq_cst_int(&save->committing, 1);
      own_seq = retro_atomic_load_acquire_int(&save->own_seq);
      own_gen = retro_atomic_load_seq_cst_int(&save->main_gen);
      dropped = flush
         ? (retro_atomic_load_seq_cst_int(&save->flush[save->flush_take])
            & AUTOSAVE_FLUSH_PAID) != 0
         : retro_atomic_load_seq_cst_int(&save->main_gen) != gen;
      if (!dropped)
         written = autosave_write(save, image, len, compress);
      /* Before the commit ends: see autosave_file_changed() */
      if (!dropped)
         autosave_keep_stat(save, own_seq, own_gen, written);
      if (written)
         save_file_set_torn(save->file, torn);
      retro_atomic_store_release_int(&save->committing, 0);
      if (dropped)
         return;
      if (written)
      {
         save->put_settled = settled;
         retro_atomic_store_release_int(&save->failed, 0);
         save->put_gen    = gen;
         save->last_write = cpu_features_get_time_usec();
         save_file_record_landed(save->file, true);
         /* A job's next image, if any, is newer */
         if (save->job)
            return;
         autosave_keep_image(save, image, len, flush);
         return;
      }
      if (!flush && save->file)
         retro_atomic_fetch_or_int(&save->file->flags,
               SAVE_FILE_WRITE_FAILED);
   }
   retro_atomic_store_release_int(&save->failed, 1);
   if (!flush)
      return;
   if (!(retro_atomic_load_acquire_int(
               &save->flush[save->flush_take]) & AUTOSAVE_FLUSH_PAID))
   {
      if (save->job && !paid && save->file)
         save->job_held = true;
      else if (!(hold && !paid && save->file
            && autosave_hold(save, rec, image, len, era, true)))
         autosave_recover(save, rec, image, len, !paid, true);
   }
   /* A pay that only met a copy under way failed none */
   else if (!paid && save->file && !met)
      retro_atomic_fetch_or_int(&save->file->flags, SAVE_FILE_BACKUP_FAILED);
   return;

unprotected:
   if (flush)
   {
      retro_atomic_store_release_int(&save->failed, 1);
      autosave_recover(save, rec, image, len, true, true);
   }
}

/* save_file_aside_new()'s limit for the aside of slot @slot, in state @w
 * with its image written: the time of a save that holds newer memory,
 * else 0. Not a recovery file's: that can be the save's own, and the
 * next load tells only a newer one. */
static int64_t autosave_aside_limit(autosave_t *save, unsigned slot, int w)
{
   int64_t limit = 0;
   size_t len    = save->flush_size[slot];
   size_t drop   = save->flush_drop[slot];
   if (!(w & (AUTOSAVE_FLUSH_PAID | AUTOSAVE_FLUSH_ASIDE_OLDER)))
      return 0;
   /* The main thread wrote since, or that image landed, with the end a
    * cut drops or without */
   if (     (w & AUTOSAVE_FLUSH_PAID)
         ||    retro_atomic_load_acquire_int(&save->main_gen)
            != save->flush_gen[slot]
         || save_file_matches(save->path, save->flush_buf[slot], len)
         || (drop && save_file_matches(save->path, save->flush_buf[slot],
               len - drop)))
      path_get_mtime(save->path, &limit);
   return limit;
}

/* A state load's torn image, once the image of the slot it waits on is
 * written, which may need the disk's last room or replace a save that
 * holds it: in a recovery file unless the save or the newest one holds
 * it, as save_item_aside() sets one aside, but dated no later than a
 * save that holds newer memory. The main thread tells it. */
static void autosave_put_aside(autosave_t *save, unsigned slot)
{
   char *rec  = (char*)malloc(PATH_MAX_LENGTH);
   bool held  = save_file_matches(save->path, save->aside,
         save->aside_size);
   /* Read after the save: a main write that paid the slot may replace
    * what it held, with no copy */
   int w      = retro_atomic_load_acquire_int(&save->flush[slot]);
   if (     !(held && !(w & AUTOSAVE_FLUSH_PAID))
         && !(rec && save_file_aside_held(save->file, rec, save->path,
               save->aside, save->aside_size)))
   {
      bool made     = false;
      int64_t limit = autosave_aside_limit(save, slot, w);
      /* No memory for a name: its lent file has one */
      if (rec || (rec = save->aside_rec))
         made = save_file_aside_new(save->file, rec, save->path,
               save->aside, save->aside_size, limit, &save->aside_rec);
      if (made && save->file)
         retro_atomic_store_release_int(&save->file->aside_place,
               (int)save_backups_place_of(rec));
      if (save->file)
         retro_atomic_fetch_or_int(&save->file->flags, made
               ? SAVE_FILE_ASIDE_MADE : SAVE_FILE_FLUSH_LOST);
   }
   free(rec);
   autosave_lent_drop(save->file, &save->aside_rec);
   free(save->aside);
   save->aside = NULL;
}

/* Writes the next waiting flush, then owes what came with it. False
 * when none was waiting. */
static bool autosave_take_flush(autosave_t *save)
{
   int w, late;
   unsigned slot = save->flush_take;
   do
   {
      w = retro_atomic_load_acquire_int(&save->flush[slot]);
      if (!(w & AUTOSAVE_FLUSH_FULL))
         return false;
   } while (!retro_atomic_cas_int(&save->flush[slot], w,
            w | AUTOSAVE_FLUSH_OUT));
   /* The main thread fills no snapshot while a slot is full. */
   if (w & AUTOSAVE_FLUSH_SNAPSHOT)
   {
      if (!save->snapshot_put)
         autosave_put(save, save->snapshot, save->snapshot_size,
               save->snapshot_drop, save->snapshot_gen,
               save->snapshot_era, true, true, false, NULL,
               save->compress);
   }
   /* Backed up already: the main thread writes the file itself. */
   else if (!(w & AUTOSAVE_FLUSH_PAID))
      autosave_put(save, save->flush_buf[slot], save->flush_size[slot],
            save->flush_drop[slot], save->flush_gen[slot],
            save->flush_era[slot],
            !(w & AUTOSAVE_FLUSH_KEPT), save->flush_settled[slot],
            save->flush_hold[slot], &save->flush_rec[slot],
            save->flush_compress[slot]);
   autosave_lent_drop(save->file, &save->flush_rec[slot]);
   if (w & AUTOSAVE_FLUSH_ASIDE)
      autosave_put_aside(save, slot);
   /* Owed before the slot empties: a main write that finds it empty
    * makes them from the file. */
   if (!(retro_atomic_load_acquire_int(&save->flush[slot])
         & AUTOSAVE_FLUSH_PAID))
      save_file_owe_bits(save->file, save->flush_owed[slot]);
   late = retro_atomic_exchange_int(&save->flush[slot], 0);
   save_file_owe_bits(save->file, late & ~AUTOSAVE_FLUSH_BITS);
   save->flush_take = !slot;
   return true;
}

/* A copy job's image of an item that left: copied for copy_reason, else
 * recovered, else left to its orphan. The slot is then the main thread's
 * again. */
static void autosave_take_copy(autosave_t *save)
{
   enum save_backup_result res;
   enum save_backup_reason why   =
      (enum save_backup_reason)save->copy_reason;
   enum save_backups_place place = SAVE_BACKUPS_PLACE_COPIES;
   bool typed     = save->file && why == SAVE_BACKUP_CORE_CHANGED;
   bool durable   = true;
   if (typed && save->copy_result != AUTOSAVE_COPY_FAILED)
      retro_atomic_fetch_add_int(&save->file->type_images, 1);
   res = save_backups_copy_image_at(save->path,
         why, save->copy, save->copy_size, true, NULL, &place);
   save_file_copied(save->file, res);
   if (res == SAVE_BACKUP_FAILED)
   {
      durable = autosave_recover(save, NULL, save->copy,
            save->copy_size, true, false);
      save_file_image_recovered(save->file, why, durable);
   }
   else
   {
      if (save->file)
         save_file_image_paid(save->file, why);
      if (res == SAVE_BACKUP_MADE)
      {
         RARCH_LOG("[SRAM] Backed up \"%s\" (%s) before writing it.\n",
               save->path, save_backups_reason_name(why));
         if (typed)
            retro_atomic_store_release_int(&save->file->type_place,
                  (int)place + 1);
      }
   }
   if (durable)
   {
      save_file_owe_bits(save->file, save->copy_owed);
      if (typed)
         retro_atomic_fetch_sub_int(&save->file->type_images, 1);
      if (!save->job && !save->copy_more)
         retro_atomic_store_release_int(&save->copy_pending, 0);
   }
   save->copy_result = durable ? AUTOSAVE_COPY_DURABLE : AUTOSAVE_COPY_FAILED;
   retro_atomic_fetch_and_int(&save->final_state,
         ~AUTOSAVE_FLUSH_COPY_ONLY);
}

/* At the quit, after the flushes: a copy job's copy image first, then
 * the last image, or a newer one handed over, then a state load's
 * image waiting in later, each then owing what came with it; once none
 * waits, closes the slot. False until closed. */
static bool autosave_take_final(autosave_t *save)
{
   int w = retro_atomic_load_acquire_int(&save->final_state);
   if (w & AUTOSAVE_FLUSH_NEWEST)
   {
      /* The main thread fills it and notifies. */
      int key = retro_eventcount_prepare_wait(&save->ec);
      if (     retro_atomic_load_acquire_int(&save->final_state)
            & AUTOSAVE_FLUSH_NEWEST)
         retro_eventcount_commit_wait(&save->ec, key);
      else
         retro_eventcount_cancel_wait(&save->ec);
      return false;
   }
   if (w & AUTOSAVE_FLUSH_COPY_ONLY)
   {
      if (save->job)
      {
         autosave_take_copy(save);
         return false;
      }
      if (!(w & (AUTOSAVE_FLUSH_FULL | AUTOSAVE_FLUSH_LATER)))
      {
         retro_atomic_fetch_and_int(&save->final_state,
               ~AUTOSAVE_FLUSH_COPY_ONLY);
         return false;
      }
   }
   if (w & AUTOSAVE_FLUSH_FULL)
   {
      if (!retro_atomic_cas_int(&save->final_state, w,
               w | AUTOSAVE_FLUSH_OUT))
         return false;
      save->job_held   = false;
      save->held_later = false;
      autosave_put(save, save->final, save->final_size, save->final_drop,
            retro_atomic_load_acquire_int(&save->main_gen),
            save_file_era(save->file), true, save->final_settled, false,
            &save->final_rec, save->final_compress);
      if (!save->job_held)
         autosave_lent_drop(save->file, &save->final_rec);
      /* later, and a newer claim on it, stay */
      do
      {
         w = retro_atomic_load_acquire_int(&save->final_state);
      } while (!retro_atomic_cas_int(&save->final_state, w,
               w & (AUTOSAVE_FLUSH_LATER | AUTOSAVE_FLUSH_NEWEST
                  | AUTOSAVE_FLUSH_COPY_ONLY)));
      save_file_owe_bits(save->file, w & ~AUTOSAVE_FLUSH_BITS);
      return false;
   }
   if (w & AUTOSAVE_FLUSH_LATER)
   {
      if (!retro_atomic_cas_int(&save->final_state, w,
               (w & ~AUTOSAVE_FLUSH_LATER) | AUTOSAVE_FLUSH_LATER_OUT))
         return false;
      save->job_held   = false;
      save->held_later = true;
      autosave_put(save, save->later, save->later_size, save->later_drop,
            retro_atomic_load_acquire_int(&save->main_gen),
            save_file_era(save->file), true, save->later_settled, false,
            NULL, save->later_compress);
      save_file_owe_bits(save->file, save->later_owed);
      retro_atomic_fetch_and_int(&save->final_state,
            ~AUTOSAVE_FLUSH_LATER_OUT);
      return false;
   }
   return retro_atomic_cas_int(&save->final_state, w,
         AUTOSAVE_FLUSH_CLOSED);
}

/* Something for the worker: its copy, a flush, or quit. */
static bool autosave_woken(autosave_t *save)
{
   return   autosave_quitting(save)
         || !retro_atomic_load_acquire_int(&save->snapshot_requested)
         || autosave_flush_waiting(save);
}

/* AUTOSAVE_SETTLE_USEC of the core's own frames at @fps */
static unsigned autosave_settle_frames(double fps)
{
   if (!(fps >= 1.0 && fps <= AUTOSAVE_SETTLE_FPS_MAX))
      return AUTOSAVE_SETTLE_FRAMES;
   return (unsigned)(fps * (AUTOSAVE_SETTLE_USEC / 1000000) + 0.5);
}

/* Whether the snapshot, @changed since the previous check, is written
 * now. One not on disk is written at a check that sees it unchanged
 * once the core has run autosave_settle_frames() since it was first
 * seen, paid from credit (one write per 3 intervals, bursts of
 * AUTOSAVE_SETTLE_BURST), or @busy after it was first seen; a write
 * that failed an interval after it. A @checked item was answered by
 * its generation only because it is not on disk. */
static bool autosave_settled(autosave_t *save, struct autosave_settle *st,
      bool changed, bool checked, retro_time_t now, retro_time_t busy)
{
   retro_time_t cost = (retro_time_t)save->interval * 3000000;
   if (     !checked && !save->unwritten
         && retro_atomic_load_acquire_int(&save->main_gen) == save->put_gen
         && save->snapshot_size == save->bufsize
         && !memcmp(save->buffer, save->snapshot, save->bufsize))
   {
      st->dirty = false;
      return false;
   }
   if (!st->dirty)
   {
      st->dirty        = true;
      st->since        = now;
      st->since_frames = save->snapshot_frames;
   }
   if (save->unwritten)
      return now >= st->retry;
   if (now - st->since >= busy)
      return true;
   if (     changed
         || save->snapshot_frames - st->since_frames
            < autosave_settle_frames(save->snapshot_fps))
      return false;
   st->credit     += now - st->credit_time;
   st->credit_time = now;
   if (st->credit > AUTOSAVE_SETTLE_BURST * cost)
      st->credit  = AUTOSAVE_SETTLE_BURST * cost;
   if (st->credit < cost)
      return false;
   st->credit     -= cost;
   return true;
}

static void autosave_thread(void *data)
{
   autosave_t *save  = (autosave_t*)data;
   /* Cadence: the previous check's copy, as a CRC */
   uint32_t prev_crc = encoding_crc32(0,
         (const uint8_t*)save->buffer, save->bufsize);
   bool prev_changed = false;
   retro_time_t busy = (retro_time_t)save->interval * 1000000;
   struct autosave_settle st;
   bool settle       = false;
   /* A due check's copy is asked for */
   bool asked        = false;
   if (busy < AUTOSAVE_BUSY_USEC)
      busy = AUTOSAVE_BUSY_USEC;
   st.since          = 0;
   st.credit         = (retro_time_t)save->interval * 3000000
      * AUTOSAVE_SETTLE_BURST;
   st.credit_time    = cpu_features_get_time_usec();
   st.retry          = 0;
   st.since_frames   = 0;
   st.dirty          = false;

   while (!autosave_quitting(save))
   {
      /* Ask for a copy and wait until the main thread has made it. */
      retro_atomic_store_release_int(&save->snapshot_requested, 1);
      for (;;)
      {
         int key;
         if (autosave_woken(save))
            break;
         key = retro_eventcount_prepare_wait(&save->ec);
         if (autosave_woken(save))
         {
            retro_eventcount_cancel_wait(&save->ec);
            break;
         }
         retro_eventcount_commit_wait(&save->ec, key);
      }

      /* A flush goes first. Any copy already made is older or no newer
       * than what the next one holds: ask again. */
      if (autosave_take_flush(save))
         continue;
      if (autosave_quitting(save))
         break;
      /* Woken by a flush the main thread took back to replace. */
      if (retro_atomic_load_acquire_int(&save->snapshot_requested))
         continue;

      /* The snapshot remains ours until the next request. Settling
       * (by the item's generation, or a copy of 1 MiB or less), as
       * autosave_settled() says; otherwise written at the first check
       * after a quiet one, once it settles, or once per busy period
       * while it keeps changing; one not yet on disk (a failed or
       * dropped write) at once. */
      {
         bool checked     = save->checked;
         uint32_t crc     = checked ? prev_crc : encoding_crc32(0,
               (const uint8_t*)save->snapshot, save->snapshot_size);
         bool changed     = checked ? !save->check_quiet : crc != prev_crc;
         retro_time_t now = cpu_features_get_time_usec();
         bool due;
         settle           =    save->interval
                            && save->interval <= AUTOSAVE_SETTLE_INTERVAL
                            && (   checked || asked
                                || save->snapshot_size <= AUTOSAVE_SETTLE_SIZE);
         if (asked && !checked)
            due = true;
         else if (settle)
            due = autosave_settled(save, &st, changed, checked, now, busy);
         else
            due =    save->unwritten || !changed || !prev_changed
                  || now - save->last_write >= busy;
         asked            = due && checked;
         save->pending    = asked || (!due && (!settle || st.dirty));
         /* A quiet check's copy holds what it saw. */
         save->ask        = !asked ? AUTOSAVE_ASK_CHECK
                          : changed ? AUTOSAVE_ASK_COPY : AUTOSAVE_ASK_QUIET;
         if (asked)
            continue;
         if (due)
         {
            autosave_put(save, save->snapshot, save->snapshot_size,
                  save->snapshot_drop, save->snapshot_gen,
                  save->snapshot_era, false, save->settled, false, NULL,
                  save->compress);
            save->snapshot_put = true;
            if (!save->unwritten)
               st.dirty = false;
            st.retry     = now + (retro_time_t)save->interval * 1000000;
         }
         prev_crc     = crc;
         prev_changed = changed;
      }
      /* The main thread wrote since the copy: a newer one, not a rest */
      if (retro_atomic_load_acquire_int(&save->main_gen) != save->snapshot_gen)
      {
         st.retry = 0;
         continue;
      }

      /* Rest an interval; a flush or quit ends it early. */
      if (save->interval)
      {
         int key = retro_eventcount_prepare_wait(&save->ec);
         if (autosave_quitting(save) || autosave_flush_waiting(save))
            retro_eventcount_cancel_wait(&save->ec);
         else
            retro_eventcount_commit_wait_timeout(&save->ec, key, settle
                  ? AUTOSAVE_SETTLE_USEC
                  : (retro_time_t)save->interval * 1000000);
         autosave_take_flush(save);
      }
   }

   /* Handed over before the quit: no later check has these. */
   while (autosave_take_flush(save))
      ;
   while (!autosave_take_final(save))
      ;

   retro_atomic_store_release_int(&save->exited, 1);
}

/* A copy job: its image, then any handed after it, each after the
 * copies its file owes. */
static void autosave_job_thread(void *data)
{
   autosave_t *save = (autosave_t*)data;
   bool changed     = true;
   /* Before its image is taken, so a newer one handed meanwhile takes
    * its place; a copy-only image pays nothing of the file's. */
   if (     save->file
         && !retro_atomic_load_acquire_int(&save->file->type_images)
         && !(retro_atomic_load_acquire_int(&save->final_state)
            & AUTOSAVE_FLUSH_COPY_ONLY))
      save_file_pay_owed(save->file, save->path, NULL, 0, true, false,
            save_file_era(save->file), &changed, NULL, NULL, 0);
   while (!autosave_take_final(save))
      ;
   retro_atomic_store_release_int(&save->exited, 1);
}

/**
 * autosave_new_writer:
 * @path            : path to autosave file
 * @data            : pointer to buffer
 * @image           : NULL, or @data in a malloc'd block the writer keeps
 *                    as its buffer when it returns one
 * @len             : size of @data buffer
 * @interval        : interval at which saves should be performed.
 * @type            : the RETRO_MEMORY_* id @data was read from
 * @item            : the save item's index, SAVE_ITEMS_NONE for a slot
 * @unwritten       : @data is not on disk yet
 * @job             : a copy job, whose thread the caller starts
 * @file            : its file's session state, or NULL
 *
 * Create and initialize autosave object. Logs nothing: it is also
 * called from autosave_check().
 *
 * @return Pointer to new autosave_t object if successful, otherwise
 * NULL.
 **/
static autosave_t *autosave_new_writer(const char *path,
      const void *data, void *image, size_t len,
      unsigned interval, bool compress, unsigned type, unsigned item,
      bool unwritten, bool job, struct save_file *file)
{
   size_t      path_len, suffix_len;
   const char *suffix;
   void       *buf               = NULL;
   char       *target            = NULL;
   const char *to                = path;
   autosave_t *handle            = (autosave_t*)malloc(sizeof(*handle));
   if (!handle)
      return NULL;

   handle->compress              = compress;
   handle->flush_compress[0]     = compress;
   handle->flush_compress[1]     = compress;
   handle->final_compress        = compress;
   handle->later_compress        = compress;
   handle->ec_inited             = false;
   handle->job                   = job;
   handle->copy_reason           = SAVE_BACKUP_CORE_CHANGED;
   handle->job_held              = false;
   handle->held_later            = false;
   handle->final_kept            = false;
   handle->final_lent            = false;
   handle->later_lent            = false;
   handle->copy_lent             = false;
   handle->copy_result           = AUTOSAVE_COPY_UNATTEMPTED;
   handle->final_era             = 0;
   retro_atomic_int_init(&handle->quit, 0);
   retro_atomic_int_init(&handle->exited, 0);
   retro_atomic_int_init(&handle->snapshot_requested, 0);
   retro_atomic_int_init(&handle->flush[0], 0);
   retro_atomic_int_init(&handle->flush[1], 0);
   retro_atomic_int_init(&handle->main_gen, 0);
   retro_atomic_int_init(&handle->committing, 0);
   retro_atomic_int_init(&handle->own_stat, 0);
   retro_atomic_int_init(&handle->own_seq, 0);
   retro_atomic_int_init(&handle->failed, 0);
   retro_atomic_int_init(&handle->final_state, 0);
   retro_atomic_int_init(&handle->copy_pending, 0);
   handle->copy_more             = false;
   handle->copy_check            = false;
   handle->flush_owed[0]         = 0;
   handle->flush_owed[1]         = 0;
   handle->flush_gen[0]          = 0;
   handle->flush_gen[1]          = 0;
   handle->flush_era[0]          = 0;
   handle->flush_era[1]          = 0;
   handle->snapshot_era          = 0;
   handle->snapshot_gen          = 0;
   handle->snapshot_fps          = 0.0;
   handle->snapshot_frames       = 0;
   handle->put_gen               = 0;
   handle->last_write            = cpu_features_get_time_usec();
   handle->flush_fill            = 0;
   handle->flush_take            = 0;
   handle->bufsize               = len;
   handle->buffer_cap            = len;
   handle->snapshot_size         = len;
   handle->snapshot_cap          = len;
   handle->flush_size[0]         = len;
   handle->flush_size[1]         = len;
   handle->flush_cap[0]          = len;
   handle->flush_cap[1]          = len;
   handle->snapshot_drop         = 0;
   handle->flush_drop[0]         = 0;
   handle->flush_drop[1]         = 0;
   handle->final_drop            = 0;
   handle->exit_owed             = 0;
   handle->hand_held             = false;
   handle->final_size            = 0;
   handle->final_cap             = 0;
   handle->final_settled         = false;
   handle->generation            = 0;
   handle->check_generation      = 0;
   handle->refused_at            = 0;
   handle->ask                   = AUTOSAVE_ASK_CHECK;
   handle->kept_flush            = 0;
   handle->item                  = item;
   handle->for_item              = item != SAVE_ITEMS_NONE;
   handle->has_generation        = false;
   handle->refusing              = false;
   handle->checked               = false;
   handle->check_quiet           = false;
   handle->settled               = false;
   handle->flush_settled[0]      = false;
   handle->flush_settled[1]      = false;
   handle->flush_hold[0]         = false;
   handle->flush_hold[1]         = false;
   handle->fill_hold             = false;
   handle->snapshot_last         = false;
   handle->newest_settled        = false;
   handle->wrote_settled         = false;
   handle->reissued              = false;
   handle->snapshot_put          = true;
   handle->put_settled           = false;
   handle->interval              = interval;
   handle->type                  = type;
   handle->unwritten             = unwritten;
   handle->pending               = false;
   handle->file                  = file;
   handle->retry_time            = 0;
   handle->buffer                = NULL;
   handle->snapshot              = NULL;
   handle->flush_buf[0]          = NULL;
   handle->flush_buf[1]          = NULL;
   handle->final                 = NULL;
   handle->flush_rec[0]          = NULL;
   handle->flush_rec[1]          = NULL;
   handle->final_rec             = NULL;
   handle->flush_lent[0]         = false;
   handle->flush_lent[1]         = false;
   handle->lend                  = NULL;
   handle->copy                  = NULL;
   handle->copy_size             = 0;
   handle->copy_owed             = 0;
   handle->later                 = NULL;
   handle->aside                 = NULL;
   handle->aside_rec             = NULL;
   handle->prev                  = NULL;
   handle->thread                = NULL;

   /* Own the path string rather than borrowing it. The caller's
    * path comes from task_save_files->elems[i].data, freed by
    * path_deinit_savefile() during the deinit chain. The worker
    * thread reads handle->path via intfstream_open_*(). Owning
    * the string keeps the lifetime contract local to
    * autosave_new/autosave_free rather than depending on top-
    * level deinit ordering at every call site. */
   if (!(handle->path = strdup(path)))
   {
      free(handle);
      return NULL;
   }

   if (     (target = (char*)malloc(PATH_MAX_LENGTH))
         && content_write_target(target, PATH_MAX_LENGTH, path))
      to = target;
   path_len                      = strlen(to);
   suffix                        = autosave_tmp_suffix(to);
   suffix_len                    = strlen(suffix) + 1;
   /* One block, freed as tmp_path */
   if (!(handle->tmp_path = (char*)malloc(2 * path_len + suffix_len + 1)))
   {
      free(target);
      free(handle->path);
      free(handle);
      return NULL;
   }
   memcpy(handle->tmp_path, to, path_len);
   memcpy(handle->tmp_path + path_len, suffix, suffix_len);
   handle->target = handle->tmp_path + path_len + suffix_len;
   memcpy(handle->tmp_path + path_len + suffix_len, to, path_len + 1);
   free(target);

   /* At least a byte: malloc(0) may return NULL. */
   if (!(buf = image ? image : malloc(len ? len : 1)))
   {
      free(handle->tmp_path);
      free(handle->path);
      free(handle);
      return NULL;
   }

   handle->buffer                = buf;

   if (!image)
      memcpy(handle->buffer, data, handle->bufsize);

   handle->snapshot              = malloc(len ? len : 1);
   handle->flush_buf[0]          = malloc(len ? len : 1);
   handle->flush_buf[1]          = malloc(len ? len : 1);
   if (     item != SAVE_ITEMS_NONE
         && (handle->final = malloc(len ? len : 1)))
      handle->final_cap          = len;
   if (     handle->snapshot && handle->flush_buf[0] && handle->flush_buf[1]
         && (item == SAVE_ITEMS_NONE || handle->final))
      handle->ec_inited          = retro_eventcount_init(&handle->ec);

   if (     !handle->snapshot || !handle->flush_buf[0]
         || !handle->flush_buf[1] || !handle->ec_inited)
   {
      free(handle->snapshot);
      free(handle->flush_buf[0]);
      free(handle->flush_buf[1]);
      free(handle->final);
      if (handle->ec_inited)
         retro_eventcount_free(&handle->ec);
      free(handle->tmp_path);
      free(handle->path);
      if (!image)
         free(handle->buffer);
      free(handle);
      return NULL;
   }

   if (job)
      return handle;

   handle->thread                = sthread_create(autosave_thread, handle);

   if (!handle->thread)
   {
      free(handle->snapshot);
      free(handle->flush_buf[0]);
      free(handle->flush_buf[1]);
      free(handle->final);
      retro_eventcount_free(&handle->ec);
      free(handle->tmp_path);
      free(handle->path);
      if (!image)
         free(handle->buffer);
      free(handle);
      return NULL;
   }

   return handle;
}

static autosave_t *autosave_new(const char *path,
      const void *data, size_t len,
      unsigned interval, bool compress, unsigned type, bool unwritten,
      struct save_file *file)
{
   return autosave_new_writer(path, data, NULL, len, interval, compress,
         type, SAVE_ITEMS_NONE, unwritten, false, file);
}

/* The notices for what the worker raised: autosave's once per session,
 * a flush's each time, and with @log in the log too. */
static void save_file_check_notices(struct save_file *f, const char *path,
      bool log)
{
   int flags;
   const int raised = SAVE_FILE_BACKUP_FAILED | SAVE_FILE_BACKUP_HELD
      | SAVE_FILE_WRITE_FAILED
      | SAVE_FILE_FLUSH_RECOVERED | SAVE_FILE_FLUSH_LOST
      | SAVE_FILE_CHANGED_ELSEWHERE | SAVE_FILE_CUT_COPIED
      | SAVE_FILE_OTHER_COPIED | SAVE_FILE_ASIDE_MADE;
   if (     !f
         || !(retro_atomic_load_acquire_int(&f->flags) & raised))
      return;
   flags = retro_atomic_fetch_and_int(&f->flags, ~raised);
   if (flags & SAVE_FILE_BACKUP_FAILED)
      save_file_backup_notice(f, path,
            (flags & SAVE_FILE_BACKUP_HELD) != 0, false);
   if (     (flags & SAVE_FILE_WRITE_FAILED)
         && !(flags & SAVE_FILE_WRITE_NOTICED))
   {
      retro_atomic_fetch_or_int(&f->flags, SAVE_FILE_WRITE_NOTICED);
      save_file_notice(MSG_SAVE_WRITE_FAILED, path, false);
   }
   if (     (flags & SAVE_FILE_CHANGED_ELSEWHERE)
         && !(flags & SAVE_FILE_CHANGED_NOTICED))
   {
      retro_atomic_fetch_or_int(&f->flags, SAVE_FILE_CHANGED_NOTICED);
      save_file_place_notice(MSG_SAVE_CHANGED_ELSEWHERE, path,
            retro_atomic_load_acquire_int(&f->copy_place), true, false);
   }
   if (flags & SAVE_FILE_FLUSH_RECOVERED)
      save_file_place_notice(MSG_SAVE_WRITE_RECOVERED, path,
            retro_atomic_load_acquire_int(&f->rec_place), false, log);
   if (flags & SAVE_FILE_FLUSH_LOST)
      save_file_notice(MSG_SAVE_WRITE_FAILED, path, log);
   /* The notice save_item_aside_tell() shows for the main thread's */
   if (flags & SAVE_FILE_ASIDE_MADE)
      save_file_place_notice(MSG_SAVE_RECOVERY_NEWER, path,
            retro_atomic_load_acquire_int(&f->aside_place), false, log);
   if (flags & SAVE_FILE_CUT_COPIED)
      save_file_place_notice(MSG_SAVE_RAM_CUT_COPIED, path,
            retro_atomic_load_acquire_int(&f->cut_place), true, log);
   if (flags & SAVE_FILE_OTHER_COPIED)
      save_file_other_notice(f, path, log);
}

/**
 * autosave_free:
 * @handle          : pointer to autosave object
 * @log             : its last flush's failure is logged as well as shown;
 *                    not from autosave_check()
 *
 * @carry           : if not NULL, whether its last write was not memory
 *
 * Frees autosave object and all associated resources.
 **/
static void autosave_free(autosave_t *handle, bool log, bool *carry)
{
   retro_atomic_store_release_int(&handle->quit, 1);
   retro_eventcount_notify(&handle->ec);
   sthread_join(handle->thread);

   /* event_save_files_landed() can't ask it any more */
   if (autosave_missed(handle))
      save_files_missed = true;
   if (handle->job_held)
      autosave_job_hold(handle, log);
   /* Its failed image's, once a later image was written after it */
   autosave_lent_drop(handle->file, &handle->final_rec);
   save_file_settle_held(handle->file);
   /* No check runs after the worker's last flush. */
   save_file_check_notices(handle->file, handle->path, log);

   if (carry)
   {
      retro_ctx_memory_info_t mem_info;
      mem_info.id = handle->type;
      core_get_memory(&mem_info);
      /* The main thread wrote the file since: buffer is not what it
       * holds. */
      *carry =  handle->unwritten
             ||    handle->put_gen
                != retro_atomic_load_acquire_int(&handle->main_gen)
             || !mem_info.data || mem_info.size != handle->bufsize
             || memcmp(handle->buffer, mem_info.data, handle->bufsize);
   }

   autosave_job_unlend(handle);
   free(handle->snapshot);
   free(handle->flush_buf[0]);
   free(handle->flush_buf[1]);
   free(handle->final);
   free(handle->later);
   free(handle->aside);
   /* Left on disk, recovery files now */
   save_file_making(handle->file, 1);
   save_file_lent_end(handle->file, handle->flush_rec[0]);
   save_file_lent_end(handle->file, handle->flush_rec[1]);
   save_file_lent_end(handle->file, handle->aside_rec);
   save_file_making(handle->file, -1);
   free(handle->final_rec);
   free(handle->flush_rec[0]);
   free(handle->flush_rec[1]);
   free(handle->aside_rec);
   free(handle->copy);
   retro_eventcount_free(&handle->ec);

   if (handle->buffer)
      free(handle->buffer);
   handle->buffer = NULL;

   if (handle->path)
      free(handle->path);
   handle->path = NULL;
   free(handle->tmp_path);

   free(handle);
}

/* A handle and the retired ones it replaced, at the end of the session:
 * its notices may never be seen, so they are logged. @carry as for
 * autosave_free() of @handle. */
static void autosave_free_chain(autosave_t *handle, bool *carry)
{
   while (handle)
   {
      autosave_t *prev = handle->prev;
      autosave_free(handle, true, carry);
      handle = prev;
      carry  = NULL;
   }
}

/* Frees the retired handles behind @handle whose workers have ended.
 * A join after the worker's last store waits for no more than its
 * return. */
static void autosave_reap(autosave_t *handle)
{
   autosave_t **link = &handle->prev;
   while (*link)
   {
      autosave_t *old = *link;
      if (retro_atomic_load_acquire_int(&old->exited))
      {
         *link     = old->prev;
         old->prev = NULL;
         autosave_free(old, false, NULL);
      }
      else
         link = &old->prev;
   }
}

/* A new handle for slot @i over memory of a new size or place; the
 * retired one stays reachable from it until its worker has ended. */
static void autosave_replace(unsigned i,
      const retro_ctx_memory_info_t *mem_info)
{
   autosave_t *old    = autosave_state.list[i];
   /* The old worker waits for a copy or has ended: what it had not
    * written goes to the new one.  A new size is a change too: some
    * cores report only the extent in use. */
   bool    unwritten  = old->unwritten
      || old->bufsize != mem_info->size
      || memcmp(old->buffer, mem_info->data, old->bufsize) != 0;
   autosave_t *handle = autosave_new(old->path, mem_info->data,
         mem_info->size, old->interval, old->compress, old->type,
         unwritten, old->file);
   if (handle)
   {
      handle->prev           = old;
      autosave_state.list[i] = handle;
   }
   else
      old->retry_time = runloop_state_get_ptr()->iter_time
         + (retro_time_t)old->interval * 1000000;
}

static void autosave_carry_drop(void)
{
   free(autosave_state.carry);
   autosave_state.carry     = NULL;
   autosave_state.carry_num = 0;
   autosave_state.every     = false;
}

/* Slot @i's worker; with @unwritten, its first copy is written,
 * changed or not. A slot whose memory reports no size waits. */
static void autosave_start_slot(unsigned i, bool unwritten)
{
   retro_ctx_memory_info_t mem_info;
   autosave_t *auto_st = NULL;

   mem_info.id         = task_save_files->elems[i].attr.i;

   core_get_memory(&mem_info);
   content_mark_sized(i, &mem_info);

   if (!mem_info.data || mem_info.size == 0)
   {
      if (!autosave_state.waits[i])
         autosave_state.waits[i] = 2;
      return;
   }

   autosave_state.waits[i] = 0;
   if (!(auto_st = autosave_new(task_save_files->elems[i].data,
         mem_info.data,
         mem_info.size,
         autosave_state.interval,
         autosave_state.compression != RETRO_SAVE_COMPRESSION_OFF,
         mem_info.id,
         unwritten,
         save_file_get(i))))
   {
      RARCH_WARN("[SRAM] %s\n", msg_hash_to_str(MSG_AUTOSAVE_FAILED));
      return;
   }

   autosave_state.list[i] = auto_st;
}

/* The workers of slots @i and on */
static void autosave_start_slots(unsigned i)
{
   for (; i < autosave_state.num; i++)
   {
      struct save_file *f = save_file_get(i);
      if (save_item_slot_held(i))
         autosave_state.waits[i] = 1;
      else
         autosave_start_slot(i,
                  autosave_state.every
               || (i < autosave_state.carry_num && autosave_state.carry[i])
               || (f && f->given_back));
   }
}

/* The files listed since autosave started, a session's later consoles',
 * get workers at once: they replace none, so no join waits. */
static void autosave_start_added(void)
{
   unsigned i;
   unsigned char *waits;
   autosave_t **list;
   unsigned num = autosave_state.num;

   if (     !task_save_files
         || num >= task_save_files->size
         || runloop_state_get_ptr()->save_load_hold
         || !(list = (autosave_t**)realloc(autosave_state.list,
               task_save_files->size * sizeof(*list))))
      return;
   autosave_state.list  = list;
   if (!(waits = (unsigned char*)realloc(autosave_state.waits,
               task_save_files->size * sizeof(*waits))))
      return;
   autosave_state.waits = waits;
   autosave_state.num   = (unsigned)task_save_files->size;
   for (i = num; i < autosave_state.num; i++)
   {
      list[i]  = NULL;
      waits[i] = 0;
   }
   autosave_start_slots(num);
}

static bool autosave_start(unsigned compression,
      unsigned autosave_interval)
{
   autosave_t **list          = NULL;
   unsigned char *waits       = NULL;

   if (     autosave_interval < 1
         || !task_save_files
         || runloop_state_get_ptr()->save_load_hold
         || !(list = (autosave_t**)
            calloc(task_save_files->size, sizeof(*autosave_state.list))))
   {
      autosave_carry_drop();
      return false;
   }
   if (!(waits = (unsigned char*)calloc(task_save_files->size,
               sizeof(*waits))))
   {
      free(list);
      autosave_carry_drop();
      return false;
   }

   autosave_state.list     = list;
   autosave_state.waits    = waits;
   autosave_state.num      = (unsigned)task_save_files->size;
   autosave_state.interval = autosave_interval;
   autosave_state.compression = compression;

   autosave_start_slots(0);
   autosave_items_start(true);
   autosave_carry_drop();
   return true;
}

static void autosave_deinit_slots(bool *carry)
{
   unsigned i;

   for (i = 0; i < autosave_state.num; i++)
   {
      autosave_t *handle = autosave_state.list[i];
      if (handle)
         autosave_free_chain(handle, carry ? &carry[i] : NULL);
      autosave_state.list[i] = NULL;
   }

   free(autosave_state.list);
   free(autosave_state.waits);

   autosave_state.list     = NULL;
   autosave_state.waits    = NULL;
   autosave_state.num      = 0;
   autosave_state.interval = 0;
   autosave_state.restart  = false;
   autosave_items_free(carry != NULL);
}

void autosave_deinit(void)
{
   autosave_deinit_slots(NULL);
   autosave_carry_drop();
}

void autosave_deinit_carry(void)
{
   bool *carry = NULL;
   bool off    = !autosave_state.list;
   bool after  = autosave_state.load_started;
   autosave_carry_drop();
   if (!off)
      carry = (bool*)calloc(autosave_state.num, sizeof(*carry));
   autosave_state.carry_num    = carry ? autosave_state.num : 0;
   autosave_deinit_slots(carry);
   autosave_state.carry        = carry;
   autosave_state.every        = after && !carry;
   autosave_state.load_started = true;
}

/* autosave_restart()'s, once no join waits for a write and no hold
 * of the saves would keep autosave from starting again. */
static void autosave_restart_check(void)
{
   unsigned i;
   unsigned interval    = autosave_state.restart_interval;
   unsigned compression = autosave_state.restart_compression;
   if (     !autosave_state.restart || autosave_items_writing()
         || runloop_state_get_ptr()->save_load_hold)
      return;
   for (i = 0; i < autosave_state.num; i++)
      if (autosave_state.list[i] && autosave_writing(autosave_state.list[i]))
         return;
   /* Each waits for a copy, so its last write can be read: where that
    * is not memory, its successor writes its first copy. */
   autosave_deinit_carry();
   autosave_start(compression, interval);
}

/* Autosave again in @compression, an enum retro_save_compression,
 * every @autosave_interval seconds (0 ends it), at the first check no
 * writer it joins is writing: the main thread never waits for a copy
 * or a write. The old mode and interval apply until then. */
void autosave_restart(unsigned compression, unsigned autosave_interval)
{
   if (!autosave_state.interval)
      return;
   autosave_state.restart             = true;
   autosave_state.restart_compression = compression;
   autosave_state.restart_interval    = autosave_interval;
   /* Inside a lock scope memory is copied only once it ends */
   if (!autosave_state.depth)
      autosave_restart_check();
}

bool autosave_apply(unsigned compression, unsigned autosave_interval)
{
   if (autosave_state.interval)
   {
      if (autosave_interval)
         autosave_start_added();
      autosave_restart(compression, autosave_interval);
   }
   else
   {
      /* From off after the load's own start: what changed while off
       * is written at the first check. */
      autosave_state.every = autosave_state.load_started;
      autosave_start(compression, autosave_interval);
   }
   autosave_state.load_started = true;
   return autosave_state.interval != 0;
}

void autosave_lock(void)
{
   autosave_state.depth++;
}

void autosave_check(void)
{
   unsigned i;
   bool unsized_due;
   retro_time_t now;

   if (autosave_state.depth)
      return;
   autosave_restart_check();
   /* A core may report a save's size only once the game runs */
   now         = runloop_state_get_ptr()->iter_time;
   unsized_due = now >= autosave_state.unsized_retry;
   if (unsized_due)
      autosave_state.unsized_retry = now + AUTOSAVE_SETTLE_USEC;

   for (i = 0; i < autosave_state.num; i++)
   {
      retro_ctx_memory_info_t mem_info;
      autosave_t *handle = autosave_state.list[i];
      if (!handle)
      {
         /* Given back: once no other writer or waiting image has the
          * file, and at each check until its memory has a size. One
          * whose memory had no size at its start: at most once each
          * AUTOSAVE_SETTLE_USEC, so it costs no call a frame. */
         if (     task_save_files
               && (   autosave_state.waits[i] == 1
                   || (autosave_state.waits[i] && unsized_due))
               && !save_item_slot_held(i))
            autosave_start_slot(i, true);
         continue;
      }
      save_file_check_notices(handle->file, handle->path, false);
      if (handle->prev)
         autosave_reap(handle);
      save_file_settle_held(handle->file);
      mem_info.id        = handle->type;
      /* Retired: replaced once the core reports its memory again, and
       * no item has it. */
      if (autosave_quitting(handle))
      {
         if (     (  handle->retry_time
                  && runloop_state_get_ptr()->iter_time < handle->retry_time)
               || (task_save_files && save_item_slot_taken(i)))
            continue;
         core_get_memory(&mem_info);
         content_mark_sized(i, &mem_info);
         if (     mem_info.data
               && !(task_save_files && save_item_slot_held(i)))
            autosave_replace(i, &mem_info);
         continue;
      }
      /* The worker asked and is waiting: the snapshot is ours to fill
       * until the flag clears. None while a restart waits or Use This
       * Save holds the saves, so each worker comes to wait idle. */
      if (     autosave_state.restart
            || (runloop_state_get_ptr()->save_load_hold
               & SAVE_LOAD_HOLD_REPLACED)
            || !retro_atomic_load_acquire_int(&handle->snapshot_requested)
            || (task_save_files && save_item_slot_held(i)))
         continue;
      /* A core may move or resize its memory at any time. */
      core_get_memory(&mem_info);
      content_mark_sized(i, &mem_info);
      if (!mem_info.data || mem_info.size != handle->bufsize)
      {
         /* Retired only while its worker is idle. */
         if (autosave_flush_waiting(handle))
            continue;
         /* Its worker is idle, waiting for this copy: it ends without
          * writing again and is joined once it has. */
         retro_atomic_store_release_int(&handle->quit, 1);
         retro_eventcount_notify(&handle->ec);
         if (mem_info.data)
            autosave_replace(i, &mem_info);
         continue;
      }
      memcpy(handle->snapshot, mem_info.data, handle->bufsize);
      handle->snapshot_gen = retro_atomic_load_relaxed_int(&handle->main_gen);
      handle->snapshot_era = save_file_era(handle->file);
      handle->snapshot_frames = runloop_state_get_ptr()->core_frames;
      handle->snapshot_fps    = video_state_get_ptr()->av_info.timing.fps;
      retro_atomic_store_release_int(&handle->snapshot_requested, 0);
      retro_eventcount_notify(&handle->ec);
   }
   autosave_items_check();
}

void autosave_unlock(void)
{
   if (autosave_state.depth && !--autosave_state.depth)
      autosave_check();
}

/* False with no room for @len bytes: @slot is as it was. */
static bool autosave_grow(autosave_t *handle, unsigned slot, size_t len)
{
   void *grown;
   if (len <= handle->flush_cap[slot])
      return true;
   if (!(grown = realloc(handle->flush_buf[slot], len)))
      return false;
   handle->flush_buf[slot] = grown;
   handle->flush_cap[slot] = len;
   return true;
}

/* False with no room for @len bytes: @owed goes to the file. @aside:
 * the AUTOSAVE_FLUSH_ASIDE of the image it replaces, older than this
 * one. */
static bool autosave_fill(autosave_t *handle, unsigned slot,
      const void *data, size_t len, size_t drop, int owed, bool kept,
      bool settled, bool compress, int aside)
{
   if (!autosave_grow(handle, slot, len))
   {
      save_file_owe_bits(handle->file, owed);
      return false;
   }
   autosave_lent_drop(handle->file, &handle->flush_rec[slot]);
   handle->flush_lent[slot] = handle->lend != NULL;
   handle->flush_rec[slot] = handle->lend;
   handle->lend            = NULL;
   memcpy(handle->flush_buf[slot], data, len);
   handle->flush_size[slot] = len;
   handle->flush_drop[slot] = drop;
   handle->flush_owed[slot] = owed;
   handle->flush_settled[slot] = settled;
   handle->flush_compress[slot] = compress;
   handle->flush_gen[slot]  = retro_atomic_load_relaxed_int(
         &handle->main_gen);
   handle->flush_era[slot]  = save_file_era(handle->file);
   handle->flush_hold[slot] = handle->fill_hold;
   retro_atomic_store_release_int(&handle->flush[slot],
         (kept ? AUTOSAVE_FLUSH_FULL | AUTOSAVE_FLUSH_KEPT
               : AUTOSAVE_FLUSH_FULL)
         | (aside ? AUTOSAVE_FLUSH_ASIDE | AUTOSAVE_FLUSH_ASIDE_OLDER : 0));
   return true;
}

/* Main thread: @data in aside for the worker, with its lent file if
 * any, unless a slot's aside still waits */
static bool autosave_aside_fill(autosave_t *handle, const void *data,
      size_t len)
{
   if (     (  retro_atomic_load_acquire_int(&handle->flush[0])
             | retro_atomic_load_acquire_int(&handle->flush[1]))
          & AUTOSAVE_FLUSH_ASIDE)
      return false;
   if (!(handle->aside = malloc(len)))
      return false;
   memcpy(handle->aside, data, len);
   handle->aside_size = len;
   handle->aside_rec  = handle->lend;
   handle->lend       = NULL;
   return true;
}

/* Hands @data to the worker of @handle, written after any flush out
 * and before any later image, then @owed; its last @drop bytes go once
 * the file is copied for the cut. @kept: of memory that stays as it is.
 * @settled: taken while can_snapshot() said true. Replaces a kept or
 * backed up image not yet taken from the slot filled last, unless that
 * slot cannot grow to hold it. With both slots full otherwise, a kept
 * image is refused, as the worker then asks for a copy; a state load's
 * (@load) takes the place of another image filled last, owing what
 * that one owed, which gets no copy; any other adds only @owed, taken
 * if the slot filled last holds it. A state load's torn image of an
 * item takes no settled one's place, kept or not: with both slots
 * full, that one owes @owed, and this one goes to a recovery file once
 * that is written, refused while another waits for one.
 * Copies; never waits. False when not taken. */
static bool autosave_flush(autosave_t *handle, const void *data,
      size_t len, size_t drop, int owed, bool kept, bool settled,
      bool compress, bool load)
{
   bool took     = false;
   bool torn     = !settled && handle->item != SAVE_ITEMS_NONE;
   unsigned fill = handle->flush_fill;
   handle->snapshot_last  = false;
   handle->newest_settled = settled;
   for (;;)
   {
      int w = retro_atomic_load_acquire_int(&handle->flush[!fill]);
      bool same;
      bool aside;
      /* A torn image never takes a settled one's place */
      bool keep =    load && torn
                  && (w & (AUTOSAVE_FLUSH_FULL | AUTOSAVE_FLUSH_PAID))
                     == AUTOSAVE_FLUSH_FULL
                  && handle->flush_settled[!fill];
      if (     (w & (AUTOSAVE_FLUSH_KEPT | AUTOSAVE_FLUSH_PAID))
            && !(w & AUTOSAVE_FLUSH_OUT) && (w & AUTOSAVE_FLUSH_FULL)
            && !keep)
      {
         /* Fails only when the worker has just taken it. */
         if (!retro_atomic_cas_int(&handle->flush[!fill], w, 0))
            continue;
         /* Empty, it is this thread's; put back, never left empty
          * before the other, which would stall the next flush. */
         if (!autosave_grow(handle, !fill, len))
         {
            /* Owing @owed, no longer replaced as a kept image; a
             * paid one is never written */
            if (w & AUTOSAVE_FLUSH_PAID)
               save_file_owe_bits(handle->file, owed);
            else if (owed)
               w = (w & ~AUTOSAVE_FLUSH_KEPT) | owed;
            retro_atomic_store_release_int(&handle->flush[!fill], w);
            break;
         }
         took = autosave_fill(handle, !fill, data, len, drop,
               owed | ((w & AUTOSAVE_FLUSH_PAID)
                  ? 0 : handle->flush_owed[!fill])
               | (w & ~AUTOSAVE_FLUSH_BITS), kept, settled, compress,
               w & AUTOSAVE_FLUSH_ASIDE);
         break;
      }
      if (!(retro_atomic_load_acquire_int(&handle->flush[fill])
            & AUTOSAVE_FLUSH_FULL))
      {
         if ((took = autosave_fill(handle, fill, data, len, drop, owed,
                  kept, settled, compress, 0)))
            handle->flush_fill = !fill;
         break;
      }
      if (kept)
         break;
      /* Only this thread fills a slot */
      same =    (w & AUTOSAVE_FLUSH_FULL)
             && handle->flush_size[!fill] == len
             && handle->flush_drop[!fill] == drop
             && handle->flush_compress[!fill] == compress
             && !memcmp(handle->flush_buf[!fill], data, len);
      /* Fails only when the worker has just taken it, having finished
       * the other: the next turn fills that. */
      if (     load && !same && !keep && (w & AUTOSAVE_FLUSH_FULL)
            && !(w & AUTOSAVE_FLUSH_OUT))
      {
         if (!retro_atomic_cas_int(&handle->flush[!fill], w, 0))
            continue;
         if (!autosave_grow(handle, !fill, len))
         {
            retro_atomic_store_release_int(&handle->flush[!fill],
                  w | owed);
            break;
         }
         took = autosave_fill(handle, !fill, data, len, drop,
               owed | handle->flush_owed[!fill]
               | (w & ~AUTOSAVE_FLUSH_BITS), kept, settled, compress,
               w & AUTOSAVE_FLUSH_ASIDE);
         break;
      }
      /* Set aside after that slot's write, which it then owes */
      aside =    keep && !same && !(w & AUTOSAVE_FLUSH_OUT)
              && autosave_aside_fill(handle, data, len);
      /* Fails only when the worker has just finished it, and it finished
       * the other first: the next turn fills. */
      if (     (w & AUTOSAVE_FLUSH_FULL)
            && retro_atomic_cas_int(&handle->flush[!fill], w,
               (keep ? w & ~AUTOSAVE_FLUSH_KEPT : w) | owed
               | (aside ? AUTOSAVE_FLUSH_ASIDE : 0)))
      {
         /* Taken if that slot holds it or it is set aside */
         took = same || aside;
         /* The newest image it writes is still settled */
         if (keep)
            handle->newest_settled = true;
         break;
      }
      if (aside)
      {
         free(handle->aside);
         handle->aside     = NULL;
         handle->lend      = handle->aside_rec;
         handle->aside_rec = NULL;
      }
   }
   if (took && kept)
      handle->kept_flush = autosave_state.kept_flushes;
   retro_eventcount_notify(&handle->ec);
   return took;
}

/* autosave_flush() of an item's image a copy comes before: with
 * @hold, held if that copy fails, as the main thread's save holds it */
static bool autosave_flush_hold(autosave_t *handle, const void *data,
      size_t len, size_t drop, int owed, bool kept, bool settled,
      bool hold, bool compress, bool load)
{
   bool took;
   handle->fill_hold = hold;
   took              = autosave_flush(handle, data, len, drop, owed, kept,
         settled, compress, load);
   handle->fill_hold = false;
   return took;
}

/* autosave_flush_hold() of an item's image a copy comes before: on
 * disk, lent, until the worker writes it. *@lent_file, unless NULL:
 * the slot that took it has a lent file of these bytes, its own or one
 * the slot already held them in. *@refused, unless NULL: the lent file
 * of an image not taken nor kept, for autosave_flush_refused(). */
static bool autosave_flush_lent(autosave_t *handle, const void *data,
      size_t len, size_t drop, int owed, bool kept, bool settled,
      bool sync, bool hold, bool compress, bool load, bool *lent_file,
      char **refused)
{
   bool took;
   handle->lend = autosave_lend(handle->file, handle->path, data, len,
         sync);
   took         = autosave_flush_hold(handle, data, len, drop, owed, kept,
         settled, hold, compress, load);
   /* The slot filled or taken is the one before flush_fill; the worker
    * takes the other first, so its lent file is still there */
   if (lent_file)
      *lent_file = took && handle->flush_lent[!handle->flush_fill];
   if (!took && !kept && refused)
   {
      *refused     = handle->lend;
      handle->lend = NULL;
   }
   autosave_lent_drop(handle->file, &handle->lend);
   return took;
}

static void autosave_owe_final(autosave_t *h, int owed);

/* Main thread: @data takes the place of retired writer @h's last
 * image, or follows it once written; @owed is owed after it. @drop,
 * @settled and @compress as autosave_flush()'s. With @flush, a state
 * load's image also replaces a copy job's image waiting behind its
 * later one, taking over what that owed. Copies; never waits. 1 when
 * handed; 0 once the writer has closed: the main thread writes the file
 * itself; -1 while the last image is being written, is owed a copy of
 * itself or a later one waits: the next save hands it again.
 * *@lent_file: handed in a lent file. */
static int autosave_hand(autosave_t *h, const void *data, size_t len,
      size_t drop, int owed, bool settled, bool flush, bool sync,
      bool compress, bool *lent_file)
{
   int w;
   int carried;
   do
   {
      w       = retro_atomic_load_acquire_int(&h->final_state);
      carried = 0;
      if (w & AUTOSAVE_FLUSH_CLOSED)
         return 0;
      /* Never written before the later image */
      if (w & AUTOSAVE_FLUSH_LATER)
         return -1;
      if (     flush && h->job && (w & AUTOSAVE_FLUSH_LATER_OUT)
            && !(w & AUTOSAVE_FLUSH_OUT))
         carried = w & ~AUTOSAVE_FLUSH_BITS;
      else if (w & (AUTOSAVE_FLUSH_OUT | ~AUTOSAVE_FLUSH_BITS))
      {
         /* Handed if that image is this one: only this thread fills it */
         if (     !(w & AUTOSAVE_FLUSH_FULL)
               || h->final_size != len || h->final_drop != drop
               || h->final_compress != compress
               || memcmp(h->final, data, len))
            return -1;
         autosave_owe_final(h, owed);
         return 1;
      }
   } while (!retro_atomic_cas_int(&h->final_state, w,
            (w & (AUTOSAVE_FLUSH_COPY_ONLY | AUTOSAVE_FLUSH_LATER_OUT))
            | AUTOSAVE_FLUSH_NEWEST));
   /* A job may clear COPY_ONLY or LATER_OUT meanwhile: the bits are
    * changed, not stored. Never over an image another holds: it keeps
    * that one. */
   if (h->final_lent)
      autosave_final_unlend(h);
   if (len > h->final_cap)
   {
      void *grown = realloc(h->final, len);
      if (!grown)
      {
         /* A put-back took the image: none is left to write */
         if (!h->final)
            w &= ~AUTOSAVE_FLUSH_FULL;
         retro_atomic_fetch_or_int(&h->final_state,
               w & (AUTOSAVE_FLUSH_FULL | ~AUTOSAVE_FLUSH_BITS));
         retro_atomic_fetch_and_int(&h->final_state,
               ~AUTOSAVE_FLUSH_NEWEST);
         retro_eventcount_notify(&h->ec);
         return -1;
      }
      h->final     = grown;
      h->final_cap = len;
   }
   memcpy(h->final, data, len);
   h->final_size    = len;
   h->final_drop    = drop;
   h->final_settled = settled;
   h->final_compress = compress;
   h->final_era     = save_file_era(h->file);
   autosave_lent_drop(h->file, &h->final_rec);
   h->final_rec     = autosave_lend(h->file, h->path, data, len, sync);
   *lent_file       = h->final_rec != NULL;
   retro_atomic_fetch_or_int(&h->final_state,
         AUTOSAVE_FLUSH_FULL | owed | carried);
   retro_atomic_fetch_and_int(&h->final_state, ~AUTOSAVE_FLUSH_NEWEST);
   retro_eventcount_notify(&h->ec);
   return 1;
}

/* Main thread: claims copy job @h's later image while one waits; the
 * job waits until autosave_later_release() */
static bool autosave_later_claim(autosave_t *h)
{
   int w;
   do
   {
      w = retro_atomic_load_acquire_int(&h->final_state);
      if (!(w & AUTOSAVE_FLUSH_LATER))
         return false;
   } while (!retro_atomic_cas_int(&h->final_state, w,
            w | AUTOSAVE_FLUSH_NEWEST));
   return true;
}

static void autosave_later_release(autosave_t *h)
{
   retro_atomic_fetch_and_int(&h->final_state, ~AUTOSAVE_FLUSH_NEWEST);
   retro_eventcount_notify(&h->ec);
}

/* Main thread: a state load's @data, less its last @drop bytes once
 * copied for the cut, that retired writer @h could not take yet waits
 * in later, written after its last image, in place of an older one
 * waiting there; @owed, and what that one owed, is owed once it is.
 * @settled, @kept as autosave_start_job()'s. The writer takes @data;
 * with @lent, a put-back holds it too. False, @data still the caller's,
 * once the writer has closed or while it writes its later image.
 * Written rzip with @compress. */
static bool autosave_hand_later(autosave_t *h, void *data, size_t len,
      size_t drop, int owed, bool settled, bool kept, bool lent,
      bool compress)
{
   int w;
   do
   {
      w = retro_atomic_load_acquire_int(&h->final_state);
      if (w & (AUTOSAVE_FLUSH_CLOSED | AUTOSAVE_FLUSH_LATER_OUT))
         return false;
   } while (!retro_atomic_cas_int(&h->final_state, w,
            w | AUTOSAVE_FLUSH_NEWEST));
   if (w & AUTOSAVE_FLUSH_LATER)
      owed |= h->later_owed;
   if (h->later_lent)
      autosave_backs_keep(h, h->later);
   else
      free(h->later);
   h->later         = data;
   h->later_size    = len;
   h->later_drop    = drop;
   h->later_owed    = owed;
   h->later_settled = settled;
   h->later_compress = compress;
   h->later_kept    = kept;
   h->later_era     = save_file_era(h->file);
   h->later_lent    = lent;
   retro_atomic_fetch_or_int(&h->final_state, AUTOSAVE_FLUSH_LATER);
   autosave_later_release(h);
   return true;
}

/* Main thread: lends copy job @h @data, the image of an item that
 * left, its orphan's, copied for @reason before the last image it
 * holds or is handed next; @owed is owed once it is. False, @data
 * still the caller's, once it has lent a copy or closed, or while it
 * writes an image. */
static bool autosave_hand_copy(autosave_t *h, void *data, size_t len,
      int owed, int reason, bool copy_debt)
{
   int w = retro_atomic_load_acquire_int(&h->final_state);
   if (!h->job || h->copy || (w & (AUTOSAVE_FLUSH_CLOSED
               | AUTOSAVE_FLUSH_OUT | AUTOSAVE_FLUSH_LATER_OUT)))
      return false;
   /* The job reads these once it sees COPY_ONLY. */
   h->copy         = data;
   h->copy_size    = len;
   h->copy_owed    = owed;
   h->copy_reason  = reason;
   h->copy_result  = copy_debt ? AUTOSAVE_COPY_FAILED : AUTOSAVE_COPY_UNATTEMPTED;
   while (!retro_atomic_cas_int(&h->final_state, w,
            w | AUTOSAVE_FLUSH_COPY_ONLY))
   {
      w = retro_atomic_load_acquire_int(&h->final_state);
      if (w & (AUTOSAVE_FLUSH_CLOSED | AUTOSAVE_FLUSH_OUT
               | AUTOSAVE_FLUSH_LATER_OUT))
      {
         h->copy = NULL;
         return false;
      }
   }
   h->copy_lent = true;
   retro_eventcount_notify(&h->ec);
   return true;
}

/* Main thread: the newest image retired writer @h still writes, NULL
 * when none waits */
static const void *autosave_final_newest(autosave_t *h, size_t *len)
{
   int w = retro_atomic_load_acquire_int(&h->final_state);
   if (     (w & AUTOSAVE_FLUSH_LATER)
         || ((w & AUTOSAVE_FLUSH_LATER_OUT) && !(w & AUTOSAVE_FLUSH_FULL)))
   {
      *len = h->later_size;
      return h->later;
   }
   if (!(w & AUTOSAVE_FLUSH_FULL))
      return NULL;
   *len = h->final_size;
   return h->final;
}

/* @owed, owed once retired writer @h's last image is written; at once
 * when none waits. */
static void autosave_owe_final(autosave_t *h, int owed)
{
   int w;
   if (autosave_later_claim(h))
   {
      h->later_owed |= owed;
      autosave_later_release(h);
      return;
   }
   do
   {
      w = retro_atomic_load_acquire_int(&h->final_state);
      if (!(w & AUTOSAVE_FLUSH_FULL))
      {
         save_file_owe_bits(h->file, owed);
         return;
      }
   } while (!retro_atomic_cas_int(&h->final_state, w, w | owed));
}

/* Main thread, before it writes slot @i itself: an image the worker
 * took before this is older than the file and is not written over it.
 * The handle when one may still land after this write, else NULL. */
static autosave_t *autosave_main_write_handle(autosave_t *handle)
{
   if (!handle || autosave_quitting(handle))
      return NULL;
   retro_atomic_fetch_add_seq_cst_int(&handle->main_gen, 1);
   /* An item's snapshot is no longer its newest image */
   handle->snapshot_last = false;
   /* Under way, or a state load's image, which is never dropped */
   if (     retro_atomic_load_seq_cst_int(&handle->committing)
         || ((retro_atomic_load_acquire_int(&handle->flush[0])
            & (AUTOSAVE_FLUSH_FULL | AUTOSAVE_FLUSH_KEPT))
            == AUTOSAVE_FLUSH_FULL)
         || ((retro_atomic_load_acquire_int(&handle->flush[1])
            & (AUTOSAVE_FLUSH_FULL | AUTOSAVE_FLUSH_KEPT))
            == AUTOSAVE_FLUSH_FULL))
      return handle;
   return NULL;
}

static autosave_t *autosave_main_write(unsigned i)
{
   return i < autosave_state.num
      ? autosave_main_write_handle(autosave_state.list[i]) : NULL;
}

/* Main thread, before it writes the file of @handle itself: a state
 * load's image, or an item's snapshot, still in a slot is backed up
 * from the image, oldest first, as the worker would once it had
 * written it. The slot is then marked. False when a copy failed: the
 * file, which may hold that image with its copy not yet owed, must
 * stay as it is. */
static bool autosave_main_pay(autosave_t *handle, bool sync)
{
   unsigned n;
   for (n = 0; n < 2; n++)
   {
      unsigned r;
      unsigned slot = n ? !handle->flush_fill : handle->flush_fill;
      int w         = retro_atomic_load_acquire_int(&handle->flush[slot]);
      int owed      = handle->flush_owed[slot] | (w & ~AUTOSAVE_FLUSH_BITS);
      bool item     = handle->item != SAVE_ITEMS_NONE;
      /* The main thread fills no snapshot while a slot is full */
      bool snap     = (w & AUTOSAVE_FLUSH_SNAPSHOT) != 0;
      /* An item's image owing nothing is still written: it may be the
       * finished one an unfinished write must follow */
      if (     (w & (AUTOSAVE_FLUSH_FULL | AUTOSAVE_FLUSH_KEPT
               | AUTOSAVE_FLUSH_PAID)) != AUTOSAVE_FLUSH_FULL
            || (item && !owed))
         continue;
      /* An unfinished image's write keeps the finished file first */
      if (!snap)
         save_file_owe_torn(handle->file,
               item && !handle->flush_settled[slot]);
      for (r = 0; r < SAVE_BACKUP_REASON_LAST; r++)
      {
         unsigned seq = 0;
         enum save_backup_result res;
         if (!(owed & (1 << r)))
            continue;
         res = save_backups_copy_image(handle->path,
               (enum save_backup_reason)r,
               snap ? handle->snapshot : handle->flush_buf[slot],
               snap ? handle->snapshot_size : handle->flush_size[slot],
               sync, save_file_seq(handle->file, r, &seq));
         save_file_copied(handle->file, res);
         if (res == SAVE_BACKUP_FAILED)
            break;
         if (res == SAVE_BACKUP_MADE)
         {
            save_file_seq_made(handle->file, r, seq);
            RARCH_LOG("[SRAM] Backed up \"%s\" (%s) before writing it.\n",
                  handle->path,
                  save_backups_reason_name((enum save_backup_reason)r));
         }
      }
      if (r < SAVE_BACKUP_REASON_LAST)
         return false;
      /* Retried when the worker takes the image; ends when it has
       * written it and owed the copies, which the file write makes. */
      while (     (w & AUTOSAVE_FLUSH_FULL)
            && !retro_atomic_cas_int(&handle->flush[slot], w,
                  (w & AUTOSAVE_FLUSH_BITS) | AUTOSAVE_FLUSH_PAID))
         w = retro_atomic_load_acquire_int(&handle->flush[slot]);
   }
   return true;
}

/* Main thread, after autosave_main_pay() and before its own write of
 * @handle's file: an image the worker is writing, or a state load's
 * image not paid, can land over that write. One whose write begins
 * later is dropped: it sees main_gen or PAID. */
static bool autosave_may_land(autosave_t *handle)
{
   unsigned i;
   /* The pay's CAS is only acq_rel: against autosave_put()'s count,
    * then its read of PAID */
   retro_atomic_thread_fence_seq_cst();
   if (retro_atomic_load_seq_cst_int(&handle->committing))
      return true;
   for (i = 0; i < 2; i++)
      if ((retro_atomic_load_acquire_int(&handle->flush[i])
            & (AUTOSAVE_FLUSH_FULL | AUTOSAVE_FLUSH_KEPT
               | AUTOSAVE_FLUSH_PAID)) == AUTOSAVE_FLUSH_FULL)
         return true;
   return false;
}

/* The file holds @data now: the worker writes it again
 * after what may land later, an item's rzip with @compress. */
static void autosave_main_written(autosave_t *handle, const void *data,
      size_t len, bool compress)
{
   if (     handle
         && (handle->item != SAVE_ITEMS_NONE || len == handle->bufsize))
      autosave_flush(handle, data, len, 0, 0, true, handle->wrote_settled,
            handle->item != SAVE_ITEMS_NONE ? compress : handle->compress,
            false);
}

/* Slot @i's live worker, or NULL; its memory in @mem_info. */
static autosave_t *autosave_flushable(unsigned i,
      retro_ctx_memory_info_t *mem_info)
{
   autosave_t *handle;
   if (     i >= autosave_state.num
         || !(handle = autosave_state.list[i])
         || autosave_quitting(handle))
      return NULL;
   mem_info->id = handle->type;
   core_get_memory(mem_info);
   if (!mem_info->data || mem_info->size != handle->bufsize)
      return NULL;
   return handle;
}

/* Main thread: save_file_differs() for @path, less the own writes of
 * its workers, @list and those before it. One renamed in has the stat
 * its worker set before the rename; one in place has its stat only
 * after, so none counts while one writes or since one kept its stat.
 * Nor while a worker sets one: it may be hiding the last. */
static bool autosave_file_changed(autosave_t *list, struct save_file *f,
      const char *path)
{
   int stat, now;
   unsigned seq       = 0;
   bool in_place      = filestream_atomic_in_place(path);
   autosave_t *handle;
   for (handle = list; handle; handle = handle->prev)
      seq += (unsigned)retro_atomic_load_seq_cst_int(&handle->own_seq);
   if (     !f
         || !(stat = retro_atomic_load_acquire_int(&f->stat))
         || (now = save_file_stat(path)) == stat
         || now == 1)
      return false;
   for (handle = list; handle; handle = handle->prev)
   {
      if (     retro_atomic_load_seq_cst_int(&handle->own_stat) == now
            || (in_place
               && retro_atomic_load_seq_cst_int(&handle->committing)))
         return false;
      seq -= (unsigned)retro_atomic_load_seq_cst_int(&handle->own_seq);
   }
   return   !seq
         && !(in_place && retro_atomic_load_acquire_int(&f->stat) != stat);
}

/* Idle writer @h left the image it took at the last kept flush, or an
 * item's copy since, out of its file: no flush or copy follows while
 * Use This Save holds the saves */
static bool autosave_missed(const autosave_t *h)
{
   if (!h)
      return false;
   if (h->kept_flush == autosave_state.kept_flushes)
      return h->unwritten;
   return h->snapshot_last && h->pending;
}

#endif

bool autosave_quiet(const char *path)
{
#ifdef HAVE_THREADS
   unsigned i;
   if (autosave_items_writing())
      return false;
   for (i = 0; i < autosave_state.num; i++)
   {
      autosave_t *h = autosave_state.list[i];
      if (     h && autosave_writing(h)
            && (   h->kept_flush == autosave_state.kept_flushes
                || string_is_equal_noncase(h->path, path)))
         return false;
   }
#endif
   (void)path;
   return true;
}

static bool content_get_memory(retro_ctx_memory_info_t *mem_info,
      struct ram_type *ram, unsigned slot)
{
   ram->type     = task_save_files->elems[slot].attr.i;
   ram->path     = task_save_files->elems[slot].data;
   mem_info->id  = ram->type;

   core_get_memory(mem_info);
   content_mark_sized(slot, mem_info);

   if (!mem_info->data || mem_info->size == 0)
      return false;

   return true;
}

static bool save_file_of_item(const struct save_file *f);

/**
 * content_load_ram_file:
 * @slot             : index into task_save_files
 *
 * Load a RAM state from disk to memory.
 */
static bool content_load_ram_file(unsigned slot)
{
   int64_t rc;
   struct ram_type ram;
   retro_ctx_memory_info_t mem_info;
   void *buf           = NULL;
   bool success        = false;
   bool have_memory    = content_get_memory(&mem_info, &ram, slot);
   struct save_file *f = save_file_get(slot);

   /* On first run of content, SRAM file will
    * not exist. This is a common enough occurrence
    * that we should check before attempting to
    * invoke the relevant read_file() function */
   if (    (!ram.path || !*ram.path)
       || !path_is_valid(ram.path))
      return false;

   /* Not read now, so copied before anything writes over it. */
   if (!have_memory)
   {
      const char *core = runloop_state_get_ptr()->system.info.library_name;
      save_file_owe(f, SAVE_BACKUP_NOT_LOADED);
      RARCH_LOG("[SRAM] %s reported no memory for \"%s\" at load; "
            "left unread.\n", core ? core : "", ram.path);
      return false;
   }

#if defined(HAVE_COMPRESSION)
   /* Always use RZIP interface when reading SRAM
    * files - this will automatically handle uncompressed
    * data */
   if (!rzipstream_read_file(ram.path, &buf, &rc))
#else
   if (!filestream_read_file(ram.path, &buf, &rc))
#endif
   {
      /* rzip reads no header from an empty file */
      if (!path_get_size(ram.path))
         rc = 0;
      else
      {
         save_file_owe(f, SAVE_BACKUP_UNREADABLE);
         if (     f
               && !(retro_atomic_fetch_or_int(&f->flags,
                     SAVE_FILE_UNREADABLE_NOTICED)
                  & SAVE_FILE_UNREADABLE_NOTICED))
         {
            save_file_notice(MSG_SAVE_FILE_UNREADABLE, ram.path, true);
         }
         return false;
      }
   }

   if (rc > 0)
   {
      if (f)
         retro_atomic_store_release_size(&f->loaded, (size_t)rc);
      if (rc > (ssize_t)mem_info.size)
      {
         if (f)
            retro_atomic_fetch_or_int(&f->flags, SAVE_FILE_LARGER);
         RARCH_WARN("[SRAM] SRAM is larger than implementation expects, "
               "doing partial load (truncating %u %s %s %u).\n",
               (unsigned)rc,
               msg_hash_to_str(MSG_BYTES),
               msg_hash_to_str(MSG_TO),
               (unsigned)mem_info.size);
         rc = mem_info.size;
      }
      memcpy(mem_info.data, buf, (size_t)rc);
      success = true;
      if (f && !save_image_blank(buf, (size_t)rc))
         retro_atomic_fetch_or_int(&f->flags, SAVE_FILE_LOADED_NONBLANK);
   }
   else
   {
      /* What a write killed part-way leaves: loaded as if missing.
       * An item reading the same file has told it. */
      if (!save_file_of_item(f))
         save_file_notice(MSG_SAVE_FILE_EMPTY, ram.path, true);
   }

   if (buf)
      free(buf);

   return success;
}

/* @rec was named by this save of the files */
static bool save_items_rec_named(const char *rec)
{
   size_t i;
   for (i = 0; save_items_rec_shown && i < save_items_rec_shown->size; i++)
      if (save_file_same_path(rec, save_items_rec_shown->elems[i].data))
         return true;
   return false;
}

/* Recovery file @rec holds the image meant for @path: the user is
 * told, once */
static void save_file_rec_made(struct save_file *f, const char *path,
      const char *rec)
{
   bool named = false;
   if (f)
   {
      named =  save_file_unhold(f, rec)
            && save_file_held_told(f, rec);
      retro_atomic_fetch_or_int(&f->flags, SAVE_FILE_RECOVERY_MADE);
   }
   if (!named && !save_items_rec_named(rec))
      save_file_rec_notice(path, save_backups_place_of(rec), true);
   RARCH_WARN("[SRAM] Unsaved progress: \"%s\"\n", rec);
   if (save_items_rec_once && !save_items_rec_named(rec))
   {
      union string_list_elem_attr attr;
      attr.i = 0;
      if (!save_items_rec_shown)
         save_items_rec_shown = string_list_new();
      if (save_items_rec_shown)
         string_list_append(save_items_rec_shown, rec, attr);
   }
}

/* The image a close or flush write could not put in @path goes to a
 * recovery file, uncompressed; either way the user is told. An erase
 * leaves nothing to recover. @timeline as save_file_recover_own_in()'s.
 * False when it is lost. */
static bool save_file_recover_in(struct save_file *f, const char *path,
      const void *data, size_t len, bool sync, bool timeline)
{
   bool made  = false;
   char *rec  = NULL;
   if (     len
         && (rec = (char*)malloc(PATH_MAX_LENGTH))
         && save_file_recover_own_in(f, rec, PATH_MAX_LENGTH, path, data,
               len, sync, false, timeline))
   {
      save_file_rec_made(f, path, rec);
      made = true;
   }
   else
      save_file_notice(MSG_SAVE_WRITE_FAILED, path, true);
   free(rec);
   return made;
}

static bool save_file_recover(struct save_file *f, const char *path,
      const void *data, size_t len, bool sync)
{
   return save_file_recover_in(f, path, data, len, sync, true);
}

#ifdef HAVE_THREADS
/* An image a worker did not take goes to a recovery file: its lent
 * file *@lent, if any, unless an existing one holds it. A save of the
 * files says it is only in memory. */
static bool autosave_flush_refused(struct save_file *f, const char *path,
      const void *data, size_t len, bool sync, char **lent)
{
   char *rec = lent && *lent ? (char*)malloc(PATH_MAX_LENGTH) : NULL;
   if (rec)
   {
      save_file_making(f, 1);
      if (save_backups_recovered(rec, PATH_MAX_LENGTH, path, data, len,
               true, true, save_file_mine, f))
         autosave_lent_drop(f, lent);
      else
      {
         strlcpy(rec, *lent, PATH_MAX_LENGTH);
         free(*lent);
         *lent = NULL;
         save_file_lent_end(f, rec);
      }
      if (f)
         retro_atomic_store_release_int(&f->rec_name,
               save_file_held_name(rec));
      save_file_making(f, -1);
      save_file_rec_made(f, path, rec);
      free(rec);
   }
   else
   {
      autosave_lent_drop(f, lent);
      save_file_recover(f, path, data, len, sync);
   }
   save_files_in_memory = true;
   return false;
}
#endif

/* Unsaved progress from an earlier session newer than the save, once a
 * session. */
static void save_file_check_recovery_at(struct save_file *f,
      const char *path)
{
   char *rec;
   int64_t mtime       = INT64_MIN;
   if (     !f
         || string_is_empty(path)
         || (retro_atomic_load_acquire_int(&f->flags)
            & SAVE_FILE_RECOVERY_NOTICED)
         || !(rec = (char*)malloc(PATH_MAX_LENGTH)))
      return;
   /* An empty save is as old as a missing one */
   if (!path_get_mtime(path, &mtime) || !path_get_size(path))
      mtime = INT64_MIN;
   if (save_backups_find_mine(rec, PATH_MAX_LENGTH, path, mtime,
            save_file_not_lent, f))
   {
      retro_atomic_fetch_or_int(&f->flags, SAVE_FILE_RECOVERY_NOTICED);
      save_file_place_notice(MSG_SAVE_RECOVERY_NEWER, path,
            save_backups_place_of(rec), false, true);
      RARCH_WARN("[SRAM] Unsaved progress: \"%s\"\n", rec);
   }
   free(rec);
}

static void save_file_check_recovery(unsigned slot)
{
   save_file_check_recovery_at(save_file_get(slot),
         task_save_files->elems[slot].data);
}

/* A recovery file this session made stays newer than the save the
 * session wrote after it (SAVE_FILE_WRITTEN_AFTER): the next load
 * announces it. */
static void save_file_keep_recovery_at(struct save_file *f,
      const char *path)
{
   char *rec;
   int64_t saved       = 0;
   int64_t made        = 0;
   if (     !f
         || !(retro_atomic_load_acquire_int(&f->flags)
            & SAVE_FILE_WRITTEN_AFTER)
         || !path_get_mtime(path, &saved)
         || !(rec = (char*)malloc(PATH_MAX_LENGTH)))
      return;
   /* 2 s, not 1: FAT keeps whole 2 s, and older vfat reads back the
    * time asked for until the inode is dropped. */
   if (     save_backups_find_mine(rec, PATH_MAX_LENGTH, path, INT64_MIN,
               save_file_not_lent, f)
         && path_get_mtime(rec, &made)
         && made <= saved)
      path_set_mtime(rec, saved + 2);
   free(rec);
}

static void save_file_keep_recovery(unsigned slot)
{
   save_file_keep_recovery_at(save_file_get(slot),
         task_save_files->elems[slot].data);
}

/* @path holds @data, compared in place */
bool save_file_matches(const char *path, const void *data,
      size_t len)
{
#if defined(HAVE_COMPRESSION)
   /* rzip refuses a 0-byte file. */
   return   (!len && !path_get_size(path))
         || rzipstream_matches_buf(path, data, len);
#else
   return filestream_matches_buf(path, data, len);
#endif
}

/**
 * content_save_image:
 * @type             : @path's memory type, for the log
 * @live             : @path's live worker, told of a write, or NULL
 * @paid             : false: a state load's image could not be backed
 *                     up, so the file stays as it is
 * @worker           : takes the write while it makes a copy the write
 *                     owes, or NULL
 * @own              : @path's workers, whose writes are no outside change
 * @skip             : reasons owed that this write goes ahead without
 * @torn             : @data was taken while can_snapshot() said false
 *
 * Saves @data as @path's image; the rest as content_save_ram_slot().
 */
static bool content_save_image(struct save_file *f, const char *path,
      unsigned type, const void *data, size_t len, bool compress,
      bool sync, bool rewrite, bool copy, bool flush, bool kept,
      autosave_t *live, bool paid, autosave_t *worker, autosave_t *own,
      int skip, bool torn)
{
   bool changed;

   /* Quick check: if the file already exists and matches
    * current memory contents, skip the write entirely.
    * This is the common case when autosave has been running. */
   if (   path && *path
       && (!rewrite || type != SAVE_ITEMS_NONE)
       &&  path_is_valid(path))
   {
      /* Compared in place rather than slurped, in both lanes.  The
       * old path allocated a second copy of the whole save file
       * purely to memcmp it and free it, and checked the size only
       * after the read had already happened - so a save that had
       * changed size, the one case where the answer is knowable for
       * free, still paid a full-size allocation and a full-file read
       * (a full decompress, in the compressed lane).  Cores with
       * megabytes of save RAM paid that on every save, against a
       * memory budget that on the handheld targets is the scarce
       * resource.
       *
       * Size first, then compare without owning a copy, stopping at
       * the first differing byte - which is the case that goes on to
       * write. */
      if (     (!rewrite && save_file_matches(path, data, len))
            || (  type != SAVE_ITEMS_NONE
               && save_file_holds_more(f, path, data, len)))
      {
         RARCH_LOG("[SRAM] %s \"%s\" (unchanged, skipping write).\n",
               msg_hash_to_str(MSG_SAVED_SUCCESSFULLY_TO),
               path);
         if (!torn)
            save_file_set_torn(f, false);
#ifdef HAVE_THREADS
         autosave_main_written(live, data, len, compress);
#endif
         if (sync)
            content_save_synced = true;
         return true;
      }
   }

#ifdef HAVE_THREADS
   changed = autosave_file_changed(own, f, path);
#else
   changed = save_file_differs(f, path);
#endif
   if (changed)
      save_file_owe(f, SAVE_BACKUP_CHANGED_ELSEWHERE);
   if (paid)
      save_file_owe_torn(f, torn);
   if (     !paid
         || !save_file_pay(f, path, data, len,
               copy, sync, kept || (!sync && !flush), save_file_era(f),
               &changed, NULL, NULL, skip))
   {
#ifdef HAVE_THREADS
      /* The worker is making a copy this write owes: it writes this
       * memory after it. */
      if (     paid && copy && f && worker
            && (retro_atomic_load_acquire_int(&f->owed)
               & (((1 << SAVE_BACKUP_REASON_LAST) - 1) << SAVE_FILE_PAYING)))
      {
         char *refused = NULL;
         bool took     = worker->item != SAVE_ITEMS_NONE
            ? autosave_flush_lent(worker, data, len, 0, 0, false,
                  worker->wrote_settled, sync, kept || (!sync && !flush),
                  compress, flush && !kept, NULL, &refused)
            : autosave_flush(worker, data, len, 0, 0, false,
                  worker->wrote_settled, worker->compress, flush && !kept);
         if (!took)
            return autosave_flush_refused(f, path, data, len, sync,
                  &refused);
         content_save_written();
         return true;
      }
#endif
      if (rewrite)
         save_files_unsynced = true;
      if (!copy)
      {
         RARCH_LOG("[SRAM] \"%s\" is written once it is backed up.\n",
               path);
         return false;
      }
      /* The image stays in memory and in the session's recovery file */
      if (kept || (!sync && !flush))
      {
         if (f)
         {
            bool held = (retro_atomic_fetch_and_int(&f->flags,
                     ~(SAVE_FILE_BACKUP_FAILED | SAVE_FILE_BACKUP_HELD))
                  & SAVE_FILE_BACKUP_HELD) != 0;
            save_file_backup_notice(f, path, held, true);
            if (held)
               save_files_held = true;
            else
               save_files_in_memory = true;
         }
         return false;
      }
      if (!len)
         RARCH_WARN("[SRAM] \"%s\" not emptied: it could not be "
               "backed up.\n", path);
      /* At a close: into the session's recovery file, named already */
      if (!flush && f)
      {
         bool held;
         char *rec = (char*)calloc(1, PATH_MAX_LENGTH);
         held      = save_file_hold_named(f, path, data, len, sync, false,
               save_file_era(f), rec, rec ? PATH_MAX_LENGTH : 0, NULL);
         if (held)
            RARCH_WARN("[SRAM] Unsaved progress: \"%s\"\n",
                  rec && *rec ? rec : path);
         free(rec);
         if (held)
            return false;
      }
      if (     !save_file_recover(f, path, data, len, sync)
            && f)
         retro_atomic_fetch_or_int(&f->flags, SAVE_FILE_BACKUP_FAILED);
      return false;
   }

   if (     changed
         && !(retro_atomic_fetch_or_int(&f->flags, SAVE_FILE_CHANGED_NOTICED)
            & SAVE_FILE_CHANGED_NOTICED))
      save_file_place_notice(MSG_SAVE_CHANGED_ELSEWHERE, path,
            retro_atomic_load_acquire_int(&f->copy_place), true, true);
   /* A shorter write, often an old core's, copied the file first */
   if (     f
         && (retro_atomic_fetch_and_int(&f->flags, ~SAVE_FILE_CUT_COPIED)
            & SAVE_FILE_CUT_COPIED))
      save_file_place_notice(MSG_SAVE_RAM_CUT_COPIED, path,
            retro_atomic_load_acquire_int(&f->cut_place), true, true);
   if (     f
         && (retro_atomic_fetch_and_int(&f->flags, ~SAVE_FILE_OTHER_COPIED)
            & SAVE_FILE_OTHER_COPIED))
      save_file_other_notice(f, path, true);

   if (!sync)
      save_files_unsynced = true;

   if (type == SAVE_ITEMS_NONE)
      RARCH_LOG("[SRAM] Saving \"%s\".\n", path);
   else
      RARCH_LOG("[SRAM] %s #%u %s \"%s\".\n",
            msg_hash_to_str(MSG_SAVING_RAM_TYPE),
            RUNLOOP_MEMORY_TYPE(type),
            msg_hash_to_str(MSG_TO),
            path);

   save_item_make_dir(path);
   /* Write via a temporary file, so a crash or power loss mid-save
    * leaves the previous save intact instead of a truncated one; in
    * place where there is no rename (filestream_atomic_in_place()). */
   {
      bool written;
      char *target   = (char*)malloc(PATH_MAX_LENGTH);
      const char *to = target
         && content_write_target(target, PATH_MAX_LENGTH, path)
         ? target : path;
#if defined(HAVE_COMPRESSION)
      if (compress)
      {
         char tmp_path[PATH_MAX_LENGTH];
         if (filestream_atomic_in_place(path))
            written = rzipstream_write_file(path, data, len);
         else
            written =    filestream_atomic_temp_name(tmp_path,
                           sizeof(tmp_path), to)
                      && content_finish_tmp(to, rzipstream_write_file(
                           tmp_path, data, len), sync);
      }
      else
#endif
         written = sync
            ? filestream_write_file_atomic_synced(
                  to, data, len)
            : filestream_write_file_atomic(
                  to, data, len);
      free(target);
      if (!written)
         goto fail;
   }

   save_file_keep_stat(f, path);
   save_file_set_torn(f, torn);
   save_file_record_landed(f, false);
   content_save_written();
#ifdef HAVE_THREADS
   autosave_main_written(live, data, len, compress);
#endif
   if (sync)
      content_save_synced = true;
   RARCH_LOG("[SRAM] %s \"%s\".\n",
         msg_hash_to_str(MSG_SAVED_SUCCESSFULLY_TO),
         path);

   return true;

fail:
   /* What a write in place left is no other program's */
   if (filestream_atomic_in_place(path))
      save_file_keep(f, save_file_stat(path), false);
   if (rewrite)
      save_files_unsynced = true;
   save_files_in_memory = true;
   RARCH_ERR("[SRAM] %s.\n",
         msg_hash_to_str(MSG_FAILED_TO_SAVE_SRAM));
   if (kept)
   {
      if (     f
            && !(retro_atomic_fetch_or_int(&f->flags,
                  SAVE_FILE_WRITE_NOTICED)
               & SAVE_FILE_WRITE_NOTICED))
         save_file_notice(MSG_SAVE_WRITE_FAILED, path, true);
      return false;
   }
   save_file_recover(f, path, data, len, sync);
   return false;
}

/**
 * content_save_ram_slot:
 * @slot             : index into task_save_files
 * @compress         : whether to use rzip compression
 * @sync             : wait for the disk before replacing
 * @rewrite          : write even if the file matches memory
 * @copy             : the safety copies the file owes may be made here
 * @flush            : a state load replaces the image next: one that
 *                     cannot be written goes to a recovery file
 * @kept             : the image stays in memory: a failed write is
 *                     shown once a session
 * @present          : set true when @slot has memory to save or erase
 *
 * Save a RAM state from memory to disk.
 * Skips the write if the on-disk content already
 * matches memory (common when autosave has been active).
 */
static bool content_save_ram_slot(unsigned slot, bool compress, bool sync,
      bool rewrite, bool copy, bool flush, bool kept, bool *present)
{
   struct ram_type ram;
   retro_ctx_memory_info_t mem_info;
   struct save_file *f;
   autosave_t *handle = NULL;
   autosave_t *worker = NULL;
   autosave_t *own    = NULL;
   bool paid          = true;
#ifdef HAVE_THREADS
   bool landing       = false;
   retro_ctx_memory_info_t worker_mem;
#endif

   /* Memory that had a size this session and reports 0 bytes, its
    * pointer kept, was erased: its save is emptied. */
   if (     !content_get_memory(&mem_info, &ram, slot)
         && (     !mem_info.data
               || !task_save_files->elems[slot].userdata
               || !path_is_valid(ram.path)))
      return false;
   if (present)
      *present = true;
   f = save_file_get(slot);
#ifdef HAVE_THREADS
   /* Written in place (no rename): while its worker lives only the
    * worker writes it, this image after its own and recovered if that
    * fails. */
   if (filestream_atomic_in_place(ram.path))
   {
      retro_ctx_memory_info_t live;
      if ((handle = autosave_flushable(slot, &live)))
      {
         if (!autosave_flush(handle, live.data, live.size, 0, 0, false,
               false, handle->compress, flush && !kept))
            return autosave_flush_refused(f, ram.path, live.data,
                  live.size, sync, NULL);
         content_save_written();
         return true;
      }
      /* A worker of the old size still writing: the next check retires
       * it, and its replacement writes this memory at once. A state
       * load's image, which that memory won't hold, is recovered. */
      if (autosave_main_write(slot))
      {
         if (flush)
            save_file_recover(f, ram.path, mem_info.data, mem_info.size,
                  sync);
         else
            save_files_in_memory = true;
         return false;
      }
   }
   else if ((handle = autosave_main_write(slot)) && copy)
      paid = autosave_main_pay(handle, sync);
   landing = handle && autosave_may_land(handle);
   worker  = autosave_flushable(slot, &worker_mem);
   if (slot < autosave_state.num)
      own = autosave_state.list[slot];
#endif

   if (!content_save_image(f, ram.path, ram.type, mem_info.data,
         mem_info.size, compress, sync, rewrite, copy, flush, kept, handle,
         paid, worker, own, 0, false))
      return false;
#ifdef HAVE_THREADS
   /* An older image may still land over this one, which a worker of
    * another size can't be handed */
   if (     landing && (flush || sync)
         && mem_info.size && mem_info.size != handle->bufsize)
   {
      /* Memory stays: the next check writes it */
      if (kept)
         return false;
      save_file_recover(f, ram.path, mem_info.data, mem_info.size, sync);
   }
#endif
   return true;
}

/* True also with nothing to save */
static bool content_save_ram_file(unsigned slot, bool compress, bool sync,
      bool rewrite, bool copy, bool flush, bool kept)
{
   bool present = false;
   return content_save_ram_slot(slot, compress, sync, rewrite, copy, flush,
         kept, &present) || !present;
}

/* An item of @storage and @flags is stored rzip under @compression, an
 * enum retro_save_compression: not a RAW_ONLY item, and not a
 * CORE_ENCODES blob under _CORE, stored as blob_save gave it. */
static bool save_item_encodes(unsigned storage, uint64_t flags,
      unsigned compression)
{
   if (     compression == RETRO_SAVE_COMPRESSION_OFF
         || (flags & RETRO_SAVE_FLAG_RAW_ONLY))
      return false;
   return !(   compression == RETRO_SAVE_COMPRESSION_CORE
            && storage == RETRO_SAVE_STORAGE_FRONTEND_BLOB
            && (flags & RETRO_SAVE_FLAG_CORE_ENCODES));
}

static bool save_item_stored_encoded(const save_item_t *it,
      unsigned compression)
{
   return save_item_encodes(it->item.storage, it->item.flags, compression);
}

/* @o's file owed "unreadable" before it was refused: a refused image
 * among the first @n orphans knows that, from before its own debt. */
static bool save_item_refused_owed(const struct save_item_orphan *o,
      unsigned n)
{
   unsigned i;
   for (i = 0; i < n; i++)
   {
      const struct save_item_orphan *e = &save_item_files.orphans[i];
      if (     e->copy_only && e->copy_reason == SAVE_BACKUP_UNREADABLE
            && SAVE_PATH_EQUAL(e->path, o->path))
         return (e->owe_after & (1 << SAVE_BACKUP_UNREADABLE)) != 0;
   }
   return    o->file
         && (retro_atomic_load_acquire_int(&o->file->owed)
            & (1 << SAVE_BACKUP_UNREADABLE));
}

/* path_deinit_savefile() frees the files' states. */
static void save_item_files_unlink(void)
{
   unsigned i;
   for (i = 0; i < save_item_files.num; i++)
   {
      save_item_files.files[i].file       = NULL;
      save_item_files.files[i].slot       = 0;
      save_item_files.files[i].slot_known = false;
   }
   for (i = 0; i < save_item_files.num_orphans; i++)
   {
      save_item_files.orphans[i].file = NULL;
      save_item_files.orphans[i].copy_debt = false;
   }
}

/* @owed, less the give-back's copy while a memory at @path is retired
 * again: the item retiring it owes that copy when it leaves. */
static int save_item_owed_now(const char *path, int owed)
{
   unsigned k;
   for (k = 0; task_save_files && k < task_save_files->size; k++)
      if (     SAVE_PATH_EQUAL(task_save_files->elems[k].data, path)
            && save_items_legacy_retired(task_save_files->elems[k].attr.i))
         return owed & ~(1 << SAVE_BACKUP_NOT_LOADED);
   return owed;
}

static bool save_item_memory_core_owned(unsigned type);
static void save_item_owe_given_back(unsigned type);

/* Memory @type writes its files again, unless one is a core-owned
 * item's. With @owe, each is copied before that first write. */
static bool save_item_give_back(unsigned type, bool owe)
{
   if (save_item_memory_core_owned(type))
      return false;
   save_items_unretire(type);
   if (owe)
      save_item_owe_given_back(type);
   return true;
}

/* The memories of the @num orphans just gone from the list: only now
 * does a lookup there find none of them. */
static void save_item_memories_give_back(unsigned *types, unsigned num)
{
   unsigned i;
   for (i = 0; i < num; i++)
      save_item_give_back(types[i], true);
   free(types);
}

/* The files still written for items that left, for
 * content_savefile_is_live() on other threads: the orphans' and the
 * retired writers'. */
static void save_item_pending_publish(void)
{
   unsigned i;
   unsigned n         = 0;
   unsigned max       = save_item_files.num_orphans;
   const char **paths = NULL;
#ifdef HAVE_THREADS
   max               += autosave_state.num_retired;
#endif
   if (max && (paths = (const char**)malloc(max * sizeof(*paths))))
   {
      for (i = 0; i < save_item_files.num_orphans; i++)
         paths[n++] = save_item_files.orphans[i].path;
#ifdef HAVE_THREADS
      for (i = 0; i < autosave_state.num_retired; i++)
         paths[n++] = autosave_state.retired[i]->path;
#endif
   }
   save_items_pending(paths, max);
   free((void*)paths);
}

static void save_item_orphans_free(void)
{
   unsigned i;
   unsigned num = save_item_files.num_orphans;
   for (i = 0; i < save_item_files.num_orphans; i++)
   {
      free(save_item_files.orphans[i].path);
#ifdef HAVE_THREADS
      /* Its copy job frees it */
      if (save_item_files.orphans[i].job)
      {
         save_item_files.orphans[i].job->copy_lent = false;
         continue;
      }
#endif
      free(save_item_files.orphans[i].data);
   }
   free(save_item_files.orphans);
   save_item_files.orphans     = NULL;
   save_item_files.num_orphans = 0;
   if (num)
      save_item_pending_publish();
}

/* The notice item @i's aside held */
static void save_item_aside_tell(const save_items_set_t *set, unsigned i)
{
#ifdef HAVE_THREADS
   autosave_t *w;
#endif
   struct save_item_file *r = &save_item_files.files[i];
   if (!r->aside_owed)
      return;
#ifdef HAVE_THREADS
   /* Not while its worker may still write it, nor once it has */
   if (r->aside_handed && r->autosave && !autosave_quitting(r->autosave))
   {
      bool waits = ((  retro_atomic_load_acquire_int(&r->autosave->flush[0])
                     | retro_atomic_load_acquire_int(&r->autosave->flush[1]))
                    & AUTOSAVE_FLUSH_FULL) != 0;
      /* Read last: a failed write is marked before its slot empties */
      if (!retro_atomic_load_acquire_int(&r->autosave->failed))
      {
         if (!waits)
            r->aside_owed = false;
         return;
      }
   }
   /* Nor while a copy job or retired writer may: its end drops it once
    * written */
   else if (     r->aside_handed
         && (w = save_file_writer(set->items[i].path))
         && !retro_atomic_load_acquire_int(&w->failed))
      return;
#endif
   r->aside_owed = false;
   r->aside_told = true;
   save_file_place_notice(MSG_SAVE_RECOVERY_NEWER, set->items[i].path,
         r->aside_place, false, true);
}

void event_save_items_deinit(void)
{
   unsigned i;
   const save_items_set_t *set = save_items_state_get_ptr()->current;
   for (i = 0; i < save_item_files.num; i++)
   {
      if (set)
         save_item_aside_tell(set, i);
#ifdef HAVE_THREADS
      autosave_item_retire(i);
#endif
      free(save_item_files.files[i].unload);
      free(save_item_files.files[i].aside);
      free(save_item_files.files[i].stopped);
      free(save_item_files.files[i].handed_rec);
   }
   free(save_item_files.files);
   save_item_orphans_free();
   memset(&save_item_files, 0, sizeof(save_item_files));
}

/* Item @i's bytes, @len of them; NULL with no memory or when the core
 * gave none. A blob's short blob_save() leaves zeros. */
static void *save_item_image(const save_items_set_t *set, unsigned i,
      size_t *len)
{
   void *image;
   *len = save_items_size(set, i);
   if (!(image = malloc(*len ? *len : 1)))
      return NULL;
   memset(image, 0, *len);
   if (!save_items_copy_out(set, i, image, *len))
   {
      free(image);
      return NULL;
   }
   return image;
}

/* Item @i's checksum and size now; false, *@crc 0, when it has no
 * image. A buffer is read in place, a blob copied out once. */
static bool save_item_crc(const save_items_set_t *set, unsigned i,
      size_t *len, uint32_t *crc)
{
   void *image;
   *crc = 0;
   if (set->items[i].item.storage != RETRO_SAVE_STORAGE_FRONTEND_BLOB)
   {
      *len = save_items_size(set, i);
      *crc = save_items_crc(set, i);
      return true;
   }
   if (!(image = save_item_image(set, i, len)))
      return false;
   *crc = encoding_crc32(0, (const uint8_t*)image, *len);
   free(image);
   return true;
}

/* No file to read: what the item holds now is kept to compare with. */
static void save_item_take_up(const save_items_set_t *set, unsigned i,
      struct save_item_file *r)
{
   size_t len;
   r->initial      = save_item_crc(set, i, &len, &r->initial_crc);
   r->initial_size = len;
}

/* @path's retired item writer not yet freed, or NULL: it alone writes
 * the file until it has closed. */
static autosave_t *save_file_writer(const char *path)
{
#ifdef HAVE_THREADS
   unsigned i;
   for (i = 0; i < autosave_state.num_retired; i++)
      if (SAVE_PATH_EQUAL(autosave_state.retired[i]->path, path))
         return autosave_state.retired[i];
#endif
   return NULL;
}

static bool save_file_open(const char *path)
{
   return save_file_writer(path) != NULL;
}

#ifdef HAVE_THREADS
/* An item's live worker writes @path. */
static bool save_item_worker_at(const char *path)
{
   unsigned i;
   for (i = 0; i < save_item_files.num; i++)
      if (     save_item_files.files[i].autosave
            && SAVE_PATH_EQUAL(save_item_files.files[i].autosave->path,
               path))
         return true;
   return false;
}
#endif

/* The newest image still waiting for @path, which is newer than the
 * file; NULL when none. */
static struct save_item_orphan *save_item_waiting(const char *path)
{
   unsigned i;
   for (i = save_item_files.num_orphans; i-- > 0; )
      if (     !save_item_files.orphans[i].copy_only
            && !save_item_files.orphans[i].core_took
            && SAVE_PATH_EQUAL(save_item_files.orphans[i].path, path))
         return &save_item_files.orphans[i];
   return NULL;
}

/* @path owes core-changed for a type it holds, or that a retired
 * writer's last image puts there: owed again after a copy-only image's
 * copy. An older type's image still to be copied knows it. */
static bool save_file_owes_type(struct save_file *f, const char *path)
{
   unsigned i;
   int type = 1 << SAVE_BACKUP_CORE_CHANGED;
   bool copying = false;
#ifdef HAVE_THREADS
   autosave_t *w = save_file_writer(path);
   int state     = w ? retro_atomic_load_acquire_int(&w->final_state) : 0;
   if (     ((state & AUTOSAVE_FLUSH_FULL) && (state & type))
         || ((state & AUTOSAVE_FLUSH_LATER) && (w->later_owed & type)))
      return true;
#endif
   for (i = 0; i < save_item_files.num_orphans; i++)
      if (     save_item_files.orphans[i].copy_only
            && SAVE_PATH_EQUAL(save_item_files.orphans[i].path, path))
      {
         if (save_item_files.orphans[i].owe_after & type)
            return true;
         if (save_item_files.orphans[i].copy_reason
               == SAVE_BACKUP_CORE_CHANGED)
            copying = true;
      }
   return !copying && f && (retro_atomic_load_acquire_int(&f->flags)
         & SAVE_FILE_TYPE_OWES);
}

/* An item filled from the newest image waiting for @path: that image
 * and the older ones there are not written, their debts going to the
 * file. With @typed (the item changed the file's type), the newest is
 * kept to be copied for it instead, the file held until it is, then
 * owing what it did. */
static void save_item_take_waiting(const char *path, bool typed)
{
   unsigned i, k;
   unsigned gone                   = 0;
   unsigned num                    = save_item_files.num_orphans;
   unsigned *back                  = (unsigned*)malloc(
         (save_item_files.num_orphans + 1) * sizeof(*back));
   struct save_item_orphan *newest = save_item_waiting(path);
   for (i = k = 0; i < save_item_files.num_orphans; i++)
   {
      struct save_item_orphan *o = &save_item_files.orphans[i];
      if (o == newest && typed)
      {
         if (!o->file)
            o->file = save_file_at(o->path);
         if (save_file_owes_type(o->file, o->path))
            o->owe_after |= 1 << SAVE_BACKUP_CORE_CHANGED;
         else
            o->owe_after &= ~(1 << SAVE_BACKUP_CORE_CHANGED);
         save_file_owe(o->file, SAVE_BACKUP_CORE_CHANGED);
         o->copy_only  = true;
      }
      else if (     !o->copy_only && !o->core_took
            && SAVE_PATH_EQUAL(o->path, path))
      {
         if (!o->file)
            o->file = save_file_at(o->path);
         /* A refused image is copied, never dropped; the file still
          * owes what it owed before. */
         if (o->owe_after & (1 << SAVE_BACKUP_UNREADABLE))
         {
            if (!save_item_refused_owed(o, k))
               o->owe_after &= ~(1 << SAVE_BACKUP_UNREADABLE);
            save_file_owe(o->file, SAVE_BACKUP_UNREADABLE);
            o->copy_only   = true;
            o->copy_reason = SAVE_BACKUP_UNREADABLE;
            save_item_files.orphans[k++] = *o;
            continue;
         }
         save_file_owe_bits(o->file,
               save_item_owed_now(o->path, o->owe_after));
         if (back)
            back[gone++] = o->memory;
         free(o->path);
         free(o->data);
         continue;
      }
      save_item_files.orphans[k++] = *o;
   }
   save_item_files.num_orphans = k;
   if (k != num)
      save_item_pending_publish();
   save_item_memories_give_back(back, gone);
}

/* A core-changed copy of @path made for a type change is shown with
 * its folder; with @log, also in the log. */
static void save_item_show_type(struct save_file *f, const char *path,
      bool log)
{
   int place;
   if (!f || !(place = retro_atomic_exchange_int(&f->type_place, 0)))
      return;
   save_file_place_notice(MSG_SAVE_ITEM_TYPE_CHANGED, path, place - 1,
         true, log);
}

static void save_item_told_type(struct save_file *f, const char *path)
{
   save_item_show_type(f, path, true);
}

/* The core-changed copy @f's claimed type owes is still to be made. */
static bool save_file_type_unpaid(struct save_file *f)
{
   unsigned i;
   int type = 1 << SAVE_BACKUP_CORE_CHANGED;
#ifdef HAVE_THREADS
   autosave_t *w = save_file_writer(f->path);
   int state     = w ? retro_atomic_load_acquire_int(&w->final_state) : 0;
   if (     ((state & AUTOSAVE_FLUSH_FULL) && (state & type))
         || ((state & AUTOSAVE_FLUSH_LATER) && (w->later_owed & type)))
      return true;
#endif
   if (retro_atomic_load_acquire_int(&f->type_images))
      return true;
   for (i = 0; i < save_item_files.num_orphans; i++)
   {
      const struct save_item_orphan *o = &save_item_files.orphans[i];
#ifdef HAVE_THREADS
      /* Copied by its job: the file owes what is still owed */
      if (     o->job && o->job->job && !(retro_atomic_load_acquire_int(
                  &o->job->final_state) & AUTOSAVE_FLUSH_COPY_ONLY))
         continue;
#endif
      if (     SAVE_PATH_EQUAL(o->path, f->path)
            && (   (o->owe_after & type)
                || (o->copy_only
                   && o->copy_reason == SAVE_BACKUP_CORE_CHANGED)))
         return true;
   }
   return    (retro_atomic_load_acquire_int(&f->flags)
               & (SAVE_FILE_TYPE_OWES | SAVE_FILE_RECOVERED_TYPE_OWES))
          || (retro_atomic_load_acquire_int(&f->owed)
             & (type << SAVE_FILE_PAYING));
}

/* @f's type, once its copy is paid; true while a copy is still owed */
static bool save_file_type_owed(struct save_file *f)
{
   if (f->type_owed && !save_file_type_unpaid(f))
   {
      save_items_held_free(&f->type_held);
      f->type_held = f->type_claim;
      memset(&f->type_claim, 0, sizeof(f->type_claim));
      f->type_owed = false;
   }
   return f->type_owed;
}

/* Core-changed for @f, owed behind any image still on its way there */
static void save_file_type_owe(struct save_file *f)
{
   int type                   = 1 << SAVE_BACKUP_CORE_CHANGED;
   struct save_item_orphan *o = save_item_waiting(f->path);
#ifdef HAVE_THREADS
   autosave_t *w              = save_file_writer(f->path);
#endif
   if (o)
      o->owe_after |= type;
#ifdef HAVE_THREADS
   else if (w)
      autosave_owe_final(w, type);
#endif
   else
      save_file_owe_bits(f, type);
   f->type_owed = true;
}

/* The file's own type came back before its copy was made */
static void save_file_type_cancel(struct save_file *f)
{
   unsigned i;
   int type     = 1 << SAVE_BACKUP_CORE_CHANGED;
   bool copying = false;
#ifdef HAVE_THREADS
   autosave_t *w = save_file_writer(f->path);
   if (w)
   {
      int state;
      do
      {
         state = retro_atomic_load_acquire_int(&w->final_state);
      } while (     (state & AUTOSAVE_FLUSH_FULL) && (state & type)
               && !retro_atomic_cas_int(&w->final_state, state,
                  state & ~type));
      if (autosave_later_claim(w))
      {
         w->later_owed &= ~type;
         autosave_later_release(w);
      }
   }
#endif
   for (i = 0; i < save_item_files.num_orphans; i++)
   {
      struct save_item_orphan *o = &save_item_files.orphans[i];
      if (!SAVE_PATH_EQUAL(o->path, f->path))
         continue;
      if (o->copy_only)
         copying = true;
      else
         o->owe_after &= ~type;
   }
   /* An image of the other type is still copied, and shown; the
    * record's copy stays owed */
   if (!copying)
   {
      int flags = retro_atomic_fetch_and_int(&f->flags,
            ~SAVE_FILE_TYPE_OWES);
      if (!(flags & SAVE_FILE_PRIMARY_TYPE_OWES))
         retro_atomic_fetch_and_int(&f->owed, ~type);
   }
   save_items_held_free(&f->type_claim);
   f->type_owed = false;
}

/* Item @it takes file @f. */
static void save_file_claim(struct save_file *f, const save_item_t *it)
{
   if (!f)
      return;
   save_file_type_owed(f);
   f->type_newest_other = save_items_held_other(
         f->type_owed ? &f->type_claim : &f->type_held, it);
   /* Another type's held image is no older version of this one's */
   if (f->type_newest_other)
      save_file_keep_held(f);
   if (!save_items_held_other(&f->type_held, it))
   {
      if (f->type_owed)
         save_file_type_cancel(f);
      save_items_held_follow(&f->type_held, it);
      save_file_record_type(f);
      return;
   }
   save_items_held_set(&f->type_claim, it);
   if (!f->type_owed)
      save_file_type_owe(f);
   save_file_record_type(f);
}

/* Item @it names its file without taking it: the first type named is
 * the file's, and a core-owned item writes the file itself. */
static void save_file_type_seed(const save_item_t *it)
{
   struct save_file *f = save_file_at(it->path);
   if (!f)
      return;
   if (!f->type_held.known || !save_items_frontend_owned(it))
      save_items_held_set(&f->type_held, it);
   else
      save_items_held_cut(&f->type_held, it);
}

static void save_item_blob_unsaved(const save_items_set_t *set,
      unsigned i, size_t len, bool over)
{
   char who[256];
   const save_item_t *it    = &set->items[i];
   struct save_item_file *r = &save_item_files.files[i];
   if (     it->item.storage != RETRO_SAVE_STORAGE_FRONTEND_BLOB
         || r->blob_told
         || (over && (!it->item.max_size || len <= it->item.max_size)))
      return;
   r->blob_told = true;
   save_items_who(who, sizeof(who), set, i);
   if (over)
      RARCH_WARN("[SRAM] %s: blob_size = %lu: over its max_size %lu. See "
            "libretro.h, retro_save_item::max_size. \"%s\" is not saved."
            "\n", who, (unsigned long)len,
            (unsigned long)it->item.max_size, it->path);
   else
      RARCH_WARN("[SRAM] %s: blob_save = false for %lu bytes. See "
            "libretro.h, retro_save_blob_save_t. \"%s\" is not saved.\n",
            who, (unsigned long)len, it->path);
}

/* A buffer item keeps what its file holds past it; without memory for
 * that, the first write below the size loaded copies the file. */
static void save_item_keep_tail(unsigned i, const char *path,
      const void *buf, size_t rc, size_t len)
{
   save_items_keep_tail(i, buf, rc);
   if (rc > len)
      RARCH_LOG("[SRAM] \"%s\" is longer than the item: keeping the %u "
            "bytes past it.\n", path, (unsigned)(rc - len));
   else if (rc < len)
      RARCH_LOG("[SRAM] \"%s\" is shorter than the item: loading its %u "
            "bytes.\n", path, (unsigned)rc);
}

/* Past fill_kept, the bytes are a cut memory's: only the copy owed
 * keeps them. */
static bool save_item_load_buffer(const save_items_set_t *set, unsigned i,
      const char *path, const void *buf, size_t rc)
{
   bool ok;
   size_t kept = save_item_files.fill_kept;
   if (kept && rc > kept)
      return save_items_copy_in(set, i, buf, kept);
   ok = save_items_copy_in(set, i, buf, rc);
   save_item_keep_tail(i, path, buf, rc, save_items_size(set, i));
   return ok;
}

/* @path is the file of a memory the frontend still writes */
static bool save_item_legacy_written(const char *path)
{
   unsigned k;
   for (k = 0; task_save_files && k < task_save_files->size; k++)
   {
      retro_ctx_memory_info_t mem;
      unsigned type = task_save_files->elems[k].attr.i;
      if (     !SAVE_PATH_EQUAL(task_save_files->elems[k].data, path)
            || save_items_legacy_retired(type))
         continue;
      mem.id   = type;
      mem.data = NULL;
      mem.size = 0;
      if (core_get_memory(&mem) && mem.data && mem.size)
         return true;
   }
   return false;
}

/* An earlier name newer than the item's own file may hold a save
 * another version of the core made since; one the frontend still
 * writes is newer after each save. */
static void save_item_check_forks(const save_item_t *it)
{
   unsigned n;
   int64_t own, old;
   if (!it->legacy || !path_get_mtime(it->path, &own))
      return;
   for (n = 0; it->legacy[n]; n++)
      if (     path_get_mtime(it->legacy[n], &old) && old > own
            && !save_item_legacy_written(it->legacy[n]))
      {
         save_file_notice(MSG_SAVE_ITEM_LEGACY_NEWER, it->legacy[n], true);
         return;
      }
}

/* Earlier name @n of item @i, read whole into @buf: to legacy_load()
 * when the core converts, else into the item as its own file would
 * be, a buffer's tail following it to the new name. False when the
 * core refused it. A callback may register again: nothing of @set is
 * read after one. */
static bool content_load_item_legacy(const save_items_set_t *set,
      unsigned i, unsigned n, const void *buf, size_t rc)
{
   size_t len;
   const save_item_t *it = &set->items[i];
   const char *path      = it->legacy[n];

   if (save_items_can_legacy_load())
   {
      bool ok;
      char *old = strdup(path);
      char *own = strdup(it->path);
      if ((ok = set->iface.legacy_load(i, n, NULL, buf, rc)) && old && own)
         RARCH_LOG("[SRAM] Converted \"%s\" to \"%s\"; the old file is "
               "kept.\n", old, own);
      free(old);
      free(own);
      return ok;
   }
   if (it->item.storage == RETRO_SAVE_STORAGE_FRONTEND_BLOB)
      return save_items_copy_in(set, i, buf, rc);
   len = save_items_size(set, i);
   save_items_copy_in(set, i, buf, rc);
   save_item_keep_tail(i, path, buf, rc, len);
   if (rc != len)
      save_file_notice(MSG_SAVE_ITEM_LEGACY_SIZE, path, true);
   return true;
}

/* The file where the frontend saved the memory item @i replaces, not
 * among its earlier names, is named in the log. */
static void save_item_check_old_file(const save_items_set_t *set,
      unsigned i)
{
   unsigned k, n;
   char who[256];
   const save_item_t *it = &set->items[i];
   for (k = 0; task_save_files && k < task_save_files->size; k++)
   {
      const char *old = task_save_files->elems[k].data;
      if (     (unsigned)task_save_files->elems[k].attr.i
               != it->item.legacy_memory
            || SAVE_PATH_EQUAL(old, it->path)
            || !path_is_valid(old))
         continue;
      for (n = 0; it->legacy && it->legacy[n]; n++)
         if (SAVE_PATH_EQUAL(it->legacy[n], old))
            return;
      save_items_who(who, sizeof(who), set, i);
      RARCH_WARN("[SRAM] %s: legacy_paths = %s: \"%s\", where the "
            "frontend saved this memory before, is not among them. See "
            "libretro.h, SET_SAVE_INTERFACE, \"Cross-core compatibility\". "
            "It was not loaded.\n", who, it->legacy ? "set" : "NULL", old);
   }
}

/* content_load_item_file() for an item with no file of its own: the
 * first earlier name the core takes. The item is taken up first, so
 * the first write makes its own file; the earlier names are never
 * written. */
static bool content_load_item_legacy_names(const save_items_set_t *set,
      unsigned i, struct save_item_file *r)
{
   unsigned n;
   int64_t rc;
   char *refused         = NULL;
   bool ok               = false;
   unsigned regs         = save_item_files.registrations;
   const save_item_t *it = &set->items[i];

   save_item_take_up(set, i, r);
   for (n = 0; !ok && it->legacy && it->legacy[n]; n++)
   {
      char *name;
      void *buf = NULL;
      if (!path_is_valid(it->legacy[n]))
         continue;
#if defined(HAVE_COMPRESSION)
      if (!rzipstream_read_file(it->legacy[n], &buf, &rc))
#else
      if (!filestream_read_file(it->legacy[n], &buf, &rc))
#endif
      {
         rc = 0;
         if (path_get_size(it->legacy[n]) > 0)
            save_file_notice(MSG_SAVE_ITEM_LEGACY_UNREADABLE,
                  it->legacy[n], true);
      }
      if (rc <= 0)
      {
         free(buf);
         continue;
      }
      name = strdup(it->legacy[n]);
      ok   = content_load_item_legacy(set, i, n, buf, (size_t)rc);
      free(buf);
      if (!ok && !refused)
         refused = name;
      else
         free(name);
      /* Registered again: the record was carried as it stands. */
      if (regs != save_item_files.registrations)
         break;
   }
   if (!ok && refused)
      save_file_notice(MSG_SAVE_ITEM_LEGACY_REFUSED, refused, true);
   free(refused);
   if (!ok && regs == save_item_files.registrations)
      save_item_check_old_file(set, i);
   return ok;
}

/* An untouched image with no file to compare with is not written. */
static bool save_item_untouched(bool initial, uint32_t crc, size_t size,
      const char *path, const void *data, size_t len)
{
   return   initial
         && len == size
         && !path_is_valid(path)
         && encoding_crc32(0, (const uint8_t*)data, len) == crc;
}

/* Fills item @i from @o, the newest image waiting for its file. A
 * refused image is still written, and the file copied before the
 * item's own write. A registration from blob_load() carries the record
 * without the take. */
static bool content_load_item_waiting(const save_items_set_t *set,
      unsigned i, struct save_item_orphan *o)
{
   bool ok;
   unsigned regs         = save_item_files.registrations;
   unsigned n            = 0;
   void *data            = o->data;
   const save_item_t *it = &set->items[i];
   const struct save_file *held = save_item_files.files[i].file;
   bool typed            = held && held->type_newest_other;

   save_item_lent        = data;
   if (it->item.storage == RETRO_SAVE_STORAGE_FRONTEND_BLOB)
      ok = save_items_copy_in(set, i, data, o->len);
   else
      ok = save_item_load_buffer(set, i, it->path, data, o->len);
   if (save_item_lent != data)
   {
      free(data);
      return ok;
   }
   save_item_lent        = NULL;
   /* A registration may have written the ones before it */
   while (save_item_files.orphans[n].data != data)
      n++;
   o = &save_item_files.orphans[n];
   if (!ok)
   {
      o->owe_after |= 1 << SAVE_BACKUP_UNREADABLE;
      if (!o->file)
         o->file = save_file_at(o->path);
      if (     o->file
            && !(retro_atomic_fetch_or_int(&o->file->flags,
                  SAVE_FILE_UNREADABLE_NOTICED)
               & SAVE_FILE_UNREADABLE_NOTICED))
         save_file_notice(MSG_SAVE_FILE_UNREADABLE, o->path, true);
   }
   else if (regs == save_item_files.registrations)
   {
      struct save_item_file *r = &save_item_files.files[i];
      /* What the load gave the ended item: still no file for it */
      if (save_item_untouched(o->initial, o->initial_crc,
               o->initial_size, o->path, o->data, o->len))
      {
         typed           = false;
         r->initial      = true;
         r->initial_crc  = o->initial_crc;
         r->initial_size = o->initial_size;
         if (it->item.storage == RETRO_SAVE_STORAGE_FRONTEND_BUFFER)
            save_item_take_up(set, i, r);
      }
      else
         r->took_image   = true;
      save_item_take_waiting(it->path, typed);
   }
   return ok;
}

#ifdef HAVE_THREADS
/* Item @i filled from the last image @h, its file's retired writer,
 * still writes: the newest. One the item refuses is copied
 * (unreadable) once written, before the item's own write. */
static bool content_load_item_final(const save_items_set_t *set,
      unsigned i, autosave_t *h, const void *image, size_t len)
{
   bool ok;
   unsigned regs         = save_item_files.registrations;
   const save_item_t *it = &set->items[i];

   autosave_state.lent   = h;
   if (it->item.storage == RETRO_SAVE_STORAGE_FRONTEND_BLOB)
      ok = save_items_copy_in(set, i, image, len);
   else
      ok = save_item_load_buffer(set, i, it->path, image, len);
   autosave_state.lent   = NULL;
   if (!ok)
   {
      autosave_owe_final(h, 1 << SAVE_BACKUP_UNREADABLE);
      if (     h->file
            && !(retro_atomic_fetch_or_int(&h->file->flags,
                  SAVE_FILE_UNREADABLE_NOTICED)
               & SAVE_FILE_UNREADABLE_NOTICED))
         save_file_notice(MSG_SAVE_FILE_UNREADABLE, h->path, true);
   }
   if (regs == save_item_files.registrations)
      save_item_files.files[i].took_image = true;
   return ok;
}
#endif

/* Item @i's file read into it; rzip reads raw files too. A blob's
 * blob_load() may register again: nothing of @set or @r is used after
 * it. */
static bool content_load_item_file(const save_items_set_t *set,
      unsigned i, struct save_item_file *r)
{
   int64_t rc;
   void *buf               = NULL;
   bool ok                 = false;
   const save_item_t *it   = &set->items[i];
   struct save_file *file  = r->file;
   const char *path        = it->path;
   struct save_item_orphan *o = save_item_waiting(path);
   unsigned regs           = save_item_files.registrations;
#ifdef HAVE_THREADS
   size_t last_len         = 0;
   autosave_t *w           = save_file_writer(path);
   const void *last        = w ? autosave_final_newest(w, &last_len) : NULL;
#endif

   if (o)
      return content_load_item_waiting(set, i, o);
#ifdef HAVE_THREADS
   if (last)
      return content_load_item_final(set, i, w, last, last_len);
#endif
   if (!path_is_valid(path))
      return content_load_item_legacy_names(set, i, r);
   save_item_check_forks(it);
#if defined(HAVE_COMPRESSION)
   if (!rzipstream_read_file(path, &buf, &rc))
#else
   if (!filestream_read_file(path, &buf, &rc))
#endif
   {
      /* rzip reads no header from an empty file */
      if (!path_get_size(path))
         rc = 0;
      else
      {
         RARCH_ERR("[SRAM] Could not read \"%s\".\n", path);
         save_file_owe(file, SAVE_BACKUP_UNREADABLE);
         if (     file
               && !(retro_atomic_fetch_or_int(&file->flags,
                     SAVE_FILE_UNREADABLE_NOTICED)
                  & SAVE_FILE_UNREADABLE_NOTICED))
            save_file_notice(MSG_SAVE_FILE_UNREADABLE, path, true);
         save_item_take_up(set, i, r);
         return false;
      }
   }
   if (rc <= 0)
   {
      /* What a write killed part-way leaves: loaded as if missing */
      save_file_notice(MSG_SAVE_FILE_EMPTY, path, true);
      save_item_take_up(set, i, r);
   }
   else
   {
      if (file)
      {
         retro_atomic_store_release_size(&file->loaded, (size_t)rc);
         if (!save_image_blank(buf, (size_t)rc))
            retro_atomic_fetch_or_int(&file->flags,
                  SAVE_FILE_LOADED_NONBLANK);
      }
      if (it->item.storage == RETRO_SAVE_STORAGE_FRONTEND_BLOB)
      {
         char *name = strdup(path);
         /* Refused: kept until copied, as an unreadable file is. */
         if (!(ok = save_items_copy_in(set, i, buf, (size_t)rc)))
         {
            save_file_owe(file, SAVE_BACKUP_UNREADABLE);
            if (     name && file
                  && !(retro_atomic_fetch_or_int(&file->flags,
                        SAVE_FILE_UNREADABLE_NOTICED)
                     & SAVE_FILE_UNREADABLE_NOTICED))
               save_file_notice(MSG_SAVE_FILE_UNREADABLE, name, true);
         }
         free(name);
      }
      else
         ok = save_item_load_buffer(set, i, path, buf, (size_t)rc);
   }
   free(buf);
   if (regs != save_item_files.registrations)
      return ok;
#ifdef HAVE_THREADS
   /* Its retired writer's last image, landed: as content_load_item_final() */
   if (w)
      save_item_files.files[i].took_image = true;
   else
#endif
   /* The file holds what the item was filled with */
   save_item_files.files[i].settled = ok;
   return ok;
}

/* Takes what an item that left gave up of @f: the offset it begins at,
 * 0 when none. *@appends: @it's format adds a memory to that item's. */
static size_t save_file_take_given_up(struct save_file *f,
      const save_item_t *it, bool *appends)
{
   size_t tag;
   size_t from = 0;
   *appends    = false;
   if (!f || !f->given_up_tag)
      return 0;
   tag         = strlen(f->given_up_tag);
   from        = f->given_up_from;
   *appends    = it->item.format
      && !strncmp(it->item.format, f->given_up_tag, tag)
      && it->item.format[tag] == '+';
   free(f->given_up_tag);
   f->given_up_tag = NULL;
   return from;
}

/* Fills the bytes a re-registration added to item @i from its tail's
 * front: true when it wrote any. Between core calls. */
static bool save_item_fill_grow(unsigned i)
{
   bool wrote               = false;
   struct save_item_file *r = &save_item_files.files[i];
   /* Another type's bytes: in the copy owed, never in this memory */
   if (r->file && r->file->type_owed)
      save_items_drop_tail(i);
   else if (save_items_grow_from_tail(i, r->grow_from))
   {
      r->tell = true;
      wrote   = true;
   }
   r->grow_from = 0;
   return wrote;
}

/* A buffer replacing a legacy memory keeps its bytes in that memory
 * too, for netplay's save sync: a size that differs is logged once. */
static void save_item_check_memory_size(const save_items_set_t *set,
      unsigned i)
{
   retro_ctx_memory_info_t mem;
   size_t len;
   char who[256];
   const save_item_t *it    = &set->items[i];
   struct save_item_file *r = &save_item_files.files[i];
   if (     r->size_told
         || it->item.storage != RETRO_SAVE_STORAGE_FRONTEND_BUFFER
         || it->item.legacy_memory == RETRO_SAVE_NO_LEGACY_MEMORY)
      return;
   len      = save_items_size(set, i) - it->tail_size;
   mem.id   = it->item.legacy_memory;
   mem.data = NULL;
   mem.size = 0;
   core_get_memory(&mem);
   if (mem.size == len)
      return;
   r->size_told = true;
   save_items_who(who, sizeof(who), set, i);
   RARCH_WARN("[SRAM] %s: legacy_memory = %u: that memory is %lu bytes "
         "and the item %lu, and an item that replaces a memory keeps its "
         "bytes there too, for netplay's save sync. See libretro.h, "
         "SET_SAVE_INTERFACE, \"Layout changes\".\n", who,
         it->item.legacy_memory, (unsigned long)mem.size,
         (unsigned long)len);
}

/* Before an item's first fill, the legacy memories the core reports
 * now may leave it out, as at the call. Left out while the content
 * loads, its file goes back to that memory's own reading, and is
 * copied before that memory first writes it. */
static void content_check_items_reported(bool at_load)
{
   unsigned i, t, k;
   const char *name;
   bool live[2]                = { false, false };
   bool asked                  = false;
   bool left                   = false;
   const save_items_set_t *set = save_items_state_get_ptr()->current;
   for (i = 0; set && i < save_item_files.num; i++)
   {
      unsigned bits   = set->items[i].legacy_unreported;
      unsigned memory = set->items[i].item.legacy_memory;
      if (save_item_files.files[i].checked)
         continue;
      save_item_files.files[i].checked = true;
      if (!bits)
         continue;
      for (t = 0; !asked && t < 2; t++)
      {
         retro_ctx_memory_info_t mem;
         mem.id   = t;
         mem.data = NULL;
         mem.size = 0;
         live[t]  = core_get_memory(&mem) && mem.data && mem.size;
      }
      asked = true;
      if (!save_items_check_reported(i, live))
         continue;
      left = true;
      if (!at_load)
         save_item_owe_given_back(memory);
      for (t = 0; at_load && task_save_files && t < 2; t++)
         for (k = 0; live[t] && (bits & (1 << t))
               && k < task_save_files->size; k++)
            if (     (unsigned)task_save_files->elems[k].attr.i == t
                  && path_is_valid(task_save_files->elems[k].data))
               save_file_owe(save_file_get(k), SAVE_BACKUP_CORE_CHANGED);
   }
   while (left && (name = save_items_take_left_out()))
      runloop_save_items_notice(name);
}

static void save_items_seed_late(void);
static void save_file_record_init(struct save_file *f);

/* Fills each frontend-owned item not filled yet from its file, or
 * takes it up as it is with loading off, then tells the core. */
static bool content_fill_items(bool is_sram_load_disabled)
{
   unsigned i, seen;
   bool ret = false;
   const save_items_set_t *set;

   save_item_files.fill_pending = false;
   content_check_items_reported(save_item_files.loading);
   /* blob_load() and loaded() may register again: the set is read
    * anew for each item, and a record carried across is not filled
    * twice. */
   for (i = 0; (set = save_items_state_get_ptr()->current)
         && i < save_item_files.num; i++)
   {
      struct save_item_file *r = &save_item_files.files[i];
      const save_item_t *it    = &set->items[i];
      unsigned regs            = save_item_files.registrations;
      size_t own;
      size_t kept;
      size_t given_up;
      bool appends;
      if (r->grow_from)
      {
         if (save_item_fill_grow(i))
            ret = true;
         continue;
      }
      if (r->taken_up || !save_items_frontend_owned(it))
         continue;
      own         = save_items_size(set, i) - it->tail_size;
      r->tell     = true;
      r->taken_up = true;
      if (!r->file)
         r->file = save_file_at(it->path);
      /* Another program's save there is finished */
      if (save_file_differs(r->file, it->path))
         save_file_set_torn(r->file, false);
      save_file_keep_stat(r->file, it->path);
      kept = r->file ? save_items_held_kept(&r->file->type_held, it) : 0;
      save_file_claim(r->file, it);
      given_up = save_file_take_given_up(r->file, it, &appends);
      save_file_check_recovery_at(r->file, it->path);
      save_item_check_memory_size(set, i);
      if (is_sram_load_disabled)
      {
         if (path_is_valid(it->path))
            save_file_owe(r->file, SAVE_BACKUP_NOT_LOADED);
         save_item_take_up(set, i, r);
      }
      else
      {
         if (it->item.storage == RETRO_SAVE_STORAGE_FRONTEND_BLOB)
            save_item_files.filling = r;
         if (appends && own > given_up)
         {
            if (!kept || given_up < kept)
               kept = given_up;
            if (     !r->file->type_owed
                  && save_file_longer_than(it->path, given_up))
               save_file_owe(r->file, SAVE_BACKUP_CUT);
            given_up = 0;
         }
         save_item_files.fill_kept = kept;
         if (content_load_item_file(set, i, r))
            ret = true;
         save_item_files.fill_kept = 0;
         save_item_files.filling = NULL;
         if (given_up && regs == save_item_files.registrations)
         {
            size_t in_tail = given_up > own ? given_up - own : 0;
            if (it->tail_size > in_tail)
               r->tail_given_up = it->tail_size - in_tail;
         }
      }
   }
   /* Each is told, filled or not, before the core runs again; a
    * registration from loaded() starts the pass over. */
   do
   {
      seen = save_item_files.registrations;
      for (i = 0; seen == save_item_files.registrations
            && i < save_item_files.num; i++)
      {
         if (     !save_item_files.files[i].tell
               || save_item_files.files[i].grow_from)
            continue;
         save_item_files.files[i].tell = false;
         set = save_items_state_get_ptr()->current;
         if (set && i < set->num_items && set->iface.loaded)
            set->iface.loaded(i);
      }
   } while (seen != save_item_files.registrations);
   save_items_seed_late();
   return ret;
}

/* What a callback registered during a fill is filled a few passes
 * here, the rest at the next frame start. */
static bool content_fill_items_all(bool is_sram_load_disabled)
{
   unsigned n;
   bool ret = content_fill_items(is_sram_load_disabled);
   for (n = 0; n < 3 && save_item_files.fill_pending; n++)
      if (content_fill_items(is_sram_load_disabled))
         ret = true;
   return ret;
}

/* Once a load, after retro_load_game() has returned. */
static bool content_load_items(bool is_sram_load_disabled)
{
   bool ret;
   if (save_item_files.loaded)
      return false;
   save_item_files.loaded  = true;
   save_item_files.loading = true;
   content_check_items_reported(true);
   ret = content_fill_items_all(is_sram_load_disabled);
   save_item_files.loading = false;
   return ret;
}

bool event_save_items_fill(bool is_sram_load_disabled)
{
   bool ret = false;
#ifdef HAVE_THREADS
   /* With autosave off, no check frees the copy jobs. */
   if (!autosave_state.interval)
      autosave_retired_reap(false);
#endif
   if (runloop_state_get_ptr()->save_load_hold)
      return false;
   if (save_item_files.fill_pending)
      ret = content_fill_items_all(is_sram_load_disabled);
   if (save_item_files.grow_filled)
   {
      save_item_files.grow_filled = false;
      ret                         = true;
   }
#ifdef HAVE_THREADS
   /* Also an item empty when filled, or changed since its start failed */
   autosave_items_start(false);
#endif
   return ret;
}

bool event_save_items_fill_pending(void)
{
   return save_item_files.fill_pending;
}

bool event_save_items_loaded(void)
{
   unsigned i;
   const save_items_set_t *set = save_items_state_get_ptr()->current;
   for (i = 0; save_item_files.loaded && set && i < set->num_items; i++)
      if (save_items_frontend_owned(&set->items[i]))
         return true;
   return false;
}

void event_save_items_ran(void)
{
   unsigned i;
   const save_items_set_t *set = save_items_state_get_ptr()->current;
   save_items_ran();
   /* Told and set aside again after a frame */
   for (i = 0; i < save_item_files.num; i++)
   {
      save_item_aside_tell(set, i);
      save_item_files.files[i].kept_told   = false;
      save_item_files.files[i].aside_told  = false;
      save_item_files.files[i].lost_told   = false;
      save_item_files.files[i].aside_taken = false;
   }
}

#ifdef HAVE_THREADS
/* A handed save fails while @f's last copy failed: its caller is told
 * it is held, in a file of its own (@in_file: its lent file or
 * insurance aside) or @f's held one, or only in memory. */
static bool save_item_handed(struct save_file *f, bool failing,
      bool in_file)
{
   if (!failing)
      return true;
   if (     in_file
         || retro_atomic_load_acquire_int(&f->held) == SAVE_FILE_HELD_MADE)
      save_files_held = true;
   else
      save_files_in_memory = true;
   return false;
}
#endif

/* @data to @path, after the copies @f owes. With @drop, its last
 * *@drop bytes go once the file is copied for the cut; while that copy
 * fails they are written too, *@drop becomes 0, and the copy stays
 * owed. @torn as content_save_image()'s. */
static bool save_item_write(struct save_file *f, const char *path,
      const void *data, size_t len, size_t *drop, bool compress,
      bool sync, bool rewrite, bool copy, bool flush, bool kept,
      autosave_t *live, autosave_t *worker, autosave_t *own, bool torn)
{
   int unpaid   = 0;
   bool changed = false;
   if (*drop)
   {
      if (f && save_file_longer_than(path, len - *drop))
         save_file_owe(f, SAVE_BACKUP_CUT);
      save_file_owe_torn(f, torn);
      if (save_file_pay(f, path, data, len - *drop, copy, sync, false,
            save_file_era(f), &changed, &unpaid, NULL, 0))
         len -= *drop;
#ifdef HAVE_THREADS
      /* Its worker is making a copy this write owes: it writes this
       * image after it, and drops the end once the file is copied. */
      else if (     copy && f && worker
            && (retro_atomic_load_acquire_int(&f->owed)
               & (SAVE_FILE_REASONS << SAVE_FILE_PAYING)))
      {
         char *refused  = NULL;
         bool lent_file = false;
         bool took      = autosave_flush_lent(worker, data, len, *drop, 0,
               false, worker->wrote_settled, sync,
               kept || (!sync && !flush), compress, flush && !kept,
               &lent_file, &refused);
         *drop          = 0;
         if (!took)
            return autosave_flush_refused(f, path, data, len, sync,
                  &refused);
         content_save_written();
         return save_item_handed(f,
               retro_atomic_load_acquire_int(&f->copy_failed) != 0,
               lent_file);
      }
#endif
      else if (f && copy && unpaid == (1 << SAVE_BACKUP_CUT))
      {
         retro_atomic_fetch_or_int(&f->flags, SAVE_FILE_BACKUP_FAILED);
         RARCH_WARN("[SRAM] No copy of \"%s\" could be kept; its last %u "
               "bytes stay.\n", path, (unsigned)*drop);
         *drop = 0;
         return content_save_image(f, path, SAVE_ITEMS_NONE, data, len,
               compress, sync, rewrite, copy, flush, kept, live, true,
               worker, own, unpaid, torn);
      }
      else
         *drop = 0;
   }
   return content_save_image(f, path, SAVE_ITEMS_NONE, data, len,
         compress, sync, rewrite, copy, flush, kept, live, true, worker,
         own, 0, torn);
}

#ifdef HAVE_THREADS
/* A generation that stood still while the bytes changed is not
 * trusted again: autosave copies the item every interval. @data NULL:
 * the buffer is read in place. */
static void save_item_check_generation(const save_items_set_t *set,
      unsigned i, const void *data, size_t len)
{
   char who[256];
   struct save_item_file *r = &save_item_files.files[i];
   autosave_t *h            = r->autosave;
   if (     !h || !h->has_generation || r->generation_stuck
         || save_items_generation(set, i) != h->generation
         || (   len == r->copy_crc_size
             && (data ? encoding_crc32(0, (const uint8_t*)data, len)
                      : save_items_crc(set, i)) == r->copy_crc))
      return;
   r->generation_stuck = true;
   h->has_generation   = false;
   save_items_who(who, sizeof(who), set, i);
   RARCH_WARN("[SRAM] %s: get_generation = %lu: it did not change while "
         "the bytes did. See libretro.h, retro_save_get_generation_t. "
         "Autosave now copies the item every interval.\n", who,
         (unsigned long)h->generation);
}
#endif

/* Item @i's image for its next write, or with @aside to set aside:
 * false when it cannot be taken, true with *data NULL when it has
 * none. An aside lost for want of memory is told. */
static bool save_item_take(const save_items_set_t *set, unsigned i,
      void **data, size_t *len, bool aside)
{
   bool over;
   const save_item_t *it    = &set->items[i];
   struct save_item_file *r = &save_item_files.files[i];
   bool blob                =
      it->item.storage == RETRO_SAVE_STORAGE_FRONTEND_BLOB;

   if (r->grow_from && save_item_fill_grow(i))
      save_item_files.grow_filled = true;
   if (!r->file)
      r->file = save_file_at(it->path);
   *len  = blob ? save_items_blob_size(set, i) : save_items_size(set, i);
   /* A blob over its max_size is never written. */
   over  = blob && it->item.max_size && *len > it->item.max_size;
   *data = *len && !over ? malloc(*len) : NULL;
   if (!*data)
   {
      if (!*len)
         return true;
      save_item_blob_unsaved(set, i, *len, true);
      if (!aside)
      {
         save_files_in_memory = true;
         RARCH_ERR("[SRAM] %s \"%s\".\n",
               msg_hash_to_str(MSG_FAILED_TO_SAVE_SRAM), it->path);
      }
      else if (!over)
      {
         RARCH_WARN("[SRAM] No memory to set aside the image now of "
               "\"%s\".\n", it->path);
         if (!r->aside_told)
            save_file_notice(MSG_SAVE_WRITE_FAILED, it->path, false);
         r->aside_told = true;
      }
      return false;
   }
   memset(*data, 0, *len);
   if (!save_items_copy_out(set, i, *data, *len))
   {
      if (aside && blob)
      {
         char who[256];
         save_items_who(who, sizeof(who), set, i);
         RARCH_WARN("[SRAM] %s: blob_save = false for %lu bytes. See "
               "libretro.h, retro_save_blob_save_t. \"%s\" keeps its last "
               "finished save; the image now is not set aside.\n", who,
               (unsigned long)*len, it->path);
      }
      else
      {
         save_files_in_memory = true;
         save_item_blob_unsaved(set, i, *len, false);
         RARCH_ERR("[SRAM] %s \"%s\".\n",
               msg_hash_to_str(MSG_FAILED_TO_SAVE_SRAM), it->path);
      }
      free(*data);
      *data = NULL;
      return false;
   }
#ifdef HAVE_THREADS
   save_item_check_generation(set, i, *data, *len);
#endif
   return true;
}

static enum save_item_receipt save_item_aside(const save_items_set_t *set,
      unsigned i, void *data, size_t len, size_t drop, autosave_t *writer);

/* Removes item @i's recovery file of an image its worker was handed:
 * a later write of the item is synced */
static void save_item_aside_retire(unsigned i)
{
   struct save_item_file *r = &save_item_files.files[i];
   if (!r->handed_rec)
      return;
   if (filestream_delete(r->handed_rec) == 0)
   {
      save_file_session_drop(r->file, r->handed_rec);
      save_backups_changed();
      RARCH_LOG("[SRAM] Removed \"%s\": the save holds it.\n",
            r->handed_rec);
   }
   free(r->handed_rec);
   r->handed_rec = NULL;
   if (r->aside_handed)
   {
      r->aside_made   = 0;
      r->aside_owed   = false;
      r->aside_handed = false;
   }
}

#ifdef HAVE_THREADS
/* save_item_aside() of an image item @i's worker was handed, noting the
 * file that holds it, a keep aside's too; the earlier noted file goes
 * once another holds this one. */
static enum save_item_receipt save_item_aside_handed(const save_items_set_t *set,
      unsigned i, void *data, size_t len, size_t drop, autosave_t *writer)
{
   char *rec;
   struct save_item_file *r = &save_item_files.files[i];
   enum save_item_receipt receipt = save_item_aside(set, i, data, len, drop,
         writer);
   if (receipt != SAVE_ITEM_RECOVERY_RECEIPT)
      return receipt;
   r->aside_handed = true;
   if (!r->aside_made || !(rec = (char*)malloc(PATH_MAX_LENGTH)))
      return receipt;
   if (     !save_backups_find_mine(rec, PATH_MAX_LENGTH,
               set->items[i].path, INT64_MIN, save_file_not_lent, r->file)
         || save_file_held_name(rec) != r->aside_made)
   {
      free(rec);
      return receipt;
   }
   if (     r->handed_rec && !string_is_equal(r->handed_rec, rec)
         && filestream_delete(r->handed_rec) == 0)
   {
      save_file_session_drop(r->file, r->handed_rec);
      save_backups_changed();
      RARCH_LOG("[SRAM] Removed \"%s\": a newer one holds it.\n",
            r->handed_rec);
   }
   free(r->handed_rec);
   r->handed_rec = rec;
   return receipt;
}
#endif

/* Writes item @i's image @data and frees it unless @lend. @flush: a
 * state load replaces the image next. @owed is owed once it is written.
 * @settled: taken while can_snapshot() said true. */
static bool save_item_put(const save_items_set_t *set, unsigned i,
      void *data, size_t len, unsigned compression, bool sync,
      bool rewrite, bool copy, bool flush, bool kept, int owed,
      bool settled, bool lend)
{
   bool ok;
   autosave_t *live         = NULL;
   autosave_t *worker       = NULL;
   size_t drop              = 0;
   const save_item_t *it    = &set->items[i];
   struct save_item_file *r = &save_item_files.files[i];
   bool blob                =
      it->item.storage == RETRO_SAVE_STORAGE_FRONTEND_BLOB;
#ifdef HAVE_THREADS
   autosave_t *writer       = save_file_writer(it->path);
   bool unpaid              = false;
   bool copy_pending        = false;
   /* Its last copy failed: this image may only be held too. A kept
    * flush asks its writer once it is idle (autosave_missed()) */
   bool failing             = !kept && r->file
      && retro_atomic_load_acquire_int(&r->file->copy_failed);
   bool lent_file           = false;
#endif

   if (save_item_untouched(r->initial, r->initial_crc, r->initial_size,
            it->path, data, len))
   {
      if (!lend)
         free(data);
      return true;
   }
   if (!blob && (it->item.flags & RETRO_SAVE_FLAG_EXACT_SIZE))
      drop = it->tail_size;
#ifdef HAVE_THREADS
   /* Its file's retired writer writes it after what it holds. A state
    * load's image it cannot take yet follows that write. */
   r->hand_refused = false;
   if (writer)
   {
      bool strict = sync && !flush && !lend
         && retro_atomic_load_acquire_int(&writer->copy_pending);
      int handed = autosave_hand(writer, data, len, drop, owed, settled,
            flush, sync, save_item_stored_encoded(it, compression),
            &lent_file);
      bool later = handed < 0 && flush
         && autosave_hand_later(writer, data, len, drop, owed, settled,
               kept, lend, save_item_stored_encoded(it, compression));
      /* Closed: its failed image is held before this newer one */
      if (!handed && writer->job_held)
         autosave_job_hold(writer, false);
      else if (handed > 0)
         writer->final_kept = !flush || kept;
      if (handed < 0 && flush && !later)
      {
         save_file_recover(r->file, it->path, data, len, false);
         autosave_owe_final(writer, owed);
      }
      else if (owed)
         RARCH_LOG("[SRAM] \"%s\" is backed up before its next write.\n",
               it->path);
      /* The job took it */
      if (later)
      {
         r->settled = settled;
         return !failing;
      }
      if (handed)
      {
         bool aside = false;
         r->settled      = handed > 0 && settled;
         r->hand_refused = handed < 0;
         if (handed < 0 && !flush)
            save_files_in_memory = true;
         /* Synced: the platform may end the process before the next save */
         if (handed < 0 && sync && !flush && !kept)
         {
            void *now = malloc(len);
            if (now)
            {
               memcpy(now, data, len);
               save_item_aside_handed(set, i, now, len, drop, writer);
            }
         }
         /* Refused: the next save writes it if the game still saves */
         if (handed < 0 && settled && !flush && !lend)
         {
            free(r->stopped);
            r->stopped      = data;
            r->stopped_size = len;
            r->stopped_old  = false;
            return false;
         }
         /* Synced: the platform may end the process before the writer
          * has written it */
         if (     handed > 0 && sync && !flush && !kept && !lend
               && !(strict && lent_file))
         {
            enum save_item_receipt receipt = save_item_aside_handed(set, i,
                  data, len, drop, strict ? writer : NULL);
            if (receipt == SAVE_ITEM_PRIMARY_RECEIPT)
               return true;
            aside = receipt == SAVE_ITEM_RECOVERY_RECEIPT;
            if (strict && !aside)
            {
               save_files_in_memory = true;
               return false;
            }
         }
         else if (!lend)
            free(data);
         return handed > 0
            ? save_item_handed(r->file, failing, lent_file || aside)
            : flush;
      }
      /* A closed writer can still hold a predecessor loan until reap. */
      if (retro_atomic_load_acquire_int(&writer->copy_pending))
      {
         if (     !rewrite && !drop
               && path_is_valid(it->path)
               && save_file_matches(it->path, data, len))
         {
            if (settled)
               save_file_set_torn(r->file, false);
            r->settled = settled;
            ok = true;
         }
         else
            ok = (copy || flush)
               && save_file_recover(r->file, it->path, data, len, sync);
         if (!ok)
            save_files_in_memory = true;
         if (rewrite)
            save_files_unsynced = true;
         save_file_owe_bits(r->file, owed);
         if (!lend)
            free(data);
         return ok;
      }
   }
   else
#endif
   if (owed)
      RARCH_LOG("[SRAM] \"%s\" is backed up before its next write.\n",
            it->path);
#ifdef HAVE_THREADS
   /* Its copies are made off the main thread, before the write: by
    * its worker, or with none by a copy job. A synced write makes
    * them itself. */
   if (     copy && !sync && (!r->autosave || !autosave_quitting(r->autosave))
         && save_file_owes(r->file, data, len - drop)
         && !(retro_atomic_load_acquire_int(&r->file->owed)
            & (SAVE_FILE_REASONS << SAVE_FILE_PAYING)))
   {
      if (r->autosave)
      {
         char *refused = NULL;
         bool took     =    autosave_flush_lent(r->autosave, data, len,
                               drop, owed, kept, settled, sync,
                               kept || !flush,
                               save_item_stored_encoded(it, compression),
                               flush && !kept, &lent_file, &refused)
                         || kept;
         if (took)
            content_save_written();
         else
            autosave_flush_refused(r->file, it->path, data, len, sync,
                  &refused);
         if (!lend)
            free(data);
         return took && save_item_handed(r->file, failing, lent_file);
      }
      /* A lent image stays the put-back's too, not copied. Never
       * beside a closed writer not yet freed: one writer per file. */
      if (     !writer
            && autosave_start_job(r->file, it->path, data, len, drop,
               owed, 0, 0, false, settled, i,
               save_item_stored_encoded(it, compression), !flush || kept,
               lend, &lent_file))
      {
         save_item_pending_publish();
         r->settled = settled;
         content_save_written();
         return save_item_handed(r->file, failing, lent_file);
      }
   }
   /* Memory that stays as it is, a state load's image, a file written
    * in place (no rename), or one owed a copy that could not be made
    * here: its worker writes it. */
   if (     r->autosave && !autosave_quitting(r->autosave)
         && (   (copy_pending = retro_atomic_load_acquire_int(
                   &r->autosave->copy_pending) != 0)
             || kept || owed || filestream_atomic_in_place(it->path)
            || (unpaid = copy && !autosave_main_pay(r->autosave, sync))))
   {
      bool aside   = false;
      bool flushed = autosave_flush(r->autosave, data, len, drop, owed,
            kept, settled, save_item_stored_encoded(it, compression),
            flush && !kept);
      bool took    = flushed || kept;
      if (took)
         content_save_written();
      else
         autosave_flush_refused(r->file, it->path, data, len, sync,
               NULL);
      /* Synced: the platform may end the process before the worker
       * has written it */
      if (     took && (unpaid || copy_pending)
            && sync && !flush && !kept && !lend)
      {
         enum save_item_receipt receipt = save_item_aside_handed(set, i,
               data, len, drop, copy_pending ? r->autosave : NULL);
         if (receipt == SAVE_ITEM_PRIMARY_RECEIPT)
            return true;
         aside = receipt == SAVE_ITEM_RECOVERY_RECEIPT;
         if (copy_pending && !aside)
         {
            save_files_in_memory = true;
            return false;
         }
      }
      else if (!lend)
         free(data);
      return flushed && save_item_handed(r->file, failing, aside);
   }
   live = autosave_main_write_handle(r->autosave);
   if (r->autosave)
      r->autosave->wrote_settled = settled;
   if (r->autosave && !autosave_quitting(r->autosave))
      worker = r->autosave;
#endif
   content_save_synced = false;
   ok = save_item_write(r->file, it->path, data, len, &drop,
         save_item_stored_encoded(it, compression), sync, rewrite, copy,
         flush, kept, live, worker, r->autosave, !settled);
   if (ok && settled && content_save_synced)
      save_item_aside_retire(i);
#ifdef HAVE_THREADS
   if (r->autosave)
   {
      r->autosave->wrote_settled  = settled && ok;
      r->autosave->newest_settled = settled && ok;
      r->autosave->reissued      = live && ok;
   }
#endif
   r->settled = settled && ok;
   save_file_owe_bits(r->file, owed);
   save_item_told_type(r->file, it->path);
   if (drop)
      save_items_drop_tail(i);
   if (ok && sync)
      save_file_keep_recovery_at(r->file, it->path);
#ifdef HAVE_THREADS
   /* Synced: its worker may have been handed it behind a copy under
    * way */
   if (ok && sync && !flush && !lend && worker)
   {
      /* A handed write drops its end once the file is copied */
      if (     !drop && it->tail_size
            && !blob && (it->item.flags & RETRO_SAVE_FLAG_EXACT_SIZE)
            && !save_file_matches(it->path, data, len))
         drop = it->tail_size;
      save_item_aside_handed(set, i, data, len, drop, NULL);
      return ok;
   }
#endif
   if (!lend)
      free(data);
   return ok;
}

/* @r's file, or its live worker's next write, holds an image taken
 * while can_snapshot() said true or filled from the file, and owes no
 * copy first. */
static bool save_item_file_settled(const struct save_item_file *r)
{
#ifdef HAVE_THREADS
   if (r->autosave)
      return    r->autosave->newest_settled
             && !retro_atomic_load_acquire_int(&r->autosave->failed);
#endif
   return    r->settled
          && !(r->file && (retro_atomic_load_acquire_int(&r->file->owed)
             & SAVE_FILE_OWED));
}

/* @r's stopped image, not to be written: a synced recovery file
 * unless its file holds it */
static void save_item_stopped_recover(struct save_item_file *r,
      const char *path)
{
   if (!save_file_matches(path, r->stopped, r->stopped_size))
      save_file_recover(r->file, path, r->stopped, r->stopped_size, true);
   free(r->stopped);
   r->stopped = NULL;
}

/* The game is still saving item @i unless @ready: its file keeps the
 * last image taken while it said true, or *@data, its stopped worker's
 * image, is lent to the caller to write. Nothing is taken from the
 * core then. False when the image now is to be written. */
static bool save_item_keeps(const save_items_set_t *set, unsigned i,
      bool ready, void **data, size_t *len)
{
   struct save_item_file *r = &save_item_files.files[i];
   *data = NULL;
   if (!ready && r->stopped && r->stopped_old)
      save_item_stopped_recover(r, set->items[i].path);
   if (ready || (!r->stopped && !save_item_file_settled(r)))
   {
      free(r->stopped);
      r->stopped = NULL;
      return false;
   }
   if (r->stopped)
   {
      *data      = r->stopped;
      *len       = r->stopped_size;
      r->stopped = NULL;
      return true;
   }
   if (!r->kept_told)
      RARCH_LOG("[SRAM] Kept the last finished save of \"%s\": the "
            "game was still saving it.\n", set->items[i].path);
   r->kept_told = true;
   return true;
}

#ifdef HAVE_THREADS
/* The worker releases the flush or final slot after its synced atomic write.
 * If the CUT copy failed it can have written the entire image. */
static bool save_item_primary_receipt(autosave_t *writer, const char *path,
      const void *data, size_t len, size_t drop)
{
   return     writer
           && !autosave_flush_waiting(writer)
           && (   !autosave_quitting(writer)
               || !(retro_atomic_load_acquire_int(&writer->final_state)
                  & (AUTOSAVE_FLUSH_FULL | AUTOSAVE_FLUSH_OUT
                     | AUTOSAVE_FLUSH_NEWEST)))
           && !retro_atomic_load_acquire_int(&writer->failed)
           && !filestream_atomic_in_place(path)
           && (   save_file_matches(path, data, len - drop)
               || (drop && save_file_matches(path, data, len)));
}
#endif

/* @data, item @i's image its file kept another over: a new recovery
 * file, synced, unless a write would skip it or the newest recovery
 * file holds it, its notice held for save_item_aside_tell(). Frees
 * @data. With @writer, a receipt requires a completed primary write
 * or a synced recovery, even when reusing an existing recovery. */
static enum save_item_receipt save_item_aside(const save_items_set_t *set,
      unsigned i, void *data, size_t len, size_t drop, autosave_t *writer)
{
   char *rec                = NULL;
   bool lost                = false;
   enum save_item_receipt receipt = SAVE_ITEM_NO_RECEIPT;
   const save_item_t *it    = &set->items[i];
   const char *path         = it->path;
   struct save_item_file *r = &save_item_files.files[i];
   size_t recovery_len      = len - drop;
   /* What a write drops once the file is copied for the cut */
   size_t tail              =
         it->item.storage != RETRO_SAVE_STORAGE_FRONTEND_BLOB
      && (it->item.flags & RETRO_SAVE_FLAG_EXACT_SIZE)
      ? it->tail_size : 0;
   if (     !data
         || (!writer
            && (   save_item_untouched(r->initial, r->initial_crc,
                      r->initial_size, path, data, recovery_len)
                || save_file_matches(path, data, recovery_len)
                || (tail && tail <= recovery_len
                   && save_file_matches(path, data, recovery_len - tail)))))
      goto done;
#ifdef HAVE_THREADS
   if (save_item_primary_receipt(writer, path, data, len, drop))
   {
      receipt = SAVE_ITEM_PRIMARY_RECEIPT;
      goto done;
   }
#endif
   if (!(rec = (char*)malloc(PATH_MAX_LENGTH)))
      lost = true;
   else if (!save_file_aside_held(r->file, rec, path, data, recovery_len))
   {
      /* An earlier one it held stays */
      save_item_aside_tell(set, i);
      if (save_file_aside_new(r->file, rec, path, data, recovery_len,
               0, NULL))
      {
         /* A shared name's may be an older file */
         r->aside_made = r->file
               && (retro_atomic_load_acquire_int(&r->file->flags)
                  & SAVE_FILE_NAME_SHARED)
            ? 0 : save_file_held_name(rec);
         r->aside_handed = false;
         if (!r->aside_told)
         {
            r->aside_owed  = true;
            r->aside_place = (int)save_backups_place_of(rec);
         }
         RARCH_WARN("[SRAM] Unsaved progress: \"%s\"\n", rec);
         receipt = SAVE_ITEM_RECOVERY_RECEIPT;
      }
      else
         lost = true;
   }
   /* Other aside callers only need to know the existing file holds it. */
   else if (save_file_recover_own(r->file, rec, PATH_MAX_LENGTH, path,
               data, recovery_len, true, true) || !writer)
      receipt = SAVE_ITEM_RECOVERY_RECEIPT;
done:
#ifdef HAVE_THREADS
   if (     receipt == SAVE_ITEM_NO_RECEIPT && data
         && save_item_primary_receipt(writer, path, data, len, drop))
      receipt = SAVE_ITEM_PRIMARY_RECEIPT;
#endif
   if (lost && receipt == SAVE_ITEM_NO_RECEIPT)
   {
      if (!r->aside_told)
         save_file_notice(MSG_SAVE_WRITE_FAILED, path, false);
      if (!r->lost_told)
         RARCH_WARN("[SRAM] The newest image of \"%s\" is lost: no "
               "recovery folder took it.\n", path);
      r->aside_told = true;
      r->lost_told  = true;
   }
   free(rec);
   free(data);
   return receipt;
}

#ifdef HAVE_THREADS
/* A settled copy @h's live worker has not written yet moves to @r for
 * the save to write, as at autosave_item_stop(): only while the worker
 * waits for its next copy, when the snapshot is the main thread's. */
static void autosave_item_lend(autosave_t *h, struct save_item_file *r)
{
   if (     retro_atomic_load_acquire_int(&h->snapshot_requested)
         && h->settled && !h->snapshot_put && h->snapshot_last
         &&    h->snapshot_gen
            == retro_atomic_load_acquire_int(&h->main_gen))
   {
      free(r->stopped);
      r->stopped       = h->snapshot;
      r->stopped_size  = h->snapshot_size;
      r->stopped_old   = false;
      h->snapshot      = NULL;
      h->snapshot_cap  = 0;
      h->snapshot_put  = true;
      h->snapshot_last = false;
   }
}

/* autosave_item_lend() undone: @r's stopped worker's image becomes
 * @h's settled copy not written yet, while the worker waits for its
 * next copy */
static void autosave_item_take_stopped(autosave_t *h,
      struct save_item_file *r, size_t drop)
{
   free(h->snapshot);
   h->snapshot      = r->stopped;
   h->snapshot_cap  = r->stopped_size;
   h->snapshot_size = r->stopped_size;
   h->snapshot_drop = drop;
   h->snapshot_gen  = retro_atomic_load_relaxed_int(&h->main_gen);
   h->snapshot_era  = save_file_era(h->file);
   h->settled       = true;
   h->snapshot_put  = false;
   h->snapshot_last = true;
   r->stopped       = NULL;
}

/* A state load's @owed for live item writer @h, whose file keeps its
 * image: owed after the newest flush waiting, else after the settled
 * snapshot, newer than any write, that the worker has not written,
 * else at once. Never waits. */
static void autosave_item_owe(autosave_t *h, int owed)
{
   unsigned fill;
   for (;;)
   {
      int w = retro_atomic_load_acquire_int(&h->flush[!h->flush_fill]);
      /* Empty: so is the slot filled before it */
      if (!(w & AUTOSAVE_FLUSH_FULL))
         break;
      /* Replaced now only by a later load's, as a state load's image */
      if (retro_atomic_cas_int(&h->flush[!h->flush_fill], w,
               (w & ~AUTOSAVE_FLUSH_KEPT) | owed))
         return;
   }
   if (     !h->snapshot_last || !h->settled
         ||    h->snapshot_gen
            != retro_atomic_load_relaxed_int(&h->main_gen))
   {
      save_file_owe_bits(h->file, owed);
      return;
   }
   fill                 = h->flush_fill;
   h->snapshot_last     = false;
   h->flush_size[fill]  = 0;
   h->flush_owed[fill]  = owed;
   h->flush_fill        = !fill;
   retro_atomic_store_release_int(&h->flush[fill],
         AUTOSAVE_FLUSH_FULL | AUTOSAVE_FLUSH_SNAPSHOT);
   retro_eventcount_notify(&h->ec);
}

/* The newest image live item writer @h holds, as autosave_item_owe()
 * finds it, lent until the main thread's next copy for @h; NULL when
 * its file holds the newest. */
static const void *autosave_item_newest(autosave_t *h, size_t *len)
{
   unsigned slot = !h->flush_fill;
   int w         = retro_atomic_load_acquire_int(&h->flush[slot]);
   if (w & AUTOSAVE_FLUSH_FULL)
   {
      if (w & AUTOSAVE_FLUSH_SNAPSHOT)
      {
         *len = h->snapshot_size;
         return h->snapshot;
      }
      if (w & AUTOSAVE_FLUSH_PAID)
         return NULL;
      *len = h->flush_size[slot];
      return h->flush_buf[slot];
   }
   if (     !h->snapshot_last || !h->settled
         ||    h->snapshot_gen
            != retro_atomic_load_relaxed_int(&h->main_gen))
      return NULL;
   *len = h->snapshot_size;
   return h->snapshot;
}
#endif

/* save_item_untouched() for buffer item @i as save_item_take() would
 * take it now, read in place: nothing to write, no image made */
static bool save_item_untouched_now(const save_items_set_t *set,
      unsigned i)
{
   size_t len;
   const save_item_t *it    = &set->items[i];
   struct save_item_file *r = &save_item_files.files[i];
   if (     !r->initial || r->grow_from
         || it->item.storage == RETRO_SAVE_STORAGE_FRONTEND_BLOB
         || (len = save_items_size(set, i)) != r->initial_size
         || path_is_valid(it->path)
         || save_items_crc(set, i) != r->initial_crc)
      return false;
   if (!r->file)
      r->file = save_file_at(it->path);
#ifdef HAVE_THREADS
   if (len)
      save_item_check_generation(set, i, NULL, len);
#endif
   return true;
}

/* @owed for item @r's file at @path, of the finished save it keeps:
 * owed after the image its writers write next. Never waits. */
static void save_item_owe_finished(struct save_item_file *r,
      const char *path, int owed)
{
#ifdef HAVE_THREADS
   autosave_t *writer = save_file_writer(path);
   if (writer)
      autosave_owe_final(writer, owed);
   else if (r->autosave && !autosave_quitting(r->autosave))
      autosave_item_owe(r->autosave, owed);
   else
#endif
      save_file_owe_bits(r->file, owed);
}

/* Item @i's last finished save, which its file keeps while the game is
 * saving: lent by what still waits to be written there, else read from
 * the file into *@owned; NULL when there is none. */
static const void *save_item_kept_image(const save_items_set_t *set,
      unsigned i, size_t *len, void **owned)
{
   int64_t rc                 = 0;
   const char *path           = set->items[i].path;
   struct save_item_file *r   = &save_item_files.files[i];
   struct save_item_orphan *o = save_item_waiting(path);
#ifdef HAVE_THREADS
   const void *newest;
   autosave_t *w              = save_file_writer(path);
#endif
   *owned = NULL;
   if (r->stopped)
   {
      *len = r->stopped_size;
      return r->stopped;
   }
   if (o)
   {
      *len = o->len;
      return o->data;
   }
#ifdef HAVE_THREADS
   if (w && (newest = autosave_final_newest(w, len)))
      return newest;
   if (     !w && r->autosave
         && (newest = autosave_item_newest(r->autosave, len)))
      return newest;
#endif
#if defined(HAVE_COMPRESSION)
   if (!rzipstream_read_file(path, owned, &rc) || rc < 0)
#else
   if (!filestream_read_file(path, owned, &rc) || rc < 0)
#endif
   {
      free(*owned);
      *owned = NULL;
      return NULL;
   }
   *len = (size_t)rc;
   return *owned;
}

/* A state belongs to one game, a shared container to many; @game: the
 * user's setting puts per-game and unstated ones back too */
static bool save_item_puts_back(const save_item_t *it, bool game)
{
   switch (it->item.scope)
   {
      case RETRO_SAVE_SCOPE_SHARED:
      case RETRO_SAVE_SCOPE_ACCESSORY:
      case RETRO_SAVE_SCOPE_CONSOLE:
      case RETRO_SAVE_SCOPE_OTHER_CONTENT:
         return true;
      default:
         break;
   }
   return game;
}

/* Item @i's entry while the flush takes the image it puts back */
static struct save_item_back *save_item_back_of(unsigned i)
{
   struct save_item_back *b;
   if (!save_item_backs.armed || i >= save_item_backs.num)
      return NULL;
   b = &save_item_backs.items[i];
   return b->want && !b->data ? b : NULL;
}

static void save_item_back_own(struct save_item_back *b, void *data,
      size_t len, const char *path)
{
#ifdef HAVE_THREADS
   autosave_t *w;
#endif
   if (!b || !data)
      return;
   b->data  = data;
   b->owned = data;
   b->len   = len;
#ifdef HAVE_THREADS
   /* A copy job took it by pointer */
   if (     (w = save_file_writer(path))
         && (   (w->final_lent && w->final == data)
             || (w->later_lent && w->later == data)))
      b->job = w;
#endif
}

static bool content_save_item_file(const save_items_set_t *set,
      unsigned i, unsigned compression, bool sync, bool rewrite, bool copy,
      bool flush, bool kept, int owed)
{
   size_t len;
   void *data;
   bool ok;
   struct save_item_file *r = &save_item_files.files[i];
   struct save_item_back *b = flush ? save_item_back_of(i) : NULL;
   bool ready               = save_items_can_snapshot(set, i);
#ifdef HAVE_THREADS
   /* Its worker has written, synced, every image it was handed, and no
    * write since can be undone; failed read last */
   if (     r->handed_rec && !r->hand_refused
         && r->autosave && !autosave_quitting(r->autosave)
         && !autosave_flush_waiting(r->autosave)
         && !retro_atomic_load_acquire_int(&r->autosave->failed)
         && !(sync ? rewrite : save_files_unsynced))
      save_item_aside_retire(i);
   /* A true answer ends the wait, as at a check */
   if (ready && r->autosave)
      r->autosave->refusing = false;
   /* A close's or a suspend's save: nothing else syncs that copy */
   if (sync && !kept && !ready && !flush && r->autosave)
      autosave_item_lend(r->autosave, r);
#endif
   if (save_item_keeps(set, i, ready, &data, &len))
   {
      ok = !data || save_item_put(set, i, data, len, compression, sync,
            rewrite, copy, flush, kept, owed, true, b != NULL);
      save_item_back_own(b, data, len, set->items[i].path);
      /* Found before the copy is owed after it */
      if (b && !data)
         b->data = save_item_kept_image(set, i, &b->len, &b->owned);
      /* A state load's copy is of the finished save the file keeps */
      if (!data && owed)
         save_item_owe_finished(r, set->items[i].path, owed);
      /* A close's, a suspend's or a state load's save: the image now
       * goes aside */
      if ((sync && !kept) || flush)
      {
         uint64_t gen = save_items_generation(set, i);
         bool none    = save_item_untouched_now(set, i);
         if (none || save_item_take(set, i, &data, &len, true))
         {
            r->aside_generation = gen;
            r->aside_taken      =    set->iface.get_generation
                                  && !r->generation_stuck;
            if (!none)
               save_item_aside(set, i, data, len, 0, NULL);
         }
      }
      return ok;
   }
   if (save_item_untouched_now(set, i))
      return true;
   if (!save_item_take(set, i, &data, &len, false))
      return false;
   ok = !data || save_item_put(set, i, data, len, compression, sync,
         rewrite, copy, flush, kept, owed, ready, b != NULL);
   save_item_back_own(b, data, len, set->items[i].path);
   return ok;
}

/* @o's image, taken by an item that changed its file's type, is
 * copied for that change (one a fill refused: unreadable) and never
 * written there; when no copy can be made, it goes to a recovery file
 * standing in for the copy, and the file stays owed one. False when it
 * went nowhere. */
static bool save_item_copy_taken(struct save_item_orphan *o, bool sync)
{
   enum save_backup_result res;
   enum save_backups_place place = SAVE_BACKUPS_PLACE_COPIES;
   enum save_backup_reason why   =
      (enum save_backup_reason)o->copy_reason;
   bool typed = o->file && why == SAVE_BACKUP_CORE_CHANGED;
   if (typed && !o->copy_debt)
      retro_atomic_fetch_add_int(&o->file->type_images, 1);
   o->copy_debt = typed;
   res = save_backups_copy_image_at(o->path,
         why, o->data, o->len, sync, NULL, &place);
   save_file_copied(o->file, res);
   if (res == SAVE_BACKUP_FAILED)
   {
      bool made = save_file_recover_in(o->file, o->path, o->data, o->len,
            sync, false);
      save_file_image_recovered(o->file, why, made);
      if (!made)
         return false;
   }
   else if (o->file)
      save_file_image_paid(o->file, why);
   if (res == SAVE_BACKUP_MADE)
   {
      RARCH_LOG("[SRAM] Backed up \"%s\" (%s) before writing it.\n",
            o->path, save_backups_reason_name(why));
      if (why == SAVE_BACKUP_CORE_CHANGED)
         save_file_place_notice(MSG_SAVE_ITEM_TYPE_CHANGED, o->path,
               (int)place, true, true);
   }
   return true;
}

/* Frees an orphan's image, or leaves it to the load callback reading it */
static void save_item_image_drop(void *data)
{
   if (data && data == save_item_lent)
      save_item_lent = NULL;
   else
      free(data);
}

/* @o's image, its write failed, is in a recovery file */
static bool save_item_orphan_kept(const struct save_item_orphan *o,
      bool sync)
{
   bool kept = !o->len;
   char *rec = kept ? NULL : (char*)malloc(PATH_MAX_LENGTH);
   if (rec)
      kept   = save_file_recover_own(o->file, rec, PATH_MAX_LENGTH, o->path,
            o->data, o->len, sync, true) != 0;
   free(rec);
   return kept;
}

/* Images waiting at one path, with the newest: one more lets the
 * oldest go to a recovery file, or the user is told it is lost. */
#define SAVE_ITEM_WAITING_MAX 4

/* The older images among the first @num orphans still waiting at @o's
 * path, *@first the oldest: @o never lands before them. */
static unsigned save_item_orphans_ahead(const struct save_item_orphan *o,
      unsigned num, unsigned *first)
{
   unsigned i;
   unsigned n = 0;
   for (i = 0; i < num; i++)
   {
      const struct save_item_orphan *a = &save_item_files.orphans[i];
      if (     a->copy_only || a->core_took
            || !SAVE_PATH_EQUAL(a->path, o->path))
         continue;
      if (!n++)
         *first = i;
   }
   return n;
}

/* Orphan @first of the @num kept leaves the list for a recovery file,
 * or the user is told it is lost; its memory goes to @back. */
static void save_item_orphan_let_go(unsigned first, unsigned num,
      bool sync, unsigned *back, unsigned *gone)
{
   struct save_item_orphan *a = &save_item_files.orphans[first];
   if (a->len)
      save_file_recover(a->file, a->path, a->data, a->len, sync);
   save_file_owe_bits(a->file, a->owe_after);
   if (back)
      back[(*gone)++] = a->memory;
   free(a->path);
   save_item_image_drop(a->data);
   memmove(a, a + 1, (num - first - 1) * sizeof(*a));
}

/* Newer @o waits behind an older image: where a failed write would, it
 * tries a recovery file meanwhile. */
static void save_item_orphan_wait(struct save_item_orphan *o, bool sync,
      bool flush, bool kept)
{
   if ((sync || flush) && o->len)
   {
      if (kept)
         save_item_orphan_kept(o, sync);
      else
         save_file_recover(o->file, o->path, o->data, o->len, sync);
   }
   o->failed = true;
}

/* @back less the memories an orphan still waiting retires */
static unsigned save_item_orphans_retiring(unsigned *back, unsigned num)
{
   unsigned i, j;
   unsigned n = 0;
   for (i = 0; back && i < num; i++)
   {
      for (j = 0; j < save_item_files.num_orphans; j++)
         if (     !save_item_files.orphans[j].copy_only
               && save_item_files.orphans[j].memory == back[i])
            break;
      if (j == save_item_files.num_orphans)
         back[n++] = back[i];
   }
   return n;
}

/* Orphan @i goes: nothing is left to do with its image */
static void save_item_orphan_remove(unsigned i)
{
   struct save_item_orphan *o = &save_item_files.orphans[i];
   unsigned *back             = (unsigned*)malloc(sizeof(*back));
   if (back)
      back[0] = o->memory;
   free(o->path);
   save_item_image_drop(o->data);
   save_item_files.num_orphans--;
   memmove(o, o + 1, (save_item_files.num_orphans - i) * sizeof(*o));
   save_item_pending_publish();
   save_item_memories_give_back(back,
         save_item_orphans_retiring(back, 1));
   if (!save_item_files.num_orphans)
      save_item_orphans_free();
}

#ifdef HAVE_THREADS
/* Main thread: the put-backs that hold copy job @h's @image keep it */
static void autosave_backs_keep(autosave_t *h, const void *image)
{
   unsigned i;
   for (i = 0; i < save_item_backs.num; i++)
      if (     save_item_backs.items[i].job == h
            && save_item_backs.items[i].owned == image)
         save_item_backs.items[i].job = NULL;
}

/* Main thread: copy job @h writes over its last image while a put-back
 * holds it, which keeps it */
static void autosave_final_unlend(autosave_t *h)
{
   autosave_backs_keep(h, h->final);
   h->final      = NULL;
   h->final_cap  = 0;
   h->final_lent = false;
}

/* Main thread: copy job @h frees its images while a put-back or an
 * orphan holds them, which keeps them; an orphan it has copied goes,
 * one it could put nowhere waits in memory */
static void autosave_job_unlend(autosave_t *h)
{
   unsigned i;
   if (h->final_lent)
      autosave_final_unlend(h);
   if (h->later_lent)
   {
      autosave_backs_keep(h, h->later);
      h->later      = NULL;
      h->later_lent = false;
   }
   if (!h->copy_lent)
      return;
   h->copy      = NULL;
   h->copy_lent = false;
   for (i = 0; i < save_item_files.num_orphans; i++)
   {
      struct save_item_orphan *o = &save_item_files.orphans[i];
      if (o->job == h)
      {
         o->job = NULL;
         o->copy_debt = h->copy_result == AUTOSAVE_COPY_FAILED
            && h->file && h->copy_reason == SAVE_BACKUP_CORE_CHANGED;
         if (h->copy_result == AUTOSAVE_COPY_DURABLE)
         {
            /* Copied, or in a recovery file: the job owed what it did */
            if (h->job)
               save_item_orphan_remove(i);
            else
            {
               /* Keep the type claim until the normal orphan drain. */
               free(o->data);
               o->data = NULL;
            }
         }
         break;
      }
   }
}
#endif

/* The last images of items that left, before anything else writes
 * their files. Without @copy, one to copy for a type change waits.
 * @land: only those another item takes the file of. */
static bool content_save_orphans(unsigned compression, bool sync,
      bool rewrite, bool copy, bool flush, bool kept, bool land)
{
   unsigned i, k, ahead;
   unsigned first = 0;
   unsigned gone  = 0;
   unsigned num   = save_item_files.num_orphans;
   unsigned *back = (unsigned*)malloc(
         (save_item_files.num_orphans + 1) * sizeof(*back));
   bool ret       = true;
   for (i = k = 0; i < save_item_files.num_orphans; i++)
   {
      struct save_item_orphan *o = &save_item_files.orphans[i];
#ifdef HAVE_THREADS
      /* Its file's last copy failed: it may stay only in memory */
      bool failing;
#endif
      if (land && !o->lands)
      {
         save_item_files.orphans[k++] = *o;
         continue;
      }
      if (!o->file)
         o->file = save_file_at(o->path);
#ifdef HAVE_THREADS
      failing = o->file
         && retro_atomic_load_acquire_int(&o->file->copy_failed);
      if (o->job && !o->job->job && !save_file_open(o->path))
      {
         save_item_files.orphans[k++] = *o;
         continue;
      }
#endif
      if (o->copy_only && !o->data)
      {
         if (!copy)
         {
            save_item_files.orphans[k++] = *o;
            continue;
         }
         o->owe_after = 0;
      }
      else if (save_file_open(o->path))
      {
         bool waits = !flush;
#ifdef HAVE_THREADS
         autosave_t *h = save_file_writer(o->path);
         /* Its file's copy job borrows it, copied before the image it
          * writes next */
         if (     o->copy_only && copy && !sync && !o->job
               && autosave_hand_copy(h, o->data, o->len, o->owe_after,
                  o->copy_reason, o->copy_debt))
            o->job = h;
         /* Its own copy job is no wait */
         if (o->job)
            waits = waits && failing;
#endif
         if (waits)
         {
            ret                  = false;
            save_files_in_memory = true;
         }
         save_item_files.orphans[k++] = *o;
         continue;
      }
      else if (o->copy_only)
      {
         if (!copy)
         {
            save_item_files.orphans[k++] = *o;
            continue;
         }
#ifdef HAVE_THREADS
         /* A copy job borrows it: it stays until the job ends, the job
          * owing what it did; an item's live worker stays the file's
          * only writer. */
         if (     !sync && !save_item_worker_at(o->path)
               && (o->job = autosave_start_job(o->file, o->path,
                  o->data, o->len, 0, o->owe_after,
                  AUTOSAVE_FLUSH_COPY_ONLY, o->copy_reason, o->copy_debt,
                  !o->torn, o->item, false, false, true, NULL)))
         {
            if (failing)
            {
               ret                  = false;
               save_files_in_memory = true;
            }
            save_item_files.orphans[k++] = *o;
            continue;
         }
#endif
         if (!save_item_copy_taken(o, sync))
         {
            ret                  = false;
            save_files_in_memory = true;
            save_item_files.orphans[k++] = *o;
            continue;
         }
      }
      else if (o->core_took)
      {
         if (o->len)
         {
            ret = false;
            if (!save_file_recover(o->file, o->path, o->data, o->len, sync))
            {
               save_files_in_memory         = true;
               save_item_files.orphans[k++] = *o;
               continue;
            }
         }
      }
      else if (     (ahead = save_item_orphans_ahead(o, k, &first))
               && !save_item_untouched(o->initial, o->initial_crc,
                  o->initial_size, o->path, o->data, o->len))
      {
         ret = false;
         if (ahead >= SAVE_ITEM_WAITING_MAX)
            save_item_orphan_let_go(first, k--, sync, back, &gone);
         save_item_orphan_wait(o, sync, flush, kept);
         save_item_files.orphans[k++] = *o;
         continue;
      }
      else if (!save_item_untouched(o->initial, o->initial_crc,
               o->initial_size, o->path, o->data, o->len))
      {
         /* Already told: a menu or pause retry is quiet */
         bool ok = save_item_write(o->file, o->path, o->data, o->len,
               &o->drop, save_item_encodes(o->storage, o->flags,
                  compression), sync, rewrite, copy, flush,
               kept && o->failed, NULL, NULL, NULL, o->torn);
         save_item_told_type(o->file, o->path);
         if (!ok)
         {
            ret       = false;
            o->failed = true;
            /* It waits for the next save, as save RAM's memory does */
            if (!sync && !flush)
            {
               save_item_files.orphans[k++] = *o;
               continue;
            }
            /* The held file may be all that has this image now */
            if (     !flush && o->file
                  && retro_atomic_cas_int(&o->file->held,
                     SAVE_FILE_HELD_MADE, SAVE_FILE_HELD_NONE))
               retro_atomic_fetch_or_int(&o->file->flags,
                     SAVE_FILE_RECOVERY_MADE);
            /* In no file: it waits, its memory still retired */
            if (!save_item_orphan_kept(o, sync))
            {
               if (o->file)
                  retro_atomic_fetch_or_int(&o->file->flags,
                        SAVE_FILE_WRITE_NOTICED | SAVE_FILE_BACKUP_NOTICED);
               save_files_in_memory = true;
               save_item_files.orphans[k++] = *o;
               continue;
            }
         }
         else if (sync)
            save_file_keep_recovery_at(o->file, o->path);
      }
      save_file_owe_bits(o->file, o->owe_after);
      if (o->copy_debt)
         retro_atomic_fetch_sub_int(&o->file->type_images, 1);
      if (back)
         back[gone++] = o->memory;
      free(o->path);
      save_item_image_drop(o->data);
   }
   save_item_files.num_orphans = k;
   if (k != num)
      save_item_pending_publish();
   gone = save_item_orphans_retiring(back, gone);
   if (!k)
      save_item_orphans_free();
   save_item_memories_give_back(back, gone);
   return ret;
}

/* Writes the orphans, then every frontend-owned item that has been
 * filled: one still waiting for its fill would overwrite its file. */
static bool content_save_items_any(unsigned compression, bool sync,
      bool rewrite, bool copy, bool flush, bool kept, int owed, bool *any)
{
   unsigned i;
   bool ret;
   const save_items_set_t *set = save_items_state_get_ptr()->current;

   save_files_rec_begin();
   if (any)
      for (i = 0; i < save_item_files.num_orphans; i++)
      {
         const struct save_item_orphan *o = &save_item_files.orphans[i];
         if (o->copy_only ? copy : !o->core_took)
         {
            *any = true;
            break;
         }
      }
   ret                         = content_save_orphans(compression, sync,
         rewrite, copy, flush, kept, false);
   for (i = 0; set && i < save_item_files.num; i++)
      if (     save_item_files.files[i].taken_up
            && save_items_frontend_owned(&set->items[i]))
      {
         if (any)
            *any = true;
         if (!content_save_item_file(set, i, compression, sync, rewrite,
               copy, flush, kept, owed))
            ret = false;
      }
   save_files_rec_end();
   return ret;
}

static bool content_save_items(unsigned compression, bool sync,
      bool rewrite, bool copy, bool flush, bool kept, int owed)
{
   return content_save_items_any(compression, sync, rewrite, copy, flush,
         kept, owed, NULL);
}

#ifdef HAVE_THREADS
/* Seconds of the core's frames while can_snapshot() says false before
 * autosave copies anyway */
#define AUTOSAVE_SETTLE_SECONDS 10

/* Item writer @h's snapshot, at its worker's request, or the check
 * it asked for. False when neither is done at this check: unchanged by
 * its generation, a grow not filled yet, mid-save short of the cap or
 * at it while a settled copy is written first, a blob over its
 * max_size or not saved, or no memory. */
static bool autosave_fill_item(autosave_t *h)
{
   size_t len, drop;
   struct save_item_file *r;
   const save_item_t *it;
   uint64_t generation         = 0;
   bool settled                = true;
   bool ready                  = true;
   const save_items_set_t *set = save_items_state_get_ptr()->current;

   if (!set || h->item >= save_item_files.num)
      return false;
   r  = &save_item_files.files[h->item];
   it = &set->items[h->item];
   /* An unchanged generation stands for an unchanged image, unless the
    * worker's last copy is not on disk yet. */
   if (set->iface.get_generation && !r->generation_stuck)
   {
      generation = save_items_generation(set, h->item);
      if (     h->has_generation && generation == h->generation
            && !h->unwritten && !h->pending)
      {
         /* A wait that ends with no change: the image its file holds
          * is finished */
         if (     save_file_holds_torn(h->file)
               && save_items_can_snapshot(set, h->item))
         {
            h->refusing       = false;
            h->newest_settled = true;
            save_file_set_torn(h->file, false);
         }
         return false;
      }
   }
   /* A grow waits for its fill from the tail at the frame start. */
   if (r->grow_from)
      return false;
   /* Mid-save: taken as finished once it has said so to the cap */
   if (set->iface.can_snapshot)
   {
      if ((settled = save_items_can_snapshot(set, h->item)))
         h->refusing = false;
      else
      {
         unsigned frames = runloop_state_get_ptr()->core_frames;
         if (!h->refusing)
         {
            h->refusing   = true;
            h->refused_at = frames;
         }
         ready =    frames - h->refused_at
                 >=   autosave_settle_frames(
                        video_state_get_ptr()->av_info.timing.fps)
                    * (AUTOSAVE_SETTLE_SECONDS * 1000000
                       / AUTOSAVE_SETTLE_USEC);
      }
   }
   /* Settling: answered by its generation, quiet when unchanged since
    * the last check and ready; copied once its worker asks, only as
    * that check saw it unless it asks for any copy. */
   if (     h->has_generation && h->ask != AUTOSAVE_ASK_COPY
         && h->interval && h->interval <= AUTOSAVE_SETTLE_INTERVAL
         && (   h->ask == AUTOSAVE_ASK_CHECK || !ready
             || generation != h->check_generation))
   {
      h->check_quiet      = ready && generation == h->check_generation;
      h->check_generation = generation;
      h->checked          = true;
      return true;
   }
   /* Asked again each check */
   if (!ready)
      return false;
   if (it->item.storage == RETRO_SAVE_STORAGE_FRONTEND_BLOB)
   {
      len = save_items_blob_size(set, h->item);
      if (it->item.max_size && len > it->item.max_size)
      {
         save_item_blob_unsaved(set, h->item, len, true);
         return false;
      }
   }
   else
      len = save_items_size(set, h->item);
   if (!len)
      return false;
   drop =    it->item.storage != RETRO_SAVE_STORAGE_FRONTEND_BLOB
          && (it->item.flags & RETRO_SAVE_FLAG_EXACT_SIZE)
          ? it->tail_size : 0;
   /* The cap's copy: a settled copy not written yet, or a stopped
    * worker's, is written first, so the file's backup holds it */
   if (!settled)
   {
      if (r->stopped)
         autosave_item_take_stopped(h, r, r->stopped_old ? 0 : drop);
      if (h->settled && !h->snapshot_put)
      {
         autosave_item_owe(h, 0);
         if (autosave_flush_waiting(h))
            return false;
      }
   }
   if (len > h->snapshot_cap)
   {
      void *grown = realloc(h->snapshot, len);
      if (!grown)
         return false;
      h->snapshot     = grown;
      h->snapshot_cap = len;
   }
   /* Room for its last image, so a SET never allocates */
   if (len > h->final_cap)
   {
      void *grown = realloc(h->final, len);
      if (grown)
      {
         h->final     = grown;
         h->final_cap = len;
      }
   }
   /* A short blob_save() leaves zeros, not an older image. */
   memset(h->snapshot, 0, len);
   if (!save_items_copy_out(set, h->item, h->snapshot, len))
   {
      save_item_blob_unsaved(set, h->item, len, false);
      /* Zeroed or part written: not a copy the close may write */
      h->snapshot_last = false;
      return false;
   }
   if (set->iface.get_generation)
   {
      r->copy_crc      = encoding_crc32(0, (const uint8_t*)h->snapshot,
            len);
      r->copy_crc_size = len;
   }
   h->snapshot_size  = len;
   h->snapshot_drop  = drop;
   h->generation     = generation;
   h->has_generation =    set->iface.get_generation != NULL
                       && !r->generation_stuck;
   h->refusing       = false;
   h->settled        = settled;
   h->newest_settled = settled;
   /* Newer than a stopped worker's image */
   free(r->stopped);
   r->stopped        = NULL;
   h->snapshot_put   = false;
   h->snapshot_last  = true;
   h->checked        = false;
   h->check_generation = generation;
   if (!settled && !r->cap_told)
   {
      r->cap_told = true;
      RARCH_WARN("[SRAM] Autosave copied \"%s\" while the game was still "
            "saving it.\n", it->path);
   }
   return true;
}

/* Frees item writer @h, then settles what it left for its end. */
static void autosave_writer_free(autosave_t *h, bool log)
{
   struct save_file *f = h->file;
   int owed            = h->exit_owed;
   bool hand_held      = h->hand_held;
   autosave_free(h, log, NULL);
   if (!f)
      return;
   if (hand_held)
      retro_atomic_cas_int(&f->held, SAVE_FILE_HELD_MADE,
            SAVE_FILE_HELD_NONE);
   save_file_owe_bits(f, save_item_owed_now(f->path, owed));
}

/* A fresh worker borrows each exact predecessor in turn. The orphan
 * owns its bytes until the worker acknowledges the copy or recovery. */
static void autosave_item_copy_next(autosave_t *h, bool start)
{
   unsigned i;
   struct save_item_orphan *next = NULL;
   if (h->copy_lent)
   {
      if (retro_atomic_load_acquire_int(&h->final_state)
            & AUTOSAVE_FLUSH_COPY_ONLY)
         return;
      autosave_job_unlend(h);
   }
   for (i = 0; i < save_item_files.num_orphans; i++)
   {
      struct save_item_orphan *o = &save_item_files.orphans[i];
      if (     !o->copy_only || !o->data
            || o->copy_reason != SAVE_BACKUP_CORE_CHANGED
            || o->job || !SAVE_PATH_EQUAL(o->path, h->path))
         continue;
      if (next)
         break;
      next = o;
   }
   if (!next)
   {
      h->copy_check = false;
      retro_atomic_store_release_int(&h->copy_pending, 0);
      return;
   }
   h->copy_check = true;
   if (start)
      return;
   h->copy         = next->data;
   h->copy_size    = next->len;
   h->copy_owed    = next->owe_after;
   h->copy_reason  = next->copy_reason;
   h->copy_result  = next->copy_debt
      ? AUTOSAVE_COPY_FAILED : AUTOSAVE_COPY_UNATTEMPTED;
   h->copy_more    = i < save_item_files.num_orphans;
   h->copy_lent    = true;
   next->job       = h;
   retro_atomic_store_release_int(&h->copy_pending, 1);
   retro_atomic_fetch_or_int(&h->final_state, AUTOSAVE_FLUSH_COPY_ONLY);
}

/* Each item writer's request; then each retired one is freed once
 * it has ended, its notices shown. */
static void autosave_items_check(void)
{
   unsigned i;
   /* Files held at one check share one notice, as a save's do */
   save_files_rec_begin();
   for (i = 0; i < save_item_files.num; i++)
   {
      autosave_t *h = save_item_files.files[i].autosave;
      if (!h)
         continue;
      save_file_settle_held(h->file);
      save_file_check_notices(h->file, h->path, false);
      save_item_show_type(h->file, h->path, false);
      if (     autosave_state.restart
            || (runloop_state_get_ptr()->save_load_hold
               & SAVE_LOAD_HOLD_REPLACED)
            || !retro_atomic_load_acquire_int(&h->snapshot_requested)
            || autosave_flush_waiting(h))
         continue;
      if (h->copy_check)
         autosave_item_copy_next(h, false);
      if (!autosave_fill_item(h))
         continue;
      h->snapshot_gen    = retro_atomic_load_relaxed_int(&h->main_gen);
      h->snapshot_era    = save_file_era(h->file);
      h->snapshot_frames = runloop_state_get_ptr()->core_frames;
      h->snapshot_fps    = video_state_get_ptr()->av_info.timing.fps;
      retro_atomic_store_release_int(&h->snapshot_requested, 0);
      retro_eventcount_notify(&h->ec);
   }
   autosave_retired_reap(false);
   save_files_rec_end();
}

/* Ended writer @h wrote every image it was handed, synced: its asides are
 * not told. With @retire they go, when nothing more can need them. */
static void autosave_retired_aside(const autosave_t *h, bool retire)
{
   unsigned i;
   if (     !h->file || h->job_held
         || retro_atomic_load_acquire_int(&h->failed))
      return;
   retire = retire && h->final_kept && !h->later && !save_files_unsynced
         && !save_item_waiting(h->path);
   for (i = 0; i < save_item_files.num; i++)
   {
      struct save_item_file *r = &save_item_files.files[i];
      if (r->file != h->file || r->hand_refused)
         continue;
      if (r->aside_handed)
         r->aside_owed = false;
      if (retire)
         save_item_aside_retire(i);
   }
}

/* Frees the retired writers and copy jobs that have ended; with
 * @jobs, only the copy jobs. */
static void autosave_retired_reap(bool jobs)
{
   unsigned i   = 0;
   unsigned num = autosave_state.num_retired;
   save_files_rec_begin();
   while (i < autosave_state.num_retired)
   {
      autosave_t *h = autosave_state.retired[i];
      if (     (h->job || !jobs) && h != autosave_state.lent
            && retro_atomic_load_acquire_int(&h->exited))
      {
         save_item_show_type(h->file, h->path, false);
         autosave_retired_aside(h, true);
         if (retro_atomic_load_acquire_int(&h->failed))
            save_files_missed = true;
         /* Off the list first: its free may look the list up */
         memmove(&autosave_state.retired[i],
               &autosave_state.retired[i + 1],
               (--autosave_state.num_retired - i) * sizeof(h));
         autosave_writer_free(h, false);
      }
      else
         i++;
   }
   if (autosave_state.num_retired != num)
      save_item_pending_publish();
   save_files_rec_end();
}

/* @data of item @item to a copy job, the only writer of @path until it
 * ends: it makes the copies @f owes, writes @data, then owes @owed.
 * With @bits AUTOSAVE_FLUSH_COPY_ONLY it copies @data for @reason
 * instead of writing it, then owes @owed and writes an image handed
 * after it (autosave_hand()).
 * @drop, @settled and @compress as autosave_flush()'s. The job frees
 * @data unless @lent: a put-back or an orphan holds it too, and the
 * last to let go frees it. @kept: @data stays in its item's memory.
 * *@lent_file, unless NULL: @data waits in a lent file. NULL, @data
 * still the caller's, with no room on the retired list or no thread. */
static autosave_t *autosave_start_job(struct save_file *f,
      const char *path, void *data, size_t len, size_t drop, int owed,
      int bits, int reason, bool copy_debt, bool settled, unsigned item,
      bool compress, bool kept, bool lent, bool *lent_file)
{
   unsigned i;
   autosave_t *h;
   unsigned live = 0;
   for (i = 0; i < save_item_files.num; i++)
      if (save_item_files.files[i].autosave)
         live++;
   if (autosave_state.num_retired + live >= autosave_state.retired_cap)
   {
      unsigned cap      = autosave_state.num_retired + live + 1;
      autosave_t **list = (autosave_t**)realloc(autosave_state.retired,
            cap * sizeof(*list));
      if (!list)
         return NULL;
      autosave_state.retired     = list;
      autosave_state.retired_cap = cap;
   }
   if (!(h = autosave_new_writer(path, "", NULL, 0, 0, compress,
         SAVE_ITEMS_NONE, SAVE_ITEMS_NONE, true, true, f)))
      return NULL;
   /* Not through autosave_new_writer(), which keeps an item's room */
   h->item        = item;
   h->for_item    = item != SAVE_ITEMS_NONE;
   h->copy_reason = reason;
   if (bits & AUTOSAVE_FLUSH_COPY_ONLY)
   {
      h->copy         = data;
      h->copy_size    = len;
      h->copy_owed    = owed;
      h->copy_result  = copy_debt
         ? AUTOSAVE_COPY_FAILED : AUTOSAVE_COPY_UNATTEMPTED;
   }
   else
   {
      h->final         = data;
      h->final_size    = len;
      h->final_cap     = len;
      h->final_drop    = drop;
      h->final_settled = settled;
      h->final_kept    = kept;
      h->final_era     = save_file_era(f);
      h->final_rec     = autosave_lend(f, path, data, len, false);
      bits            |= AUTOSAVE_FLUSH_FULL | owed;
      if (lent_file)
         *lent_file    = h->final_rec != NULL;
   }
   retro_atomic_store_release_int(&h->quit, 1);
   retro_atomic_store_release_int(&h->final_state, bits);
   if (!(h->thread = sthread_create(autosave_job_thread, h)))
   {
      autosave_lent_drop(h->file, &h->final_rec);
      h->final = NULL;
      h->copy  = NULL;
      autosave_free(h, false, NULL);
      return NULL;
   }
   if (bits & AUTOSAVE_FLUSH_COPY_ONLY)
      h->copy_lent  = lent;
   else
      h->final_lent = lent;
   autosave_state.retired[autosave_state.num_retired++] = h;
   return h;
}

/* Item @i's writer leaves it: it writes what it holds, then the last
 * image save_item_file_close() gave it, and ends; the file is its own
 * until then. Cannot fail: its room was kept at its start. */
static void autosave_item_retire(unsigned i)
{
   autosave_t *h = save_item_files.files[i].autosave;
   if (!h)
      return;
   save_item_files.files[i].autosave = NULL;
   autosave_state.retired[autosave_state.num_retired++] = h;
   save_item_pending_publish();
   retro_atomic_store_release_int(&h->quit, 1);
   retro_eventcount_notify(&h->ec);
}

static autosave_t *autosave_new_item(const save_items_set_t *set,
      unsigned i)
{
   size_t len;
   autosave_t *h            = NULL;
   struct save_item_file *r = &save_item_files.files[i];
   const save_item_t *it    = &set->items[i];
   uint64_t generation      = save_items_generation(set, i);
   void *image              = save_item_image(set, i, &len);

   if (!r->file)
      r->file = save_file_at(it->path);
   if (image && len)
   {
      uint32_t crc = encoding_crc32(0, (const uint8_t*)image, len);
      if (set->iface.get_generation)
      {
         r->copy_crc      = crc;
         r->copy_crc_size = len;
      }
      /* Written at its first check after a change its start missed,
       * a stopped worker's image it does not hold, or over an image
       * taken while the game saved. A carried write, not the image
       * taken up at the load, is what the file holds. An untouched
       * one that still has no file is not made by a start. */
      h = autosave_new_writer(it->path, image, image, len,
            autosave_state.interval,
            save_item_stored_encoded(it, autosave_state.compression),
            SAVE_ITEMS_NONE, i,
               r->took_image
            || ((r->stopped || r->unwatched || autosave_state.every)
               && !save_item_untouched(r->initial, r->initial_crc,
                     r->initial_size, it->path, image, len))
            || save_file_holds_torn(r->file)
            || (r->carried
               ? len != r->carry_size || crc != r->carry_crc
               : r->initial
                  && (len != r->initial_size || crc != r->initial_crc)),
            false, r->file);
   }
   if (!h)
      free(image);
   if (h)
   {
      /* What its file holds until its first write */
      h->newest_settled   = r->settled;
      h->wrote_settled    = r->settled;
      h->put_settled      = r->settled;
      r->took_image       = false;
      r->unwatched        = false;
      r->carried          = false;
      h->generation       = generation;
      h->check_generation = generation;
      h->has_generation   =    set->iface.get_generation != NULL
                            && !r->generation_stuck;
   }
   else if (len || set->iface.get_generation)
   {
      r->unwatched        = true;
      r->start_failed     = true;
      r->start_generation = generation;
      if (len && !r->start_told)
      {
         r->start_told = true;
         RARCH_WARN("[SRAM] %s\n", msg_hash_to_str(MSG_AUTOSAVE_FAILED));
      }
   }
   else
   {
      r->unwatched    = true;
      r->start_empty  = true;
      r->start_frames = runloop_state_get_ptr()->core_frames;
   }
   return h;
}

/* A worker for each frontend-owned item filled without one, once no
 * other writer or waiting image has its file: one writer per file.
 * One that could not start is tried again when its generation moves,
 * at its next registration, or with @fresh (a settings change); an
 * empty one with no generation, an interval of the core's frames
 * later, as its worker would check it. It calls the core: never
 * inside a registration. */
static void autosave_items_start(bool fresh)
{
   unsigned i;
   unsigned live               = 0;
   const save_items_set_t *set = save_items_state_get_ptr()->current;

   if (!autosave_state.interval || !save_item_files.loaded || !set)
      return;
   /* A job that has ended leaves its file to the item's worker */
   autosave_retired_reap(true);
   for (i = 0; i < save_item_files.num; i++)
   {
      if (fresh)
      {
         save_item_files.files[i].start_failed = false;
         save_item_files.files[i].start_empty  = false;
      }
      if (save_item_files.files[i].autosave)
         live++;
   }
   for (i = 0; i < save_item_files.num; i++)
   {
      struct save_item_file *r = &save_item_files.files[i];
      const save_item_t *it    = &set->items[i];
      if (     r->autosave
            || !r->taken_up
            || !save_items_frontend_owned(it)
            || save_file_open(it->path)
            || save_item_waiting(it->path))
      {
         /* This start's "every" is gone once its file is free */
         if (autosave_state.every && r->taken_up && !r->autosave)
            r->unwatched = true;
         continue;
      }
      if (     r->start_failed
            && (     !set->iface.get_generation
                  || save_items_generation(set, i) == r->start_generation))
         continue;
      if (     r->start_empty
            &&   runloop_state_get_ptr()->core_frames - r->start_frames
               <   autosave_settle_frames(
                     video_state_get_ptr()->av_info.timing.fps)
                 * autosave_state.interval
                 / (AUTOSAVE_SETTLE_USEC / 1000000))
         continue;
      if (autosave_state.num_retired + live >= autosave_state.retired_cap)
      {
         unsigned cap      = autosave_state.num_retired + live + 1;
         autosave_t **list = (autosave_t**)realloc(autosave_state.retired,
               cap * sizeof(*list));
         if (!list)
            return;
         autosave_state.retired     = list;
         autosave_state.retired_cap = cap;
      }
      if ((r->autosave = autosave_new_item(set, i)))
      {
         autosave_item_copy_next(r->autosave, true);
         r->start_failed = false;
         r->start_empty  = false;
         live++;
      }
   }
}

/* Joined at the close: the type-change notice for a copy made since
 * its last check */
static void autosave_item_free(autosave_t *h)
{
   struct save_file *f = h->file;
   autosave_writer_free(h, true);
   if (f)
      save_item_told_type(f, f->path);
}

/* Joins item @r's writer and marks what its file holds. A settled
 * snapshot newer than anything written that the worker dropped at its
 * quit moves to @r, for the next save to write, unless it is what the
 * worker holds as the file's. */
static void autosave_item_stop(autosave_t *h, struct save_item_file *r)
{
   int gen;
   retro_atomic_store_release_int(&h->quit, 1);
   retro_eventcount_notify(&h->ec);
   sthread_join(h->thread);
   h->thread = NULL;
   gen       = retro_atomic_load_acquire_int(&h->main_gen);
   if (     h->settled && !h->snapshot_put && h->snapshot_last
         && h->snapshot_gen == gen)
   {
      if (     !h->unwritten && h->put_gen == gen
            && h->snapshot_size == h->bufsize
            && !memcmp(h->buffer, h->snapshot, h->bufsize))
      {
         r->settled   = true;
         return;
      }
      free(r->stopped);
      r->stopped      = h->snapshot;
      r->stopped_size = h->snapshot_size;
      r->stopped_old  = false;
      h->snapshot     = NULL;
   }
   if (!h->unwritten && h->put_gen == gen)
      r->settled = h->put_settled;
   else
      r->settled = h->wrote_settled && !h->reissued;
}

/* An item writer or copy job writes, or has an image to write; ended
 * ones are freed first. */
static bool autosave_items_writing(void)
{
   unsigned i;
   autosave_retired_reap(false);
   if (autosave_state.num_retired)
      return true;
   for (i = 0; i < save_item_files.num; i++)
      if (     save_item_files.files[i].autosave
            && autosave_writing(save_item_files.files[i].autosave))
         return true;
   return false;
}

/* At autosave_deinit(): every item writer, joined. With @carry, what
 * each file held is kept, as autosave_free() keeps a slot's. */
static void autosave_items_free(bool carry)
{
   unsigned i;
   unsigned num = autosave_state.num_retired;
   for (i = 0; i < save_item_files.num; i++)
   {
      struct save_item_file *r = &save_item_files.files[i];
      autosave_t *h            = r->autosave;
      if (h)
      {
         autosave_item_stop(h, r);
         /* Joined: as save_item_aside_tell() for a live worker */
         if (     r->aside_handed && !autosave_flush_waiting(h)
               && !retro_atomic_load_acquire_int(&h->failed))
            r->aside_owed = false;
         if (carry)
         {
            r->carried    = true;
            r->carry_size =    !h->unwritten
                            &&    h->put_gen
                               == retro_atomic_load_acquire_int(&h->main_gen)
                          ? h->bufsize : 0;
            r->carry_crc  = r->carry_size ? encoding_crc32(0,
                  (const uint8_t*)h->buffer, r->carry_size) : 0;
         }
         autosave_item_free(h);
      }
      save_item_files.files[i].autosave = NULL;
   }
   /* Each off the list first: its free may look the list up */
   while (autosave_state.num_retired)
   {
      autosave_t *h = autosave_state.retired[0];
      memmove(&autosave_state.retired[0], &autosave_state.retired[1],
            --autosave_state.num_retired * sizeof(h));
      retro_atomic_store_release_int(&h->quit, 1);
      retro_eventcount_notify(&h->ec);
      sthread_join(h->thread);
      h->thread = NULL;
      autosave_retired_aside(h, false);
      autosave_item_free(h);
   }
   free(autosave_state.retired);
   autosave_state.retired     = NULL;
   autosave_state.num_retired = 0;
   autosave_state.retired_cap = 0;
   if (num)
      save_item_pending_publish();
}
#endif

static bool save_item_same_file(const save_item_t *a,
      const save_item_t *b)
{
   return   save_items_frontend_owned(a)
         && save_items_frontend_owned(b)
         && a->item.storage == b->item.storage
         && string_is_equal(a->path, b->path)
         &&    (a->item.flags & RETRO_SAVE_FLAG_RAW_ONLY)
            == (b->item.flags & RETRO_SAVE_FLAG_RAW_ONLY)
         && (     a->item.storage != RETRO_SAVE_STORAGE_FRONTEND_BLOB
               ||    (a->item.flags & RETRO_SAVE_FLAG_CORE_ENCODES)
                  == (b->item.flags & RETRO_SAVE_FLAG_CORE_ENCODES));
}

/* Takes @image, @torn if taken while can_snapshot() said false; with
 * no memory to keep it, it goes to a recovery file now. A shorter
 * write of the file after it, as by the legacy memory it gives back,
 * owes a copy of it ("cut"). */
static void save_item_orphan_add(const save_item_t *it, unsigned item,
      struct save_item_file *r, void *image, size_t len, size_t drop,
      unsigned memory, bool torn)
{
   struct save_item_orphan *o;
   size_t path_size   = strlen(it->path) + 1;
   char *path         = (char*)malloc(path_size);
   struct save_item_orphan *list = (struct save_item_orphan*)realloc(
         save_item_files.orphans,
         (save_item_files.num_orphans + 1) * sizeof(*list));
   if (list)
      save_item_files.orphans = list;
   if (!list || !path)
   {
      save_file_recover(r->file, it->path, image, len, false);
      free(path);
      free(image);
      return;
   }
   memcpy(path, it->path, path_size);
   o               = &list[save_item_files.num_orphans++];
   o->path         = path;
   o->file         = r->file;
   o->data         = image;
   o->len          = len;
   o->drop         = drop;
   o->memory       = memory;
   o->owe_after    = 0;
   o->rec_kept     = false;
   o->rec_synced   = false;
   o->failed       = false;
   o->initial      = r->initial;
   o->initial_crc  = r->initial_crc;
   o->initial_size = r->initial_size;
   o->flags        = it->item.flags;
   o->storage      = it->item.storage;
   o->copy_only    = false;
   o->copy_debt    = false;
   o->copy_reason  = SAVE_BACKUP_CORE_CHANGED;
   o->item         = item;
   o->torn         = torn;
   o->lands        = false;
   o->core_took    = false;
#ifdef HAVE_THREADS
   o->job          = NULL;
#endif
   save_item_pending_publish();
}

/* The legacy memory item @it of the last set retired, when @set leaves
 * it out (it retires that memory until its last image is written) */
static unsigned save_item_left_out_memory(const save_item_t *it,
      const save_items_set_t *set)
{
   unsigned k;
   for (k = 0; set && k < set->num_items; k++)
      if (     set->items[k].left_out
            && string_is_equal(set->items[k].item.id, it->item.id))
         return it->item.legacy_memory;
   return RETRO_SAVE_NO_LEGACY_MEMORY;
}

/* Memory @type's save file is one a core-owned item names or holds:
 * the core's, so its legacy writer stays retired. */
static bool save_item_memory_core_owned(unsigned type)
{
   unsigned k;
   for (k = 0; task_save_files && k < task_save_files->size; k++)
      if (     (unsigned)task_save_files->elems[k].attr.i == type
            && save_items_core_written_live(
               task_save_files->elems[k].data))
         return true;
   return false;
}

#ifdef HAVE_THREADS
static void save_files_given_back(unsigned type)
{
   unsigned k;
   for (k = 0; task_save_files && k < task_save_files->size; k++)
   {
      struct save_file *f;
      if (     (unsigned)task_save_files->elems[k].attr.i == type
            && (f = save_file_get(k)))
         f->given_back = true;
   }
}
#endif

/* Item @i of @old leaves: the file remembers what it gave up */
static void save_item_file_give_up(const save_items_set_t *old,
      unsigned i, const struct save_item_file *r)
{
   size_t own, whole, from;
   struct save_file *f;
   const save_item_t *it = &old->items[i];
   if (     !r->taken_up || !it->item.format
         || it->item.storage != RETRO_SAVE_STORAGE_FRONTEND_BUFFER)
      return;
   own   = save_items_size(old, i) - it->tail_size;
   whole = (r->grow_from && r->grow_from < own ? r->grow_from : own)
      + it->tail_size;
   if (it->item.flags & RETRO_SAVE_FLAG_EXACT_SIZE)
      from = own;
   else
      from = whole - (r->tail_given_up < it->tail_size
            ? r->tail_given_up : it->tail_size);
   if (from >= whole || !(f = save_file_at(it->path)))
      return;
   free(f->given_up_tag);
   f->given_up_tag  = strdup(it->item.format);
   f->given_up_from = from;
}

/* Item @i of @old left the set or changed its file: its last image waits
 * for the next save of the files. None is kept for an item not filled
 * yet or a blob in its own fill. */
static void save_item_file_close(const save_items_set_t *old,
      unsigned i, const save_items_set_t *set)
{
   void *image                = NULL;
   void *room                 = NULL;
   const unsigned char *taken = NULL;
   size_t len                 = 0;
   size_t took                = 0;
   size_t drop                = 0;
   size_t room_cap            = 0;
   const save_item_t *it      = &old->items[i];
   struct save_item_file *r   = &save_item_files.files[i];
   bool settled;
   bool keep                  = r->taken_up
      && save_items_frontend_owned(it);
   /* Use This Save is replacing the file: the image waits as an
    * orphan, which only the saves it holds write */
   bool held                  = (runloop_state_get_ptr()->save_load_hold
         & SAVE_LOAD_HOLD_REPLACED) != 0;
#ifdef HAVE_THREADS
   autosave_t *h              = r->autosave;

   if (r->taken_up)
      save_files_given_back(it->item.legacy_memory);
   /* Its writer's room, unless a memory or a type change waits on the
    * image's write */
   if (     h && !held && !(r->file && save_file_type_owed(r->file))
         && save_item_left_out_memory(it, set)
            == RETRO_SAVE_NO_LEGACY_MEMORY)
   {
      room     = h->final;
      room_cap = h->final_cap;
   }
#endif

   save_item_file_give_up(old, i, r);
   if (r == save_item_files.filling)
   {
      keep                    = false;
      save_item_files.filling = NULL;
   }
   if (keep && set && it->next != SAVE_ITEMS_NONE && !it->tail_size)
   {
      const save_item_t *n = &set->items[it->next];
      if (     n->item.storage == RETRO_SAVE_STORAGE_FRONTEND_BUFFER
            && string_is_equal(n->path, it->path))
      {
         /* Behind the bytes a cut put in front of it */
         size_t had = save_items_size(old, i);
         size_t now = save_items_size(set, it->next) - n->tail_size;
         size_t cut = had > now ? had - now : 0;
         if (n->tail_size > cut)
         {
            taken = (const unsigned char*)n->tail + cut;
            took  = n->tail_size - cut;
         }
      }
   }
   /* Its segments are readable, and a blob is saved, only during this
    * SET_SAVE_INTERFACE. */
   if (     keep
         && (len = save_items_size(old, i) + took)
         && (image = len <= room_cap ? room : malloc(len)))
   {
      memset(image, 0, len);
      if (!save_items_copy_out(old, i, image, len - took))
      {
         if (image != room)
            free(image);
         image = NULL;
         save_item_blob_unsaved(old, i, len - took, false);
      }
   }
   if (!image)
   {
      unsigned memory = save_item_left_out_memory(it, set);
      if (     keep && !len
            && it->item.storage == RETRO_SAVE_STORAGE_FRONTEND_BLOB)
         len = save_items_blob_size(old, i);
      /* Lost, unless it was empty */
      if (keep && len)
      {
         save_item_blob_unsaved(old, i, len, true);
         RARCH_ERR("[SRAM] %s \"%s\".\n",
               msg_hash_to_str(MSG_FAILED_TO_SAVE_SRAM), it->path);
      }
      /* Nothing of it waits for the file. Never filled, the bytes a
       * cut put in front of the next item's tail are not the file's. */
      if (!r->taken_up)
         save_items_drop_tail(it->next);
      /* The next write must not replace the image held */
      if (save_item_give_back(memory, false) && r->file)
      {
#ifdef HAVE_THREADS
         if (h)
            h->hand_held = true;
         else
#endif
            retro_atomic_cas_int(&r->file->held, SAVE_FILE_HELD_MADE,
                  SAVE_FILE_HELD_NONE);
      }
      return;
   }
   {
      size_t own = len - took - it->tail_size;
      if (took)
         memcpy((unsigned char*)image + own, taken, took);
      /* A grow not filled yet: the file as it was, with the current
       * head. */
      if (r->grow_from && r->grow_from < own)
      {
         memmove((unsigned char*)image + r->grow_from,
               (unsigned char*)image + own, len - own);
         len = r->grow_from + len - own;
      }
      if ((it->item.flags & RETRO_SAVE_FLAG_EXACT_SIZE) && len > own)
         drop = len - own;
   }
   if (!r->file)
      r->file = save_file_at(it->path);
   /* Taken while the game saves: a finished image not written yet is
    * written first, and a stopped worker's is recovered */
   if (!(settled = save_items_can_snapshot(old, i)))
   {
      if (!held)
         save_item_owe_finished(r, it->path, 0);
      if (r->stopped)
         save_item_stopped_recover(r, it->path);
   }
   /* A shorter write after it, as by the legacy memory it gives back,
    * owes a copy of it ("cut"). */
   if (     r->file
         && len > (size_t)retro_atomic_load_acquire_size(&r->file->loaded))
      retro_atomic_store_release_size(&r->file->loaded, len);
#ifdef HAVE_THREADS
   if (image == room)
   {
      h->final_size    = len;
      h->final_drop    = drop;
      h->final_settled = settled;
      retro_atomic_fetch_or_int(&h->final_state, AUTOSAVE_FLUSH_FULL);
      return;
   }
#endif
   save_item_orphan_add(it, i, r, image, len, drop,
         save_item_left_out_memory(it, set), !settled);
}

/* Item @j of @old kept its file as item @i of @set. A cut put the cut
 * bytes in front of the tail (save_items_register()), less any a grow
 * not filled yet added; a grow is filled from the tail at the frame
 * start, never inside this call. A cut with no memory for its bytes,
 * or of an EXACT_SIZE item, owes a copy. */
static void save_item_file_reshape(const save_items_set_t *old,
      unsigned j, const save_items_set_t *set, unsigned i,
      struct save_item_file *r)
{
   size_t had, own, tail;
   bool lost;
   const save_item_t *it = &set->items[i];

   if (it->item.storage != RETRO_SAVE_STORAGE_FRONTEND_BUFFER)
      return;
   /* Never filled: what a cut kept is not the file's */
   if (!r->taken_up)
   {
      save_items_drop_tail(i);
      return;
   }
   had  = save_items_size(old, j) - old->items[j].tail_size;
   own  = save_items_size(set, i) - it->tail_size;
   /* A stopped worker's image of the old size is written only by the
    * autosave cap, whose mid-save copy keeps it; a save while the game
    * says false puts it in a recovery file. */
   if (had != own && r->stopped)
      r->stopped_old = true;
#ifdef HAVE_THREADS
   /* Not the game's write: its generation need not move */
   if (had != own && r->autosave)
      r->autosave->has_generation = false;
#endif
   lost = had > own && it->tail_size < had - own;
   /* The tail before this cut put its bytes in front */
   tail = it->tail_size;
   if (had > own)
      tail = tail > had - own ? tail - (had - own) : 0;
   if (     (old->items[j].item.flags & RETRO_SAVE_FLAG_EXACT_SIZE)
         || r->tail_given_up > tail)
      r->tail_given_up = tail;
   /* The bytes a pending grow added were never read from the file. */
   if (r->grow_from && had > own)
   {
      size_t from = own > r->grow_from ? own : r->grow_from;
      save_items_cut_tail(i, from - own, had - from);
      if (own <= r->grow_from)
         r->grow_from = 0;
   }
   /* What an EXACT_SIZE item gave up stays in the copy, out of a memory
    * its tag appends */
   if (     own > had && it->tail_size && r->tail_given_up
         && own - (r->grow_from ? r->grow_from : had)
            > it->tail_size - r->tail_given_up
         && it->item.format && old->items[j].item.format)
   {
      size_t tag = strlen(old->items[j].item.format);
      if (     !strncmp(it->item.format, old->items[j].item.format, tag)
            && it->item.format[tag] == '+')
      {
         size_t keep = it->tail_size - r->tail_given_up;
         if (keep)
            save_items_cut_tail(i, keep, r->tail_given_up);
         else
         {
            save_items_drop_tail(i);
            r->grow_from = 0;
         }
         r->tail_given_up = 0;
         lost             = true;
      }
   }
   /* A grow already pending keeps where it began. */
   if (own > had && it->tail_size && !r->grow_from)
   {
      r->grow_from                 = had;
      save_item_files.fill_pending = true;
   }
   if (lost || (had > own && (it->item.flags & RETRO_SAVE_FLAG_EXACT_SIZE)))
   {
      if (!r->file)
         r->file = save_file_at(it->path);
      save_file_owe(r->file, SAVE_BACKUP_CUT);
   }
}

/* Memory @type, given back after the load passed over its files: each
 * is copied before the memory's first write, a last image on its way
 * there landing first. */
static void save_item_owe_given_back(unsigned type)
{
   unsigned k;
   if (save_items_legacy_retired(type))
      return;
   for (k = 0; task_save_files && k < task_save_files->size; k++)
   {
      struct save_item_orphan *o;
#ifdef HAVE_THREADS
      autosave_t *w;
#endif
      const char *path = task_save_files->elems[k].data;
      if ((unsigned)task_save_files->elems[k].attr.i != type)
         continue;
      if ((o = save_item_waiting(path)))
         o->owe_after |= 1 << SAVE_BACKUP_NOT_LOADED;
#ifdef HAVE_THREADS
      else if ((w = save_file_writer(path)))
         w->exit_owed |= 1 << SAVE_BACKUP_NOT_LOADED;
#endif
      else if (path_is_valid(path))
         save_file_owe(save_file_get(k), SAVE_BACKUP_NOT_LOADED);
   }
}

static bool save_file_owes_refused(struct save_file *f)
{
   return (retro_atomic_load_acquire_int(&f->owed)
         & (1 << SAVE_BACKUP_UNREADABLE)) != 0;
}

/* The file a write of @path ends in, malloc'd: links are followed, in
 * the folders that are there when it is not yet */
static char *save_file_target(const char *path)
{
   char *s = (char*)malloc(PATH_MAX_LENGTH);
   if (s && !strstr(path, "://") && !path_is_valid(path))
   {
      strlcpy(s, path, PATH_MAX_LENGTH);
      path_resolve_realpath_weak(s, PATH_MAX_LENGTH);
   }
   else if (s)
      content_write_target(s, PATH_MAX_LENGTH, path);
   return s;
}

/* Targets @a and @b are one file: also when they differ by case alone
 * and share a stat, as where the disk ignores case */
static bool save_file_same_target(const char *a, const char *b)
{
   return string_is_equal(a, b)
      || (   string_is_equal_noncase(a, b) && path_is_valid(a)
          && save_file_stat(a) == save_file_stat(b));
}

/* Per item of @set the target of a name new in it; NULL without one, or
 * with no writer, image or owed copy to compare it with */
static char **save_items_new_targets(const save_items_set_t *set,
      const save_items_set_t *old)
{
   unsigned i, k;
   struct save_file *f = save_file_list;
   char **to           = NULL;
   bool waiting        = save_item_files.num_orphans != 0;
#ifdef HAVE_THREADS
   waiting             = waiting || autosave_state.num_retired;
#endif
   for (; f && !waiting; f = f->next)
      waiting = save_file_owes_refused(f);
   for (i = 0; waiting && set && i < set->num_items; i++)
   {
      const char *path = set->items[i].path;
      for (k = 0; path && old && k < old->num_items; k++)
         if (old->items[k].path && SAVE_PATH_EQUAL(old->items[k].path, path))
            path = NULL;
      if (path && (to || (to = (char**)calloc(set->num_items, sizeof(*to)))))
         to[i] = save_file_target(path);
   }
   return to;
}

/* An item takes @path's file: a core by this name, or any by another
 * name of it, new in @set and resolved in @to. Any file of a folder
 * counts: landing in its own file early harms none. */
static bool save_item_file_taken(const save_items_set_t *set, char **to,
      const char *path)
{
   unsigned i;
   bool taken = save_items_core_written_file(path);
   char *s    = !taken && to ? save_file_target(path) : NULL;
   for (i = 0; s && !taken && i < set->num_items; i++)
   {
      size_t _len = to[i] ? strlen(to[i]) : 0;
      if (!_len || SAVE_PATH_EQUAL(set->items[i].path, path))
         continue;
      taken = save_file_same_target(to[i], s)
         || (  set->items[i].item.storage == RETRO_SAVE_STORAGE_CORE_FOLDER
            && !strncmp(to[i], s, _len) && PATH_CHAR_IS_SLASH(s[_len]));
   }
   free(s);
   return taken;
}

/* A core may read a file it takes once its registration returns, and
 * tells nobody: what departed items still have for the file is in it by
 * then, and for a fill by another name of it. That can fall in a frame
 * and still waits for the writers and the disk: nothing else keeps an
 * old save from the core, or off the core's own. What can't be written
 * now stays out of the file. */
static void save_item_files_land(const save_items_set_t *set, char **to)
{
   unsigned i;
   bool lands                  = false;
   runloop_state_t *runloop_st = runloop_state_get_ptr();
#ifdef HAVE_THREADS
   bool ended                  = false;
   for (i = 0; i < autosave_state.num_retired; i++)
   {
      autosave_t *h = autosave_state.retired[i];
      if (!h->thread || !save_item_file_taken(set, to, h->path))
         continue;
      sthread_join(h->thread);
      h->thread = NULL;
      ended     = true;
   }
   if (ended)
      autosave_retired_reap(false);
#endif
   for (i = 0; i < save_item_files.num_orphans; i++)
   {
      struct save_item_orphan *o = &save_item_files.orphans[i];
      o->lands = !o->core_took && save_item_file_taken(set, to, o->path);
      lands    = lands || o->lands;
   }
   if (!lands)
      return;
   save_files_rec_begin();
   /* Raw: the core reads the file itself */
   if (     (runloop_st->flags & RUNLOOP_FLAG_USE_SRAM)
         && !runloop_st->save_load_hold)
      content_save_orphans(RETRO_SAVE_COMPRESSION_OFF, true, false, true,
            false, false, true);
   for (i = 0; i < save_item_files.num_orphans; )
   {
      struct save_item_orphan *o = &save_item_files.orphans[i];
      if (o->lands)
      {
         o->lands     = false;
         o->core_took = true;
         /* Unchanged since its load: told by the file, which the new
          * item writes next. A refused image owes a copy of itself. */
         if (     !o->copy_only
               && (     save_item_untouched(o->initial, o->initial_crc,
                           o->initial_size, o->path, o->data, o->len)
                     || (!o->owe_after
                        && save_file_matches(o->path, o->data, o->len))))
         {
            save_file_owe_bits(o->file ? o->file : save_file_at(o->path),
                  o->owe_after);
            save_item_orphan_remove(i);
            continue;
         }
      }
      i++;
   }
   save_files_rec_end();
}

/* Finds the slot whose file each item new to its file has by another name
 * of it: once, as it takes calls to the disk */
static void save_item_slots_link(const save_items_set_t *set)
{
   unsigned i, k;
   if (!task_save_files || !task_save_files->size)
      return;
   for (i = 0; i < save_item_files.num; i++)
   {
      struct save_item_file *r = &save_item_files.files[i];
      const char *path         = set->items[i].path;
      char *to;
      if (r->slot_known || !path)
         continue;
      to                       = save_file_target(path);
      r->slot_known            = to != NULL;
      for (k = 0; to && !r->slot && k < task_save_files->size; k++)
      {
         const char *name = task_save_files->elems[k].data;
         char *s;
         if (SAVE_PATH_EQUAL(name, path))
            continue;
         if (!(s = save_file_target(name)))
            r->slot_known = false;
         else if (save_file_same_target(to, s))
         {
            r->slot       = k + 1;
            RARCH_LOG("[SRAM] \"%s\" is an item's file, \"%s\": memory %u "
                  "is not written there.\n", name, path,
                  RUNLOOP_MEMORY_TYPE(task_save_files->elems[k].attr.i));
         }
         free(s);
      }
      free(to);
   }
}

/* An item has slot @i's file by another name of it */
static bool save_item_slot_linked(unsigned i)
{
   unsigned k;
   for (k = 0; k < save_item_files.num; k++)
      if (save_item_files.files[k].slot == i + 1)
         return true;
   return false;
}

#ifdef HAVE_THREADS
/* The writers of save RAM or the clock an item has taken end, each once
 * what it was handed is in the file: nothing older lands there after the
 * registration. autosave_check() replaces one once the memory is given
 * back. */
static void save_item_slots_end(void)
{
   unsigned i;
   for (i = 0; i < autosave_state.num; i++)
   {
      autosave_t *h = autosave_state.list[i];
      if (     !h
            || !(   save_items_legacy_retired(h->type)
                 || save_items_path_is_live(h->path)
                 || save_item_slot_linked(i)))
         continue;
      for (; h; h = h->prev)
      {
         retro_atomic_store_release_int(&h->quit, 1);
         retro_eventcount_notify(&h->ec);
         sthread_join(h->thread);
         h->thread = NULL;
         /* Idle, for autosave_writing(): a copy it was given may be
          * left untaken */
         retro_atomic_store_release_int(&h->snapshot_requested, 1);
      }
   }
}
#endif

/* The core writes its files next, so a copy owed for one it refused is
 * made now */
static void save_item_files_copy_refused(const save_items_set_t *set,
      char **to)
{
   struct save_file *f;
   bool changed = false;
   for (f = save_file_list; f; f = f->next)
      if (     save_file_owes_refused(f)
            && save_item_file_taken(set, to, f->path))
         save_file_pay_owed(f, f->path, NULL, 0, true, false,
               save_file_era(f), &changed, NULL, NULL,
               ~(1 << SAVE_BACKUP_UNREADABLE));
}

void event_save_items_registered(void)
{
   unsigned i;
   save_items_state_t *st       = save_items_state_get_ptr();
   const save_items_set_t *set  = st->current;
   const save_items_set_t *old  = st->previous;
   struct save_item_file *files = NULL;
   char **to;

   save_item_files.registrations++;
   if (     set
         && set->num_items
         && !(files = (struct save_item_file*)calloc(set->num_items,
               sizeof(*files))))
   {
      const char *msg = msg_hash_to_str(MSG_FAILED_TO_SAVE_SRAM);
      RARCH_ERR("[SRAM] No memory for the save items' files.\n");
      runloop_msg_queue_push(msg, strlen(msg), 1, 180, false, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
   }
   for (i = 0; old && i < save_item_files.num; i++)
   {
      unsigned next = old->items[i].next;
      if (     files
            && next != SAVE_ITEMS_NONE
            && save_item_same_file(&old->items[i], &set->items[next]))
      {
         files[next] = save_item_files.files[i];
         files[next].start_failed = false;
         files[next].start_empty  = false;
         if (!string_is_equal(old->items[i].item.id,
                  set->items[next].item.id))
            save_file_keep_held(save_file_at(set->items[next].path));
#ifdef HAVE_THREADS
         if (files[next].autosave)
            files[next].autosave->item = next;
#endif
         if (save_item_files.filling == &save_item_files.files[i])
            save_item_files.filling = &files[next];
         save_item_file_reshape(old, i, set, next, &files[next]);
      }
      else
      {
         if (     files
               && next != SAVE_ITEMS_NONE
               && string_is_equal(old->items[i].path, set->items[next].path))
         {
            files[next].slot       = save_item_files.files[i].slot;
            files[next].slot_known = save_item_files.files[i].slot_known;
         }
         /* The memory's next write goes over the item's save */
         else if (save_item_files.files[i].slot && save_item_files.loaded)
            save_file_owe(save_file_get(save_item_files.files[i].slot - 1),
                  SAVE_BACKUP_NOT_LOADED);
         save_item_file_close(old, i, set);
         save_item_aside_tell(old, i);
         free(save_item_files.files[i].stopped);
         free(save_item_files.files[i].handed_rec);
#ifdef HAVE_THREADS
         autosave_item_retire(i);
#endif
      }
   }
   free(save_item_files.files);
   save_item_files.files = files;
   save_item_files.num   = files ? set->num_items : 0;
   for (i = 0; old && save_item_files.loaded && i < old->num_items; i++)
      save_item_owe_given_back(old->items[i].item.legacy_memory);
   /* Opening the content freed the types the replaced set named */
   for (i = 0; old && i < old->num_items; i++)
   {
      struct save_file *f = save_file_at(old->items[i].path);
      if (f && !f->type_held.known)
         save_items_held_set(&f->type_held, &old->items[i]);
   }
   to = save_items_new_targets(set, old);
   save_item_slots_link(set);
#ifdef HAVE_THREADS
   save_item_slots_end();
#endif
   save_item_files_land(set, to);
   save_item_files_copy_refused(set, to);
   for (i = 0; to && i < set->num_items; i++)
      free(to[i]);
   free(to);
   /* An item still to be filled takes its file at its fill */
   for (i = 0; i < save_item_files.num; i++)
      if (     save_item_files.files[i].taken_up
            && save_items_frontend_owned(&set->items[i]))
      {
         struct save_item_file *r = &save_item_files.files[i];
         if (!r->file)
            r->file = save_file_at(set->items[i].path);
         save_file_claim(r->file, &set->items[i]);
      }
      else
         save_file_type_seed(&set->items[i]);

   /* An item's file new since the load: its record, as at the load */
   for (i = 0; save_item_files.loaded && i < save_item_files.num; i++)
      if (save_items_frontend_owned(&set->items[i]))
         save_file_record_init(save_file_at(set->items[i].path));

   /* An item added after the load, or moved to another file, is filled
    * before the core runs again, never inside this call. */
   for (i = 0; save_item_files.loaded && i < save_item_files.num; i++)
      if (     (!save_item_files.files[i].taken_up
               && save_items_frontend_owned(&set->items[i]))
            || (!save_item_files.files[i].checked
               && set->items[i].legacy_unreported))
         save_item_files.fill_pending = true;
}

/* An item replaces slot @i's memory or has its file by another name, or
 * one that left still writes the file or has an image waiting for it */
static bool save_item_slot_taken(unsigned i)
{
   const char *path = task_save_files->elems[i].data;
   return   save_items_legacy_retired(task_save_files->elems[i].attr.i)
         || save_item_slot_linked(i)
         || save_file_open(path)
         || save_item_waiting(path);
}

/* Slot @i is not the legacy writer's now: an item has it. A memory
 * reporting a size after the items were filled, at a file an item
 * keeps, is retired here (one writer). */
static bool save_item_slot_held(unsigned i)
{
   unsigned held;
   retro_ctx_memory_info_t mem;
   unsigned type    = task_save_files->elems[i].attr.i;
   const char *path = task_save_files->elems[i].data;
   if (save_item_slot_taken(i))
      return true;
   if (     !save_item_files.loaded || save_item_files.fill_pending
         || !save_items_state_get_ptr()->current)
      return false;
   mem.id   = type;
   mem.data = NULL;
   mem.size = 0;
   if (     !core_get_memory(&mem) || !mem.data || !mem.size
         || (held = save_items_check_memory(type, path)) == SAVE_ITEMS_NONE)
      return false;
   {
      char who[256];
      save_items_who(who, sizeof(who), save_items_state_get_ptr()->current,
            held);
      RARCH_WARN("[SRAM] %s keeps \"%s\": memory %u, reported only now, "
            "is not written there.\n", who, path,
            RUNLOOP_MEMORY_TYPE(type));
   }
   return true;
}

/* Slot @i's memory is the game's, and no item names it */
static bool save_item_slot_memory(unsigned i, retro_ctx_memory_info_t *mem)
{
   unsigned j;
   const save_items_set_t *set = save_items_state_get_ptr()->current;
   mem->id   = task_save_files->elems[i].attr.i;
   mem->data = NULL;
   mem->size = 0;
   for (j = 0; set && j < set->num_items; j++)
      if (set->items[j].item.legacy_memory == mem->id)
         return false;
   return core_get_memory(mem) && mem->data && mem->size;
}

/* That memory is not blank, nor as the content load left it */
static bool save_item_slot_changed(unsigned i, retro_ctx_memory_info_t *mem)
{
   const struct save_file *f = save_file_get(i);
   return   f && save_item_slot_memory(i, mem)
         && !save_image_blank(mem->data, mem->size)
         && (  mem->size != f->loaded_size
            || encoding_crc32(0, (const uint8_t*)mem->data, mem->size)
               != f->loaded_crc);
}

/* Slot @i's file is one the core writes itself */
static bool save_item_slot_core_written(unsigned i)
{
   unsigned k;
   const save_items_set_t *set = save_items_state_get_ptr()->current;
   for (k = 0; set && k < save_item_files.num; k++)
      if (     save_item_files.files[k].slot == i + 1
            && !save_items_frontend_owned(&set->items[k]))
         return true;
   return save_items_core_path_is_live(task_save_files->elems[i].data);
}

/* Slot @i's file holds @data, its memory. A core may keep more after it
 * in a file of its own, such as a clock. */
static bool save_item_slot_saved(unsigned i, const void *data, size_t len)
{
   const char *path = task_save_files->elems[i].data;
   return   save_file_matches(path, data, len)
         || (  save_item_slot_core_written(i)
            && save_file_starts(path, data, len));
}

/* Held slot @i's memory is in no file: it waits behind a departed item's
 * writer or image at its file, was reported only after the items were
 * filled, or changed while an item has its file by another name */
static bool save_item_slot_waits(unsigned i)
{
   retro_ctx_memory_info_t mem;
   if (!save_item_slot_linked(i))
      return save_item_slot_memory(i, &mem);
   return   save_item_slot_changed(i, &mem)
         && !save_item_slot_saved(i, mem.data, mem.size);
}

bool event_save_files(bool is_sram_used, unsigned compression, bool sync,
      bool copy, const char *path_cheat_database,
      const char *path_cheat_user)
{
   unsigned i;
   bool any     = false;
   bool ret     = true;
   bool rewrite = sync && save_files_unsynced;
   save_files_held      = false;
   save_files_in_memory = false;
#ifdef HAVE_CHEATS
   cheat_manager_save_game_specific_cheats(path_cheat_database,
         path_cheat_user);
#endif
   if (     !task_save_files
         || !is_sram_used
         || runloop_state_get_ptr()->save_load_hold)
      return false;
   if (sync)
      save_files_unsynced = false;
   save_files_rec_begin();
   if (!content_save_items_any(compression, sync, rewrite, copy, false, false,
            0, &any))
      ret = false;
   for (i = 0; i < task_save_files->size; i++)
   {
      if (save_item_slot_held(i))
      {
         if (save_item_slot_waits(i))
         {
            ret                  = false;
            save_files_in_memory = true;
         }
      }
      else
      {
         bool present = false;
         if (     !content_save_ram_slot(i,
                     compression != RETRO_SAVE_COMPRESSION_OFF, sync,
                     rewrite, copy, false, false, &present)
               && present)
            ret = false;
         if (present)
            any = true;
      }
   }
   save_files_rec_end();
   if (sync)
   {
      for (i = 0; i < task_save_files->size; i++)
         save_file_keep_recovery(i);
      save_file_records_close();
   }
   return ret && any;
}

#ifdef HAVE_THREADS
/* A state load replaces memory @i, given back while a departed item's
 * writer still has its file: the memory goes to a recovery file, and
 * the last image landing there owes @bits. */
static void save_file_recover_given_back(unsigned i, int bits)
{
   retro_ctx_memory_info_t mem;
   struct save_item_orphan *o;
   const char *path = task_save_files->elems[i].data;
   autosave_t *w    = save_file_writer(path);

   if (!w || save_items_legacy_retired(task_save_files->elems[i].attr.i))
      return;
   mem.id   = task_save_files->elems[i].attr.i;
   mem.data = NULL;
   mem.size = 0;
   if (core_get_memory(&mem) && mem.data && mem.size)
      save_file_recover(save_file_get(i), path, mem.data, mem.size, false);
   if ((o = save_item_waiting(path)))
      o->owe_after |= bits;
   else
      w->exit_owed |= bits;
}
#endif

static void save_files_flush(bool is_sram_used, unsigned compression,
      int owed, bool kept)
{
   unsigned i;
   bool missed;
   if (runloop_state_get_ptr()->save_load_hold)
      return;
   if (kept)
   {
      save_files_missed = false;
#ifdef HAVE_THREADS
      autosave_state.kept_flushes++;
#endif
   }
   if (!task_save_files || !is_sram_used)
      return;
   save_files_rec_begin();
   /* Every item, departed ones first: never over a newer write */
   missed = !content_save_items(compression, kept, false, true, !kept, kept,
         owed);
   for (i = 0; i < task_save_files->size; i++)
   {
      int bits;
#ifdef HAVE_THREADS
      retro_ctx_memory_info_t mem_info;
      autosave_t *handle;
#endif
      /* a session's state puts back every console's */
      bits = RUNLOOP_MEMORY_TYPE(task_save_files->elems[i].attr.i)
            == RETRO_MEMORY_SAVE_RAM ? owed : 0;
      if (save_item_slot_held(i))
      {
#ifdef HAVE_THREADS
         if (bits)
            save_file_recover_given_back(i, bits);
#endif
         if (kept && save_item_slot_waits(i))
            missed = true;
         continue;
      }
#ifdef HAVE_THREADS
      handle = autosave_flushable(i, &mem_info);
#endif
      if (bits)
         RARCH_LOG("[SRAM] \"%s\" is backed up before its next write.\n",
               task_save_files->elems[i].data);
#ifdef HAVE_THREADS
      if (handle)
      {
         bool took = autosave_flush(handle, mem_info.data, mem_info.size, 0,
               bits, kept, false, handle->compress, !kept);
         if (took || kept)
            content_save_written();
         else
            autosave_flush_refused(save_file_get(i),
                  task_save_files->elems[i].data, mem_info.data,
                  mem_info.size, false, NULL);
         missed = missed || !took;
         continue;
      }
#endif
      /* No worker: written here, owed copies made first; synced when
       * the game stops (menu, pause), not for a state load. */
      if (!content_save_ram_file(i,
               compression != RETRO_SAVE_COMPRESSION_OFF, kept, false, true,
               !kept, kept))
         missed = true;
      save_file_owe_bits(save_file_get(i), bits);
   }
   if (kept && missed)
      save_files_missed = true;
   save_files_rec_end();
}

void event_flush_save_files(bool is_sram_used, unsigned compression,
      int owed)
{
   save_files_flush(is_sram_used, compression, owed, false);
}

void event_flush_kept_save_files(bool is_sram_used, unsigned compression)
{
   save_files_flush(is_sram_used, compression, 0, true);
}

bool event_save_files_landed(void)
{
   unsigned i;
   const save_items_set_t *set = save_items_state_get_ptr()->current;
   /* The last image of an item that left waits for its file */
   for (i = 0; i < save_item_files.num_orphans; i++)
      if (     save_item_files.orphans[i].data
#ifdef HAVE_THREADS
            /* Lent to its file's worker, which says so itself */
            && !save_item_files.orphans[i].job
#endif
            )
         return false;
#ifdef HAVE_THREADS
   for (i = 0; i < autosave_state.num; i++)
      if (autosave_missed(autosave_state.list[i]))
         return false;
   for (i = 0; i < save_item_files.num; i++)
      if (autosave_missed(save_item_files.files[i].autosave))
         return false;
#endif
   if (save_files_missed)
      return false;
   /* Mid-save the flush kept what the file holds, not the image now */
   for (i = 0; set && i < save_item_files.num; i++)
   {
      size_t len;
      bool holds, told, taken;
      void *data               = NULL;
      const char *path         = set->items[i].path;
      struct save_item_file *r = &save_item_files.files[i];
      if (     !r->taken_up
            || !save_items_frontend_owned(&set->items[i])
            || save_items_can_snapshot(set, i))
         continue;
      /* Only a check: no memory for it loses no save */
      told          = r->aside_told;
      r->aside_told = true;
      taken         = save_item_take(set, i, &data, &len, true);
      r->aside_told = told;
      if (!taken)
         return false;
      holds =   !data
             || save_item_untouched(r->initial, r->initial_crc,
                   r->initial_size, path, data, len)
             || save_file_matches(path, data, len);
      free(data);
      if (!holds)
         return false;
   }
   return true;
}

void event_save_files_compression(unsigned compression)
{
   const save_items_state_t *items = save_items_state_get_ptr();
#ifdef HAVE_THREADS
   /* The mode autosave runs in, or is to restart in */
   if (compression != (autosave_state.restart
         ? autosave_state.restart_compression
         : autosave_state.compression))
      autosave_restart(compression, autosave_state.restart
            ? autosave_state.restart_interval : autosave_state.interval);
#endif
   /* A held event is older: this one replaces it */
   if (     !items->asked || items->event_pending
         || compression != items->compression)
      save_items_frontend_event(
            RETRO_SAVE_FRONTEND_EVENT_COMPRESSION_CHANGED, compression);
}

void event_flush_save_items(bool is_sram_used, unsigned compression,
      int owed)
{
   if (     task_save_files && is_sram_used
         && !runloop_state_get_ptr()->save_load_hold)
      content_save_items(compression, false, false, true, true, false,
            owed);
}

static void save_item_backs_free(void)
{
   unsigned i;
   for (i = 0; i < save_item_backs.num; i++)
   {
#ifdef HAVE_THREADS
      /* Its job frees it */
      if (save_item_backs.items[i].job)
      {
         autosave_t *h = save_item_backs.items[i].job;
         if (h->later == save_item_backs.items[i].owned)
            h->later_lent = false;
         else
            h->final_lent = false;
         continue;
      }
#endif
      free(save_item_backs.items[i].owned);
   }
   free(save_item_backs.items);
   memset(&save_item_backs, 0, sizeof(save_item_backs));
}

void event_save_items_back_begin(bool game)
{
   unsigned i;
   const save_items_set_t *set = save_items_state_get_ptr()->current;
   save_item_backs_free();
   if (     !set || !save_item_files.num
         || !(save_item_backs.items = (struct save_item_back*)calloc(
               save_item_files.num, sizeof(*save_item_backs.items))))
      return;
   save_item_backs.num           = save_item_files.num;
   save_item_backs.registrations = save_item_files.registrations;
   save_item_backs.armed         = true;
   for (i = 0; i < save_item_files.num; i++)
      save_item_backs.items[i].want =
            save_item_files.files[i].taken_up
         && !save_item_files.files[i].grow_from
         && save_items_frontend_owned(&set->items[i])
         && save_item_puts_back(&set->items[i], game);
}

void event_save_items_back_take(void)
{
   unsigned i;
   const save_items_set_t *set;
   save_item_backs.armed = false;
   for (i = 0; i < save_item_backs.num; i++)
   {
      struct save_item_back *b = &save_item_backs.items[i];
      if (     !(set = save_items_state_get_ptr()->current)
            || save_item_backs.registrations
               != save_item_files.registrations)
      {
         save_item_backs_free();
         return;
      }
      if (!b->want || b->data)
         continue;
      /* The image the flush would have saved */
      if (save_items_can_snapshot(set, i))
         b->data = b->owned = save_item_image(set, i, &b->len);
      else
         b->data = save_item_kept_image(set, i, &b->len, &b->owned);
   }
}

void event_save_items_back_put(bool loaded)
{
   unsigned i;
   const save_items_set_t *set;
   if (!loaded)
   {
      save_item_backs_free();
      return;
   }
   for (i = 0; i < save_item_backs.num; i++)
   {
      struct save_item_back *b = &save_item_backs.items[i];
      if (     !(set = save_items_state_get_ptr()->current)
            || save_item_backs.registrations
               != save_item_files.registrations)
         break;
      if (b->data && !save_items_copy_in(set, i, b->data, b->len))
         b->data = NULL;
   }
   for (i = 0; i < save_item_backs.num; i++)
      if (     save_item_backs.items[i].data
            && save_item_backs.registrations
               == save_item_files.registrations
            && (set = save_items_state_get_ptr()->current)
            && i < set->num_items && set->iface.loaded)
         set->iface.loaded(i);
   save_item_backs_free();
}

/* Saves off: the checksum of what ran first, NULL for a core that
 * reports its memory later, which has nothing to compare with: any it
 * reports is kept. */
static void save_file_seed_rec(struct save_file *f, const uint32_t *crc)
{
   f->rec_flags = SAVE_FILE_REC_RAN | (f->rec_flags
         & (SAVE_FILE_REC_SLOT | SAVE_FILE_REC_SLOT_UNSYNCED));
   if (crc)
   {
      f->rec_crc    = *crc;
      f->rec_flags |= SAVE_FILE_REC_CRC;
   }
}

static void save_file_seed_slot(struct save_file *f, const void *data,
      size_t len)
{
   uint32_t crc = data ? encoding_crc32(0, (const uint8_t*)data, len) : 0;
   save_file_seed_rec(f, data ? &crc : NULL);
   f->rec_flags &= ~(SAVE_FILE_REC_SLOT | SAVE_FILE_REC_SLOT_UNSYNCED);
   if (data)
   {
      f->rec_slot_crc = f->rec_crc;
      f->rec_flags   |= SAVE_FILE_REC_SLOT;
   }
}

/* False when @data, of checksum @crc and changed since the last call,
 * is in no file. @timeline as save_file_recover_own_in()'s: without
 * it, a recovery file already holding @data leaves the timeline too. */
static bool save_file_recover_crc(struct save_file *f, const char *path,
      const void *data, size_t len, uint32_t crc, bool sync, bool timeline)
{
   char *rec;
   bool made    = false;
   if (     (timeline || !(f->rec_flags & SAVE_FILE_REC_KEPT))
         && (f->rec_flags & SAVE_FILE_REC_CRC) && crc == f->rec_crc
         && (!sync || !(f->rec_flags & SAVE_FILE_REC_UNSYNCED)))
      return true;
   if (!(rec = (char*)malloc(PATH_MAX_LENGTH)))
      return false;
   if (save_file_recover_own_in(f, rec, PATH_MAX_LENGTH, path, data, len,
            sync, true, timeline))
   {
      made = true;
      save_file_unhold(f, rec);
      if (!(f->rec_flags & SAVE_FILE_REC_CRC) || crc != f->rec_crc)
         RARCH_WARN("[SRAM] Unsaved progress: \"%s\"\n", rec);
      f->rec_crc    = crc;
      f->rec_flags |= SAVE_FILE_REC_CRC | SAVE_FILE_REC_KEPT;
      if (sync)
         f->rec_flags &= ~SAVE_FILE_REC_UNSYNCED;
      else
         f->rec_flags |= SAVE_FILE_REC_UNSYNCED;
   }
   else
      f->rec_flags &= ~SAVE_FILE_REC_KEPT;
   free(rec);
   return made;
}

static bool save_file_recover_away(struct save_file *f, const char *path,
      const void *data, size_t len, bool sync)
{
   return save_file_recover_crc(f, path, data, len,
         encoding_crc32(0, (const uint8_t*)data, len), sync, true);
}

/* Save RAM, compared with its own last image: compared with rec_crc,
 * it and an item at its path would each look changed at every call */
static void save_file_recover_slot(struct save_file *f, const char *path,
      const void *data, size_t len, bool sync)
{
   uint32_t crc = encoding_crc32(0, (const uint8_t*)data, len);
   if (     (f->rec_flags & SAVE_FILE_REC_SLOT) && crc == f->rec_slot_crc
         && (!sync || !(f->rec_flags & SAVE_FILE_REC_SLOT_UNSYNCED)))
      return;
   if (!save_file_recover_crc(f, path, data, len, crc, sync, true))
      return;
   f->rec_slot_crc = crc;
   f->rec_flags   |= SAVE_FILE_REC_SLOT;
   if (sync)
      f->rec_flags &= ~SAVE_FILE_REC_SLOT_UNSYNCED;
   else
      f->rec_flags |= SAVE_FILE_REC_SLOT_UNSYNCED;
}

/* Item @i's file state while saves are off; NULL when it has none */
static struct save_file *save_item_rec_file(const save_items_set_t *set,
      unsigned i)
{
   struct save_item_file *r = &save_item_files.files[i];
   if (     !r->taken_up
         || !save_items_frontend_owned(&set->items[i]))
      return NULL;
   if (!r->file)
      r->file = save_file_at(set->items[i].path);
   return r->file;
}

/* After the first frame, an item starts from its fill */
static void save_items_seed_late(void)
{
   unsigned i;
   const save_items_set_t *set = save_items_state_get_ptr()->current;
   if (!save_item_files.rec_seeded)
      return;
   for (i = 0; set && i < save_item_files.num; i++)
   {
      size_t len;
      uint32_t crc;
      struct save_file *f = save_item_rec_file(set, i);
      if (!f || (f->rec_flags & SAVE_FILE_REC_RAN))
         continue;
      save_file_seed_rec(f, save_item_crc(set, i, &len, &crc) ? &crc : NULL);
   }
}

void event_seed_recovered_save_files(void)
{
   unsigned i;
   const save_items_set_t *set = save_items_state_get_ptr()->current;
   if (!task_save_files)
      return;
   save_item_files.rec_seeded = true;
   for (i = 0; i < task_save_files->size; i++)
   {
      struct ram_type ram;
      retro_ctx_memory_info_t mem_info;
      struct save_file *f = save_file_get(i);
      if (!f)
         continue;
      if (content_get_memory(&mem_info, &ram, i))
         save_file_seed_slot(f, mem_info.data, mem_info.size);
      else
         save_file_seed_slot(f, NULL, 0);
   }
   for (i = 0; set && i < save_item_files.num; i++)
   {
      size_t len;
      uint32_t crc;
      struct save_file *f = save_item_rec_file(set, i);
      if (!f)
         continue;
      save_file_seed_rec(f, save_item_crc(set, i, &len, &crc) ? &crc : NULL);
   }
}

/* Saves off: @o's image is safe, so the memory it kept retired goes
 * back, and owes its file a copy before it first writes there. */
static void save_item_orphan_give_back(struct save_item_orphan *o)
{
   if (save_item_give_back(o->memory, true))
      o->memory = RETRO_SAVE_NO_LEGACY_MEMORY;
}

/* Saves off: each departed item's last image, once, in a recovery
 * file */
static void save_item_orphans_recover(bool sync)
{
   unsigned i;
   for (i = 0; i < save_item_files.num_orphans; i++)
   {
      uint32_t crc;
      struct save_item_orphan *o = &save_item_files.orphans[i];
#ifdef HAVE_THREADS
      if (o->copy_only && (!o->data || (o->job && !o->job->job)))
         continue;
#endif
      /* Its image is safe: a core-owned item may have refused this */
      if (o->rec_synced || (o->rec_kept && !sync))
      {
         save_item_orphan_give_back(o);
         continue;
      }
      if (!o->file)
         o->file = save_file_at(o->path);
      if (!o->file)
         continue;
      /* Left before the first frame: nothing of it to recover */
      if (!(o->file->rec_flags & SAVE_FILE_REC_RAN))
      {
         save_item_orphan_give_back(o);
         continue;
      }
      crc = encoding_crc32(0, (const uint8_t*)o->data, o->len);
      /* Safe now: a live item's image moves rec_crc on later. A
       * copy-only one's recovery file leaves the timeline below. */
      if (     (   !o->copy_only
               || !(o->file->rec_flags & SAVE_FILE_REC_KEPT))
            && (o->file->rec_flags & SAVE_FILE_REC_CRC)
            && !(o->file->rec_flags & SAVE_FILE_REC_UNSYNCED)
            && crc == o->file->rec_crc)
      {
         o->rec_synced = true;
         save_item_orphan_give_back(o);
         continue;
      }
      /* A copy-only image stands in for its copy */
      if (save_file_recover_crc(o->file, o->path, o->data, o->len, crc, sync,
               !o->copy_only))
         save_item_orphan_give_back(o);
      o->rec_kept   = (o->file->rec_flags & SAVE_FILE_REC_KEPT) != 0;
      o->rec_synced = o->rec_kept && sync;
   }
}

/* @f's newest recovery image is buffer item @i's now, read in place:
 * nothing to recover, no image made */
static bool save_item_rec_unchanged(const save_items_set_t *set,
      unsigned i, const struct save_file *f, bool sync)
{
   return   set->items[i].item.storage != RETRO_SAVE_STORAGE_FRONTEND_BLOB
         && (f->rec_flags & SAVE_FILE_REC_CRC)
         && (!sync || !(f->rec_flags & SAVE_FILE_REC_UNSYNCED))
         && save_items_crc(set, i) == f->rec_crc;
}

void event_recover_save_files(bool sync)
{
   unsigned i;
   const save_items_set_t *set = save_items_state_get_ptr()->current;
   if (!task_save_files || runloop_state_get_ptr()->save_load_hold)
      return;
   /* First: the newest recovery file of a path is its live image */
   save_item_orphans_recover(sync);
   for (i = 0; i < task_save_files->size; i++)
   {
      struct ram_type ram;
      retro_ctx_memory_info_t mem_info;
      struct save_file *f = save_file_get(i);
      /* Before the first frame nothing has run */
      if (     f && (f->rec_flags & SAVE_FILE_REC_RAN)
            && !save_items_legacy_retired(task_save_files->elems[i].attr.i)
            && content_get_memory(&mem_info, &ram, i))
         save_file_recover_slot(f, task_save_files->elems[i].data,
               mem_info.data, mem_info.size, sync);
   }
   for (i = 0; set && i < save_item_files.num; i++)
   {
      size_t len;
      void *image;
      struct save_file *f = save_item_rec_file(set, i);
      if (     !f || !(f->rec_flags & SAVE_FILE_REC_RAN)
            || save_item_rec_unchanged(set, i, f, sync)
            || !(image = save_item_image(set, i, &len)))
         continue;
      save_file_recover_away(f, set->items[i].path, image, len, sync);
      free(image);
   }
}

/* Saves off, no frame run: @crc is that of @f's image before the
 * unload, and what left @f did so before the first frame: nothing of
 * it to recover */
static void save_item_seed_unload(struct save_file *f,
      const uint32_t *crc)
{
   unsigned k;
   for (k = 0; k < save_item_files.num_orphans; k++)
   {
      struct save_item_orphan *o = &save_item_files.orphans[k];
      if ((o->file ? o->file : save_file_at(o->path)) == f)
         o->rec_synced = true;
   }
   save_file_seed_rec(f, crc);
}

/* Just before retro_unload_game(): each frontend-owned item's image
 * for the final write, as the core may free its buffers while
 * unloading. One flagged UNLOAD_WRITES is taken after it instead. */
void event_save_items_unloading(bool is_sram_used, bool saves_off)
{
   unsigned i;
   const save_items_set_t *set = save_items_state_get_ptr()->current;
   save_items_unloading();
   if (     !task_save_files || !(is_sram_used || saves_off)
         || runloop_state_get_ptr()->save_load_hold)
      return;
   for (i = 0; set && i < save_item_files.num; i++)
   {
      bool ready;
      struct save_item_file *r = &save_item_files.files[i];
      if (     !r->taken_up
            || !save_items_frontend_owned(&set->items[i])
            || (set->items[i].item.flags & RETRO_SAVE_FLAG_UNLOAD_WRITES))
         continue;
      r->unloading   = true;
      ready          = save_items_can_snapshot(set, i);
      r->unload_torn = false;
      if (!save_item_keeps(set, i, ready, &r->unload, &r->unload_size))
      {
         save_item_take(set, i, &r->unload, &r->unload_size, false);
         r->unload_torn = !ready;
      }
      /* Not again when the close's save set it aside unchanged */
      else if (     is_sram_used
               && !(   r->aside_taken
                    && save_items_generation(set, i) == r->aside_generation))
         save_item_take(set, i, &r->aside, &r->aside_size, true);
   }
   /* Saves off, no frame run: what the unload changes in a flagged
    * item is recovered at the final write. */
   for (i = 0; !is_sram_used && set && i < save_item_files.num; i++)
   {
      size_t len;
      uint32_t crc;
      struct save_file *f = save_item_rec_file(set, i);
      if (     !f || (f->rec_flags & SAVE_FILE_REC_RAN)
            || !(set->items[i].item.flags & RETRO_SAVE_FLAG_UNLOAD_WRITES))
         continue;
      save_item_seed_unload(f,
            save_item_crc(set, i, &len, &crc) ? &crc : NULL);
   }
   /* Memory no item names, at an item's file, which the core and the item
    * may still write: compared with it after that */
   for (i = 0; set && i < task_save_files->size; i++)
   {
      retro_ctx_memory_info_t mem;
      struct save_file *f = save_file_get(i);
      if (     !(   save_item_slot_linked(i)
                 || save_items_path_is_live(task_save_files->elems[i].data))
            || !save_item_slot_changed(i, &mem))
         continue;
      if ((f->unload = malloc(mem.size)))
      {
         memcpy(f->unload, mem.data, mem.size);
         f->unload_size = mem.size;
      }
      else if (is_sram_used)
         save_file_recover(f, f->path, mem.data, mem.size, true);
   }
}

/* After retro_unload_game(): the session's last write, synced, the
 * workers stopped first. Nothing while held; a recovery file for each
 * image while saves are off. */
void event_save_items_final(bool is_sram_used, unsigned compression,
      bool saves_off)
{
   unsigned i;
   bool rewrite                = save_files_unsynced;
   const save_items_set_t *set = save_items_state_get_ptr()->current;
#ifdef HAVE_THREADS
   autosave_items_free(false);
#endif
   if (     !task_save_files || !(is_sram_used || saves_off)
         || runloop_state_get_ptr()->save_load_hold)
      return;
   save_files_rec_begin();
   if (is_sram_used)
   {
      save_files_unsynced = false;
      content_save_orphans(compression, true, rewrite, true, false, false,
            false);
   }
   else
      save_item_orphans_recover(true);
   for (i = 0; set && i < save_item_files.num; i++)
   {
      struct save_item_file *r = &save_item_files.files[i];
      void *data               = r->unload;
      size_t len               = r->unload_size;
      void *aside              = r->aside;
      size_t aside_size        = r->aside_size;
      bool torn                = r->unload_torn;
      r->unload                = NULL;
      r->aside                 = NULL;
      if (!r->unloading)
      {
         bool ready;
         if (     !r->taken_up
               || !save_items_frontend_owned(&set->items[i])
               || !(set->items[i].item.flags
                  & RETRO_SAVE_FLAG_UNLOAD_WRITES))
            continue;
         ready = save_items_can_snapshot(set, i);
         torn  = false;
         if (save_item_keeps(set, i, ready, &data, &len))
         {
            if (is_sram_used)
               save_item_take(set, i, &aside, &aside_size, true);
         }
         else if (!save_item_take(set, i, &data, &len, false))
            continue;
         else
            torn = !ready;
      }
      r->unloading = false;
      if (is_sram_used)
      {
         if (data)
         {
            char *rec = r->aside_made
               ? (char*)malloc(PATH_MAX_LENGTH) : NULL;
            /* The image an aside made a file for, saved: that file
             * goes once this write is synced, untold */
            bool same =    rec
                        && save_backups_find_mine(rec, PATH_MAX_LENGTH,
                           set->items[i].path, INT64_MIN,
                           save_file_not_lent, r->file)
                        && save_file_held_name(rec) == r->aside_made
                        && filestream_matches_buf(rec, data, len);
            if (     save_item_put(set, i, data, len, compression, true,
                        rewrite, true, false, false, 0, !torn, false)
                  && same
                  && filestream_delete(rec) == 0)
            {
               save_file_session_drop(r->file, rec);
               save_backups_changed();
               RARCH_LOG("[SRAM] Removed \"%s\": the save holds it.\n",
                     rec);
               r->aside_made = 0;
               r->aside_owed = false;
            }
            free(rec);
         }
         save_item_aside(set, i, aside, aside_size, 0, NULL);
         save_item_aside_tell(set, i);
      }
      else if (data)
      {
         struct save_file *f = save_item_rec_file(set, i);
         if (f && (f->rec_flags & SAVE_FILE_REC_RAN))
            save_file_recover_away(f, set->items[i].path, data, len,
                  true);
         free(data);
      }
   }
   for (i = 0; i < task_save_files->size; i++)
   {
      struct save_file *f = save_file_get(i);
      void *data          = f ? f->unload : NULL;
      if (!data)
         continue;
      f->unload           = NULL;
      if (!save_item_slot_saved(i, data, f->unload_size))
      {
         if (is_sram_used)
            save_file_recover(f, f->path, data, f->unload_size, true);
         else if (f->rec_flags & SAVE_FILE_REC_RAN)
            save_file_recover_slot(f, f->path, data, f->unload_size, true);
      }
      free(data);
   }
   save_files_rec_end();
   save_file_records_close();
}

bool event_save_files_recovered(void)
{
   struct save_file *f;
   for (f = save_file_list; f; f = f->next)
      if (f->rec_flags & SAVE_FILE_REC_KEPT)
         return true;
   return false;
}

bool event_save_files_held(void)
{
   return save_files_held;
}

bool event_save_files_in_memory(void)
{
   return save_files_in_memory;
}

int64_t event_save_session_start(void)
{
   if (!save_session_start)
      save_session_start = (int64_t)time(NULL);
   return save_session_start;
}

/* @path's temps older than the session, its copies' among them; never
 * while @path is missing (a temp may be all that is left) or a writer
 * holds them. */
static void save_file_sweep(const char *path)
{
   const char *temps[2];
   int64_t before = event_save_session_start();
   size_t i, _len;
   char *tmp;

   if (     string_is_empty(path)
         || !path_is_valid(path)
         || save_file_writer(path)
         || !(tmp = (char*)malloc(PATH_MAX_LENGTH)))
      return;
   _len     = strlcpy(tmp, path, PATH_MAX_LENGTH);
   temps[0] = ".tmp";
   temps[1] = autosave_tmp_suffix(path);
   for (i = 0; i < ARRAY_SIZE(temps) && _len < PATH_MAX_LENGTH; i++)
   {
      int64_t mtime = 0;
      if (     strlcpy(tmp + _len, temps[i], PATH_MAX_LENGTH - _len)
                  < PATH_MAX_LENGTH - _len
            && path_get_mtime(tmp, &mtime)
            && mtime < before)
         filestream_delete(tmp);
   }
   free(tmp);
   save_backups_sweep_temps(path, before);
}

void event_save_records_session(const struct save_records_session *s)
{
   struct save_record r;
   save_backups_record_free(&save_records_facts);
   save_records_facts_set = false;
   if (s->off)
      return;
   memset(&r, 0, sizeof(r));
   r.core_name     = (char*)s->core_name;
   r.core_version  = (char*)s->core_version;
   r.system        = (char*)s->system;
   r.content_path  = (char*)s->content_path;
   r.content_size  = s->content_size;
   r.type_size     = -1;
   r.type_cut_size = -1;
   r.crc           = s->crc;
   r.has_crc       = s->has_crc;
   save_records_facts_set = save_backups_record_copy(&save_records_facts,
         &r);
}

/* Main thread: @r is what @f's next record write writes */
static void save_file_record_set(struct save_file *f,
      struct save_file_record *r)
{
   struct save_file_record *prev = (struct save_file_record*)
      retro_atomic_load_acquire_ptr(&f->record);
   retro_atomic_store_release_ptr(&f->record, &r->record);
   if (prev)
   {
      prev->old     = f->record_old;
      f->record_old = prev;
   }
}

/* Main thread: @r replaces @f's record; a record write that took the
 * old one writes again */
static void save_file_record_republish(struct save_file *f,
      struct save_file_record *r)
{
   save_file_record_set(f, r);
   /* The read is an RMW, to order against a claim: one after it sees
    * @r, one before is seen here */
   if (     retro_atomic_fetch_or_int(&f->record_due, 0)
         & (SAVE_RECORD_WRITTEN | SAVE_RECORD_WRITING))
      retro_atomic_fetch_or_int(&f->record_due, SAVE_RECORD_AGAIN);
}

void event_save_records_crc(uint32_t crc, unsigned gen)
{
   struct save_file *f;
   if (     gen != runloop_state_get_ptr()->save_load_gen
         || !save_records_facts_set)
      return;
   save_records_facts.crc     = crc;
   save_records_facts.has_crc = true;
   for (f = save_file_list; f; f = f->next)
   {
      struct save_file_record *r;
      const struct save_record *cur = (const struct save_record*)
         retro_atomic_load_acquire_ptr(&f->record);
      if (!cur || !(r = (struct save_file_record*)calloc(1, sizeof(*r))))
         continue;
      if (!save_backups_record_copy(&r->record, cur))
      {
         free(r);
         continue;
      }
      r->record.crc     = crc;
      r->record.has_crc = true;
      save_file_record_republish(f, r);
   }
}

bool event_save_records_decline(const char *expected,
      const struct save_record_declined *d, size_t num)
{
   size_t i, j;
   struct save_file *f;
   struct save_file_record *r;
   struct save_record_declined *all;
   const struct save_record *cur = NULL;
   for (f = save_file_list; f; f = f->next)
      if (SAVE_PATH_EQUAL(f->path, expected))
         break;
   if (     !num || !f || !f->record_path
         || !(cur = (const struct save_record*)
               retro_atomic_load_acquire_ptr(&f->record))
         || !(r = (struct save_file_record*)calloc(1, sizeof(*r))))
      return false;
   if (     !save_backups_record_copy(&r->record, cur)
         || !(all = (struct save_record_declined*)realloc(
               r->record.declined,
               (r->record.num_declined + num) * sizeof(*all))))
   {
      save_backups_record_free(&r->record);
      free(r);
      return false;
   }
   r->record.declined = all;
   for (i = 0; i < num; i++)
   {
      char *path = strdup(d[i].path);
      if (!path)
      {
         save_backups_record_free(&r->record);
         free(r);
         return false;
      }
      for (j = 0; j < r->record.num_declined; j++)
         if (SAVE_PATH_EQUAL(all[j].path, d[i].path))
            break;
      if (j < r->record.num_declined)
         free(all[j].path);
      else
         r->record.num_declined++;
      all[j].path  = path;
      all[j].size  = d[i].size;
      all[j].mtime = d[i].mtime;
   }
   save_file_record_republish(f, r);
   /* The close writes it, also for a file this session never wrote */
   retro_atomic_fetch_or_int(&f->record_due, SAVE_RECORD_DUE);
   return true;
}

/* Two record strings alike; absent reads as "" */
static bool save_file_record_same(const char *a, const char *b)
{
   return string_is_equal(a ? a : "", b ? b : "");
}

/* A frontend-owned item's type, the one a record keeps */
static bool save_file_type_recorded(const save_items_held_t *h)
{
   return h->known
      && (   h->storage == RETRO_SAVE_STORAGE_FRONTEND_BUFFER
          || h->storage == RETRO_SAVE_STORAGE_FRONTEND_BLOB);
}

static bool save_file_record_type_is(const struct save_record *r,
      const save_items_held_t *h)
{
   if (!save_file_type_recorded(h))
      return !r->type_id && !r->type_format;
   return    save_file_record_same(r->type_id, h->id)
          && save_file_record_same(r->type_format, h->format)
          && save_file_record_same(r->type_cut_format, h->cut_format)
          && r->type_size     == (int64_t)h->size
          && r->type_cut_size == (h->cut_format ? (int64_t)h->cut_size : -1)
          && r->type_storage  == h->storage;
}

static void save_file_record_type_set(struct save_record *r,
      const save_items_held_t *h)
{
   bool typed = save_file_type_recorded(h);
   free(r->type_id);
   free(r->type_format);
   free(r->type_cut_format);
   r->type_id         = typed && h->id ? strdup(h->id) : NULL;
   r->type_format     = typed && h->format ? strdup(h->format) : NULL;
   r->type_cut_format = typed && h->cut_format
      ? strdup(h->cut_format) : NULL;
   r->type_size       = typed ? (int64_t)h->size : -1;
   r->type_cut_size   = r->type_cut_format ? (int64_t)h->cut_size : -1;
   r->type_storage    = typed ? h->storage : 0;
}

/* Main thread: @f's record takes the type @f holds now, once no
 * copy for a type is owed or on its way: a type settled early must
 * not reach the record before its copy is made */
static void save_file_record_type(struct save_file *f)
{
   struct save_file_record *r;
   const struct save_record *cur = (const struct save_record*)
      retro_atomic_load_acquire_ptr(&f->record);
   if (     !cur
         || save_file_writer(f->path)
         || save_file_type_unpaid(f)
         || save_file_record_type_is(cur, &f->type_held)
         || !(r = (struct save_file_record*)calloc(1, sizeof(*r))))
      return;
   if (!save_backups_record_copy(&r->record, cur))
   {
      free(r);
      return;
   }
   save_file_record_type_set(&r->record, &f->type_held);
   save_file_record_republish(f, r);
}

/* @f holds the type its record @old names, whatever this session's
 * items named for it; unless a core-owned one did, which writes the
 * file itself */
static void save_file_type_from_record(struct save_file *f,
      struct save_record *old)
{
   save_items_held_t *h = &f->type_held;
   if (     (!old->type_id && !old->type_format)
         || (   old->type_storage != RETRO_SAVE_STORAGE_FRONTEND_BUFFER
             && old->type_storage != RETRO_SAVE_STORAGE_FRONTEND_BLOB)
         || f->type_owed
         || (h->known && !save_file_type_recorded(h)))
      return;
   save_items_held_free(h);
   h->id                = old->type_id;
   h->format            = old->type_format;
   h->cut_format        = old->type_cut_format;
   h->size              = old->type_size > 0 ? (size_t)old->type_size : 0;
   h->cut_size          = h->cut_format && old->type_cut_size > 0
      ? (size_t)old->type_cut_size : 0;
   h->storage           = old->type_storage;
   h->known             = true;
   old->type_id         = NULL;
   old->type_format     = NULL;
   old->type_cut_format = NULL;
}

/* At the load, before any writer starts: the copies @f owes for what
 * its record @old (NULL: none reads) says last wrote it. Another
 * device that shares the folder has paths and core builds of its own. */
static void save_file_record_compare(struct save_file *f,
      const struct save_record *old)
{
   const struct save_record *s = &save_records_facts;
   if (old
         ? (   !save_file_record_same(old->core_name, s->core_name)
            || (   !old->other_device
                && !save_file_record_same(old->core_version,
                   s->core_version)))
         : path_get_size(f->path) > 0)
   {
      retro_atomic_fetch_or_int(&f->flags, SAVE_FILE_RECORD_OWES);
      retro_atomic_fetch_or_int(&f->owed, 1 << SAVE_BACKUP_CORE_CHANGED);
   }
   if (     old
         && (old->has_crc && s->has_crc
            ? old->crc != s->crc
            : (   !old->other_device
               && !string_is_empty(old->content_path)
               && !string_is_empty(s->content_path)
               && !SAVE_PATH_EQUAL(old->content_path, s->content_path))))
      save_file_owe(f, SAVE_BACKUP_OTHER_CONTENT);
}

/* At the load, before any writer starts: @f's record path and the
 * record this session writes, with the old one's first write and
 * declined candidates; the copies the old one owes and the type it
 * names */
static void save_file_record_init(struct save_file *f)
{
   struct save_record old;
   struct save_file_record *r = NULL;
   char *path;
   if (     !f || f->record_path || !save_records_facts_set
         || !(path = (char*)malloc(PATH_MAX_LENGTH)))
      return;
   if (     save_backups_record_path(path, PATH_MAX_LENGTH, f->path)
         && (r = (struct save_file_record*)calloc(1, sizeof(*r)))
         && save_backups_record_copy(&r->record, &save_records_facts)
         && (r->record.save = strdup(f->path))
         && (f->record_path = strdup(path)))
   {
      bool got = save_backups_record_read(path, &old);
      save_file_record_compare(f, got ? &old : NULL);
      if (got)
      {
         strlcpy(r->record.first_written, old.first_written,
               sizeof(r->record.first_written));
         r->record.declined     = old.declined;
         r->record.num_declined = old.num_declined;
         old.declined           = NULL;
         old.num_declined       = 0;
         save_file_type_from_record(f, &old);
         save_backups_record_free(&old);
      }
      save_file_record_type_set(&r->record, &f->type_held);
      save_file_record_set(f, r);
   }
   else if (r)
   {
      save_backups_record_free(&r->record);
      free(r);
   }
   free(path);
}

/* An item reads @f, its own file */
static bool save_file_of_item(const struct save_file *f)
{
   unsigned i;
   for (i = 0; f && i < save_item_files.num; i++)
      if (save_item_files.files[i].file == f)
         return true;
   return false;
}

/* @f for @path, when its name is @n and a suffix; its record file in
 * @rec (PATH_MAX_LENGTH). False for another name: one the core gives,
 * or another content's. */
static bool save_files_find_set(struct save_find_file *f, const char *path,
      const char *n, char *rec)
{
   const char *name = path_basename(path);
   size_t _len      = strlen(n);
   if (strncmp(name, n, _len) || name[_len] != '.')
      return false;
   f->mem_size = -1;
   if (!(f->path = strdup(path)) || !(f->suffix = strdup(name + _len)))
   {
      free(f->path);
      f->path = NULL;
      return false;
   }
   if (save_backups_record_path(rec, PATH_MAX_LENGTH, path))
      f->record = strdup(rec);
   return true;
}

bool event_save_find_files(struct save_find_input *in)
{
   unsigned i;
   char *name;
   char *stem;
   size_t k, n                 = 0;
   char *rec                   = NULL;
   const save_items_set_t *set = save_items_state_get_ptr()->current;
   size_t room                 = (task_save_files ? task_save_files->size : 0)
      + (set ? set->num_items : 0);

   if (     !room || !in->num_names
         || !(rec = (char*)malloc(3 * PATH_MAX_LENGTH))
         || !(in->files = (struct save_find_file*)calloc(room,
               sizeof(*in->files))))
   {
      free(rec);
      return false;
   }
   /* N with its player's tag */
   name = rec + PATH_MAX_LENGTH;
   stem = rec + 2 * PATH_MAX_LENGTH;
   strlcpy(name, in->names[0].stem, PATH_MAX_LENGTH);
   strlcat(name, in->player_tag ? in->player_tag : "", PATH_MAX_LENGTH);
   for (i = 0; task_save_files && i < task_save_files->size; i++)
   {
      retro_ctx_memory_info_t mem;
      struct save_find_file *f = &in->files[n];
      unsigned type            = task_save_files->elems[i].attr.i;
      /* The names are console 0's, and a core item's file is never the
       * frontend's to write */
      if (     RUNLOOP_MEMORY_CONSOLE(type)
            || save_items_legacy_retired(type)
            || save_items_core_written_live(task_save_files->elems[i].data))
         continue;
      mem.id   = type;
      mem.data = NULL;
      mem.size = 0;
      core_get_memory(&mem);
      /* A memory the core reports none of is not read at load; save
       * RAM is looked for anyway, as a core may size it later */
      if (!mem.size && type != RETRO_MEMORY_SAVE_RAM)
         continue;
      if (save_files_find_set(f, task_save_files->elems[i].data, name,
               rec))
         f->subsystem = in->subsystem_dir != NULL;
      /* A subsystem session's other roms' are named after them */
      else if (in->subsystem_dir)
      {
         strlcpy(stem, path_basename(task_save_files->elems[i].data),
               PATH_MAX_LENGTH);
         path_remove_extension(stem);
         if (!save_files_find_set(f, task_save_files->elems[i].data, stem,
                  rec))
            continue;
         f->subsystem = true;
         f->other_rom = true;
      }
      else
         continue;
      f->rtc       = type == RETRO_MEMORY_RTC;
      f->no_memory = !mem.size;
      if (mem.size)
         f->mem_size = (int64_t)mem.size;
      if (mem.size && mem.data && !in->paths_only)
      {
         f->fresh_crc = encoding_crc32(0, (const uint8_t*)mem.data,
               mem.size);
         f->fresh     = true;
      }
      n++;
   }
   for (i = 0; set && i < set->num_items; i++)
   {
      size_t len;
      uint32_t crc;
      const save_item_t *it    = &set->items[i];
      struct save_find_file *f = &in->files[n];
      if (     !it->path || !save_items_frontend_owned(it)
            || !save_files_find_set(f, it->path, name, rec))
         continue;
      n++;
      if (in->paths_only)
      {
         if ((len = it->item.storage == RETRO_SAVE_STORAGE_FRONTEND_BLOB
                  ? save_items_blob_size(set, i) : save_items_size(set, i)))
            f->mem_size = (int64_t)len;
      }
      else if (save_item_crc(set, i, &len, &crc))
      {
         f->mem_size  = (int64_t)len;
         f->fresh_crc = crc;
         f->fresh     = true;
      }
      k = 0;
      while (it->legacy && it->legacy[k])
         k++;
      if (k && (f->legacy = (char**)calloc(k, sizeof(char*))))
         for (k = 0; it->legacy[k]; k++)
            if ((f->legacy[f->num_legacy] = strdup(it->legacy[k])))
               f->num_legacy++;
   }
   free(rec);
   in->num_files = n;
   return n > 0;
}

/* Slot @i's file at a load: true when it was read into its memory */
static bool content_load_slot(unsigned i, bool is_sram_load_disabled)
{
   struct ram_type ram;
   retro_ctx_memory_info_t mem_info;
   bool ret            = false;
   const char *path    = task_save_files->elems[i].data;
   struct save_file *f = save_file_get(i);

   save_file_keep_stat(f, path);
   if (is_sram_load_disabled)
   {
      /* Not loaded on request: copied before anything writes over it. */
      if (path_is_valid(path))
         save_file_owe(f, SAVE_BACKUP_NOT_LOADED);
   }
   else if (save_items_legacy_retired(task_save_files->elems[i].attr.i))
      return false;
   else if (   !save_file_of_item(f)
            || content_get_memory(&mem_info, &ram, i))
      ret = content_load_ram_file(i);
   save_file_check_recovery(i);
   return ret;
}

bool event_load_save_files(bool is_sram_load_disabled)
{
   unsigned i;
   struct save_file *f;
   struct save_file *g;
   bool ret     = false;
   bool content = !save_item_files.loaded;

#ifdef HAVE_THREADS
   /* The next autosave start is the load's own, not a LOAD_FILES' */
   if (!save_item_files.loaded)
      autosave_state.load_started = false;
#endif
   if (!task_save_files)
      return false;

   /* The recovery folders and core are set now, maybe not at the
    * registration */
   for (f = save_file_list; f; f = f->next)
      for (g = f->next; g; g = g->next)
         save_file_share_name(f, g);

   /* At the content load, before anything reads a save */
   if (!save_item_files.loaded)
   {
      const save_items_set_t *set = save_items_state_get_ptr()->current;
      /* The list may be made after the registration */
      save_item_slots_link(set);
      /* A record names console 0's game: a session's others get none */
      for (i = 0; i < task_save_files->size; i++)
         if (!RUNLOOP_MEMORY_CONSOLE(task_save_files->elems[i].attr.i))
            save_file_record_init(save_file_get(i));
      for (i = 0; set && i < set->num_items; i++)
         if (save_items_frontend_owned(&set->items[i]))
            save_file_record_init(save_file_at(set->items[i].path));
      /* The .srm or .rtc may be a core item's file, its temps the core's */
      for (i = 0; i < task_save_files->size; i++)
         if (!save_items_core_written_live(task_save_files->elems[i].data))
            save_file_sweep(task_save_files->elems[i].data);
      for (i = 0; set && i < set->num_items; i++)
         if (save_items_frontend_owned(&set->items[i]))
            save_file_sweep(set->items[i].path);
   }

   ret = content_load_items(is_sram_load_disabled);

   /* Report a successful load operation if
    * any type of RAM file is found and
    * processed correctly */
   for (i = 0; i < task_save_files->size; i++)
      ret |= content_load_slot(i, is_sram_load_disabled);
   /* Not at a LOAD_FILES: what it leaves in memory may be played */
   for (i = 0; content && i < task_save_files->size; i++)
   {
      retro_ctx_memory_info_t mem;
      mem.id   = task_save_files->elems[i].attr.i;
      mem.data = NULL;
      mem.size = 0;
      if (     !(f = save_file_get(i))
            || !core_get_memory(&mem) || !mem.data || !mem.size)
         continue;
      f->loaded_size = mem.size;
      f->loaded_crc  = encoding_crc32(0, (const uint8_t*)mem.data,
            mem.size);
   }

   return ret && !is_sram_load_disabled;
}

/**
 * content_savefile_is_live:
 * @path             : absolute path to a file on disk
 *
 * Answers whether a loaded core owns @path. Ownership runs from the
 * point the save file list is built for the content up to the point
 * the deinit chain has written save RAM back out and torn the list
 * down again, and it is the window in which core memory rather than
 * the file on disk holds the authoritative copy.
 *
 * Anything that would replace or remove such a file needs to ask:
 * whatever it puts on disk is overwritten from core memory when the
 * content closes.
 *
 * A registered save item's file, or a file inside a core folder it
 * names that its patterns select, is owned while the item is
 * registered, and after it leaves until its last image is written.
 * While loading is held, only the files a core writes itself are;
 * while discovery holds it, the session's save files are too, as it
 * may copy into them.
 *
 * The comparison ignores case on every platform. A false positive
 * costs nothing beyond leaving a file alone for one more round, while
 * a false negative is the data loss this exists to prevent.
 *
 * The session's auto state (<state name>.auto) is owned in the same
 * window: the auto save at unload writes over it.
 *
 * A Use This Save job's file is owned from the command to the job's
 * callback, across a close meanwhile.
 *
 * Returns: true if a loaded core owns @path.
 **/
bool content_savefile_is_live(const char *path)
{
   size_t i, _len;
   const char *state;

   if (string_is_empty(path))
      return false;
   if (SAVE_PATH_EQUAL_NONCASE(content_savefile_replacing, path))
      return true;
   /* Held (save_load_hold): nothing was loaded, nothing writes them
    * but the core its own files, and discovery or Use This Save the
    * session's. */
   if (runloop_state_get_ptr()->save_load_hold)
   {
      if (runloop_state_get_ptr()->save_load_hold
            & (SAVE_LOAD_HOLD_DISCOVERY | SAVE_LOAD_HOLD_REPLACED))
      {
         if (save_items_path_or_pending_is_live(path))
            return true;
         for (i = 0; task_save_files && i < task_save_files->size; i++)
            if (SAVE_PATH_EQUAL_NONCASE(task_save_files->elems[i].data, path))
               return true;
      }
      return save_items_core_path_is_live(path);
   }
   if (save_items_path_or_pending_is_live(path))
      return true;
   if (!task_save_files)
      return false;

   for (i = 0; i < task_save_files->size; i++)
      if (SAVE_PATH_EQUAL_NONCASE(task_save_files->elems[i].data, path))
         return true;

   state = runloop_state_get_ptr()->name.savestate;
   _len  = strlen(state);
   return   _len
         && string_starts_with_case_insensitive(path, state)
         && string_is_equal_noncase(path + _len, ".auto");
}

void content_savefile_set_replacing(const char *path)
{
   if (path)
      strlcpy(content_savefile_replacing, path,
            sizeof(content_savefile_replacing));
   else
      content_savefile_replacing[0] = '\0';
}

void content_savefile_cut(const char *path)
{
#ifdef HAVE_THREADS
   unsigned i;
#endif
   struct save_file *f = save_file_at(path);
   if (!f)
      return;
   save_file_keep(f, save_file_stat(path), false);
#ifdef HAVE_THREADS
   /* Its worker writes at its next check, though memory is as it was */
   for (i = 0; i < autosave_state.num; i++)
      if (autosave_state.list[i] && autosave_state.list[i]->file == f)
         autosave_main_write_handle(autosave_state.list[i]);
   for (i = 0; i < save_item_files.num; i++)
      if (save_item_files.files[i].file == f)
         autosave_main_write_handle(save_item_files.files[i].autosave);
#endif
}

void path_init_savefile_rtc(const char *savefile_path)
{
   union string_list_elem_attr attr;
   char savefile_name_rtc[PATH_MAX_LENGTH];

   attr.i = RETRO_MEMORY_SAVE_RAM;
   string_list_append(task_save_files, savefile_path, attr);

   /* Infer .rtc save path from save RAM path. */
   attr.i = RETRO_MEMORY_RTC;
   fill_pathname(savefile_name_rtc,
         savefile_path, ".rtc",
         sizeof(savefile_name_rtc));
   string_list_append(task_save_files, savefile_name_rtc, attr);
}

void path_deinit_savefile(void)
{
   runloop_state_get_ptr()->savefile_consoles = false;
   if (task_save_files)
      string_list_free(task_save_files);
   task_save_files = NULL;
   save_item_files_unlink();
   while (save_file_list)
   {
      struct save_file *next = save_file_list->next;
      struct save_file_record *r = (struct save_file_record*)
         retro_atomic_load_acquire_ptr(&save_file_list->record);
      /* Every writer has stopped */
      if (r)
      {
         r->old                     = save_file_list->record_old;
         save_file_list->record_old = r;
      }
      while ((r = save_file_list->record_old))
      {
         save_file_list->record_old = r->old;
         save_backups_record_free(&r->record);
         free(r);
      }
      free(save_file_list->record_path);
      save_items_held_free(&save_file_list->type_held);
      save_items_held_free(&save_file_list->type_claim);
      free(save_file_list->given_up_tag);
      free(save_file_list->held_path);
      free(save_file_list->unload);
      free(save_file_list->path);
      free(save_file_list);
      save_file_list = next;
   }
   free(save_file_slots);
   save_file_slots     = NULL;
   save_file_slots_num = 0;
   save_backups_record_free(&save_records_facts);
   save_records_facts_set = false;
   content_savefile_lifetimes++;
}

void path_init_savefile_new(void)
{
   task_save_files = string_list_new();
   content_savefile_lifetimes++;
}

unsigned content_savefile_lifetime(void)
{
   return content_savefile_lifetimes;
}

void content_save_written(void)
{
   content_save_write_count++;
}

unsigned content_save_writes(void)
{
   return content_save_write_count;
}

void content_state_fetched(void)
{
   content_state_fetch_count++;
   runloop_savestate_files_changed();
}

unsigned content_state_fetches(void)
{
   return content_state_fetch_count;
}

void savefile_add(const char *path, unsigned type)
{
   union string_list_elem_attr attr;
   attr.i = type;
   if (task_save_files)
      string_list_append(task_save_files, path, attr);
}

size_t savefile_count_console(unsigned console)
{
   size_t i;
   size_t n = 0;
   for (i = 0; task_save_files && i < task_save_files->size; i++)
      if (RUNLOOP_MEMORY_CONSOLE(task_save_files->elems[i].attr.i) == console)
         n++;
   return n;
}

unsigned savefile_memory_type(unsigned console, size_t index)
{
   size_t i;
   for (i = 0; i < task_save_files->size; i++)
      if (     RUNLOOP_MEMORY_CONSOLE(task_save_files->elems[i].attr.i) == console
            && !index--)
         break;
   return (unsigned)task_save_files->elems[i].attr.i;
}

void path_init_savefile_rtc_console(unsigned console,
      const char *savefile_path)
{
   size_t i;

   if (!task_save_files)
      return;

   i = task_save_files->size;
   path_init_savefile_rtc(savefile_path);
   for (; i < task_save_files->size; i++)
      task_save_files->elems[i].attr.i = RUNLOOP_CONSOLE_MEMORY(console,
            task_save_files->elems[i].attr.i);
   runloop_state_get_ptr()->savefile_consoles = true;
   content_savefile_lifetimes++;
}

bool event_load_save_files_console(unsigned console,
      bool is_sram_load_disabled)
{
   unsigned i;
   bool ret = false;

   /* event_load_save_files() loads them once nothing holds the saves */
   if (runloop_state_get_ptr()->save_load_hold & SAVE_LOAD_HOLD_PENDING)
      return false;

   /* Its content's load: nothing has read or written its files yet */
   for (i = 0; task_save_files && i < task_save_files->size; i++)
      if (RUNLOOP_MEMORY_CONSOLE(task_save_files->elems[i].attr.i) == console)
      {
         save_file_sweep(task_save_files->elems[i].data);
         ret |= content_load_slot(i, is_sram_load_disabled);
      }

   return ret;
}

