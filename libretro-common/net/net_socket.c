/* Copyright  (C) 2010-2022 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (net_socket.c).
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

#include <stddef.h>
#include <stdlib.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>

#ifdef _MSC_VER
#include <compat/msvc.h>
#endif

#include <features/features_cpu.h>

#include <net/net_socket.h>

#if defined(__linux__) || defined(__APPLE__) \
   || ((defined(BSD) || defined(__FreeBSD__)) && !defined(ORBIS) && !defined(__PROSPERO__))
#include <sys/ioctl.h>
#endif

/* Winsock's send/recv count in int: a larger request is clamped and the
 * callers' loops send or receive the rest. */
#ifdef _WIN32
#define NET_IO_LEN(n) ((int)((n) > INT_MAX ? INT_MAX : (n)))
#else
#define NET_IO_LEN(n) (n)
#endif

int socket_init(void **address, uint16_t port, const char *server,
      enum socket_type type, int family)
{
   char port_buf[6];
   struct addrinfo hints      = {0};
   struct addrinfo **addrinfo = (struct addrinfo**)address;
   struct addrinfo *addr      = NULL;

   if (!family)
#if defined(HAVE_SOCKET_LEGACY) || defined(WIIU)
      family = AF_INET;
#else
      family = AF_UNSPEC;
#endif

   hints.ai_family = family;

   switch (type)
   {
      case SOCKET_TYPE_DATAGRAM:
         hints.ai_socktype = SOCK_DGRAM;
         break;
      case SOCKET_TYPE_STREAM:
         hints.ai_socktype = SOCK_STREAM;
         break;
      default:
         return -1;
   }

   if (!server)
      hints.ai_flags = AI_PASSIVE;

   if (!network_init())
      return -1;

   snprintf(port_buf, sizeof(port_buf), "%hu", (unsigned short)port);
   hints.ai_flags |= AI_NUMERICSERV;

   if (getaddrinfo_retro(server, port_buf, &hints, addrinfo))
      return -1;

   addr = *addrinfo;
   if (!addr)
      return -1;

   return (int)socket(addr->ai_family, addr->ai_socktype, addr->ai_protocol);
}

int socket_next(void **address)
{
   struct addrinfo **addrinfo = (struct addrinfo**)address;
   struct addrinfo *addr      = *addrinfo;

   if ((*addrinfo = addr = addr->ai_next))
      return (int)socket(addr->ai_family, addr->ai_socktype, addr->ai_protocol);

   return -1;
}

ssize_t socket_receive_all_nonblocking(int fd, bool *err,
      void *data_, size_t len)
{
   ssize_t ret = recv(fd, (char*)data_, NET_IO_LEN(len), 0);
   if (ret > 0)
      return ret;
   if (ret < 0 && isagain((int)ret))
      return 0;
   *err = true;
   return -1;
}

bool socket_receive_all_blocking(int fd, void *data_, size_t len)
{
   const uint8_t *data = (const uint8_t*)data_;

   while (len)
   {
      ssize_t ret = recv(fd, (char*)data, NET_IO_LEN(len), 0);

      if (!ret)
         return false;

      if (ret < 0)
      {
         if (!isagain((int)ret))
            return false;
      }
      else
      {
         data += ret;
         len  -= ret;
      }
   }

   return true;
}

#ifndef RETRO_DISABLE_HOST_CLOCK
bool socket_receive_all_blocking_with_timeout(int fd,
      void *data_, size_t len, int timeout)
{
   const uint8_t *data    = (const uint8_t*)data_;
   retro_time_t  deadline = cpu_features_get_time_usec();

   if (timeout > 0)
      deadline += (retro_time_t)timeout * 1000;
   else
      deadline += 5000000;

   while (len)
   {
      ssize_t ret = recv(fd, (char*)data, NET_IO_LEN(len), 0);

      if (!ret)
         return false;

      if (ret < 0)
      {
         int _timeout;
         bool ready = true;

         if (!isagain((int)ret))
            return false;

         _timeout = (int)((deadline - cpu_features_get_time_usec()) / 1000);
         if (_timeout <= 0)
            return false;

         if (!socket_wait(fd, &ready, NULL, _timeout) || !ready)
            return false;
      }
      else
      {
         data += ret;
         len  -= ret;
      }
   }

   return true;
}
#endif

/* The time to the first one goes by two names. What has neither has at
 * most the option without the times, and those are hours. */
