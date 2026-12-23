/* LD_PRELOAD shim (Linux) for the E2E kill points: the first write
 * into a file opened for writing whose path starts with SAVE_E2E_STALL
 * puts half its bytes on disk, creates SAVE_E2E_STALL_MARK and stalls,
 * so run.py can kill the process in the middle of that write.  With
 * SAVE_E2E_STALL_RELEASE set, the write goes on once that file exists.
 * SAVE_E2E_RENAME_STALL holds an exact temporary path before rename, or
 * after a successful rename if SAVE_E2E_RENAME_LANDED is set.
 * SAVE_E2E_RENAME_TARGET optionally requires an exact destination.
 * SAVE_E2E_JOIN_MARK marks a join of the thread held at that rename.
 * A stat of a path starting with SAVE_E2E_STAT_STALL sleeps
 * SAVE_E2E_STAT_STALL_MS; the first creates SAVE_E2E_STAT_STALL_MARK.
 * A dlmopen sleeps SAVE_E2E_DLMOPEN_STALL_MS; the first creates
 * SAVE_E2E_DLMOPEN_STALL_MARK. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include <retro_atomic.h>

enum rename_gate
{
   RENAME_UNCLAIMED,
   RENAME_CLAIMED,
   RENAME_HELD,
   RENAME_RELEASED
};

static FILE *stalled_fp;
static int   stalled_fd = -1;
static int   done;
static pthread_t rename_thread;
static retro_atomic_int_t rename_state;

static int matches(const char *path)
{
   const char *prefix = getenv("SAVE_E2E_STALL");
   return !done && path && prefix && *prefix
      && !strncmp(path, prefix, strlen(prefix));
}

static void wait_for_release(void)
{
   const char *release = getenv("SAVE_E2E_STALL_RELEASE");
   struct timespec ts;
   ts.tv_sec  = 0;
   ts.tv_nsec = 10000000;
   while (!release || !*release || access(release, F_OK) != 0)
      nanosleep(&ts, NULL);
}

static void stall(void)
{
   const char *mark = getenv("SAVE_E2E_STALL_MARK");
   int fd;
   done = 1;
   if (mark && (fd = open(mark, O_WRONLY | O_CREAT | O_TRUNC, 0644)) >= 0)
      close(fd);
   wait_for_release();
}

int rename(const char *from, const char *to)
{
   int (*real)(const char*, const char*) =
      (int (*)(const char*, const char*))dlsym(RTLD_NEXT, "rename");
   const char *path = getenv("SAVE_E2E_RENAME_STALL");
   const char *target = getenv("SAVE_E2E_RENAME_TARGET");
   if (path && !strcmp(from, path) && (!target || !strcmp(to, target)))
   {
      const char *mark = getenv("SAVE_E2E_STALL_MARK");
      const char *join_mark = getenv("SAVE_E2E_JOIN_MARK");
      int landed = getenv("SAVE_E2E_RENAME_LANDED") != NULL;
      int fd;
      if (join_mark)
      {
         if (!retro_atomic_cas_int(&rename_state, RENAME_UNCLAIMED, RENAME_CLAIMED))
            return real(from, to);
      }
      if (landed)
      {
         int result = real(from, to);
         if (result != 0)
         {
            if (join_mark)
               retro_atomic_store_release_int(&rename_state, RENAME_UNCLAIMED);
            return result;
         }
      }
      if (join_mark)
      {
         /* Publish the thread before the held marker becomes visible. */
         rename_thread = pthread_self();
         retro_atomic_store_release_int(&rename_state, RENAME_HELD);
      }
      fd = mark ? open(mark, O_WRONLY | O_CREAT | O_EXCL, 0644) : -1;
      if (fd >= 0)
      {
         close(fd);
         wait_for_release();
      }
      if (join_mark)
         retro_atomic_store_release_int(&rename_state, RENAME_RELEASED);
      if (landed)
         return 0;
   }
   return real(from, to);
}

int pthread_join(pthread_t thread, void **result)
{
   int (*real)(pthread_t, void **) =
      (int (*)(pthread_t, void **))dlsym(RTLD_NEXT, "pthread_join");
   const char *mark = getenv("SAVE_E2E_JOIN_MARK");
   if (mark && syscall(SYS_gettid) == getpid()
         && retro_atomic_load_acquire_int(&rename_state) == RENAME_HELD
         && pthread_equal(thread, rename_thread))
   {
      int fd = open(mark, O_WRONLY | O_CREAT | O_EXCL, 0644);
      if (fd >= 0)
         close(fd);
   }
   return real(thread, result);
}

