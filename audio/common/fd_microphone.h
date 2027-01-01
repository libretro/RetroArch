#ifndef RARCH_AUDIO_FD_MICROPHONE_H
#define RARCH_AUDIO_FD_MICROPHONE_H

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <unistd.h>
#include <retro_atomic.h>
#include "../microphone_driver.h"
#include "../audio_device_label.h"

/* Configuration and pause belong to the control thread. The capture
 * reader shares an immutable, nonblocking descriptor until teardown. */
typedef struct fd_mic
{
   int fd;
   retro_atomic_int_t take;
   retro_atomic_int_t lost; /* the device failed a read */
   bool (*set_active)(int fd, bool active);
} fd_mic_t;

static void fd_mic_free(void *ctx) {}

static void fd_mic_close(void *ctx, void *handle)
{
   fd_mic_t *m = (fd_mic_t*)handle;
   if (m)
   {
      close(m->fd);
      free(m);
   }
}

static void *fd_mic_open(const char *device, const char *fallback,
      unsigned rate, unsigned *new_rate,
      unsigned (*configure)(int, unsigned), bool (*set_active)(int, bool))
{
   char path[PATH_MAX_LENGTH];
   fd_mic_t *m;
   int fd;
   if (!rate || rate > INT_MAX || !new_rate)
      return NULL;
   if (device && *device && strcmp(device, "default"))
   {
      audio_device_label_path(path, sizeof(path), device);
      fallback = path;
   }
   fd = open(fallback, O_RDONLY | O_NONBLOCK);
   if (fd < 0)
      return NULL;
   rate = configure(fd, rate);
   if (!rate || !set_active(fd, false) || !(m = (fd_mic_t*)malloc(sizeof(*m))))
   {
      close(fd);
      return NULL;
   }
   m->fd = fd;
   m->set_active = set_active;
   retro_atomic_int_init(&m->take, 0);
   retro_atomic_int_init(&m->lost, 0);
   *new_rate = rate;
   return m;
}

static bool fd_mic_state(void *handle, bool active)
{
   fd_mic_t *m = (fd_mic_t*)handle;
   int take;
   if (!m)
      return false;
   take = retro_atomic_load_acquire_int(&m->take);
   if ((bool)(take & 1) != active)
   {
      if (!m->set_active(m->fd, active))
         return false;
      retro_atomic_store_release_int(&m->take, (take + 1u) & INT_MAX);
   }
   return true;
}

static bool fd_mic_start(void *ctx, void *m) { return fd_mic_state(m, true); }
static bool fd_mic_stop(void *ctx, void *m) { return fd_mic_state(m, false); }

static bool fd_mic_alive(const void *ctx, const void *handle)
{
   const fd_mic_t *m = (const fd_mic_t*)handle;
   return m && (retro_atomic_load_acquire_int(&m->take) & 1)
         && !retro_atomic_load_acquire_int(&m->lost);
}

static size_t fd_mic_wait(void *ctx, void *handle, size_t len)
{
   fd_mic_t *m = (fd_mic_t*)handle;
   struct pollfd pfd;
   int take;
   if (!m || len < sizeof(int16_t))
      return 0;
   take = retro_atomic_load_acquire_int(&m->take);
   if (!(take & 1))
      return 0;
   pfd.fd = m->fd;
   pfd.events = POLLIN;
   pfd.revents = 0;
   /* A device that is gone reports no data; let the read say so. */
   if (poll(&pfd, 1, 10) <= 0
         || !(pfd.revents & (POLLIN | POLLERR | POLLHUP | POLLNVAL))
         || retro_atomic_load_acquire_int(&m->take) != take)
      return 0;
   /* Readiness permits a nonblocking transfer up to len. Only read()
    * knows how many samples the device actually delivered. */
   return len;
}

static int fd_mic_read(void *ctx, void *handle, void *dst, size_t len)
{
   fd_mic_t *m = (fd_mic_t*)handle;
   ssize_t got;
   int take, err;
   if (!m || !dst)
      return -1;
   len = MIN(len, (size_t)INT_MAX) & ~(size_t)1;
   take = retro_atomic_load_acquire_int(&m->take);
   if (!(take & 1) || !len)
      return 0;
   got = read(m->fd, dst, len);
   err = got < 0 ? errno : 0;
   if (retro_atomic_load_acquire_int(&m->take) != take)
      return 0;
   if (err == EAGAIN || err == EWOULDBLOCK || err == EINTR)
      return 0;
   if (err)
   {
      retro_atomic_store_release_int(&m->lost, 1);
      return -1;
   }
   return (int)got;
}

static void fd_mic_drop(void *ctx, void *handle)
{
   int16_t scratch[1024];
   unsigned i;
   for (i = 0; i < 64; i++)
      if (fd_mic_read(ctx, handle, scratch, sizeof(scratch)) <= 0)
         break;
}
#endif