#if defined(TCP_KEEPIDLE)
#define SOCKET_KEEPIDLE TCP_KEEPIDLE
#elif defined(__APPLE__) && defined(TCP_KEEPALIVE)
#define SOCKET_KEEPIDLE TCP_KEEPALIVE
#endif

bool socket_keepalive(int fd, unsigned idle, unsigned interval)
{
#if defined(_WIN32) && !defined(_XBOX) && defined(_WSAIOW) && defined(IOC_VENDOR)
   /* SIO_KEEPALIVE_VALS and its struct tcp_keepalive, which not every SDK
    * has a mstcpip.h for; the socket options are only in Windows 10 */
   struct
   {
      u_long onoff;
      u_long time;       /* in ms */
      u_long interval;
   } vals;
   DWORD out     = 0;
   vals.onoff    = 1;
   vals.time     = idle * 1000;
   vals.interval = interval * 1000;
   return WSAIoctl((SOCKET)fd, _WSAIOW(IOC_VENDOR, 4), &vals, sizeof(vals),
         NULL, 0, &out, NULL, NULL) == 0;
#elif !defined(_WIN32) && defined(SOCKET_KEEPIDLE) && defined(TCP_KEEPINTVL) \
   && defined(TCP_KEEPCNT)
   int on    = 1;
   int first = (int)idle;
   int then  = (int)interval;
   int count = 10;
   return setsockopt(fd, IPPROTO_TCP, SOCKET_KEEPIDLE,
               (const char*)&first, sizeof(first)) == 0
       && setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL,
               (const char*)&then, sizeof(then)) == 0
       && setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT,
               (const char*)&count, sizeof(count)) == 0
       && setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE,
               (const char*)&on, sizeof(on)) == 0;
#else
   (void)fd;
   (void)idle;
   (void)interval;
   return false;
#endif
}

bool socket_set_block(int fd, bool block)
{
#if defined(_WIN32)
   u_long i = !block;

   return !ioctlsocket(fd, FIONBIO, &i);
#elif defined(__PS3__) || defined(VITA) || defined(WIIU)
   int i = !block;

   return !setsockopt(fd, SOL_SOCKET, SO_NBIO, &i, sizeof(i));
#elif defined(GEKKO) && !defined(GEKKO_NATIVE)
   u32 i = !block;

   return !net_ioctl(fd, FIONBIO, &i);
#else
   int flags = fcntl(fd, F_GETFL);

   if (block)
      flags &= ~O_NONBLOCK;
   else
      flags |= O_NONBLOCK;

   return !fcntl(fd, F_SETFL, flags);
#endif
}

bool socket_nonblock(int fd)
{
   return socket_set_block(fd, false);
}

int socket_unsent(int fd)
{
   int unsent = 0;
#if defined(__linux__) && defined(TIOCOUTQ)
   if (ioctl(fd, TIOCOUTQ, &unsent) == 0)
      return unsent;
#elif defined(__APPLE__) && defined(SO_NWRITE)
   socklen_t len = sizeof(unsent);
   if (getsockopt(fd, SOL_SOCKET, SO_NWRITE, &unsent, &len) == 0)
      return unsent;
#elif defined(FIONWRITE)
   if (ioctl(fd, FIONWRITE, &unsent) == 0)
      return unsent;
#endif
   (void)fd;
   (void)unsent;
   return -1;
}

int socket_close(int fd)
{
#if defined(_WIN32) && !defined(_XBOX360)
   /* WinSock has headers from the stone age. */
   return closesocket(fd);
#elif defined(__PS3__) || defined(WIIU)
   return socketclose(fd);
#elif defined(VITA)
   return sceNetSocketClose(fd);
#else
   return close(fd);
#endif
}

