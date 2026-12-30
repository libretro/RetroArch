/*  RetroArch - A frontend for libretro.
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

#include <stdlib.h>
#include <string.h>

#include <features/features_cpu.h>
#include <queues/task_queue.h>
#include <retro_atomic.h>
#include <retro_timers.h>

/* The worker hands calls and results over on lock-free stacks. */
#if defined(HAVE_THREADS) && defined(RETRO_ATOMIC_HAS_PTR)
#define CLOUD_SYNC_ASYNC
#include <queues/mpsc_stack.h>
#include <rthreads/rthreads.h>
#include <rthreads/retro_eventcount.h>
#endif

#include "cloud_sync_driver.h"
#include "../list_special.h"
#include "../retroarch.h"
#include "../tasks/tasks_internal.h"
#include "../verbosity.h"

static cloud_sync_driver_t cloud_sync_null = {
   NULL,  /* sync_begin */
   NULL,  /* sync_end */
   NULL,  /* read */
   NULL,  /* update */
   NULL,  /* free */
   "null", /* ident */
   0      /* flags */
};

const cloud_sync_driver_t *cloud_sync_drivers[] = {
   &cloud_sync_webdav,
#ifdef HAVE_SSL
   &cloud_sync_google_drive,
#endif
#ifdef HAVE_S3
   &cloud_sync_s3,
#endif
#ifdef HAVE_ICLOUD
   &cloud_sync_icloud,
#endif
#ifdef HAVE_ICLOUD_DRIVE
   &cloud_sync_icloud_drive,
#endif
#ifdef HAVE_SMBCLIENT
   &cloud_sync_smb,
#endif
#ifdef HAVE_NFSCLIENT
   &cloud_sync_nfs,
#endif
   &cloud_sync_null,
   NULL
};

static cloud_sync_driver_state_t cloud_sync_driver_st = {0};
/* The sync's own, whichever is selected while it runs */
static const cloud_sync_driver_t *cloud_sync_captured;

cloud_sync_driver_state_t *cloud_sync_state_get_ptr(void)
{
   return &cloud_sync_driver_st;
}

/**
 * config_get_cloud_sync_driver_options:
 *
 * Get an enumerated list of all cloud sync driver names, separated by '|'.
 *
 * @return string listing of all cloud sync driver names, separated by '|'.
 **/
const char* config_get_cloud_sync_driver_options(void)
{
   return char_list_new_special(STRING_LIST_CLOUD_SYNC_DRIVERS, NULL);
}

void cloud_sync_find_driver(const char *cloud_sync_driver,
      const char *prefix, bool verbosity_enabled)
{
   cloud_sync_driver_state_t
      *cloud_sync_st              = &cloud_sync_driver_st;
   int i                        = (int)driver_find_index(
         "cloud_sync_driver", cloud_sync_driver);

   if (i >= 0)
      cloud_sync_st->driver       = (const cloud_sync_driver_t*)
         cloud_sync_drivers[i];
   else
   {
      if (verbosity_enabled && cloud_sync_driver[0])
      {
         unsigned d;
         RARCH_ERR("Couldn't find any %s named \"%s\"\n", prefix,
               cloud_sync_driver);

         RARCH_LOG_OUTPUT("Available %ss are:\n", prefix);
         for (d = 0; cloud_sync_drivers[d]; d++)
            RARCH_LOG_OUTPUT("\t%s\n", cloud_sync_drivers[d]->ident);

         RARCH_WARN("Going to default to null...\n");
      }

      i = (int)driver_find_index("cloud_sync_driver", "null");
      cloud_sync_st->driver = (const cloud_sync_driver_t*)cloud_sync_drivers[i];
   }
}

#ifdef CLOUD_SYNC_ASYNC
/* A blocking driver's calls go to one worker thread per sync, which
 * runs them in the order they were made; the caller gets true at once
 * and its handler runs from cloud_sync_poll() on its own thread, so a
 * slow or absent server never holds up the thread driving the sync -
 * the frame loop itself when Threaded Tasks is off. The worker leaves
 * once the sync ends (END done, or BEGIN failed) and nothing is
 * queued. */
enum cloud_sync_op_type
{
   CLOUD_SYNC_OP_BEGIN = 0,
   CLOUD_SYNC_OP_END,
   CLOUD_SYNC_OP_READ,
   CLOUD_SYNC_OP_UPDATE,
   CLOUD_SYNC_OP_FREE,
   CLOUD_SYNC_OP_LIST
};

