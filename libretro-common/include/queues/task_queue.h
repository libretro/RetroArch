/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (task_queue.h).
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

#ifndef __LIBRETRO_SDK_TASK_QUEUE_H__
#define __LIBRETRO_SDK_TASK_QUEUE_H__

#include <stdint.h>
#include <stddef.h>
#include <boolean.h>

#include <retro_common.h>
#include <retro_common_api.h>
#include <retro_atomic.h>

#include <libretro.h>

RETRO_BEGIN_DECLS

enum task_type
{
   /** A regular task. The vast majority of tasks will use this type. */
   TASK_TYPE_NONE,

   /**
    * Only one blocking task can exist in the queue at a time.
    * Attempts to add a new one while another is running will fail.
    */
   TASK_TYPE_BLOCKING
};

enum task_style
{
   TASK_STYLE_NONE,
   TASK_STYLE_POSITIVE,
   TASK_STYLE_NEGATIVE
};

typedef struct retro_task retro_task_t;

/* Execution-context contract, relied on throughout tasks/:
 *
 * The handler runs on the task runner's context - the single worker
 * thread when the threaded runner is active, the pumping thread
 * otherwise. Because the threaded runner has exactly one worker,
 * handlers never race each other; but a handler must confine its
 * writes to its own task's state (and to data whose ownership was
 * transferred into it at push), because everything else here runs
 * elsewhere.
 *
 * The callback and cleanup run on whichever thread retires the
 * queue - task_queue_check() or a task_queue_wait() - which in
 * RetroArch is the main thread. File-scope statics in task files
 * (pending flags, result caches, handoff pointers) are therefore
 * written only from push-side code and callbacks, never from
 * handlers: that main-affinity, not any lock, is what makes them
 * safe. A handler that wrote one would race the main thread. */

/** @copydoc retro_task::callback */
typedef void (*retro_task_callback_t)(retro_task_t *task,
      void *task_data,
      void *user_data, const char *error);

/** @copydoc retro_task::handler */
typedef void (*retro_task_handler_t)(retro_task_t *task);

/** @copydoc task_finder_data::func */
typedef bool (*retro_task_finder_t)(retro_task_t *task,
      void *userdata);

/**
 * Displays a message output by a task. An empty message signals
 * completion to an attached frontend when notification text is suppressed.
 * It must update task lifetime state without displaying a notification.
 */
typedef void (*retro_task_queue_msg_t)(retro_task_t *task,
      const char *msg,
      unsigned prio, unsigned duration, bool flush);

/** @copydoc task_retriever_data::func */
typedef bool (*retro_task_retriever_t)(retro_task_t *task, void *data);

/**
 * Called by \c task_queue_wait after each task executes
 * (i.e. once per pass over the queue).
 * @param data Arbitrary data.
 * The function should cast this to a known type.
 * @return \c true if \c task_queue_wait should continue waiting,
 * \c false if it should return early.
 * @see task_queue_wait
 */
typedef bool (*retro_task_condition_fn_t)(void *data);

typedef struct
{
   char *source_file;
} decompress_task_data_t;