int socket_select(int nfds, fd_set *readfds, fd_set *writefds,
      fd_set *err_fds, struct timeval *timeout)
{
#if defined(__PS3__)
   return socketselect(nfds, readfds, writefds, err_fds, timeout);
#elif defined(VITA)
   int i, j;
   fd_set rfds, wfds, efds;
   int epoll_fd;
   SceNetEpollEvent *events     = NULL;
   int              event_count = 0;
   int              timeout_us  = -1;
   int              ret         = -1;

   if (nfds < 0 || nfds > 1024)
      return SCE_NET_ERROR_EINVAL;
   if (timeout && (timeout->tv_sec < 0 || timeout->tv_usec < 0))
      return SCE_NET_ERROR_EINVAL;

   epoll_fd = sceNetEpollCreate("socket_select", 0);
   if (epoll_fd < 0)
      return SCE_NET_ERROR_ENOMEM;

   FD_ZERO(&rfds);
   FD_ZERO(&wfds);
   FD_ZERO(&efds);

   for (i = 0; i < nfds; i++)
   {
      if (readfds && FD_ISSET(i, readfds))
         event_count++;
      else if (writefds && FD_ISSET(i, writefds))
         event_count++;
      else if (err_fds && FD_ISSET(i, err_fds))
         event_count++;
   }

#define ALLOC_EVENTS(count) \
   events = (SceNetEpollEvent*)calloc((count), sizeof(*events)); \
   if (!events) \
   { \
      ret = SCE_NET_ERROR_ENOMEM; \
      goto done; \
   }

   if (event_count)
   {
      ALLOC_EVENTS(event_count)

      for (i = 0, j = 0; i < nfds && j < event_count; i++)
      {
         SceNetEpollEvent *event = &events[j];

         if (readfds && FD_ISSET(i, readfds))
            event->events |= SCE_NET_EPOLLIN;
         if (writefds && FD_ISSET(i, writefds))
            event->events |= SCE_NET_EPOLLOUT;

         if (event->events || (err_fds && FD_ISSET(i, err_fds)))
         {
            event->data.fd = i;

            ret = sceNetEpollControl(epoll_fd, SCE_NET_EPOLL_CTL_ADD,
               i, event);
            if (ret < 0)
            {
               switch (ret)
               {
                  case SCE_NET_ERROR_EBADF:
                  case SCE_NET_ERROR_ENOMEM:
                     break;
                  default:
                     ret = SCE_NET_ERROR_EBADF;
                     break;
               }
               goto done;
            }

            j++;
         }
      }

      memset(events, 0, event_count * sizeof(*events));

      /* Keep a copy of the original sets for lookup later. */
      if (readfds)
         memcpy(&rfds, readfds, sizeof(rfds));
      if (writefds)
         memcpy(&wfds, writefds, sizeof(wfds));
      if (err_fds)
         memcpy(&efds, err_fds, sizeof(efds));
   }
   else
   {
      /* Necessary to work with epoll wait. */
      event_count = 1;
      ALLOC_EVENTS(1)
   }

#undef ALLOC_EVENTS

   if (readfds)
      FD_ZERO(readfds);
   if (writefds)
      FD_ZERO(writefds);
   if (err_fds)
      FD_ZERO(err_fds);

   /* Vita's epoll takes a microsecond timeout parameter. */
   if (timeout)
      timeout_us = (int)(timeout->tv_usec + (timeout->tv_sec * 1000000));

   ret = sceNetEpollWait(epoll_fd, events, event_count, timeout_us);
   if (ret <= 0)
      goto done;

#define EPOLL_FD_SET(op, in_set, out_set) \
   if ((event->events & (op)) && FD_ISSET(event->data.fd, (in_set))) \
   { \
      FD_SET(event->data.fd, (out_set)); \
      j++; \
   }

   for (i = 0, j = 0; i < ret; i++)
   {
      SceNetEpollEvent *event = &events[i];

      /* Sanity check */
      if (event->data.fd < 0 || event->data.fd >= nfds)
         continue;

      EPOLL_FD_SET(SCE_NET_EPOLLIN,  &rfds, readfds)
      EPOLL_FD_SET(SCE_NET_EPOLLOUT, &wfds, writefds)
      EPOLL_FD_SET(SCE_NET_EPOLLERR, &efds, err_fds)
   }

   ret = j;

#undef EPOLL_FD_SET

done:
   free(events);
   sceNetEpollDestroy(epoll_fd);

   return ret;
#else
   return select(nfds, readfds, writefds, err_fds, timeout);
#endif
}