#define CLOUD_SYNC_OP_FLG_DONE    (1 << 0) /* the driver called back */
#define CLOUD_SYNC_OP_FLG_SUCCESS (1 << 1)
#define CLOUD_SYNC_OP_FLG_PATH    (1 << 2) /* ... with a path */

/* One allocation: the strings follow the struct. */
typedef struct cloud_sync_op
{
   mpsc_stack_node_t             node;  /* first: the stacks hold ops */
   const cloud_sync_driver_t    *driver;
   cloud_sync_complete_handler_t cb;
   void                         *user_data;
   RFILE                        *file;  /* UPDATE's file; then the result's */
   cloud_sync_version_t         *version; /* the caller's, but for BEGIN and END */
   char                         *path;  /* NULL for BEGIN and END */
   char                         *local; /* READ's local file */
   unsigned                      flags;
   int                           gen;   /* cloud_sync_async.gen when made */
   int                           type;
} cloud_sync_op_t;

static struct
{
   retro_eventcount_t wake;    /* the worker parks here */
   retro_eventcount_t idle;    /* cloud_sync_deinit() waits here */
   mpsc_stack_t       queue;   /* calls, for the worker */
   mpsc_stack_t       done;    /* results, for cloud_sync_poll */
   cloud_sync_op_t   *ready;   /* the poller's, oldest first */
   /* Moved on by cloud_sync_deinit(): a call from before it is dropped,
    * and the result of one still running is the worker's to dispose
    * of. */
   retro_atomic_int_t gen;
   retro_atomic_int_t worker;  /* a worker thread is running */
   retro_atomic_int_t poller;  /* task::ident of the poller */
   int                call;    /* the worker's: gen of the call it runs */
   bool               inited;  /* made on the calling thread */
} cloud_sync_async;

static void cloud_sync_op_capture(void *user_data, const char *path,
      bool success, RFILE *file)
{
   cloud_sync_op_t *op = (cloud_sync_op_t*)user_data;
   op->flags |= CLOUD_SYNC_OP_FLG_DONE;
   if (success)
      op->flags |= CLOUD_SYNC_OP_FLG_SUCCESS;
   if (path)
      op->flags |= CLOUD_SYNC_OP_FLG_PATH;
   op->file   = file;
}

static void cloud_sync_op_run(cloud_sync_op_t *op)
{
   const cloud_sync_driver_t *driver = op->driver;
   switch (op->type)
   {
      case CLOUD_SYNC_OP_BEGIN:
         driver->cloud_sync_begin(cloud_sync_op_capture, op);
         break;
      case CLOUD_SYNC_OP_END:
         driver->cloud_sync_end(cloud_sync_op_capture, op);
         break;
      case CLOUD_SYNC_OP_READ:
         driver->cloud_sync_read(op->path, op->local, op->version,
               cloud_sync_op_capture, op);
         break;
      case CLOUD_SYNC_OP_UPDATE:
         driver->cloud_sync_update(op->path, op->file, op->version,
               cloud_sync_op_capture, op);
         break;
      case CLOUD_SYNC_OP_FREE:
         driver->cloud_sync_free(op->path, op->version, cloud_sync_op_capture, op);
         break;
      case CLOUD_SYNC_OP_LIST:
         driver->cloud_sync_list(op->local, cloud_sync_op_capture, op);
         break;
   }
   /* A call that never called back failed; an upload's file goes back
    * to the handler, which closes it. */
   if (!(op->flags & CLOUD_SYNC_OP_FLG_DONE))
   {
      op->flags = CLOUD_SYNC_OP_FLG_DONE;
      if (op->type != CLOUD_SYNC_OP_UPDATE)
         op->file = NULL;
   }
}

static void cloud_sync_op_drop(cloud_sync_op_t *op)
{
   if (op->file)
      filestream_close(op->file);
   free(op);
}

static void cloud_sync_op_list_free(mpsc_stack_node_t *node)
{
   while (node)
   {
      mpsc_stack_node_t *next = node->next;
      cloud_sync_op_drop((cloud_sync_op_t*)node);
      node = next;
   }
}

/* Where the worker decides to leave; the async test queues a call
 * there. */
#ifdef CLOUD_SYNC_TEST_HOOKS
void cloud_sync_test_worker_leaving(void);
#define CLOUD_SYNC_WORKER_LEAVING() cloud_sync_test_worker_leaving()
#else
#define CLOUD_SYNC_WORKER_LEAVING() do { } while (0)
#endif

static bool cloud_sync_worker_has_work(int gen)
{
   return !mpsc_stack_empty(&cloud_sync_async.queue)
      || retro_atomic_load_acquire_int(&cloud_sync_async.gen) != gen;
}

