/* Netplay's socket buffers, over a socket that gives and takes as told.
 *
 * The code between the BEGIN/END markers of netplay_frontend.c runs here
 * with its memcpy counted: a savestate that arrives over many polls may
 * not be copied again at each of them. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include <boolean.h>
#include <libretro.h>

#include "../../../network/netplay/netplay_private.h"

static unsigned failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { printf("      FAIL: %s\n", msg); failures++; } } while (0)

#define WIRE_SIZE (1 << 22)

static uint8_t wire[WIRE_SIZE];
static size_t wire_written, wire_read;
static size_t give_max, take_room;
static size_t copied;
static unsigned sends;
static bool socket_broken;

static ssize_t test_send(const void *data, size_t len, size_t room)
{
   sends++;
   if (socket_broken)
      return -1;
   if (len > room)
      len = room;
   if (len > sizeof(wire) - wire_written)
      len = sizeof(wire) - wire_written;
   memcpy(wire + wire_written, data, len);
   wire_written += len;
   return (ssize_t)len;
}

/* Takes take_room bytes in all until that is set again */
ssize_t socket_send_all_nonblocking(int fd, const void *data, size_t len,
      bool no_signal)
{
   ssize_t sent = test_send(data, len, take_room);
   if (sent > 0 && take_room != (size_t)-1)
      take_room -= sent;
   return sent;
}

bool socket_send_all_blocking_with_timeout(int fd, const void *data, size_t len,
      int timeout, bool no_signal)
{
   return test_send(data, len, (size_t)-1) == (ssize_t)len;
}

ssize_t socket_receive_all_nonblocking(int fd, bool *err, void *data,
      size_t len)
{
   size_t have = wire_written - wire_read;
   if (!len || socket_broken)
   {
      *err = true;
      return -1;
   }
   if (len > have)
      len = have;
   if (len > give_max)
      len = give_max;
   memcpy(data, wire + wire_read, len);
   wire_read += len;
   return (ssize_t)len;
}

static void *test_memcpy(void *out, const void *in, size_t len)
{
   copied += len;
   return memcpy(out, in, len);
}

#define memcpy test_memcpy
#include "socket_buffer_fragment.c"
#undef memcpy

static uint8_t pattern(size_t i)
{
   return (uint8_t)(i * 31 + (i >> 8) * 7 + (i >> 16));
}

static void wire_clear(void)
{
   wire_written = wire_read = 0;
   give_max     = take_room = (size_t)-1;
   copied       = 0;
   sends        = 0;
   socket_broken = false;
}

static void sbuf_new(struct socket_buffer *sbuf, size_t size)
{
   memset(sbuf, 0, sizeof(*sbuf));
   sbuf->data  = (unsigned char*)malloc(size);
   sbuf->bufsz = size;
}

/* A state that arrives a piece per poll, each of which starts over */
static void t_recv_pieces(void)
{
   struct socket_buffer sbuf;
   size_t i, state = 1 << 20;
   unsigned polls  = 0;
   uint32_t header[2];
   const uint8_t *taken = NULL;

   printf("   recv: a state in 256 pieces is not copied\n");
   wire_clear();
   sbuf_new(&sbuf, 2 * state);
   for (i = 0; i < sizeof(header) + state; i++)
      wire[i] = pattern(i);
   wire_written = sizeof(header) + state;
   give_max     = 4096;

   for (polls = 0; polls < 1000 && !taken; polls++)
   {
      if (     netplay_recv(&sbuf, 0, header, sizeof(header))
                  == (ssize_t)sizeof(header)
            && netplay_recv(&sbuf, 0, NULL, state) == (ssize_t)state)
         taken = netplay_recv_taken(&sbuf, state, NULL);
      else
         netplay_recv_reset(&sbuf);
   }
   CHECK(taken != NULL, "the state arrived");
   CHECK(polls > 200, "it took many polls");
   for (i = 0; taken && i < state; i++)
      if (taken[i] != pattern(sizeof(header) + i))
         break;
   CHECK(i == state, "the state is whole");
   CHECK(copied == polls * sizeof(header), "only headers were copied");
   netplay_recv_flush(&sbuf);
   CHECK(!sbuf.start && !sbuf.read && !sbuf.end, "an empty buffer begins at the front");
   free(sbuf.data);
}