#ifdef NETWORK_HAVE_POLL
int socket_poll(struct pollfd *fds, unsigned nfds, int timeout)
{
#if defined(_WIN32)
   /* select() exists on 9x, XP, Vista+, and Xbox XTL. WSAPoll does not.
    * A Winsock fd_set is a count and an array that select() reads up to
    * the count, and FD_SET drops what passes FD_SETSIZE (64), so more
    * sockets than that get sets sized for them. */
   fd_set sets[3];
   fd_set *rfds = &sets[0], *wfds = &sets[1], *efds = &sets[2];
   void   *big  = NULL;
   struct timeval tv, *ptv = NULL;
   unsigned i;
   int ret;
   int nready = 0;

   if (nfds && !fds)
      return -1;

   if (nfds > FD_SETSIZE)
   {
      size_t one = offsetof(fd_set, fd_array) + nfds * sizeof(SOCKET);
      if (!(big = malloc(3 * one)))
         return -1;
      rfds = (fd_set*)big;
      wfds = (fd_set*)((char*)big + one);
      efds = (fd_set*)((char*)big + 2 * one);
   }
   rfds->fd_count = 0;
   wfds->fd_count = 0;
   efds->fd_count = 0;

   for (i = 0; i < nfds; i++)
   {
      SOCKET s = (SOCKET)fds[i].fd;

      fds[i].revents = 0;

      if (s == INVALID_SOCKET)
      {
         fds[i].revents = POLLNVAL;
         nready++;
         continue;
      }

      if (fds[i].events & (POLLIN | POLLRDNORM | POLLRDBAND | POLLPRI))
         rfds->fd_array[rfds->fd_count++] = s;
      if (fds[i].events & (POLLOUT | POLLWRNORM | POLLWRBAND))
         wfds->fd_array[wfds->fd_count++] = s;
      efds->fd_array[efds->fd_count++] = s;
   }

   if (timeout >= 0)
   {
      tv.tv_sec  = (long)timeout / 1000;
      tv.tv_usec = ((long)timeout % 1000) * 1000;
      ptv = &tv;
   }

   /* Winsock ignores nfds and walks the fd_set. */
   ret = socket_select(0, rfds, wfds, efds, ptv);
   if (ret < 0)
   {
      free(big);
      return ret;
   }

   for (i = 0; i < nfds; i++)
   {
      SOCKET s = (SOCKET)fds[i].fd;

      if (fds[i].revents & POLLNVAL)
         continue;

      if (FD_ISSET(s, rfds))
         fds[i].revents |= (short)(fds[i].events &
               (POLLIN | POLLRDNORM | POLLRDBAND | POLLPRI));
      if (FD_ISSET(s, wfds))
         fds[i].revents |= (short)(fds[i].events &
               (POLLOUT | POLLWRNORM | POLLWRBAND));
      if (FD_ISSET(s, efds))
         fds[i].revents |= POLLERR;
      if (fds[i].revents)
         nready++;
   }

   free(big);
   return nready;
#elif defined(VITA)
   int i, j;
   int epoll_fd;
   SceNetEpollEvent *events     = NULL;
   int              event_count = (int)nfds;
   int              ret         = -1;

   if (event_count < 0)
      return SCE_NET_ERROR_EINVAL;

   epoll_fd = sceNetEpollCreate("socket_poll", 0);
   if (epoll_fd < 0)
      return SCE_NET_ERROR_ENOMEM;

#define ALLOC_EVENTS(count) \
   events = (SceNetEpollEvent*)calloc((count), sizeof(*events)); \
   if (!events) \
   { \
      ret = SCE_NET_ERROR_ENOMEM; \
      goto done; \
   }

   if (event_count)
   {
      ALLOC_EVENTS(event_count)

      for (i = 0; i < event_count; i++)
      {
         struct pollfd    *fd    = &fds[i];
         SceNetEpollEvent *event = &events[i];

         fd->revents = 0;

         if (fd->fd < 0)
            continue;

         event->events  = fd->events;
         event->data.fd = fd->fd;

         ret = sceNetEpollControl(epoll_fd, SCE_NET_EPOLL_CTL_ADD,
            fd->fd, event);
         if (ret < 0)
            goto done;
      }

      memset(events, 0, event_count * sizeof(*events));
   }
   else
   {
      /* Necessary to work with epoll wait. */
      event_count = 1;
      ALLOC_EVENTS(1)
   }

#undef ALLOC_EVENTS

   /* Vita's epoll takes a microsecond timeout parameter. */
   if (timeout > 0)
      timeout *= 1000;

   ret = sceNetEpollWait(epoll_fd, events, event_count, timeout);
   if (ret <= 0)
      goto done;

   for (i = 0, j = 0; i < ret; i++)
   {
      unsigned k;
      SceNetEpollEvent *event = &events[i];

      /* Sanity check */
      if (event->data.fd < 0)
         continue;

      for (k = 0; k < nfds; k++)
      {
         struct pollfd *fd = &fds[k];

         if (fd->fd == event->data.fd)
         {
            fd->revents = event->events;
            j++;
            break;
         }
      }
   }

   ret = j;

done:
   free(events);
   sceNetEpollDestroy(epoll_fd);

   return ret;
#elif defined(_3DS)
   int i;
   int timeout_quotient;
   int timeout_remainder;
   int ret = -1;

#define TIMEOUT_DIVISOR 100
   if (timeout <= TIMEOUT_DIVISOR)
      return poll(fds, nfds, timeout);

   timeout_quotient = timeout / TIMEOUT_DIVISOR;
   for (i = 0; i < timeout_quotient; i++)
   {
      ret = poll(fds, nfds, TIMEOUT_DIVISOR);
      /* Success or error. */
      if (ret)
         return ret;
   }

   timeout_remainder = timeout % TIMEOUT_DIVISOR;
   if (timeout_remainder)
      ret = poll(fds, nfds, timeout_remainder);

   return ret;
#undef TIMEOUT_DIVISOR

#elif defined(GEKKO) && !defined(GEKKO_NATIVE)
   return net_poll(fds, nfds, timeout);
#else
   return poll(fds, nfds, timeout);
#endif
}
#endif