static void cloud_sync_worker(void *data)
{
   mpsc_stack_node_t *calls = NULL; /* taken from the queue, oldest first */
   int                gen   = retro_atomic_load_acquire_int(
         &cloud_sync_async.gen);
   bool               ended = false;
   (void)data;

   for (;;)
   {
      cloud_sync_op_t *op;

      if (!calls)
         calls = mpsc_stack_reverse(mpsc_stack_drain(&cloud_sync_async.queue));
      if (!calls)
      {
         int key;
         if (ended || retro_atomic_load_acquire_int(&cloud_sync_async.gen) != gen)
         {
            /* Leaving: a call queued since the check above either sees
             * no worker and starts one, or is taken here. */
            CLOUD_SYNC_WORKER_LEAVING();
            retro_atomic_exchange_int(&cloud_sync_async.worker, 0);
            retro_atomic_thread_fence_seq_cst();
            if (     !mpsc_stack_empty(&cloud_sync_async.queue)
                  && retro_atomic_cas_int(&cloud_sync_async.worker, 0, 1))
               continue;
            retro_eventcount_notify(&cloud_sync_async.idle);
            return;
         }
         key = retro_eventcount_prepare_wait(&cloud_sync_async.wake);
         if (cloud_sync_worker_has_work(gen))
            retro_eventcount_cancel_wait(&cloud_sync_async.wake);
         else
            retro_eventcount_commit_wait(&cloud_sync_async.wake, key);
         continue;
      }

      op    = (cloud_sync_op_t*)calls;
      calls = calls->next;
      /* Queued before cloud_sync_deinit(): dropped, not run. */
      if (op->gen != retro_atomic_load_acquire_int(&cloud_sync_async.gen))
      {
         cloud_sync_op_drop(op);
         continue;
      }
      gen = cloud_sync_async.call = op->gen;
      cloud_sync_op_run(op);
      if (op->type == CLOUD_SYNC_OP_END)
         ended = true;
      else if (op->type == CLOUD_SYNC_OP_BEGIN)
         ended = !(op->flags & CLOUD_SYNC_OP_FLG_SUCCESS);

      /* Outlived the exit wait: nobody polls for it. One that slips
       * past this check is dropped by the poll. */
      if (op->gen != retro_atomic_load_acquire_int(&cloud_sync_async.gen))
         cloud_sync_op_drop(op);
      else
      {
         mpsc_stack_push(&cloud_sync_async.done, &op->node);
         task_queue_wake((uint32_t)retro_atomic_load_acquire_int(
                  &cloud_sync_async.poller));
      }
   }
}

/* Queues the call for the worker, starting one if none runs. False
 * when it could not be queued: nothing was called and @file is still
 * the caller's. */
static bool cloud_sync_op_push(const cloud_sync_driver_t *driver,
      int type, const char *path, const char *local, RFILE *file,
      cloud_sync_version_t *version,
      cloud_sync_complete_handler_t cb, void *user_data)
{
   size_t           plen  = path  ? strlen(path)  + 1 : 0;
   size_t           llen  = local ? strlen(local) + 1 : 0;
   cloud_sync_op_t *op;
   sthread_t       *thread;

   if (!cloud_sync_async.inited)
   {
      if (!retro_eventcount_init(&cloud_sync_async.wake))
         return false;
      if (!retro_eventcount_init(&cloud_sync_async.idle))
      {
         retro_eventcount_free(&cloud_sync_async.wake);
         return false;
      }
      mpsc_stack_init(&cloud_sync_async.queue);
      mpsc_stack_init(&cloud_sync_async.done);
      cloud_sync_async.inited = true;
   }
   if (!(op = (cloud_sync_op_t*)malloc(sizeof(*op) + plen + llen)))
      return false;
   op->driver    = driver;
   op->cb        = cb;
   op->user_data = user_data;
   op->file      = file;
   op->version   = version;
   op->path      = plen ? (char*)(op + 1)    : NULL;
   op->local     = llen ? (char*)(op + 1) + plen : NULL;
   op->flags     = 0;
   op->gen       = retro_atomic_load_acquire_int(&cloud_sync_async.gen);
   op->type      = type;
   if (plen)
      memcpy(op->path, path, plen);
   if (llen)
      memcpy(op->local, local, llen);

   mpsc_stack_push(&cloud_sync_async.queue, &op->node);
   /* Against the leaving worker's own: one of the two sees the other. */
   retro_atomic_thread_fence_seq_cst();
   if (!retro_atomic_cas_int(&cloud_sync_async.worker, 0, 1))
   {
      retro_eventcount_notify(&cloud_sync_async.wake);
      return true;
   }
   if ((thread = sthread_create(cloud_sync_worker, NULL)))
   {
      sthread_detach(thread);
      return true;
   }
   /* No worker ran, so the queue held only this call. */
   mpsc_stack_drain(&cloud_sync_async.queue);
   retro_atomic_exchange_int(&cloud_sync_async.worker, 0);
   free(op);
   return false;
}

