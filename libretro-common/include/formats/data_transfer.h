/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (data_transfer.h).
 * ---------------------------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge,
 * to any person obtaining a copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

#ifndef __LIBRETRO_SDK_FORMAT_DATA_TRANSFER_H__
#define __LIBRETRO_SDK_FORMAT_DATA_TRANSFER_H__

#include <stddef.h>
#include <stdint.h>
#include <boolean.h>

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* Strict decommit: release pages unreadable, so touching a released
 * byte faults instead of quietly reading zeros.  The switch was
 * DT_WINDOW_STRICT when only the window decommitted strictly;
 * discard() honours it now too, so the general spelling is DT_STRICT
 * and the old name is an alias.  Defined here rather than in the .c
 * so a consumer built with either spelling agrees with the module
 * about which one is in force. */
#if defined(DT_WINDOW_STRICT) && !defined(DT_STRICT)
#define DT_STRICT
#endif

/* A growing, stable-pointer view of a file being read: the source-side
 * companion to the image_transfer/audio_transfer decode facades, for
 * consumers that decode against a partially-read buffer (the video
 * still decoders via image_transfer_set_avail, the partial-read
 * demuxers via rwebm_set_avail/rmp4_set_avail, or any other
 * incremental parser).
 *
 * The sharp edges are packaged into an unmissable shape rather than a
 * documented one: the buffer pointer is valid and stable from open
 * (the length is known there and the whole of it is reserved, or
 * allocated, up front); filling happens in caller-budgeted steps; and
 * a read that ends short of the file (I/O error, the file shrank) is
 * reported as failure with an honest byte count, never as completion.
 *
 * Each of those cost a real bug in the thumbnail partial-read work;
 * this interface exists so the next consumer cannot re-hit them.
 *
 * Reads are synchronous.  This began as a wrapper over nbio and took
 * its vocabulary from it, but nothing here is asynchronous: iterate()
 * blocks for the length of its budget on the calling thread, the
 * caller does the time-slicing, and free() has nothing in flight to
 * cancel.  The scope comment at the top of data_transfer.c states what
 * the module does and does not cover. */

typedef struct data_transfer data_transfer_t;


/* A growable buffer.  ensure() makes at least 'need' bytes usable at
 * base, growing by doubling; base may move, so callers must re-read it
 * after every ensure.  The 'ceiling' passed to init is a hint about
 * the eventual size and is otherwise ignored.  release() is
 * idempotent.
 *
 * This used to reserve 'ceiling' bytes of address space and commit
 * pages as it grew, on the theory that it avoided copies and kept the
 * base stable.  Measured against plain doubling it was neither faster
 * in the steady state (226-244 ms either way filling 64 MiB) nor
 * lighter (+4288 vs +4292 KiB peak with 4 MiB touched of a 64 MiB
 * ceiling): untouched pages of a fresh allocation are no more
 * resident than uncommitted ones.  It cost a page-protection syscall
 * per step and put VirtualAlloc/mmap/mprotect in a format module, so
 * it went.  The cyclic window below still reserves, because there the
 * alternative really is holding the whole file. */
typedef struct data_transfer_arena
{
   uint8_t *base;
   size_t   committed;  /* bytes usable at base    */
   size_t   cap;        /* current allocation      */
} data_transfer_arena_t;

bool data_transfer_arena_init(data_transfer_arena_t *a, size_t ceiling);