enum retro_task_flags
{
   /**
    * If \c true, the frontend should use some alternative means
    * of displaying this task's progress or messages.
    * Not used within cores.
    */
   RETRO_TASK_FLG_ALTERNATIVE_LOOK = (1 << 0),
   /**
    * Set to \c true by \c handler to indicate that this task has finished.
    * At this point the task queue will call \c callback and \c cleanup,
    * then deallocate the task.
    */
   RETRO_TASK_FLG_FINISHED         = (1 << 1),
   /**
    * Set to true by the task queue to signal that this task \em must end.
    * \c handler should check to see if this is set,
    * aborting or completing its work as soon as possible afterward.
    * \c callback and \c cleanup will still be called as normal.
    *
    * @see task_queue_reset
    */
   RETRO_TASK_FLG_CANCELLED        = (1 << 2),
   /**
    * If set, the task queue will not call \c progress_cb
    * and will not display any messages from this task.
    */
   RETRO_TASK_FLG_MUTE             = (1 << 3),
   /**
    * Set by the pusher to promise that \c handler and \c cleanup
    * touch nothing but what the task owns - its own state, and the
    * task_set_* and task_get_* accessors - and nothing that outlives
    * the queue or is torn down with it: no logging, no pushing other
    * tasks, no subsystem the frontend frees on the way out.  Either
    * may call \c task_queue_wake().
    *
    * In exchange, if \c task_queue_deinit() on the threaded runner
    * finds a worker, the one or an extra one, still inside this task's
    * handler after its bound, it stops waiting for that worker:
    * the task is taken off the queue and the worker is left to
    * finish the handler on its own.  When the handler returns, that
    * worker runs \c cleanup and frees the task; \c callback never
    * runs.  The GCD runner does the same with the GCD thread the
    * handler is on.  Meant for handlers
    * that can block in an OS call for arbitrarily long, such as a
    * device enumeration.
    */
   RETRO_TASK_FLG_DETACHABLE       = (1 << 4),
   /**
    * Set by the pusher before \c task_queue_push: \c handler runs on
    * the thread that calls \c task_queue_check - the frontend's main
    * thread - under every runner, never on the worker.  For work that
    * must happen there (calls into the core, the drivers, the menu)
    * yet wants a task's lifetime: pushed, found, cancelled, retired
    * through \c callback and \c cleanup like any other.  It runs
    * inside the check's handler budget, so a handler that returns
    * unfinished is called again on a later check, as on the
    * unthreaded runner.  Not changed after the push.
    */
   RETRO_TASK_FLG_MAIN_THREAD      = (1 << 5),
   /**
    * Set by the pusher before \c task_queue_push: \c handler may run
    * at the same time as any other task's, on one of the threaded
    * runner's extra workers, which take only tasks marked so.  A task
    * without it runs on the one worker every task has always run on,
    * one at a time with every other such task, as before.  For work
    * that shares nothing with other tasks but what it publishes on its
    * own - a shader stage's compile, a decode into its own buffer.  One
    * task is never in two handlers at once either way, but its calls
    * may each be on a different worker.  Ignored with
    * \c RETRO_TASK_FLG_MAIN_THREAD and by the unthreaded runner.  On
    * the GCD runner (Apple) a task without it runs on a serial queue,
    * one at a time with every other such task, and one with it on a
    * concurrent queue, on as many of the system's threads as it gives.
    * Not changed after the push.
    */
   RETRO_TASK_FLG_PARALLEL         = (1 << 6)
};

/**
 * A unit of work executed by the task system,
 * spread across one or more frames.
 *
 * Some fields are set by the caller,
 * others are set by the task system.
 */
struct retro_task
{
   /**
    * The time (in microseconds) when the task should start running,
    * or 0 if it should start as soon as possible.
    * The exact time this task starts will depend on when the queue is next updated.
    * Set by the caller.
    * @note This is a point in time, not a duration.
    * It is not affected by a frontend's time manipulation (pausing, fast-forward, etc.).
    * @see cpu_features_get_time_usec
    */
   retro_time_t when;

   /**
    * The horizon the handler asked for with task_queue_park() on this
    * pass, applied when the pass ends.  Owned by the task queue.
    */
   retro_time_t park;

   /**
    * The main body of work for a task.
    * Should be as fast as possible,
    * as it will be called with each task queue update
    * (usually once per frame).
    * Must not be \c NULL.
    *
    * @param task The task that this handler is associated with.
    * Can be used to configure or query the task.
    * Will never be \c NULL.
    * @see task_queue_check
    */
   retro_task_handler_t  handler;

   /**
    * Called when this task finishes;
    * executed during the next task queue update
    * after \c finished is set to \c true.
    * May be \c NULL, in which case this function is skipped.
    *
    * @param task The task that is being cleaned up.
    * Will never be \c NULL.
    * @param task_data \c task's \c task_data field.
    * @param user_data \c task's \c user_data field.
    * @param error \c task's \c error field.
    * @see task_queue_check
    * @see retro_task_callback_t
    */
   retro_task_callback_t callback;

   /**
    * Called when this task finishes immediately after \c callback is run.
    * Used to clean up any resources or state owned by the task.
    * May be \c NULL, in which case this function is skipped.
    *
    * @param task The task that is being cleaned up.
    * Will never be \c NULL.
    */
   retro_task_handler_t cleanup;

   /**
    * Pointer to arbitrary data, intended for "returning" an object from the task
    * (although it can be used for any purpose).
    * If owned by the task, it should be cleaned up within \c cleanup.
    * Not modified or freed by the task queue.
    */
   void *task_data;

   /**
    * Pointer to arbitrary data, intended for passing parameters to the task.
    * If owned by the task, it should be cleaned up within \c cleanup.
    * Not modified or freed by the task queue.
    */
   void *user_data;

   /**
    * Pointer to arbitrary data, intended for state that exists for the task's lifetime.
    * If owned by the task, it should be cleaned up within \c cleanup.
    * Separately allocated state is never freed by the queue. Storage from
    * \c task_init_with_state is released with the task.
    */
   void *state;