static void cloud_sync_async_poll(cloud_sync_poll_budget_t within, void *budget)
{
   if (!cloud_sync_async.inited)
      return;

   /* The oldest result always runs; more only while @within allows. */
   for (;;)
   {
      cloud_sync_op_t *op;

      if (!cloud_sync_async.ready)
         cloud_sync_async.ready = (cloud_sync_op_t*)mpsc_stack_reverse(
               mpsc_stack_drain(&cloud_sync_async.done));
      if (!(op = cloud_sync_async.ready))
         return;
      cloud_sync_async.ready = (cloud_sync_op_t*)op->node.next;

      if (op->gen != retro_atomic_load_acquire_int(&cloud_sync_async.gen))
      {
         cloud_sync_op_drop(op);
         continue;
      }
      op->cb(op->user_data,
            (op->flags & CLOUD_SYNC_OP_FLG_PATH) ? op->path : NULL,
            (op->flags & CLOUD_SYNC_OP_FLG_SUCCESS) != 0, op->file);
      free(op);

      if (within && !within(budget, 0, 0))
         return;
   }
}

bool cloud_sync_wait(unsigned ms)
{
   retro_time_t left;
   retro_time_t until = cpu_features_get_time_usec() + (retro_time_t)ms * 1000;
   for (;;)
   {
      int key;
      if (retro_atomic_load_acquire_int(&cloud_sync_async.gen) != cloud_sync_async.call)
         return false;
      if ((left = until - cpu_features_get_time_usec()) <= 0)
         return true;
      key = retro_eventcount_prepare_wait(&cloud_sync_async.wake);
      if (retro_atomic_load_acquire_int(&cloud_sync_async.gen) != cloud_sync_async.call)
         retro_eventcount_cancel_wait(&cloud_sync_async.wake);
      else
         retro_eventcount_commit_wait_timeout(&cloud_sync_async.wake, key, (int64_t)left);
   }
}

void cloud_sync_wake_set(uint32_t ident)
{
   retro_atomic_store_release_int(&cloud_sync_async.poller, (int)ident);
}

static void cloud_sync_async_deinit(unsigned timeout_ms)
{
   retro_time_t deadline;

   if (!cloud_sync_async.inited)
      return;
   deadline = cpu_features_get_time_usec() + (retro_time_t)timeout_ms * 1000;

   /* Calls not started are dropped; the worker leaves after its own,
    * which it disposes of itself if it finishes past the wait. */
   retro_atomic_fetch_add_int(&cloud_sync_async.gen, 1);
   cloud_sync_op_list_free(mpsc_stack_drain(&cloud_sync_async.queue));
   retro_eventcount_notify(&cloud_sync_async.wake);
   while (retro_atomic_load_acquire_int(&cloud_sync_async.worker))
   {
      retro_time_t left;
      int          key = retro_eventcount_prepare_wait(&cloud_sync_async.idle);
      if (!retro_atomic_load_acquire_int(&cloud_sync_async.worker))
      {
         retro_eventcount_cancel_wait(&cloud_sync_async.idle);
         break;
      }
      if ((left = deadline - cpu_features_get_time_usec()) <= 0)
      {
         retro_eventcount_cancel_wait(&cloud_sync_async.idle);
         break;
      }
      retro_eventcount_commit_wait_timeout(&cloud_sync_async.idle, key,
            (int64_t)left);
   }
   cloud_sync_op_list_free((mpsc_stack_node_t*)cloud_sync_async.ready);
   cloud_sync_async.ready = NULL;
   cloud_sync_op_list_free(mpsc_stack_drain(&cloud_sync_async.done));
}

#define CLOUD_SYNC_BLOCKING(driver) \
   ((driver)->flags & CLOUD_SYNC_DRIVER_FLG_BLOCKING)
#else
void cloud_sync_wake_set(uint32_t ident) { (void)ident; }
bool cloud_sync_wait(unsigned ms)
{
   retro_sleep(ms);
   return true;
}
#endif

