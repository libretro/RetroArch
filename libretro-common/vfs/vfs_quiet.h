/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (vfs_quiet.h).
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
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

#ifndef __LIBRETRO_SDK_VFS_QUIET_H__
#define __LIBRETRO_SDK_VFS_QUIET_H__

/* A server that has gone quiet, as one switched off or out of reach
 * does: a call to it is not refused, it runs into the timeout.
 *
 * Loading one thing can take a hundred calls, each of which would wait
 * for that anew. Once three waits in a row were for nothing, a call
 * that only reads fails at once for the next few seconds, and then one
 * finds out again. A call that writes always asks: what it holds may
 * not be offered twice. One answer ends it.
 *
 * A zero-filled vfs_quiet_t is ready. The fields are not read as one:
 * the worst of a race is a wait more, or one connection not tried. */

#include <time.h>

#include <retro_atomic.h>
#include <retro_inline.h>

/* Seconds for which a quiet server is not asked again */
#define VFS_QUIET_SECS 5

typedef struct
{
   retro_atomic_int_t count;   /* waits for nothing in a row */
   retro_atomic_int_t since;   /* when the last one was */
   retro_atomic_int_t server;  /* hash of the server's name */
} vfs_quiet_t;

static INLINE int vfs_quiet_hash(const char *server)
{
   unsigned h = 5381;
   while (*server)
      h = h * 33 + (unsigned char)*server++;
   return (int)(h & 0x7fffffff);
}

/* Now, in seconds */
static INLINE int vfs_quiet_time(void)
{
   return (int)(time(NULL) & 0x3fffffff);
}

/* @server gave an answer, or the settings are new */
static INLINE void vfs_quiet_clear(vfs_quiet_t *q)
{
   if (retro_atomic_load_acquire_int(&q->count))
      retro_atomic_store_release_int(&q->count, 0);
}

/* A wait for @server ran out, on a connection or on a call: one that
 * was refused, or given up by its caller, says nothing. */
static INLINE void vfs_quiet_add(vfs_quiet_t *q, const char *server)
{
   int hash = vfs_quiet_hash(server);
   if (retro_atomic_load_acquire_int(&q->server) != hash)
   {
      retro_atomic_store_release_int(&q->count, 0);
      retro_atomic_store_release_int(&q->server, hash);
   }
   retro_atomic_store_release_int(&q->since, vfs_quiet_time());
   retro_atomic_fetch_add_int(&q->count, 1);
}

/* The waits after which reads are not worth another */
#define VFS_QUIET_WAITS 3

/* Whether the last @waits waits for @server, just now, were for nothing */
static INLINE bool vfs_quiet_now(vfs_quiet_t *q, const char *server, int waits)
{
   int age;
   if (retro_atomic_load_acquire_int(&q->count) < waits)
      return false;
   /* the clock may have been set back */
   age = vfs_quiet_time() - retro_atomic_load_acquire_int(&q->since);
   return   age >= 0 && age < VFS_QUIET_SECS
         && retro_atomic_load_acquire_int(&q->server) == vfs_quiet_hash(server);
}

#endif
