/* Copyright  (C) 2010-2022 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (net_socket.h).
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

#ifndef _LIBRETRO_SDK_NET_SOCKET_H
#define _LIBRETRO_SDK_NET_SOCKET_H

#include <stddef.h>
#include <stdint.h>
#include <boolean.h>

#include <net/net_compat.h>

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

enum socket_domain
{
   SOCKET_DOMAIN_INET = 0
};

enum socket_type
{
   SOCKET_TYPE_DATAGRAM = 0,
   SOCKET_TYPE_STREAM,
   SOCKET_TYPE_SEQPACKET
};

enum socket_protocol
{
   SOCKET_PROTOCOL_NONE = 0,
   SOCKET_PROTOCOL_TCP,
   SOCKET_PROTOCOL_UDP
};

enum socket_connect_result
{
   SOCKET_CONNECT_ERROR = -1,
   SOCKET_CONNECT_PENDING,
   SOCKET_CONNECT_READY
};

typedef struct socket_target
{
   unsigned port;
   const char *server;
   enum socket_domain domain;
   enum socket_protocol prot;
} socket_target_t;

int socket_init(void **address, uint16_t port, const char *server,
      enum socket_type type, int family);

int socket_next(void **address);

int socket_close(int fd);

bool socket_set_block(int fd, bool block);

/* TODO: all callers should be converted to socket_set_block() */
bool socket_nonblock(int fd);

/**
 * socket_unsent:
 * @fd                 : a connected TCP socket.
 *
 * Bytes that were sent on @fd and that the peer has not acknowledged:
 * less than before, and it is taking them.
 *
 * Returns: the number of bytes, -1 where the platform does not say.
 */
int socket_unsent(int fd);

/**
 * socket_keepalive:
 * @idle     : seconds without traffic before the peer is asked
 * @interval : and from then on, every so many
 *
 * Has the system ask the peer of a TCP connection whether it still knows
 * of it. One that was restarted, or lost the connection otherwise, says so,
 * and the socket fails; without it a side that only waits never finds out.
 * One that is there, however busy, answers by itself. A peer that cannot be
 * reached is given up on after 10 of them.
 *
 * Returns: false where that cannot be set for a socket.
 **/
bool socket_keepalive(int fd, unsigned idle, unsigned interval);

int socket_select(int nfds, fd_set *readfds, fd_set *writefds,
      fd_set *errorfds, struct timeval *timeout);

#ifdef NETWORK_HAVE_POLL
int socket_poll(struct pollfd *fds, unsigned nfds, int timeout);
#endif

bool socket_wait(int fd, bool *rd, bool *wr, int timeout);

bool socket_send_all_blocking(int fd, const void *data_, size_t len, bool no_signal);

#ifndef RETRO_DISABLE_HOST_CLOCK
bool socket_send_all_blocking_with_timeout(int fd,
      const void *data_, size_t len, int timeout, bool no_signal);
#endif

ssize_t socket_send_all_nonblocking(int fd, const void *data_, size_t len,
      bool no_signal);

bool socket_receive_all_blocking(int fd, void *data_, size_t len);

#ifndef RETRO_DISABLE_HOST_CLOCK
bool socket_receive_all_blocking_with_timeout(int fd,
      void *data_, size_t len, int timeout);

/**
 * socket_transfer_moving:
 * @data    : what to send, or where to receive.
 * @out     : send, or receive.
 * @timeout : milliseconds without any movement, 0 for 5 seconds.
 * @sent    : for a receive, bytes sent before it that may be on their way
 *            still. Where socket_unsent() has no figure the wait is longer
 *            by what they take on a slow link.
 * @stop    : asked at least every 50 ms whether to give up, or NULL.
 *
 * All @len bytes on a non-blocking stream socket, for as long as some go
 * through or the peer takes what was sent before: no limit to the whole.
 */
bool socket_transfer_moving(int fd, void *data, size_t len, bool out,
      int timeout, size_t sent, bool (*stop)(void *userdata), void *userdata);
#endif

ssize_t socket_receive_all_nonblocking(int fd, bool *error,
      void *data_, size_t len);

bool socket_bind(int fd, void *data);

int socket_connect(int fd, void *data);

/* A resolved addrinfo, never a hostname. Begin once on a fresh descriptor;
 * step only after PENDING, and stop after a terminal result. A successful
 * begin leaves it nonblocking. Caller holds the address and closes to cancel.
 * No resolution, clock, retry loop or wait; caller schedules/deadlines it. */
int socket_connect_begin(int fd, void *data);
int socket_connect_step(int fd, void *data);

bool socket_connect_with_timeout(int fd, void *data, int timeout);

int socket_create(
      const char *name,
      enum socket_domain domain_type,
      enum socket_type socket_type,
      enum socket_protocol protocol_type);

void socket_set_target(void *data, socket_target_t *in_addr);

RETRO_END_DECLS

#endif