bool socket_wait(int fd, bool *rd, bool *wr, int timeout)
{
#ifdef NETWORK_HAVE_POLL
   struct pollfd fds = {0};

   NET_POLL_FD(fd, &fds);

   if (rd && *rd)
   {
      NET_POLL_EVENT(POLLIN, &fds);
      *rd = false;
   }
   if (wr && *wr)
   {
      NET_POLL_EVENT(POLLOUT, &fds);
      *wr = false;
   }

   if (socket_poll(&fds, 1, timeout) < 0)
      return false;

   if (rd && NET_POLL_HAS_EVENT(POLLIN, &fds))
      *rd = true;
   if (wr && NET_POLL_HAS_EVENT(POLLOUT, &fds))
      *wr = true;

   return !NET_POLL_HAS_EVENT((POLLERR | POLLNVAL), &fds);
#else
   fd_set rfd, wfd, efd;
   struct timeval tv, *ptv = NULL;

   FD_ZERO(&rfd);
   FD_ZERO(&wfd);
   FD_ZERO(&efd);

   if (rd && *rd)
   {
      FD_SET(fd, &rfd);
      *rd = false;
   }
   if (wr && *wr)
   {
      FD_SET(fd, &wfd);
      *wr = false;
   }
   FD_SET(fd, &efd);

   if (timeout >= 0)
   {
      tv.tv_sec  = (unsigned)timeout / 1000;
      tv.tv_usec = ((unsigned)timeout % 1000) * 1000;
      ptv = &tv;
   }

   if (socket_select(fd + 1, &rfd, &wfd, &efd, ptv) < 0)
      return false;

   if (rd && FD_ISSET(fd, &rfd))
      *rd = true;
   if (wr && FD_ISSET(fd, &wfd))
      *wr = true;

   return !FD_ISSET(fd, &efd);
#endif
}

bool socket_send_all_blocking(int fd, const void *data_, size_t len,
      bool no_signal)
{
   const uint8_t *data = (const uint8_t*)data_;
   int           flags = no_signal ? MSG_NOSIGNAL : 0;

   while (len)
   {
      ssize_t ret = send(fd, (const char*)data, NET_IO_LEN(len), flags);

      if (!ret)
         continue;

      if (ret < 0)
      {
         if (!isagain((int)ret))
            return false;
      }
      else
      {
         data += ret;
         len  -= ret;
      }
   }

   return true;
}

#ifndef RETRO_DISABLE_HOST_CLOCK
bool socket_send_all_blocking_with_timeout(int fd,
      const void *data_, size_t len,
      int timeout, bool no_signal)
{
   const uint8_t *data    = (const uint8_t*)data_;
   int           flags    = no_signal ? MSG_NOSIGNAL : 0;
   retro_time_t  deadline = cpu_features_get_time_usec();

   if (timeout > 0)
      deadline += (retro_time_t)timeout * 1000;
   else
      deadline += 5000000;

   while (len)
   {
      ssize_t ret = send(fd, (const char*)data, NET_IO_LEN(len), flags);

      if (!ret)
         continue;

      if (ret < 0)
      {
         int _timeout;
         bool ready = true;

         if (!isagain((int)ret))
            return false;

         _timeout = (int)((deadline - cpu_features_get_time_usec()) / 1000);
         if (_timeout <= 0)
            return false;

         if (!socket_wait(fd, NULL, &ready, _timeout) || !ready)
            return false;
      }
      else
      {
         data += ret;
         len  -= ret;
      }
   }

   return true;
}
#endif