void cloud_sync_capture(void)
{
   const cloud_sync_driver_t *driver = cloud_sync_state_get_ptr()->driver;
   cloud_sync_captured               = driver;
   if (driver && driver->cloud_sync_capture)
      driver->cloud_sync_capture();
}

/* A server that went silent, by the word of a driver that tells
 * (CLOUD_SYNC_DRIVER_FLG_TELLS): each call to it would wait as long as the
 * one before. Those that failed for it are held, and what is called for
 * next with them, while one at a time is made again to see whether the
 * server is back. Then all are, and the sync goes on; or it is not, and
 * the files are left for the next sync. The manifest is still asked for
 * then: it may be one of the files that the server cannot take. */
#ifndef CLOUD_SYNC_HOLD_USEC
#define CLOUD_SYNC_HOLD_USEC  ((retro_time_t)30 * 1000000)
#define CLOUD_SYNC_AGAIN_USEC ((retro_time_t)2 * 1000000)
#endif

enum cloud_sync_server_state
{
   CLOUD_SYNC_ANSWERS = 0,
   CLOUD_SYNC_HOLDS,
   CLOUD_SYNC_NO_FILES,
   CLOUD_SYNC_NOTHING
};

enum cloud_sync_call_type
{
   CLOUD_SYNC_CALL_BEGIN = 0,
   CLOUD_SYNC_CALL_READ,
   CLOUD_SYNC_CALL_UPDATE,
   CLOUD_SYNC_CALL_FREE,
   CLOUD_SYNC_CALL_LIST
};

/* One allocation: the strings follow the struct. */
typedef struct cloud_sync_call
{
   struct cloud_sync_call       *next;
   const cloud_sync_driver_t    *driver;
   cloud_sync_complete_handler_t cb;
   void                         *user_data;
   RFILE                        *file;     /* UPDATE's */
   cloud_sync_version_t         *version;
   char                         *path;     /* NULL for BEGIN and LIST */
   char                         *local;    /* READ's and LIST's file */
   retro_time_t                  since;    /* the first time it had no answer */
   cloud_sync_version_t          asked;    /* *version as it was handed over */
   enum cloud_sync_call_type     type;
   unsigned                      tries;
   bool                          manifest;
   bool                          probe;    /* made to see if there is an answer */
   bool                          again;    /* made again after there was one */
} cloud_sync_call_t;

/* The thread's that drives the sync, as the drivers' handlers are */
static struct
{
   cloud_sync_call_t           *held;
   retro_time_t                 since;     /* silent */
   retro_time_t                 next_at;   /* the next probe */
   unsigned                     running;
   enum cloud_sync_server_state state;
   bool                         said;      /* silent, by the driver */
   bool                         heard;     /* in this sync */
   bool                         gone;      /* given up, and not heard since */
} cloud_sync_server;

/* A driver's that blocks: set on the worker */
static retro_atomic_int_t cloud_sync_server_now;

enum cloud_sync_server cloud_sync_server_status(void)
{
   if (cloud_sync_server.state == CLOUD_SYNC_HOLDS)
      return CLOUD_SYNC_SERVER_WAITS;
   if (cloud_sync_server.gone)
      return CLOUD_SYNC_SERVER_LOST;
   /* not given up on yet, but it takes its time */
   if (cloud_sync_server.running && task_http_quiet())
      return CLOUD_SYNC_SERVER_WAITS;
   return (enum cloud_sync_server)retro_atomic_load_acquire_int(
         &cloud_sync_server_now);
}

void cloud_sync_server_is(enum cloud_sync_server status)
{
   retro_atomic_store_release_int(&cloud_sync_server_now, (int)status);
}

void cloud_sync_silent(void)
{
   cloud_sync_server.said = true;
}

void cloud_sync_heard(void)
{
   cloud_sync_server.said  = false;
   cloud_sync_server.heard = true;
   cloud_sync_server.gone  = false;
   if (cloud_sync_server.state != CLOUD_SYNC_HOLDS)
      return;
   RARCH_LOG("[CloudSync] The server answers again.\n");
   cloud_sync_server.state = CLOUD_SYNC_ANSWERS;
}

static void cloud_sync_call_hold(cloud_sync_call_t *call)
{
   cloud_sync_call_t **at;
   call->next = NULL;
   for (at = &cloud_sync_server.held; *at; at = &(*at)->next);
   *at = call;
}