   /**
    * Human-readable details about an error that occurred while running the task.
    * Should be created and assigned within \c handler if there was an error.
    * Will be cleaned up by the task queue with \c free() upon this task's completion.
    *
    * If \c handler may set this more than once on the same task,
    * call \c task_free_error before the subsequent \c task_set_error
    * to avoid leaking the previous string.
    *
    * @see task_set_error
    * @see task_free_error
    */
   char *error;

   /**
    * Called to update a task's \c progress,
    * or to update some view layer (e.g. an on-screen display)
    * about the task's progress.
    *
    * Skipped if \c NULL or if \c mute is set.
    *
    * @param task The task whose progress is being updated or reported.
    * @see progress
    */
   void (*progress_cb)(retro_task_t*);

   /**
    * Human-readable description of this task.
    * May be \c NULL,
    * but if not then it will be disposed of by the task system with \c free()
    * upon this task's completion.
    *
    * Can be modified or replaced at any time, but \c task_set_title
    * does \em not free the previous value: callers must call
    * \c task_free_title first to avoid leaking the prior title.
    *
    * @see strdup
    * @see task_set_title
    * @see task_free_title
    */
   char *title;

   /**
    * Pointer to arbitrary data, intended for use by a frontend
    * (for example, to associate a sticky notification with a task).
    *
    * This should be cleaned up within \c cleanup if necessary.
    * Cores may use this for any purpose.
    */
   void *frontend_userdata;

   /**
    * What the frontend last showed of the task, kept by whoever owns
    * \c frontend_userdata so an unchanged task costs it nothing: the
    * key it showed it under, task_get_text_gen() at the time, a
    * generation of its own, and progress and flags packed into one
    * word.  The task system only zeroes them.
    */
   uintptr_t frontend_shown_key;
   unsigned frontend_shown_text_gen;
   unsigned frontend_shown_epoch;
   unsigned frontend_shown_state;

   /**
    * @private Pointer to the next task in the queue.
    * Do not touch this; it is managed by the task system.
    */
   retro_task_t *next;

   /** @private The threaded runner's list of every task from its push
    * until it is retired, which find() walks from any thread; and the
    * title and error as other threads are to read them, published by
    * the setters while the handler owns the fields themselves. */
#ifdef RETRO_ATOMIC_HAS_PTR
   retro_atomic_ptr_t live_next;
   retro_atomic_ptr_t title_shown;
   retro_atomic_ptr_t error_shown;
#else
   void *live_next;
   void *title_shown;
   void *error_shown;
#endif

   /** @private Bumped after each publication of title_shown or
    * error_shown; see task_get_text_gen(). */
   retro_atomic_int_t text_gen;

   /**
    * Indicates the current progress of the task.
    *
    * -1 means the task is indefinite or not measured,
    * 0-100 is a percentage of the task's completion.
    *
    * Set by the caller. Atomic: once the task is pushed, use
    * task_set_progress / task_get_progress.
    *
    * @see progress_cb
    */
   retro_atomic_int_t progress;

   /**
    * A unique identifier assigned to a task when it's created.
    * Set by the task system.
    */
   uint32_t ident;

   /**
    * The type of task this is.
    * Set by the caller.
    */
   enum task_type type;
   enum task_style style;

   /**
    * \c retro_task_flags. Atomic: once the task is pushed, use
    * task_set_flags / task_get_flags.
    */
   retro_atomic_int_t flags;

   /** @private Owned by the threaded runner: whether the task is done
    * and waits to be retired, a wake it has yet to act on, and on GCD
    * whether its handler runs and deinit has let go of it. */
   retro_atomic_int_t qstate;
   retro_atomic_int_t wake;
   retro_atomic_int_t run;

   /**
    * With \c RETRO_TASK_FLG_PARALLEL: how many extra workers the task
    * needs.  Its push starts as many as are missing, at most 8 in all,
    * to be shared with every other parallel task until
    * task_queue_deinit(); 0, the default, needs no more than
    * task_queue_set_parallel_workers() asked for.  Ignored without the
    * flag, by the unthreaded runner and by GCD.  Set by the pusher
    * before \c task_queue_push and not changed after.
    */
   unsigned parallel_workers;

   /**
    * Parked: \c when is a horizon from task_queue_park(), not a start
    * time the caller set, so waits on the queue still count the task
    * as running.  Woken: task_queue_wake() named the task since its
    * handler was last picked up.  Owned by the task queue, read and
    * written under its running lock.
    */
   bool parked;
   bool woken;
   /**
    * A worker is in its handler; no other worker takes it.  Owned by the
    * task queue, read and written under its running lock.
    */
   bool busy;