static FILE *open_stream(const char *sym, const char *path, const char *mode)
{
   FILE *(*real)(const char*, const char*) =
      (FILE *(*)(const char*, const char*))dlsym(RTLD_NEXT, sym);
   FILE *fp = real(path, mode);
   if (fp && strpbrk(mode, "wa+") && matches(path))
      stalled_fp = fp;
   return fp;
}

FILE *fopen(const char *path, const char *mode)
{
   return open_stream("fopen", path, mode);
}

FILE *fopen64(const char *path, const char *mode)
{
   return open_stream("fopen64", path, mode);
}

size_t fwrite(const void *p, size_t size, size_t n, FILE *fp)
{
   size_t (*real)(const void*, size_t, size_t, FILE*) =
      (size_t (*)(const void*, size_t, size_t, FILE*))dlsym(RTLD_NEXT, "fwrite");
   if (!done && stalled_fp && fp == stalled_fp && size * n > 1)
   {
      size_t half = size * n / 2;
      real(p, 1, half, fp);
      fflush(fp);
      stall();
      return real((const char*)p + half, 1, size * n - half, fp)
         == size * n - half ? n : 0;
   }
   return real(p, size, n, fp);
}

static int open_fd(const char *sym, const char *path, int flags, mode_t mode)
{
   int (*real)(const char*, int, ...) =
      (int (*)(const char*, int, ...))dlsym(RTLD_NEXT, sym);
   int fd = real(path, flags, mode);
   if (fd >= 0 && (flags & (O_WRONLY | O_RDWR)) && matches(path))
      stalled_fd = fd;
   return fd;
}

int open(const char *path, int flags, ...)
{
   mode_t mode = 0;
   if (flags & O_CREAT)
   {
      va_list ap;
      va_start(ap, flags);
      mode = (mode_t)va_arg(ap, int);
      va_end(ap);
   }
   return open_fd("open", path, flags, mode);
}

int open64(const char *path, int flags, ...)
{
   mode_t mode = 0;
   if (flags & O_CREAT)
   {
      va_list ap;
      va_start(ap, flags);
      mode = (mode_t)va_arg(ap, int);
      va_end(ap);
   }
   return open_fd("open64", path, flags, mode);
}

ssize_t write(int fd, const void *p, size_t len)
{
   ssize_t (*real)(int, const void*, size_t) =
      (ssize_t (*)(int, const void*, size_t))dlsym(RTLD_NEXT, "write");
   if (!done && fd >= 0 && fd == stalled_fd && len > 1)
   {
      ssize_t ret = real(fd, p, len / 2);
      stall();
      if (ret != (ssize_t)(len / 2))
         return ret;
      return (ret = real(fd, (const char*)p + len / 2, len - len / 2)) < 0
         ? ret : (ssize_t)(len / 2) + ret;
   }
   return real(fd, p, len);
}

static void held_sleep(const char *mark, const char *ms)
{
   struct timespec ts;
   long n;
   int fd;
   if (mark && *mark
         && (fd = open(mark, O_WRONLY | O_CREAT | O_EXCL, 0644)) >= 0)
      close(fd);
   n          = ms && *ms ? atol(ms) : 0;
   ts.tv_sec  = n / 1000;
   ts.tv_nsec = (n % 1000) * 1000000L;
   nanosleep(&ts, NULL);
}

static void stat_stall(const char *path)
{
   const char *prefix = getenv("SAVE_E2E_STAT_STALL");
   if (!path || !prefix || !*prefix || strncmp(path, prefix, strlen(prefix)))
      return;
   held_sleep(getenv("SAVE_E2E_STAT_STALL_MARK"),
         getenv("SAVE_E2E_STAT_STALL_MS"));
}

int stat(const char *path, struct stat *st)
{
   int (*real)(const char*, struct stat*) =
      (int (*)(const char*, struct stat*))dlsym(RTLD_NEXT, "stat");
   stat_stall(path);
   return real(path, st);
}

int stat64(const char *path, struct stat64 *st)
{
   int (*real)(const char*, struct stat64*) =
      (int (*)(const char*, struct stat64*))dlsym(RTLD_NEXT, "stat64");
   stat_stall(path);
   return real(path, st);
}

void *dlmopen(Lmid_t lmid, const char *path, int flags)
{
   void *(*real)(Lmid_t, const char*, int) =
      (void *(*)(Lmid_t, const char*, int))dlsym(RTLD_NEXT, "dlmopen");
   held_sleep(getenv("SAVE_E2E_DLMOPEN_STALL_MARK"),
         getenv("SAVE_E2E_DLMOPEN_STALL_MS"));
   return real(lmid, path, flags);
}