static void cloud_sync_call_cb(void *user_data, const char *path,
      bool success, RFILE *file)
{
   cloud_sync_call_t *call = (cloud_sync_call_t*)user_data;

   if (cloud_sync_server.running)
      cloud_sync_server.running--;
   if (success || (call->version && call->version->refused))
      cloud_sync_heard();
   /* Connecting blocks, for seconds when there is no answer: to begin is
    * not worth a few of those without a thread for it */
   else if (cloud_sync_server.said
         && (call->type != CLOUD_SYNC_CALL_BEGIN || task_queue_is_threaded()))
   {
      retro_time_t now = cpu_features_get_time_usec();
      if (cloud_sync_server.state == CLOUD_SYNC_ANSWERS)
      {
         RARCH_WARN("[CloudSync] The server has gone silent, waiting for it.\n");
         cloud_sync_server.state = CLOUD_SYNC_HOLDS;
         cloud_sync_server.since = now;
      }
      else if (cloud_sync_server.state == CLOUD_SYNC_NO_FILES)
         cloud_sync_server.state = CLOUD_SYNC_NOTHING;
      if (cloud_sync_server.state == CLOUD_SYNC_HOLDS)
      {
         cloud_sync_server.next_at = now + CLOUD_SYNC_AGAIN_USEC;
         if (     call->probe
               && now - cloud_sync_server.since >= CLOUD_SYNC_HOLD_USEC)
         {
            RARCH_WARN("[CloudSync] The server is still silent: the rest is left for the next sync.\n");
            cloud_sync_server.state = call->manifest
               ? CLOUD_SYNC_NOTHING : CLOUD_SYNC_NO_FILES;
            cloud_sync_server.gone  = true;
         }
         /* Unless it is silent to this one, and not to others */
         else if (!call->again || now - call->since < 2 * CLOUD_SYNC_HOLD_USEC)
         {
            if (!call->tries)
               call->since = now;
            if (call->type != CLOUD_SYNC_CALL_UPDATE && file)
               filestream_close(file);
            call->tries++;
            cloud_sync_call_hold(call);
            return;
         }
      }
   }
   if (call->type == CLOUD_SYNC_CALL_BEGIN && !success && !cloud_sync_server.heard)
      cloud_sync_server.gone = true;
   call->cb(call->user_data, path, success, file);
   free(call);
}

/* False when it could not be made: nothing was called */
static bool cloud_sync_call_run(cloud_sync_call_t *call)
{
   const cloud_sync_driver_t *driver = call->driver;
   bool ret                          = false;

   if (call->tries)
   {
      if (call->version)
         *call->version = call->asked;
      if (call->file)
         filestream_seek(call->file, 0, RETRO_VFS_SEEK_POSITION_START);
   }
   cloud_sync_server.running++;
   switch (call->type)
   {
      case CLOUD_SYNC_CALL_BEGIN:
         ret = driver->cloud_sync_begin(cloud_sync_call_cb, call);
         break;
      case CLOUD_SYNC_CALL_READ:
         ret = driver->cloud_sync_read(call->path, call->local,
               call->version, cloud_sync_call_cb, call);
         break;
      case CLOUD_SYNC_CALL_UPDATE:
         ret = driver->cloud_sync_update(call->path, call->file,
               call->version, cloud_sync_call_cb, call);
         break;
      case CLOUD_SYNC_CALL_FREE:
         ret = driver->cloud_sync_free(call->path,
               call->version, cloud_sync_call_cb, call);
         break;
      case CLOUD_SYNC_CALL_LIST:
         ret = driver->cloud_sync_list(call->local, cloud_sync_call_cb, call);
         break;
   }
   if (!ret)
      cloud_sync_server.running--;
   return ret;
}

/* Of a driver that tells. False when it is not to be made, or could not:
 * @file is still the caller's. */
static bool cloud_sync_call(const cloud_sync_driver_t *driver,
      enum cloud_sync_call_type type, const char *path, const char *local,
      RFILE *file, cloud_sync_version_t *version,
      cloud_sync_complete_handler_t cb, void *user_data)
{
   size_t plen   = path  ? strlen(path)  + 1 : 0;
   size_t llen   = local ? strlen(local) + 1 : 0;
   bool manifest = path && !strcmp(path, CLOUD_SYNC_SERVER_MANIFEST);
   cloud_sync_call_t *call;

   if (     cloud_sync_server.state == CLOUD_SYNC_NOTHING
         || (cloud_sync_server.state == CLOUD_SYNC_NO_FILES && !manifest))
      return false;
   if (!(call = (cloud_sync_call_t*)calloc(1, sizeof(*call) + plen + llen)))
      return false;
   call->driver    = driver;
   call->cb        = cb;
   call->user_data = user_data;
   call->file      = file;
   call->version   = version;
   call->type      = type;
   call->manifest  = manifest;
   if (version)
      call->asked  = *version;
   if (plen)
      call->path   = (char*)memcpy(call + 1, path, plen);
   if (llen)
      call->local  = (char*)memcpy((char*)(call + 1) + plen, local, llen);

   if (cloud_sync_server.state == CLOUD_SYNC_HOLDS)
      cloud_sync_call_hold(call);
   else if (!cloud_sync_call_run(call))
   {
      free(call);
      return false;
   }
   return true;
}