/* Every message size at every offset of a small buffer, edge included */
static void t_recv_wrap(void)
{
   size_t bufsz = 23, start, len, i;
   unsigned wrapped_seen = 0;

   printf("   recv: copied or taken, at and around the edge\n");
   for (start = 0; start < bufsz; start++)
      for (len = 1; len < bufsz; len++)
      {
         struct socket_buffer sbuf;
         uint8_t out[32], wrapped[32];
         const uint8_t *taken;
         ssize_t ret;

         wire_clear();
         sbuf_new(&sbuf, bufsz);
         sbuf.start = sbuf.read = sbuf.end = start;
         for (i = 0; i < len; i++)
            wire[i] = pattern(i + start);
         wire_written = len - 1;
         memset(out, 0xee, sizeof(out));

         ret = netplay_recv(&sbuf, 0, out, len);
         CHECK(ret == (ssize_t)len - 1, "short read says what there is");
         CHECK(out[0] == 0xee && sbuf.read == start, "short read takes nothing");
         netplay_recv_reset(&sbuf);
         wire_written = len;

         ret = netplay_recv(&sbuf, 0, out, len);
         CHECK(ret == (ssize_t)len, "full read");
         taken = netplay_recv_taken(&sbuf, len, wrapped);
         for (i = 0; i < len; i++)
            if (out[i] != pattern(i + start) || taken[i] != out[i])
               break;
         CHECK(i == len, "same bytes copied and taken");
         if (taken == wrapped)
            wrapped_seen++;
         CHECK((taken == wrapped) == (start + len > bufsz), "put together only if it wraps");

         netplay_recv_reset(&sbuf);
         CHECK(netplay_recv(&sbuf, 0, NULL, len) == (ssize_t)len, "read again after a reset");
         netplay_recv_flush(&sbuf);
         CHECK(!buf_used(&sbuf), "flushed");
         free(sbuf.data);
      }
   CHECK(wrapped_seen > 0, "some wrapped");
}

/* A buffer that grows between a message's header and its payload */
static void t_resize(void)
{
   size_t bufsz = 23, start, i;

   printf("   recv: a buffer that grows part way through a message\n");
   for (start = 0; start < bufsz; start++)
   {
      struct socket_buffer sbuf;
      uint8_t head[4], wrapped[60];
      const uint8_t *taken;

      wire_clear();
      sbuf_new(&sbuf, bufsz);
      sbuf.start = sbuf.read = sbuf.end = start;
      for (i = 0; i < 64; i++)
         wire[i] = pattern(i);
      wire_written = 64;
      CHECK(netplay_recv(&sbuf, 0, head, sizeof(head)) == (ssize_t)sizeof(head), "header");
      CHECK(netplay_resize_socket_buffer(&sbuf, 80), "grown");
      CHECK(netplay_recv(&sbuf, 0, NULL, 60) == 60, "payload");
      taken = netplay_recv_taken(&sbuf, 60, wrapped);
      for (i = 0; i < 60 && taken[i] == pattern(i + 4); i++);
      CHECK(i == 60 && taken != wrapped, "whole and in one piece");
      free(sbuf.data);
   }
}

/* What a peer reads is what was queued, in order, however the socket
 * takes it */
static void t_send(void)
{
   static uint8_t state[200000];
   static const size_t rooms[] = { 0, 1, 11, 12, 13, 5000, 150000, 200012, (size_t)-1 };
   size_t r, i;

   printf("   send: a state goes out in order, copied only where it must be\n");
   for (i = 0; i < sizeof(state); i++)
      state[i] = pattern(i);

   for (r = 0; r < sizeof(rooms) / sizeof(rooms[0]); r++)
   {
      struct socket_buffer sbuf;
      uint8_t input[12];
      size_t went;

      memset(input, 0x5a, sizeof(input));
      wire_clear();
      sbuf_new(&sbuf, 2 * sizeof(state));
      take_room = rooms[r];

      CHECK(netplay_send(&sbuf, 0, input, sizeof(input)), "queue input");
      CHECK(!sends, "a small command waits for the flush");
      CHECK(netplay_send(&sbuf, 0, state, sizeof(state)), "send the state");
      went = wire_written > sizeof(input) ? wire_written - sizeof(input) : 0;
      CHECK(copied == sizeof(input) + sizeof(state) - went, "copied only what did not go out");
      CHECK(netplay_send(&sbuf, 0, input, sizeof(input)), "queue more input");
      take_room = (size_t)-1;
      CHECK(netplay_send_flush(&sbuf, 0, false), "flush");

      CHECK(wire_written == sizeof(state) + 2 * sizeof(input), "all went out");
      CHECK(!memcmp(wire, input, sizeof(input)), "input first");
      CHECK(!memcmp(wire + sizeof(input), state, sizeof(state)), "then the state");
      CHECK(!memcmp(wire + sizeof(input) + sizeof(state), input, sizeof(input)), "then input");
      free(sbuf.data);
   }

   {
      struct socket_buffer sbuf;
      printf("   send: larger than the buffer, and a broken socket\n");
      wire_clear();
      sbuf_new(&sbuf, 64);
      take_room = 1000;
      CHECK(netplay_send(&sbuf, 0, state, sizeof(state)), "larger than the buffer");
      CHECK(wire_written == sizeof(state) && !memcmp(wire, state, sizeof(state)), "whole");
      socket_broken = true;
      CHECK(!netplay_send(&sbuf, 0, state, sizeof(state)), "a broken socket is told");
      CHECK(netplay_recv(&sbuf, 0, NULL, 1) == -1, "to the reader too");
      free(sbuf.data);
   }
}

int main(void)
{
   printf("Netplay socket buffers\n");
   t_recv_pieces();
   t_recv_wrap();
   t_resize();
   t_send();
   if (failures)
      printf("%u FAILED\n", failures);
   else
      printf("all passed\n");
   return failures ? 1 : 0;
}