ssize_t socket_send_all_nonblocking(int fd, const void *data_, size_t len,
      bool no_signal)
{
   const uint8_t *data = (const uint8_t*)data_;
   int           flags = no_signal ? MSG_NOSIGNAL : 0;

   while (len)
   {
      ssize_t ret = send(fd, (const char*)data, NET_IO_LEN(len), flags);

      if (!ret)
         break;

      if (ret < 0)
      {
         if (isagain((int)ret))
            break;

         return -1;
      }
      else
      {
         data += ret;
         len  -= ret;
      }
   }

   return (ssize_t)((size_t)data - (size_t)data_);
}

#ifndef RETRO_DISABLE_HOST_CLOCK
/* Bytes a second of a slow link, where it can not be watched */
#define NET_SLOW_LINK (32 * 1024)

bool socket_transfer_moving(int fd, void *data_, size_t len, bool out,
      int timeout, size_t sent, bool (*stop)(void *userdata), void *userdata)
{
   uint8_t     *data   = (uint8_t*)data_;
   retro_time_t quiet  = (retro_time_t)(timeout > 0 ? timeout : 5000) * 1000;
   retro_time_t until  = 0;
   int          unsent = -1;
   bool         waited = false;

   while (len)
   {
      retro_time_t now;
      ssize_t      n;
      int          wait;
      bool         ready = true, err = false;

      if (stop && stop(userdata))
         return false;
      n = out ? socket_send_all_nonblocking(fd, data, len, true)
              : socket_receive_all_nonblocking(fd, &err, data, len);
      if (n < 0 || err)
         return false;
      data += n;
      len  -= (size_t)n;
      if (!len)
         break;

      now = cpu_features_get_time_usec();
      if (n || !until)
         until = now + quiet;
      else if (waited)
      {
         int left = socket_unsent(fd);
         if (left >= 0)
         {
            if (left < unsent)
               until = now + quiet;
            unsent   = left;
         }
         else if (!out && now >= until)
         {
            until += (retro_time_t)(sent / NET_SLOW_LINK) * 1000000;
            sent   = 0;
         }
      }
      if (now >= until)
         return false;

      /* a few looks at what is unsent before the time is up */
      wait = (int)(quiet / 4000);
      if (stop && wait > 50)
         wait = 50;
      if ((retro_time_t)wait * 1000 > until - now)
         wait = (int)((until - now) / 1000) + 1;
      if (!socket_wait(fd, out ? NULL : &ready, out ? &ready : NULL, wait))
         return false;
      waited = !ready;
   }
   return true;
}
#endif

bool socket_bind(int fd, void *data)
{
   struct addrinfo *addr = (struct addrinfo*)data;

   {
      int on = 1;

      setsockopt(fd, SOL_SOCKET, SO_REUSEADDR,
         (char*)&on, sizeof(on));
   }

   return !bind(fd, addr->ai_addr, (socklen_t)addr->ai_addrlen);
}

int socket_connect(int fd, void *data)
{
   struct addrinfo *addr = (struct addrinfo*)data;

#ifdef WIIU
   {
      int op = 1;

      setsockopt(fd, SOL_SOCKET, SO_WINSCALE, &op, sizeof(op));

      if (addr->ai_socktype == SOCK_STREAM)
      {
         int recvsz = WIIU_RCVBUF;
         int sendsz = WIIU_SNDBUF;

         setsockopt(fd, SOL_SOCKET, SO_TCPSACK, &op, sizeof(op));
         setsockopt(fd, SOL_SOCKET, SO_RUSRBUF, &op, sizeof(op));
         setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &recvsz, sizeof(recvsz));
         setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &sendsz, sizeof(sendsz));
      }
   }
#endif

   return connect(fd, addr->ai_addr, (socklen_t)addr->ai_addrlen);
}