static void cloud_sync_call_fail(cloud_sync_call_t *call)
{
   call->cb(call->user_data, call->path, false, call->file);
   free(call);
}

/* Makes again what is held, or one of it, when it is time */
static void cloud_sync_held_poll(void)
{
   cloud_sync_call_t *call = cloud_sync_server.held;

   if (!call)
      return;
   if (cloud_sync_server.state == CLOUD_SYNC_HOLDS)
   {
      cloud_sync_call_t **at, **least = &cloud_sync_server.held;
      if (     cloud_sync_server.running
            || cpu_features_get_time_usec() < cloud_sync_server.next_at)
         return;
      /* Another each time: it may be the one that has no answer */
      for (at = least; *at; at = &(*at)->next)
         if ((*at)->tries < (*least)->tries)
            least = at;
      call        = *least;
      *least      = call->next;
      call->probe = true;
      if (!cloud_sync_call_run(call))
         cloud_sync_call_fail(call);
      return;
   }
   cloud_sync_server.held = NULL;
   while (call)
   {
      cloud_sync_call_t *next = call->next;
      call->again = call->tries != 0;
      call->probe = false;
      if (     cloud_sync_server.state != CLOUD_SYNC_ANSWERS
            || !cloud_sync_call_run(call))
         cloud_sync_call_fail(call);
      call = next;
   }
}

/* Of a sync that was cut short */
static void cloud_sync_held_drop(void)
{
   cloud_sync_call_t *call = cloud_sync_server.held;
   while (call)
   {
      cloud_sync_call_t *next = call->next;
      if (call->file)
         filestream_close(call->file);
      free(call);
      call = next;
   }
   memset(&cloud_sync_server, 0, sizeof(cloud_sync_server));
}

void cloud_sync_poll(cloud_sync_poll_budget_t within, void *budget)
{
   cloud_sync_held_poll();
#ifdef CLOUD_SYNC_ASYNC
   cloud_sync_async_poll(within, budget);
#else
   (void)within;
   (void)budget;
#endif
}

void cloud_sync_deinit(unsigned timeout_ms)
{
   cloud_sync_held_drop();
#ifdef CLOUD_SYNC_ASYNC
   cloud_sync_async_deinit(timeout_ms);
#else
   (void)timeout_ms;
#endif
}

bool cloud_sync_begin(cloud_sync_complete_handler_t cb, void *user_data)
{
   const cloud_sync_driver_t *driver = cloud_sync_captured;
   if (!driver || !driver->cloud_sync_begin)
      return false;
   cloud_sync_held_drop();
   cloud_sync_server_is(CLOUD_SYNC_SERVER_OK);
#ifdef CLOUD_SYNC_ASYNC
   if (CLOUD_SYNC_BLOCKING(driver))
      return cloud_sync_op_push(driver, CLOUD_SYNC_OP_BEGIN,
            NULL, NULL, NULL, NULL, cb, user_data);
#endif
   if (driver->flags & CLOUD_SYNC_DRIVER_FLG_TELLS)
      return cloud_sync_call(driver, CLOUD_SYNC_CALL_BEGIN,
            NULL, NULL, NULL, NULL, cb, user_data);
   return driver->cloud_sync_begin(cb, user_data);
}

bool cloud_sync_end(cloud_sync_complete_handler_t cb,
      void *user_data)
{
   const cloud_sync_driver_t *driver = cloud_sync_captured;
   if (!driver || !driver->cloud_sync_end)
      return false;
#ifdef CLOUD_SYNC_ASYNC
   if (CLOUD_SYNC_BLOCKING(driver))
      return cloud_sync_op_push(driver, CLOUD_SYNC_OP_END,
            NULL, NULL, NULL, NULL, cb, user_data);
#endif
   return driver->cloud_sync_end(cb, user_data);
}

bool cloud_sync_finds(void)
{
   const cloud_sync_driver_t *driver = cloud_sync_captured;
   return driver && (driver->flags & CLOUD_SYNC_DRIVER_FLG_FINDS);
}

int cloud_sync_transfers(void)
{
   const cloud_sync_driver_t *driver = cloud_sync_captured;
   return driver && driver->transfers ? (int)driver->transfers : 5;
}