/* Cyclic streaming window over a file, for sequential consumers that
 * loop (background music).  The whole file gets an address-space
 * reservation so the consumer sees one stable base of the full
 * length, but physical pages exist only for [0, keep) - the head,
 * kept forever because loops land there - plus a moving window
 * [lo, hi) that the feeder advances behind the consumer and extends
 * ahead of it.  rewind() decommits the old window after the consumer
 * loops; extend() re-reads from the file, so a second lap costs I/O,
 * not memory.  Compile with DT_STRICT to make advanced-past
 * pages fault on touch instead of reading as zeros - the oracle's
 * proof that a consumer honours the sequential contract.  Platforms
 * without reservations fall back to holding the whole file.
 *
 * SINGLE OWNER, ONE THREAD.  A windowed transfer serves exactly one
 * consumer, and every call on it - feed/advance/extend/rewind and
 * every read of window_base() - belongs to that one owner.  This is a
 * hard contract, not a convention: sharing one window between two
 * consumers (the obvious way to serve audio and video from a single
 * transfer) was measured and does not work.
 *
 * The reason is page lifetime, which no amount of refcounting fixes.
 * feed() advances the window behind the consumer, and advancing
 * decommits: MADV_DONTNEED, or PROT_NONE under DT_STRICT.  A
 * second consumer trailing the first - audio behind video, the normal
 * case - reads pages the feeder is releasing underneath it.  Keeping
 * the struct alive keeps the struct alive; the pages still go.  Under
 * STRICT that faults.  Without it the read silently returns zeros,
 * which is worse: measured at 8-58 MB of zero-filled bytes per run,
 * no crash, decoders consuming them as if they were file content.
 *
 * There is deliberately no accessor for the committed frontier (whi).
 * A second consumer would need it to know which bytes are readable at
 * all, and exposing it would make sharing look supportable when the
 * decommit hazard above still stands.  Reading past the frontier hits
 * reserved PROT_NONE address space and dies immediately - which is
 * the intended outcome for code that should not be there.
 *
 * Two consumers wanting the same bytes should each hold their own
 * transfer, or one should copy what the other needs.  The copy is
 * cheap; sharing is a concurrency redesign whose failure mode is
 * silent corruption. */
/* A producer-backed transfer: the bytes come from a callback instead
 * of a file - an archive entry inflating as it is pulled, or any
 * other decoder producing sequential output.  The total length must
 * be known up front (a ZIP central directory carries it), so the
 * buffer is one exact malloc: plain memory the consumer can adopt
 * and free(), with no reservation machinery - a loaded ROM lives for
 * the whole session, so there is nothing to discard.  The callback
 * writes up to the room remaining at dst and returns bytes produced
 * (n is a pacing hint - producers with chunked granularity may
 * overshoot it; dst always has room to the declared end), 0 at end
 * of stream, negative on error.  iterate()'s byte budget and the
 * completion/ownership surface behave exactly as for files, which is
 * the point: a decoding producer becomes tick-sliceable the same way
 * a raw read is. */
typedef int64_t (*data_transfer_source_read_t)(void *ud, uint8_t *dst,
      size_t n);
data_transfer_t *data_transfer_open_source(size_t len,
      data_transfer_source_read_t read_cb, void *ud);
/* Adopt a complete malloc-allocated buffer. Ownership passes on success. */
data_transfer_t *data_transfer_from_owned_buffer(uint8_t *data, size_t len);

/* Detach the filled buffer from a source-mode transfer: returns the
 * exact-size malloc'd data (caller frees) and frees the transfer.
 * NULL unless the transfer completed successfully. */
uint8_t *data_transfer_source_detach(data_transfer_t *dt, size_t *len);

/* Borrow a seekable source for the window's lifetime. The callback writes
 * directly into final window storage, returning bytes read or -1 on error.
 * A short read fails the operation. Closing the window does not close ud
 * unless data_transfer_set_release() said how.
 * data_transfer_open_window(path), which opens a file for it, is in
 * <streams/data_transfer_file.h>. */
typedef int64_t (*data_transfer_read_at_t)(void *ud, uint64_t offset,
      uint8_t *dst, size_t bytes);
data_transfer_t *data_transfer_open_window_reader(size_t length, size_t keep,
      data_transfer_read_at_t read_at, void *ud);

/* Release the reader or producer user data when the transfer is freed. */
typedef void (*data_transfer_release_t)(void *ud);
void data_transfer_set_release(data_transfer_t *dt,
      data_transfer_release_t release);

/* A complete read-only view. On success the transfer takes the owner
 * and calls release(owner) once at teardown. The bytes cannot detach. */
data_transfer_t *data_transfer_from_view(const uint8_t *data, size_t len,
      void *owner, data_transfer_release_t release);

/* The same read-only view as a fully resident window. All positions
 * remain readable, including after advance, rewind and rebase. */
data_transfer_t *data_transfer_window_from_view(const uint8_t *data, size_t len,
      void *owner, data_transfer_release_t release);

/* Consumes a previous resident window (or NULL), even on error. */
data_transfer_t *data_transfer_read_window_reuse(data_transfer_t *dt,
      size_t len, data_transfer_source_read_t read_cb, void *ud);

