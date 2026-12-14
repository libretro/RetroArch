/* Copyright (C) 2026 The RetroArch team
 * SPDX-License-Identifier: GPL-3.0-or-later */

/* newlib lock replacement for PSL1GHT.
 *
 * PSL1GHT's newlib creates its static locks on first use, under a meta
 * lock that a libc constructor creates. Static C++ constructors in a
 * statically linked core can run before that constructor, and then lock
 * the meta lock before it exists, which hangs the program before main().
 *
 * These definitions take the place of newlib's lock.o and
 * lock_recursive.o (and with them the meta lock in lock_internal.o).
 * Each lock is an lwmutex created on first use, as in newlib, and the
 * lock's unused _pad word records whether that has happened, so a lock
 * already created costs one acquire load on top of the lwmutex call.
 *
 * Creation is serialised by an lwmutex of our own. Whichever comes
 * first creates it: our priority-101 constructor or the first lock
 * use. Both happen before main(), while the process has one thread,
 * so nothing races its creation; threads that later race to create
 * the same lock block on it in the kernel instead of spinning.
 *
 * Plain and recursive locks behave the same, as in newlib, which
 * creates both kinds recursive. */

#include <string.h>

#include <sys/lock.h>
#include <lv2/mutex.h>

#include <retro_atomic.h>
#include <retro_inline.h>

/* States kept in an lwmutex's _pad word. Zero is what newlib's static
 * initialisers and our init functions leave there. */
#define PS3_LIBC_LOCK_NEW     0
#define PS3_LIBC_LOCK_READY   1
#define PS3_LIBC_LOCK_FAILED  2

static sys_lwmutex_t ps3_libc_lock_guard;
static int           ps3_libc_lock_guard_state = PS3_LIBC_LOCK_NEW;

static int ps3_libc_lock_create(sys_lwmutex_t *m, int recursive)
{
   sys_lwmutex_attr_t attr;
   memset(&attr, 0, sizeof(attr));
   attr.attr_protocol  = SYS_LWMUTEX_PROTOCOL_PRIO;
   attr.attr_recursive = recursive
      ? SYS_LWMUTEX_ATTR_RECURSIVE
      : SYS_LWMUTEX_ATTR_NOT_RECURSIVE;
   memcpy(attr.name, "libclk", 6);
   return (sysLwMutexCreate(m, &attr) == 0)
      ? PS3_LIBC_LOCK_READY
      : PS3_LIBC_LOCK_FAILED;
}

/* Runs only before main(), single-threaded: see the top of the file. */
static void ps3_libc_lock_guard_init(void)
{
   if (ps3_libc_lock_guard_state == PS3_LIBC_LOCK_NEW)
      ps3_libc_lock_guard_state = ps3_libc_lock_create(
            &ps3_libc_lock_guard, 0);
}

static void ps3_libc_lock_guard_ctor(void) __attribute__((constructor(101)));
static void ps3_libc_lock_guard_ctor(void)
{
   ps3_libc_lock_guard_init();
}

static sys_lwmutex_t *ps3_libc_lock_create_slow(sys_lwmutex_t *m,
      retro_atomic_int_t *state) __attribute__((noinline));
static sys_lwmutex_t *ps3_libc_lock_create_slow(sys_lwmutex_t *m,
      retro_atomic_int_t *state)
{
   int s;

   ps3_libc_lock_guard_init();
   /* Without a guard no lock can be created safely: run unlocked, as
    * for a lock whose own creation failed. */
   if (ps3_libc_lock_guard_state != PS3_LIBC_LOCK_READY)
      return NULL;

   sysLwMutexLock(&ps3_libc_lock_guard, 0);
   s = retro_atomic_load_relaxed_int(state);
   if (s == PS3_LIBC_LOCK_NEW)
   {
      s = ps3_libc_lock_create(m, 1);
      retro_atomic_store_release_int(state, s);
   }
   sysLwMutexUnlock(&ps3_libc_lock_guard);

   return (s == PS3_LIBC_LOCK_READY) ? m : NULL;
}

static INLINE retro_atomic_int_t *ps3_libc_lock_state(sys_lwmutex_t *m)
{
   return (retro_atomic_int_t*)&m->_pad;
}

static INLINE sys_lwmutex_t *ps3_libc_lock_get(void *lock)
{
   sys_lwmutex_t      *m     = (sys_lwmutex_t*)lock;
   retro_atomic_int_t *state = ps3_libc_lock_state(m);
   int s                     = retro_atomic_load_acquire_int(state);

   if (s == PS3_LIBC_LOCK_READY)
      return m;
   if (s == PS3_LIBC_LOCK_FAILED)
      return NULL;
   return ps3_libc_lock_create_slow(m, state);
}

static INLINE int ps3_libc_lock_init(void *lock)
{
   memset(lock, 0, sizeof(sys_lwmutex_t));
   return 0;
}

static INLINE int ps3_libc_lock_acquire(void *lock)
{
   sys_lwmutex_t *m = ps3_libc_lock_get(lock);
   return m ? sysLwMutexLock(m, 0) : 0;
}

static INLINE int ps3_libc_lock_try_acquire(void *lock)
{
   sys_lwmutex_t *m = ps3_libc_lock_get(lock);
   return m ? sysLwMutexTryLock(m) : 0;
}

/* The caller holds the lock, so its own acquire already saw READY. */
static INLINE int ps3_libc_lock_release(void *lock)
{
   sys_lwmutex_t *m = (sys_lwmutex_t*)lock;
   if (retro_atomic_load_relaxed_int(ps3_libc_lock_state(m))
         != PS3_LIBC_LOCK_READY)
      return 0;
   return sysLwMutexUnlock(m);
}

static INLINE int ps3_libc_lock_close(void *lock)
{
   sys_lwmutex_t *m = (sys_lwmutex_t*)lock;
   if (retro_atomic_load_relaxed_int(ps3_libc_lock_state(m))
         == PS3_LIBC_LOCK_READY)
      sysLwMutexDestroy(m);
   memset(lock, 0, sizeof(sys_lwmutex_t));
   return 0;
}

int __libc_lock_init(__libc_lock_t *lock)
{ return ps3_libc_lock_init(lock); }
int __libc_lock_close(__libc_lock_t *lock)
{ return ps3_libc_lock_close(lock); }
int __libc_lock_acquire(__libc_lock_t *lock)
{ return ps3_libc_lock_acquire(lock); }
int __libc_lock_try_acquire(__libc_lock_t *lock)
{ return ps3_libc_lock_try_acquire(lock); }
int __libc_lock_release(__libc_lock_t *lock)
{ return ps3_libc_lock_release(lock); }

int __libc_lock_init_recursive(__libc_lock_recursive_t *lock)
{ return ps3_libc_lock_init(lock); }
int __libc_lock_close_recursive(__libc_lock_recursive_t *lock)
{ return ps3_libc_lock_close(lock); }
int __libc_lock_acquire_recursive(__libc_lock_recursive_t *lock)
{ return ps3_libc_lock_acquire(lock); }
int __libc_lock_try_acquire_recursive(__libc_lock_recursive_t *lock)
{ return ps3_libc_lock_try_acquire(lock); }
int __libc_lock_release_recursive(__libc_lock_recursive_t *lock)
{ return ps3_libc_lock_release(lock); }