/* @version for @driver's call: a driver that keeps none is handed none,
 * but for the MD5 it takes on a read, and nothing is known of the
 * file's afterwards. */
static cloud_sync_version_t *cloud_sync_version_for(
      const cloud_sync_driver_t *driver, cloud_sync_version_t *version,
      bool read, bool hashes)
{
   bool keeps = (driver->flags & CLOUD_SYNC_DRIVER_FLG_VERSIONS) != 0;
   if (!version)
      return NULL;
   version->refused = false;
   version->same    = false;
   version->resumed = false;
   version->md5[0]  = '\0';
   /* a read is told the version that it may have a part of */
   if ((read && !version->keep) || !keeps)
   {
      version->known   = false;
      version->etag[0] = '\0';
   }
   return keeps || (hashes && (driver->flags & CLOUD_SYNC_DRIVER_FLG_HASHES))
      ? version : NULL;
}

bool cloud_sync_read(const char *path, const char *file,
      cloud_sync_version_t *version,
      cloud_sync_complete_handler_t cb, void *user_data)
{
   const cloud_sync_driver_t *driver = cloud_sync_captured;
   if (!driver || !driver->cloud_sync_read)
      return false;
   version = cloud_sync_version_for(driver, version, true, true);
#ifdef CLOUD_SYNC_ASYNC
   if (CLOUD_SYNC_BLOCKING(driver))
      return cloud_sync_op_push(driver, CLOUD_SYNC_OP_READ,
            path, file, NULL, version, cb, user_data);
#endif
   if (driver->flags & CLOUD_SYNC_DRIVER_FLG_TELLS)
      return cloud_sync_call(driver, CLOUD_SYNC_CALL_READ,
            path, file, NULL, version, cb, user_data);
   return driver->cloud_sync_read(path, file, version, cb, user_data);
}

bool cloud_sync_update(const char *path, RFILE *file,
      cloud_sync_version_t *version,
      cloud_sync_complete_handler_t cb, void *user_data)
{
   const cloud_sync_driver_t *driver = cloud_sync_captured;
   if (!driver || !driver->cloud_sync_update)
      return false;
   version = cloud_sync_version_for(driver, version, false, true);
#ifdef CLOUD_SYNC_ASYNC
   if (CLOUD_SYNC_BLOCKING(driver))
      return cloud_sync_op_push(driver, CLOUD_SYNC_OP_UPDATE,
            path, NULL, file, version, cb, user_data);
#endif
   if (driver->flags & CLOUD_SYNC_DRIVER_FLG_TELLS)
      return cloud_sync_call(driver, CLOUD_SYNC_CALL_UPDATE,
            path, NULL, file, version, cb, user_data);
   return driver->cloud_sync_update(path, file, version, cb, user_data);
}

bool cloud_sync_list(const char *file,
      cloud_sync_complete_handler_t cb, void *user_data)
{
   const cloud_sync_driver_t *driver = cloud_sync_captured;
   if (!driver || !driver->cloud_sync_list)
      return false;
#ifdef CLOUD_SYNC_ASYNC
   if (CLOUD_SYNC_BLOCKING(driver))
      return cloud_sync_op_push(driver, CLOUD_SYNC_OP_LIST,
            NULL, file, NULL, NULL, cb, user_data);
#endif
   if (driver->flags & CLOUD_SYNC_DRIVER_FLG_TELLS)
      return cloud_sync_call(driver, CLOUD_SYNC_CALL_LIST,
            NULL, file, NULL, NULL, cb, user_data);
   return driver->cloud_sync_list(file, cb, user_data);
}

bool cloud_sync_free(const char *path, cloud_sync_version_t *version,
      cloud_sync_complete_handler_t cb, void *user_data)
{
   const cloud_sync_driver_t *driver = cloud_sync_captured;
   if (!driver || !driver->cloud_sync_free)
      return false;
   version = cloud_sync_version_for(driver, version, false, false);
#ifdef CLOUD_SYNC_ASYNC
   if (CLOUD_SYNC_BLOCKING(driver))
      return cloud_sync_op_push(driver, CLOUD_SYNC_OP_FREE,
            path, NULL, NULL, version, cb, user_data);
#endif
   if (driver->flags & CLOUD_SYNC_DRIVER_FLG_TELLS)
      return cloud_sync_call(driver, CLOUD_SYNC_CALL_FREE,
            path, NULL, NULL, version, cb, user_data);
   return driver->cloud_sync_free(path, version, cb, user_data);
}