/* Fill a resident window in one synchronous callback. The callback
 * must supply exactly len bytes. No reference to ud is retained. */
data_transfer_t *data_transfer_read_window(size_t len,
      data_transfer_source_read_t read_cb, void *ud);

const uint8_t *data_transfer_window_base(data_transfer_t *dt, size_t *len);
/* True when the transfer is genuinely windowed - address space was
 * reserved and only the window is committed.  False when the platform
 * has no reservation and data_transfer_open_window degraded to holding
 * the whole file, so a caller can charge admission against the window
 * in the first case and against the file in the second. */
bool data_transfer_window_is_reserved(data_transfer_t *dt);

/* Bytes currently committed by a windowed transfer: the resident head
 * plus the moving window. A count for measurement (harness numbers,
 * a memory readout), not a position: it says how much is resident,
 * not where, so it gives a second consumer nothing to read by. For a
 * transfer that settled into a whole-file commit it is the length. */
size_t data_transfer_window_resident(data_transfer_t *dt);
/* True when this build can reserve address space, i.e. when
 * data_transfer_open_window will map a window rather than degrading to
 * reading the whole file.  Lets a caller decide before opening whether
 * the open is cheap (head only) or is going to slurp - the capability
 * macro itself is private to data_transfer.c, so testing it outside
 * would silently take the wrong branch. */
bool data_transfer_reserve_supported(void);
bool data_transfer_window_extend(data_transfer_t *dt, size_t hi);
/* Make an arbitrary byte range resident and read, without touching
 * the sequential window: pages between the frontier and the range
 * stay uncommitted.  This is what lets a trailing MP4 moov become
 * readable without paging the multi-gigabyte mdat before it through
 * memory.  Idempotent; safe to overlap the head, the window, or a
 * previous island.  The island stays resident until the handle is
 * freed - the decommit sweeps only run below the sequential
 * frontier, which an island by construction sits above.  Callers
 * must only dereference bytes inside the head, the window, or a
 * range this call has covered. */
bool data_transfer_window_ensure(data_transfer_t *dt, size_t lo,
      size_t hi);
/* Restart the sequential window at pos: after a need-range open
 * jumped over the mdat to a trailing moov, the read frontier still
 * sits at the head, and the first extend() toward the media would
 * read the skipped gigabytes after all.  Rebasing moves the frontier
 * to the media floor so extend()/advance() stream the samples from
 * there, exactly as they do for a front-moov file from the head.
 * No-op when pos does not lie past the frontier, so front-moov files
 * are unaffected. */
void data_transfer_window_rebase(data_transfer_t *dt, size_t pos);
/* Skip forward without reading the gap or the new page's prefix.
 * Consumers must not read below pos outside the head or pinned range. */
void data_transfer_window_skip(data_transfer_t *dt, size_t pos);
void data_transfer_window_advance(data_transfer_t *dt, size_t lo);
void data_transfer_window_rewind(data_transfer_t *dt);
/* Raise the permanently-resident head.  For codecs whose loop
 * landing sits past metadata of unpredictable size (FLAC PICTURE
 * blocks can push the first frame beyond any fixed head), the
 * feeder grows the head to cover the decoder's start position once
 * it is known - the loop must land on resident pages, because the
 * jump happens on the audio thread before any feeder tick. */
bool data_transfer_window_grow_keep(data_transfer_t *dt, size_t keep);
/* Positioned read of file bytes into a caller buffer, touching no
 * window state and committing no pages - for walking container
 * metadata (FLAC block headers) to learn the layout before deciding
 * what the head must cover. */
bool data_transfer_window_peek(data_transfer_t *dt, size_t off,
      void *dst, size_t n);
/* Release an inert range inside the head - bytes the consumer will
 * never revisit (a skipped PICTURE block between the stream info
 * and the first frame).  Whole pages strictly inside (from, to)
 * are decommitted; under DT_STRICT they fault on touch. */
void data_transfer_window_punch(data_transfer_t *dt, size_t from,
      size_t to);
/* One-call feeder policy: keep [tell - margin, tell + lookahead)
 * resident, detecting a backwards tell as a loop.  Returns false on
 * an I/O failure (the consumer will hit the end-of-data wall). */
