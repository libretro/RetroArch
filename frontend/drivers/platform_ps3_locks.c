/* Recursive newlib lock replacement for PSL1GHT.
 *
 * PSL1GHT's own recursive locks need a "meta lock" that a libc constructor
 * creates. Static C++ constructors (iostream, atexit registration) can run
 * before it exists, and then lock the invalid lwmutex (CELL_ESRCH), which
 * hangs or aborts the program before main().
 *
 * These are real recursive lwmutexes created lazily on first use, guarded by
 * a small spinlock, so they do not depend on libc's constructors. The unused
 * _pad field records the state. Same approach as rockbot's ps3_platform.cpp.
 */
#include <string.h>
#include <sys/lock.h>
#include <sys/thread.h>
#include <lv2/mutex.h>

enum { LOCK_NEW = 0, LOCK_READY = 1, LOCK_FAILED = 2 };

static volatile int g_guard = 0;

static sys_lwmutex_t *ensure_lock(__libc_lock_t *lock)
{
   sys_lwmutex_t *m = (sys_lwmutex_t*)lock;
   unsigned state   = *(volatile unsigned*)&m->_pad;

   if (state == LOCK_READY)
   {
      __atomic_thread_fence(__ATOMIC_ACQUIRE);
      return m;
   }
   if (state == LOCK_FAILED)
      return NULL;

   while (__sync_lock_test_and_set(&g_guard, 1) != 0)
      sysThreadYield();

   state = *(volatile unsigned*)&m->_pad;
   if (state == LOCK_NEW)
   {
      sys_lwmutex_attr_t attr;
      memset(&attr, 0, sizeof(attr));
      attr.attr_protocol  = SYS_LWMUTEX_PROTOCOL_PRIO;
      attr.attr_recursive = SYS_LWMUTEX_ATTR_RECURSIVE;
      memcpy(attr.name, "stlock", 6);
      state = (sysLwMutexCreate(m, &attr) == 0) ? LOCK_READY : LOCK_FAILED;
      __sync_synchronize();
      *(volatile unsigned*)&m->_pad = state;
   }
   __sync_lock_release(&g_guard);
   return (state == LOCK_READY) ? m : NULL;
}

int __libc_lock_init_recursive(__libc_lock_recursive_t *lock)
{
   memset(lock, 0, sizeof(*lock));
   return 0;
}

int __libc_lock_acquire_recursive(__libc_lock_recursive_t *lock)
{
   sys_lwmutex_t *m = ensure_lock(lock);
   return m ? sysLwMutexLock(m, 0) : 0;
}

int __libc_lock_try_acquire_recursive(__libc_lock_recursive_t *lock)
{
   sys_lwmutex_t *m = ensure_lock(lock);
   return m ? sysLwMutexTryLock(m) : 0;
}

int __libc_lock_release_recursive(__libc_lock_recursive_t *lock)
{
   sys_lwmutex_t *m = (sys_lwmutex_t*)lock;
   if (*(volatile unsigned*)&m->_pad != LOCK_READY)
      return 0;
   return sysLwMutexUnlock(m);
}

int __libc_lock_close_recursive(__libc_lock_recursive_t *lock)
{
   sys_lwmutex_t *m = (sys_lwmutex_t*)lock;
   if (*(volatile unsigned*)&m->_pad == LOCK_READY)
      sysLwMutexDestroy(m);
   memset(lock, 0, sizeof(*lock));
   return 0;
}