   /** @private Predecessor cached by the checking thread only.
    * NULL also covers a task whose predecessor is not yet known. */
   retro_task_t *live_prev;
};

/**
 * Parameters for \c task_queue_find.
 *
 * @see task_queue_find
 */
typedef struct task_finder_data
{
   /**
    * Predicate to call for each task.
    * Must not be \c NULL.
    *
    * @param task The task to query.
    * @param userdata \c userdata from this struct.
    * @return \c true if this task matches the search criteria,
    * at which point \c task_queue_find will stop searching and return \c true.
    */
   retro_task_finder_t func;

   /**
    * Pointer to arbitrary data.
    * Passed directly to \c func.
    * May be \c NULL.
    */
   void *userdata;
} task_finder_data_t;

/**
 * Contains the result of a call to \c task_retriever_data::func.
 * Implemented as an intrusive singly-linked list.
 */
typedef struct task_retriever_info
{
   /**
    * The next item in the result list,
    * or \c NULL if this is the last one.
    */
   struct task_retriever_info *next;

   /**
    * Arbitrary data returned by \c func.
    * Can be anything, but should be a simple \c struct
    * so that it can be freed by \c task_queue_retriever_info_free.
    */
   void *data;
} task_retriever_info_t;

/**
 * Parameters for \c task_queue_retrieve.
 *
 * @see task_queue_retrieve
 */
typedef struct task_retriever_data
{
   /**
    * Contains the result of each call to \c func that returned \c true.
    * Should be initialized to \c NULL.
    * Will remain \c NULL after \c task_queue_retrieve if no tasks matched.
    * Must be freed by \c task_queue_retriever_info_free.
    * @see task_queue_retriever_info_free
    */
   task_retriever_info_t *list;

   /**
    * The handler to compare against.
    * Only tasks with this handler will be considered for retrieval.
    * Must not be \c NULL.
    */
   retro_task_handler_t handler;

   /**
    * The predicate that determines if the given task will be retrieved.
    * Must not be \c NULL.
    *
    * @param task[in] The task to query.
    * @param data[out] Arbitrary data that the retriever should return.
    * Allocated by the task queue based on \c element_size.
    * @return \c true if \c data should be appended to \c list.
    */
   retro_task_retriever_t func;

   /**
    * The size of the output that \c func may write to.
    * Must not be zero.
    */
   size_t element_size;
} task_retriever_data_t;

/**
 * Returns the next item in the result list.
 * Here's a usage example, assuming that \c results is used to store strings:
 *
 * @code{.c}
 * void print_results(task_retriever_info_t *results)
 * {
 *    char* text = NULL;
 *    task_retriever_info_t *current = results;
 *    while (text = task_queue_retriever_info_next(&current))
 *    {
 *       printf("%s\n", text);
 *    }
 * }
 * @endcode
 *
 * @param link Pointer to the first element in the result list.
 * Must not be \c NULL.
 * @return The next item in the result list.
 */
void *task_queue_retriever_info_next(task_retriever_info_t **link);

/**
 * Frees the result of a call to \c task_queue_retrieve.
 * @param list The result list to free.
 * May be \c NULL, in which case this function does nothing.
 * The list, its nodes, and its elements will all be freed.
 *
 * Each node owns its inline result. Release any resources held inside
 * a result before this call, but do not free the result separately.
 */
void task_queue_retriever_info_free(task_retriever_info_t *list);

/**
 * Cancels the provided task.
 * The task should finish its work as soon as possible afterward.
 * Only on the thread that drives the queue or from a handler the queue
 * runs: from another thread, use task_queue_cancel_ident().
 *
 * @param task The task to cancel.
 * @see task_set_cancelled
 */
void task_queue_cancel_task(void *task);

/**
 * task_queue_cancel_ident:
 * @ident : The task::ident of the task to cancel.
 *
 * Cancels a running task as task_queue_cancel_task() does, or one
 * pushed from another thread and still held for the next gather,
 * which then retires it cancelled without running it; its callback
 * still runs.  Does nothing for a task that is no longer running.
 * Safe from any thread where the platform has lock-free atomics;
 * elsewhere, only where task_queue_cancel_task() is.  From a handler
 * on the unthreaded queue it misses, as task_queue_find() does, the
 * tasks that the check running that handler has taken off the queue.
 * From another thread, while the queue switches, while it is
 * unthreaded, or while pushes from other threads are held, the cancel
 * is made at the next gather.
 *
 * @return \c false only when such a cancel could not be recorded.
 */
bool task_queue_cancel_ident(uint32_t ident);