bool data_transfer_window_feed(data_transfer_t *dt, size_t tell,
      size_t lookahead, size_t margin);
/* window_feed with a ceiling on the bytes one call may read.  The
 * policy is identical - same rewind detection, same advance, same
 * target of tell + lookahead - but when the frontier already covers
 * the consumer (frontier >= tell), a call extends it by at most
 * 'budget' bytes and later calls carry on from there, so a feeder
 * ticking on a frame loop pays a bounded read per tick instead of
 * the whole lookahead in one burst (the first tick after open, and
 * every lap of a looping consumer, are exactly such bursts).
 *
 * The budget is deliberately NOT applied while the frontier is
 * behind the consumer.  There the bytes at tell itself are what is
 * missing - a lap that landed past the head, an open that rebased -
 * and leaving them for a later tick leaves the consumer's very next
 * read on unresident pages; that catch-up is one unbudgeted extend
 * from margin bytes behind tell, never from further back: a frontier
 * further behind than that moves up first, so a gap the consumer has
 * passed is never read in.  budget == 0 disables
 * the ceiling entirely, making this window_feed by another name.
 *
 * *resident_hi (may be NULL) reports the sequential bound this call
 * left resident: the offset the owner may advertise to its consumer
 * as readable, clamped nowhere - on the no-reservation fallback it
 * is the full length, since everything is.  It is feed-owner state,
 * valid between this call and the owner's next feed, for the one
 * consumer the window serves; it is not the shared-frontier accessor
 * the single-owner contract above declines to provide. */
/* Owner-thread retention of one already-readable encoded span across
 * moving-window advance/rewind/rebase. No read, allocation or copy. The
 * owner clears it with (0,0) after use; resident() includes pinned pages
 * outside the normal window. The permanent head is always retained. */
bool data_transfer_window_pin(data_transfer_t *dt, size_t lo, size_t hi);

bool data_transfer_window_feed_budget(data_transfer_t *dt, size_t tell,
      size_t lookahead, size_t margin, size_t budget,
      size_t *resident_hi);

bool data_transfer_arena_ensure(data_transfer_arena_t *a, size_t need);
void data_transfer_arena_release(data_transfer_arena_t *a);

/* Open a file of any size for prefix reading: address space for the
 * whole file is reserved up front, but physical memory is committed
 * only as far as the fill actually reaches - the caller's iterate
 * budget, not the file's size, decides the footprint.  A consumer
 * that needs 2% of a 4 GB file to decode a still costs 2%, and the
 * uncommitted tail is hardware-protected, so a read past avail()
 * faults immediately instead of returning garbage.
 *
 * commit_cap (0 = none) is a hard ceiling on committed bytes: a
 * transfer that reaches it stops there and reports capped() - a
 * distinct terminal from complete (the whole file arrived) and
 * failed (the read ended short inside the committed region).
 * complete() keeps its whole-file meaning for every consumer.
 *
 * On platforms without address-space reservation the buffer degrades
 * to a plain allocation of min(len, commit_cap), or of the whole file
 * when commit_cap is 0.  There is no built-in ceiling: a caller that
 * asks for no cap gets no cap, and a file too large for memory is
 * refused at open rather than presented as a capped prefix. */
data_transfer_t *data_transfer_open_prefix_reader(size_t length,
      size_t commit_cap, data_transfer_read_at_t read_at, void *ud);
/* data_transfer_open_prefix(path, commit_cap), which opens a file for
 * it, is in <streams/data_transfer_file.h>. */

/* The fill stopped at commit_cap with the file continuing beyond it.
 * Terminal: iterate() will not advance further. */
bool data_transfer_capped(data_transfer_t *dt);

/* Bounded-memory streaming over a prefix transfer: release the
 * physical backing of the leading bytes below 'up_to' (rounded down
 * to a page).  avail() is unchanged, but the released bytes are GONE
 * - a caller that might read them again must data_transfer_refill()
 * first, and the discard contract is a promise not to touch them
 * meanwhile.  A consumer that discards behind its read position as
 * it goes plays a file of any size in a constant residency window.
 * Best-effort: a no-op on a window handle and on the no-reservation
 * fallback (whose bytes simply stay).  Under DT_STRICT the released
 * bytes fault on touch rather than reading as zeros, which turns a
 * consumer's look-back margin from an assumption into something a
 * test can catch. */