/* Where the platform keeps socket errors in errno (or WSAGetLastError
 * on Windows), a failed socket_connect_with_timeout() leaves the reason
 * there too, so callers can report it.  A non-blocking connect reports
 * a refused or unreachable peer through SO_ERROR rather than errno, and
 * a timeout through nothing at all, so both are copied over by hand. */
#if defined(_WIN32) || (!defined(__PS3__) && !defined(VITA) \
      && !defined(WIIU) && !(defined(GEKKO) && !defined(GEKKO_NATIVE)) \
      && !defined(_3DS))
#define SOCKET_CONNECT_SETS_ERROR
static void socket_set_last_error(int err)
{
#ifdef _WIN32
   WSASetLastError(err);
#else
   errno = err;
#endif
}
#endif

int socket_connect_begin(int fd, void *data)
{
   int result;
   if (fd < 0 || !data || !socket_nonblock(fd))
      return SOCKET_CONNECT_ERROR;
   result = socket_connect(fd, data);
   if (!result)
      return SOCKET_CONNECT_READY;
   return isinprogress(result) || isagain(result)
      ? SOCKET_CONNECT_PENDING : SOCKET_CONNECT_ERROR;
}

int socket_connect_step(int fd, void *data)
{
   int result;
   if (fd < 0 || !data)
      return SOCKET_CONNECT_ERROR;
#ifdef NETWORK_HAVE_POLL
   {
      struct pollfd fds = {0};
      NET_POLL_FD(fd, &fds);
      NET_POLL_EVENT(POLLOUT, &fds);
      result = socket_poll(&fds, 1, 0);
      if (result < 0)
         return SOCKET_CONNECT_ERROR;
      if (!result || !NET_POLL_HAS_EVENT(POLLOUT | POLLERR | POLLHUP | POLLNVAL, &fds))
         return SOCKET_CONNECT_PENDING;
   }
#else
   {
      fd_set writable, errors;
      struct timeval timeout;
#ifndef _WIN32
      if (fd >= FD_SETSIZE)
         return SOCKET_CONNECT_ERROR;
#endif
      FD_ZERO(&writable);
      FD_ZERO(&errors);
      FD_SET(fd, &writable);
      FD_SET(fd, &errors);
      timeout.tv_sec = timeout.tv_usec = 0;
      result = socket_select(fd + 1, NULL, &writable, &errors, &timeout);
      if (result < 0)
         return SOCKET_CONNECT_ERROR;
      if (!result || (!FD_ISSET(fd, &writable) && !FD_ISSET(fd, &errors)))
         return SOCKET_CONNECT_PENDING;
   }
#endif
#if defined(GEKKO) && !defined(GEKKO_NATIVE)
   result = socket_connect(fd, data);
   if (!result || -result == EISCONN)
      return SOCKET_CONNECT_READY;
#elif defined(_3DS) || defined(GEKKO_NATIVE)
   result = socket_connect(fd, data);
   if (!result || errno == EISCONN)
      return SOCKET_CONNECT_READY;
#elif defined(WIIU)
   result = socket_connect(fd, data);
   if (!result || socketlasterr() == SO_EISCONN)
      return SOCKET_CONNECT_READY;
#else
   {
      int error = -1;
      socklen_t size = sizeof(error);
      result = getsockopt(fd, SOL_SOCKET, SO_ERROR, (char*)&error, &size);
      if (result < 0 || size != sizeof(error))
         return SOCKET_CONNECT_ERROR;
      if (!error)
         return SOCKET_CONNECT_READY;
#ifdef SOCKET_CONNECT_SETS_ERROR
      socket_set_last_error(error);
#endif
      return SOCKET_CONNECT_ERROR;
   }
#endif
#if defined(GEKKO) || defined(GEKKO_NATIVE) || defined(_3DS) || defined(WIIU)
   return isinprogress(result) || isagain(result)
      ? SOCKET_CONNECT_PENDING : SOCKET_CONNECT_ERROR;
#endif
}

bool socket_connect_with_timeout(int fd, void *data, int timeout)
{
   int res;
   struct addrinfo *addr = (struct addrinfo*)data;

   if (!socket_nonblock(fd))
      return false;

#ifdef WIIU
   {
      int op = 1;

      setsockopt(fd, SOL_SOCKET, SO_WINSCALE, &op, sizeof(op));

      if (addr->ai_socktype == SOCK_STREAM)
      {
         int recvsz = WIIU_RCVBUF;
         int sendsz = WIIU_SNDBUF;

         setsockopt(fd, SOL_SOCKET, SO_TCPSACK, &op, sizeof(op));
         setsockopt(fd, SOL_SOCKET, SO_RUSRBUF, &op, sizeof(op));
         setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &recvsz, sizeof(recvsz));
         setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &sendsz, sizeof(sendsz));
      }
   }