/**
 * task_queue_park:
 * @task         : The task whose handler is running; called from it.
 * @horizon_usec : The longest the task may wait before its handler
 *                 runs again.
 *
 * For a handler returning unfinished because it waits on something -
 * another task's callback, a thread, a device - rather than because
 * its work is cut into slices.  The handler is not run again until
 * task_queue_wake() names the task, the task is cancelled, or
 * @horizon_usec passes.  The horizon is a watchdog; whatever ends the
 * wait should wake the task.  The unthreaded queue, which runs a
 * handler once per check, ignores it.
 */
void task_queue_park(retro_task_t *task, retro_time_t horizon_usec);

/**
 * task_queue_wake:
 * @ident : The task::ident of the task to wake.
 *
 * Runs a parked task's handler again as soon as the queue can.  Safe
 * from any thread, and does nothing for a task that is not parked or
 * is no longer running.  A wake that arrives while the handler is
 * running cancels the park that pass asks for, so a waker publishes
 * whatever the handler checks first and wakes after.  A switch between
 * the threaded and the unthreaded queue ends every park, unless it
 * leaves a stuck handler behind.  A wake from another thread that meets
 * the switch is dropped, and one already in flight puts the switch off
 * to the next task_queue_check().
 */
void task_queue_wake(uint32_t ident);

typedef struct task_progress_snapshot
{
   char *title;
   char *error;
   uint8_t flags;
   int8_t progress;
   /* Byte count, or UINT16_MAX when the title needs measuring. */
   uint16_t title_len;
} task_progress_snapshot_t;

/* Copies display properties, the strings under their lock. The flags
 * are read first, so a snapshot that shows a finished task has the
 * error that task set before finishing. The caller must keep the
 * task alive during this call and free the snapshot's title and error.
 * On allocation failure returns false with both strings set to NULL;
 * flags and progress remain valid. */
bool task_get_progress_snapshot(const retro_task_t *task,
      task_progress_snapshot_t *snapshot);

/* As task_get_progress_snapshot(), but a title that fits may be
 * copied into caller storage. Keep that buffer alive while using the
 * snapshot. Free the title only if it differs from title_buf. The
 * error, if present, is always separately owned by the caller. */
bool task_get_progress_snapshot_buffered(const retro_task_t *task,
      task_progress_snapshot_t *snapshot, char *title_buf, size_t capacity);

/* A value that differs from the last one read whenever the task's
 * title or error may have changed since, so a frontend can skip
 * copying text it already has.  Read it before the snapshot: a change
 * that lands in between is then seen again on the next read, at worst
 * copying the same text twice.  Where the strings are not published
 * through the setters (the runner without lock-free atomics) every
 * read differs, and every snapshot copies as before. */
unsigned task_get_text_gen(const retro_task_t *task);

void task_set_flags(retro_task_t *task, uint8_t flags, bool set);

/**
 * Sets \c task::error to the given value.
 * Thread-safe if the task queue is threaded.
 *
 * Ownership of \c error transfers to the task; the task system
 * will \c free() it when the task completes (or via
 * \c task_free_error).  \c error must therefore point to memory
 * obtained via \c malloc / \c strdup / similar -- string
 * literals or stack buffers will cause an invalid free later.
 *
 * @warning This does \em not free the previous error message.
 * When replacing an already-set error, callers \em must call
 * \c task_free_error first to avoid a leak:
 * @code
 *    task_free_error(task);
 *    task_set_error(task, strdup("New error"));
 * @endcode
 * Alternatively, guard with \c task_get_error so the second
 * \c task_set_error is skipped when an error is already set.
 *
 * @param task The task to modify.
 * Behavior is undefined if \c NULL.
 * @param error The error message to set.
 * @see retro_task::error
 * @see task_free_error
 */
void task_set_error(retro_task_t *task, char *error);

/**
 * Sets \c task::progress to the given value.
 * Thread-safe if the task queue is threaded.
 *
 * @param task The task to modify.
 * Behavior is undefined if \c NULL.
 * @param progress The progress value to set.
 * @see retro_task::progress
 */
void task_set_progress(retro_task_t *task, int8_t progress);

/**
 * Sets \c task::title to the given value.
 * Thread-safe if the task queue is threaded.
 *
 * Ownership of \c title transfers to the task; the task system
 * will \c free() it when the task completes (or via
 * \c task_free_title).  \c title must therefore point to memory
 * obtained via \c malloc / \c strdup / similar -- string
 * literals or stack buffers will cause an invalid free later.
 *
 * @warning This does \em not free the previous title.  When
 * replacing an already-set title, callers \em must call
 * \c task_free_title first to avoid a leak:
 * @code
 *    task_free_title(task);
 *    task_set_title(task, strdup("New title"));
 * @endcode
 *
 * @param task The task to modify.
 * Behavior is undefined if \c NULL.
 * @param title The title to set.
 * @see retro_task::title
 * @see task_free_title
 */