void data_transfer_discard(data_transfer_t *dt, size_t up_to);

/* Exclusive prefix owner: declare file bytes permanently inert. Whole
 * pages strictly inside the range may remain unread/uncommitted even
 * below avail(), including after refill(). Every consumer must promise
 * never to inspect those pages (e.g. a parsed container Void payload).
 * File position and avail() do not change until iterate(). Intervals
 * persist until free; source/window handles refuse the operation.
 * No-reservation and small pooled fallbacks retain normal reads. */
bool data_transfer_prefix_inert(data_transfer_t *dt, size_t from, size_t to);

/* Make [from, avail) readable again after discards, re-reading any
 * released span from the file (the transfer keeps it open).  The cost
 * of a backward seek, paid honestly: false only if the re-read fails
 * (the file shrank or errored), in which case the transfer settles
 * failed. */
bool data_transfer_refill(data_transfer_t *dt, size_t from);


/* Read up to roughly max_bytes more of the file (rounded up to the
 * backend's chunk; 0 means no budget - fill to the end).  Returns the
 * bytes now valid at the front of the buffer.  Cheap once the fill is
 * over. */
size_t data_transfer_iterate(data_transfer_t *dt, size_t max_bytes);

/* Consulted before the fill's internal reads and opt-in inert skips,
 * which is a far finer
 * grain than a byte budget can express: returning false stops the
 * fill where it stands.  'avail' and 'len' are the position and the
 * total, so a caller has what it needs to report progress without
 * holding the handle.
 *
 * Stopping this way is a pause, not a failure - nothing settles, and
 * the next iterate resumes where this one stopped. */
typedef bool (*data_transfer_continue_t)(void *ud, size_t avail,
      size_t len);

/* iterate() with that hook.  One mechanism covers three things a
 * caller would otherwise build itself: a time budget (return false
 * once the clock says so), cancellation (return false on a flag), and
 * progress (report from inside, then return true).
 *
 * The hook is where the clock belongs.  Callers previously wrapped
 * iterate() in a do/while that checked elapsed time between calls,
 * which made the byte budget a stand-in for a time slice and left the
 * check no finer than the chunk they passed - a frame budget could
 * overshoot by however long one chunk took to read from cold storage.
 * Consulted here it lands between the fill's own reads instead, and
 * no timing dependency enters this module.
 *
 * Both budgets apply; whichever comes first stops the fill. Inert
 * skips advance logical avail without spending the read-byte budget.
 * Pass 0
 * for max_bytes to let the hook govern alone. */
size_t data_transfer_iterate_while(data_transfer_t *dt, size_t max_bytes,
      data_transfer_continue_t should_continue, void *ud);

/* The buffer.  Valid and stable from open; its leading
 * data_transfer_avail() bytes are file content, the rest not yet.
 * Explicitly discarded or permanently inert pages are excluded.
 * *len receives the full file length. */
const uint8_t *data_transfer_ptr(data_transfer_t *dt, size_t *len);

/* Logical prefix frontier, monotonic. Discarded/permanently inert pages
 * below it remain outside the reader's contract. */
size_t data_transfer_avail(data_transfer_t *dt);

/* The whole file arrived. */
bool data_transfer_complete(data_transfer_t *dt);

/* The read ended short of the file (I/O error, the file shrank
 * underneath the fill).  avail() is frozen at the bytes actually
 * delivered; complete() never becomes true. */
bool data_transfer_failed(data_transfer_t *dt);

/* Close, cancelling any in-flight read.  NULL-safe. */
void data_transfer_free(data_transfer_t *dt);

/* Release the calling thread's pooled reservations.
 *
 * A prefix transfer over a file small enough to fit a pool slot
 * recycles its reservation instead of releasing it, which skips the
 * first-touch faults that dominate a small load.  The pool holds a
 * bounded amount of memory per thread between loads; this hands it
 * back - for a low-memory signal, or when a thread is done loading.
 * Purely an optimisation either way: nothing needs to call it, and a
 * flushed pool simply refills. */
void data_transfer_pool_flush(void);

RETRO_END_DECLS

#endif