#endif

   res = connect(fd, addr->ai_addr, (socklen_t)addr->ai_addrlen);
   if (res)
   {
      bool ready = true;
      bool waited;

      if (!isinprogress(res) && !isagain(res))
         return false;

      if (timeout <= 0)
         timeout = 5000;

      waited = socket_wait(fd, NULL, &ready, timeout);
      if (!waited || !ready)
      {
#ifdef SOCKET_CONNECT_SETS_ERROR
         int       err   = 0;
         socklen_t errsz = sizeof(err);
         getsockopt(fd, SOL_SOCKET, SO_ERROR, (char*)&err, &errsz);
         if (err)
            socket_set_last_error(err);
         /* Poll/select succeeded but the socket never became writable:
          * that is the timeout.  A failed poll/select already left its
          * own errno. */
         else if (waited && !ready)
         {
#if defined(_WIN32)
            socket_set_last_error(WSAETIMEDOUT);
#elif defined(ETIMEDOUT)
            socket_set_last_error(ETIMEDOUT);
#endif
         }
#endif
         return false;
      }
   }

#if defined(GEKKO) && !defined(GEKKO_NATIVE)
   /* libogc does not have getsockopt implemented */
   res = connect(fd, addr->ai_addr, addr->ai_addrlen);
   if (res < 0 && -res != EISCONN)
      return false;
#elif defined(_3DS) || defined(GEKKO_NATIVE)
   /* libctru getsockopt does not return expected value; on the Wii,
    * connecting again is what works under emulation too */
   if ((connect(fd, addr->ai_addr, addr->ai_addrlen) < 0) && errno != EISCONN)
      return false;
#elif defined(WIIU)
   /* On WiiU, getsockopt() returns -1 and sets lastsocketerr() (Wii's
    * equivalent to errno) to 16. */
   if ((connect(fd, addr->ai_addr, addr->ai_addrlen) == -1)
         && socketlasterr() != SO_EISCONN)
      return false;
#else
   {
      int       err = -1;
      socklen_t errsz = sizeof(err);

      getsockopt(fd, SOL_SOCKET, SO_ERROR, (char*)&err, &errsz);
      if (err)
      {
#ifdef SOCKET_CONNECT_SETS_ERROR
         socket_set_last_error(err);
#endif
         return false;
      }
   }
#endif

   return true;
}

int socket_create(
      const char *name,
      enum socket_domain   domain_type,
      enum socket_type     socket_type,
      enum socket_protocol protocol_type)
{
   int domain   = 0;
   int type     = 0;
   int protocol = 0;

   switch (domain_type)
   {
      case SOCKET_DOMAIN_INET:
         domain = AF_INET;
         break;
      default:
         break;
   }

   switch (socket_type)
   {
      case SOCKET_TYPE_DATAGRAM:
         type = SOCK_DGRAM;
         break;
      case SOCKET_TYPE_STREAM:
         type = SOCK_STREAM;
         break;
      case SOCKET_TYPE_SEQPACKET:
      default:
         /* TODO/FIXME - implement */
         break;
   }

   switch (protocol_type)
   {
      case SOCKET_PROTOCOL_TCP:
         protocol = IPPROTO_TCP;
         break;
      case SOCKET_PROTOCOL_UDP:
         protocol = IPPROTO_UDP;
         break;
      case SOCKET_PROTOCOL_NONE:
      default:
         break;
   }

#ifdef VITA
   return sceNetSocket(name, domain, type, protocol);
#else
   return (int)socket(domain, type, protocol);
#endif
}

void socket_set_target(void *data, socket_target_t *in_addr)
{
   struct sockaddr_in *out_target = (struct sockaddr_in*)data;

#ifdef GEKKO
   out_target->sin_len          = 8;
#endif
   switch (in_addr->domain)
   {
      case SOCKET_DOMAIN_INET:
         out_target->sin_family = AF_INET;
         break;
      default:
         out_target->sin_family = 0;
         break;
   }
   out_target->sin_port         = htons(in_addr->port);
   inet_pton(AF_INET, in_addr->server, &out_target->sin_addr);
}