void task_set_title(retro_task_t *task, char *title);

/**
 * Sets \c task::data to the given value.
 * Thread-safe if the task queue is threaded.
 *
 * @param task The task to modify.
 * Behavior is undefined if \c NULL.
 * @param data The data to set.
 * @see retro_task::data
 */
void task_set_data(retro_task_t *task, void *data);

/**
 * Frees the \c task's title, if any.
 * Thread-safe if the task queue is threaded.
 *
 * @param task The task to modify.
 * @see task_set_title
 */
void task_free_title(retro_task_t *task);

/**
 * Frees the \c task's error message, if any.
 * Thread-safe if the task queue is threaded.
 *
 * @param task The task to modify.
 * @see task_set_error
 */
void task_free_error(retro_task_t *task);

/**
 * Returns \c task::error.
 * Thread-safe if the task queue is threaded.
 *
 * @param task The task to query.
 * Behavior is undefined if \c NULL.
 * @return The value of \c task::error.
 * @see retro_task::error
 */
char* task_get_error(retro_task_t *task);

/**
 * Returns \c task::progress.
 * Thread-safe if the task queue is threaded.
 *
 * @param task The task to query.
 * Behavior is undefined if \c NULL.
 * @return The value of \c task::progress.
 * @see retro_task::progress
 */
int8_t task_get_progress(retro_task_t *task);

/**
 * Returns \c task::title.
 * Thread-safe if the task queue is threaded.
 *
 * @param task The task to query.
 * Behavior is undefined if \c NULL.
 * @return The value of \c task::title.
 * @see retro_task::title
 */
char* task_get_title(retro_task_t *task);

/**
 * Returns \c task::data.
 * Thread-safe if the task queue is threaded.
 *
 * @param task The task to query.
 * Behavior is undefined if \c NULL.
 * @return The value of \c task::data.
 * @see retro_task::data
 */
void* task_get_data(retro_task_t *task);

/**
 * Returns whether the task queue is running
 * on the same thread that called \c task_queue_init.
 *
 * @return \c true if the caller is running
 * on the same thread that called \c task_queue_init.
 */
bool task_is_on_main_thread(void);

/**
 * Ensures that the task queue is in threaded mode.
 *
 * Next time \c retro_task_queue_check is called,
 * the task queue will be recreated with threading enabled.
 * Existing tasks will continue to run on the new thread.
 */
void task_queue_set_threaded(void);

/**
 * Ensures that the task queue is not in threaded mode.
 *
 * Next time \c retro_task_queue_check is called,
 * the task queue will be recreated with threading disabled.
 * Existing tasks will continue to run on whichever thread updates the queue.
 *
 * @see task_queue_set_threaded
 * @see task_queue_is_threaded
 */
void task_queue_unset_threaded(void);

/**
 * Returns whether the task queue is running in threaded mode.
 *
 * @return \c true if the task queue is running its tasks on a separate thread.
 */
bool task_queue_is_threaded(void);

/**
 * Asks that the task worker thread, once spawned, be placed on the
 * fast cores of a mixed-core processor (see sthread_prefer_fast_cores).
 * Takes effect at the next task_queue_init(); a worker already running
 * is not moved. Off by default. No effect where the queue runs on the
 * caller's thread or on GCD.
 */
void task_queue_set_prefer_fast_cores(bool prefer);

/**
 * How many extra workers the threaded runner starts for
 * RETRO_TASK_FLG_PARALLEL tasks, beside the one worker every task runs
 * on; at most 8.  They start the first time such a task is pushed after
 * a task_queue_init(), and stop at task_queue_deinit().  A task whose
 * \c parallel_workers asks for more starts the rest; the extra workers
 * only grow until the deinit, a lower number here stopping none.  None
 * by default: a parallel task then runs on the one worker like any
 * other.  The frontend sizes it to the machine; the queue reads no core
 * count.  No effect on the GCD runner, whose concurrency is the
 * system's.
 */
void task_queue_set_parallel_workers(unsigned count);

/**
 * Calls the function given in \c find_data for each task
 * until it returns \c true for one of them,
 * or until all tasks have been searched.
 *
 * On the thread that drives the queue it also sees tasks pushed from
 * other threads and held for the next gather.  From a thread other
 * than that one and the queue's own, it never sees held pushes, and it
 * reports \c false unless the queue is threaded with no switch under
 * way.  Such a find can miss a task, its own thread's held push
 * included, so a push it guards against may be made twice.
 *
 * A task is found until its callback has run, on every runner.  From a
 * handler or callback on the unthreaded queue it misses the tasks that
 * check has taken off the queue.
 *
 * @param find_data Parameters for the search.
 * Behavior is undefined if \c NULL.
 * @return \c true if \c find_data::func returned \c true for any task.
 * @see task_finder_data_t
 */
bool task_queue_find(task_finder_data_t *find_data);

/**
 * Retrieves arbitrary data from every task
 * whose handler matches \c data::handler.
 *
 * @param data[in, out] Parameters for retrieving data from the task queue,
 * including the results themselves.
 * Behavior is undefined if \c NULL.
 * @see task_retriever_data_t
 */
void task_queue_retrieve(task_retriever_data_t *data);

 /**
  * Runs each task.
  * If a task is finished or cancelled,
  * its callback and cleanup handler will be called.
  * Afterwards, the task will be deallocated.
  * If used in a core, generally called in \c retro_run
  * and just before \c task_queue_deinit.
  * @warning This must only be called from the main thread.
  */
void task_queue_check(void);

uint8_t task_get_flags(retro_task_t *task);

/**
 * Schedules a task to start running.
 * If \c task::when is 0, it will start as soon as possible.
 *
 * Tasks with the same \c task::when value
 * will be executed in the order they were scheduled.
 *
 * Where the platform has lock-free atomics, a push from a thread other
 * than the one that drives the queue, made while the queue switches
 * between threaded and unthreaded, while it is unthreaded, or while
 * earlier held pushes still wait, is held for the next gather, by
 * task_queue_check(), a wait or a reset, and returns true. A thread's
 * pushes start in the order it made them. A \c TASK_TYPE_BLOCKING task
 * refused there is cancelled, and its callback still runs. Elsewhere
 * such a push goes straight in, as one from the thread that drives the
 * queue does.
 *
 * @param task The task to schedule.
 * @return \c true unless \c task's type is \c TASK_TYPE_BLOCKING
 * and there's already a blocking task in the queue.
 */
bool task_queue_push(retro_task_t *task);

/**
 * Block until all active (i.e. current time > \c task::when) tasks have finished,
 * or until the given function returns \c false.
 * A held push counts as active.
 * If a scheduled task's \c when is passed while within this function,
 * it will start executing.
 *
 * Must only be called from the main thread.
 *
 * @param cond Function to call after all tasks in the queue have executed
 * (i.e. once per pass over the task queue).
 * May be \c NULL, in which case the task queue will wait unconditionally.
 * @param data Pointer to arbitrary data, passed directly into \c cond.
 * May be \c NULL.
 * @see retro_task_condition_fn_t
 * @see task_queue_deinit
 * @see task_queue_reset
 * @warning Passing \c NULL to \c cond is strongly discouraged.
 * If you use tasks that run indefinitely
 * (e.g. for the lifetime of the core),
 * you will need a way to stop these tasks externally;
 * otherwise, you risk the frontend and core freezing.
 */
void task_queue_wait(retro_task_condition_fn_t cond, void* data);

/**
 * task_queue_wait_timeout:
 * @cond              : Condition to keep waiting on; waiting ends when
 *                      it returns false, as with task_queue_wait().
 * @data              : Userdata passed to @cond.
 * @timeout_usec      : Upper bound on the wait, in microseconds.
 *
 * As task_queue_wait(), but gives up after @timeout_usec rather than
 * waiting indefinitely.  For waits that depend on something outside
 * the machine - a network round trip, say - where "never" is a
 * reachable outcome and hanging the frontend is not an acceptable
 * response to it.
 *
 * @return true when @cond is no longer satisfied, i.e. the thing
 * being waited for finished; false when the timeout was reached with
 * @cond still true, so the caller must handle not having it.
 */
bool task_queue_wait_timeout(retro_task_condition_fn_t cond, void *data,
      retro_time_t timeout_usec);

/**
 * Marks all tasks in the queue as cancelled,
 * held pushes included.
 *
 * The tasks won't immediately be terminated;
 * each task may finish its work,
 * but must do so as quickly as possible.
 *
 * Must only be called from the main thread.
 *
 * @see task_queue_wait
 * @see task_queue_deinit
 * @see task_set_finished
 * @see task_get_cancelled
 */
void task_queue_reset(void);

/**
 * Deinitializes the task system.
 *
 * Cancels held for the next gather are applied;
 * held pushes stay held for the next runner.
 * No task callback runs here.
 * No other thread may be inside a task_queue call.
 * Outstanding tasks will not be cleaned up;
 * if the intent is to finish the core or frontend's work,
 * then all tasks must be finished before calling this function.
 * May be safely called multiple times in a row,
 * but only from the main thread.
 * @see task_queue_wait
 * @see task_queue_reset
 */
void task_queue_deinit(void);

/**
 * Initializes the task system with the provided parameters.
 * Must be called before any other task_queue_* function,
 * and must only be called from the main thread.
 *
 * @param threaded \c true if tasks should run on a separate thread,
 * \c false if they should remain on the calling thread.
 * All tasks run in sequence on a single thread.
 * If you want to scale a task to multiple threads,
 * you must do so within the task itself.
 * @param msg_push The task system will call this function to output messages.
 * If \c NULL, no messages will be output.
 * @note Calling this function while the task system is already initialized
 * will reinitialize it with the new parameters,
 * but it will not reset the task queue;
 * all existing tasks will continue to run
 * when the queue is updated.
 * @see task_queue_deinit
 * @see retro_task_queue_msg_t
 */
void task_queue_init(bool threaded, retro_task_queue_msg_t msg_push);

/**
 * Bounds what one task_queue_check() may do on the calling thread,
 * which is the thread that also drives the frame loop.
 *
 * Retirement: finished tasks are retired (progress push, callback,
 * cleanup, free) on the checking thread, and a burst of completions -
 * a thumbnail scan, a bulk download - used to retire in one call
 * however long the callbacks took. With a budget, a check retires at
 * least one task, then stops once @retire_max tasks or @retire_usec
 * microseconds have gone by; the rest stay queued, still findable,
 * for the next check. On the lock-free runner a reader can delay
 * cleanup past retirement. Once safe, those cleanups get a separate
 * allowance with the same limits. While a backlog remains, each check
 * retires at most one new task. Waits drain eligible cleanups in full.
 *
 * The handler budget applies to handlers on the checking thread:
 * all handlers on the unthreaded queue and RETRO_TASK_FLG_MAIN_THREAD
 * handlers on the threaded queue. A check runs at least one due
 * handler, then stops once @handler_usec has elapsed. Unvisited ready
 * tasks go ahead of those that yielded, so a busy queue rotates.
 * Worker handlers are outside this budget.
 *
 * Zero for any bound means unbounded, which is the default and the
 * behaviour before budgets existed.
 *
 * task_queue_wait() and task_queue_wait_timeout() loop on the check,
 * so a budget slows a blocking wait but never changes what it waits
 * for.
 */
void task_queue_set_budget(retro_time_t retire_usec, unsigned retire_max,
      retro_time_t handler_usec);

/**
 * Called when a task handler occupies the calling thread for longer
 * than the configured budget.
 *
 * @param task The task whose handler ran long.
 * @param usec How long the handler call took, in microseconds.
 * @see task_queue_set_slow_handler_cb
 */
typedef void (*retro_task_slow_handler_t)(retro_task_t *task,
      retro_time_t usec);

/**
 * Report task handlers that occupy the calling thread too long.
 *
 * This measures every handler that runs on the thread calling
 * task_queue_check() - the frame loop's thread: all of them on the
 * unthreaded queue, and the RETRO_TASK_FLG_MAIN_THREAD ones on the
 * threaded queue.  There, a handler that does not return within a
 * frame's worth of time is a visible stall, and the queue is the
 * only place that can attribute one to a specific task.  Handlers
 * on the worker are not measured: taking a long time there is the
 * point.
 *
 * @param cb Called for each handler invocation exceeding
 * \c budget_usec, or \c NULL to disable the check (the default -
 * with no callback registered, no clock is read).
 * @param budget_usec Threshold in microseconds; values below 1
 * are treated as 1.
 */
void task_queue_set_slow_handler_cb(retro_task_slow_handler_t cb,
      retro_time_t budget_usec);

/**
 * Allocates and initializes a new task.
 * Deallocated by the task queue after it finishes executing.
 *
 * @returns Pointer to a newly allocated task,
 * or \c NULL if allocation fails.
 */
retro_task_t *task_init(void);

/**
 * Like \c task_init, with \c state_size uninitialized bytes immediately
 * after the task. The state pointer is NULL for zero bytes. Use only for
 * types whose alignment requirement does not exceed that of retro_task_t.
 * Initialize state before pushing. Cleanup must release any resources it
 * owns, but must never free or reallocate the trailing storage itself.
 * Returns NULL on size overflow or allocation failure.
 */
retro_task_t *task_init_with_state(size_t state_size);

RETRO_END_DECLS

#endif
