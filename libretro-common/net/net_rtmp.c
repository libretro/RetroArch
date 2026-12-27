/* Copyright (C) 2026 The RetroArch team.
 * SPDX-License-Identifier: MIT
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 */
#include <retro_posix_source.h>
#include <stdlib.h>
#include <string.h>

#include <net/net_rtmp_chunk.h>
#include <net/net_rtmp_handshake.h>
#include <net/net_rtmp_receive.h>
#include <net/net_rtmp_control.h>
#include <net/net_rtmp_command.h>
#include <net/net_rtmp_reply.h>
#include <net/net_rtmp_publish.h>
#include <net/net_rtmp_session.h>
#include <net/net_rtmp_socket.h>
#include <net/net_rtmp_client.h>

#if !defined(NET_RTMP_ONLY) || defined(NET_RTMP_WITH_SOCKET) \
      || defined(NET_RTMP_WITH_CLIENT)
#include <net/net_socket.h>
#ifdef HAVE_SSL
#include <net/net_socket_ssl.h>
#endif
#endif

/* Every piece builds by default. The tests build a piece at a time:
 * define NET_RTMP_ONLY and a NET_RTMP_WITH_<piece> per piece wanted, of
 * CHUNK, HANDSHAKE, RECEIVE, CONTROL, COMMAND, REPLY, PUBLISH, SESSION,
 * SOCKET, CLIENT. */

#if !defined(NET_RTMP_ONLY) || defined(NET_RTMP_WITH_CHUNK)
struct net_rtmp_chunk
{
   net_rtmp_span_t spans[3];
   size_t count, index, offset, remaining, in_chunk, header_size, header_offset;
   uint32_t timestamp;
   unsigned chunk_size, chunk_id;
   uint8_t header[18];
   bool active;
};
#endif

#if !defined(NET_RTMP_ONLY) || defined(NET_RTMP_WITH_HANDSHAKE)
struct net_rtmp_handshake
{
   size_t sent, received;
   unsigned receive_stage;
   uint8_t c1[1537], c2[1536];
   bool failed;
};
#endif

#if !defined(NET_RTMP_ONLY) || defined(NET_RTMP_WITH_RECEIVE)
struct receive_stream
{
   size_t used;
   uint32_t timestamp, delta, stamp, length, stream;
   unsigned id, type;
   bool valid, active, extended;
};

enum receive_stage { RECEIVE_BASIC, RECEIVE_ID, RECEIVE_HEADER, RECEIVE_EXTENDED, RECEIVE_PAYLOAD };
struct net_rtmp_receive
{
   struct receive_stream *streams;
   uint8_t *storage;
   size_t limit, have, need, left;
   unsigned count, chunk_size, id, fmt, current, ready;
   enum receive_stage stage;
   uint8_t header[11], extension[4];
   bool failed, finished;
};
#endif

#if !defined(NET_RTMP_ONLY) || defined(NET_RTMP_WITH_CONTROL)
struct net_rtmp_control
{
   uint64_t received, acknowledged, output_ack;
   uint32_t window, bandwidth, peer_ack, ping, response_window;
   unsigned limit_type, output_type;
   uint8_t output[6];
   bool failed, ping_pending, window_pending, borrowed;
};
#endif

#if !defined(NET_RTMP_ONLY) || defined(NET_RTMP_WITH_COMMAND)
struct command_writer
{
   uint8_t *data;
   size_t capacity, used;
   bool failed;
};
#endif

#if !defined(NET_RTMP_ONLY) || defined(NET_RTMP_WITH_REPLY)
struct reply_container
{
   net_rtmp_span_t key;
   uint32_t remaining;
   unsigned root;
   bool named, value_pending;
};
struct net_rtmp_reply
{
   net_rtmp_reply_info_t info;
   struct reply_container stack[8];
   const uint8_t *data;
   size_t size, offset;
   unsigned depth, roots, objects, fields;
   bool failed, done;
};
#endif

#if !defined(NET_RTMP_ONLY) || defined(NET_RTMP_WITH_PUBLISH)
enum publish_wait { PUBLISH_CONNECT, PUBLISH_CREATE, PUBLISH_START };
struct net_rtmp_publish
{
   net_rtmp_command_config_t config;
   net_rtmp_reply_t *reply;
   char *strings;
   size_t output_size;
   uint32_t stream, input_stream, create_transaction;
   enum net_rtmp_publish_state state;
   enum net_rtmp_publish_error error;
   enum net_rtmp_command command;
   enum publish_wait wait;
   uint8_t output[10000];
   bool pending, borrowed, input, legacy;
};
#endif

#if !defined(NET_RTMP_ONLY) || defined(NET_RTMP_WITH_SESSION)
enum session_output
{
   SESSION_OUTPUT_NONE, SESSION_OUTPUT_CONTROL,
   SESSION_OUTPUT_PUBLISH, SESSION_OUTPUT_SIZE, SESSION_OUTPUT_CLOSE
};
struct net_rtmp_session
{
   net_rtmp_handshake_t *handshake;
   net_rtmp_publish_t *publish;
   net_rtmp_control_t *control;
   net_rtmp_receive_t *receive;
   net_rtmp_chunk_t *chunk, *media;
   net_rtmp_span_t view;
   uint64_t sent, acknowledged;
   uint32_t peer_ack;
   size_t close_size;
   unsigned chunk_size;
   enum net_rtmp_session_state state;
   enum session_output owner;
   uint8_t size_bytes[4];
   uint8_t close_bytes[34];
   bool borrowed, handshake_view, reply, media_active, media_complete;
   bool media_wire;
};
#endif

#if !defined(NET_RTMP_ONLY) || defined(NET_RTMP_WITH_SOCKET)
struct net_rtmp_socket
{
   net_rtmp_session_t *session;
#ifdef HAVE_SSL
   void *ssl;
#endif
   size_t offset, size;
   size_t output_at, output_size;
   int fd;
   uint8_t input[4096];
   /* What goes out next, a chunk's header with its payload and the chunks
    * after it: each would be a packet, and through TLS a record, of its
    * own. As much as one record holds. */
   uint8_t output[16384];
   bool failed;
#ifdef HAVE_SSL
   bool tls_pending;
#endif
};
#endif

#if !defined(NET_RTMP_ONLY) || defined(NET_RTMP_WITH_CLIENT)
struct net_rtmp_client
{
   net_rtmp_session_t *session;
   net_rtmp_socket_t *transport;
   net_resolve_t *resolver;
   struct addrinfo *address;
   const char *hostname;
#ifdef HAVE_SSL
   void *ssl;
#endif
   enum net_rtmp_client_state state;
   int fd;
   bool secure;
};
#endif

#if !defined(NET_RTMP_ONLY) || defined(NET_RTMP_WITH_CHUNK)

static void rtmp_be(uint8_t *p, uint32_t v, unsigned n)
{
   unsigned i;
   for (i = 0; i < n; i++)
      p[n - i - 1] = (uint8_t)(v >> (i * 8));
}

static unsigned rtmp_basic(uint8_t *p, unsigned fmt, unsigned id)
{
   if (id < 64)
   {
      p[0] = (uint8_t)((fmt << 6) | id);
      return 1;
   }
   id -= 64;
   p[0] = (uint8_t)((fmt << 6) | (id >= 256 ? 1 : 0));
   p[1] = (uint8_t)id;
   if (id < 256)
      return 2;
   p[2] = (uint8_t)(id >> 8);
   return 3;
}

static void rtmp_header(net_rtmp_chunk_t *c, bool first,
      uint32_t stream, unsigned type)
{
   unsigned n = rtmp_basic(c->header, first ? 0 : 3, c->chunk_id);
   if (first)
   {
      rtmp_be(c->header + n, c->timestamp < 0xffffff ? c->timestamp : 0xffffff, 3);
      rtmp_be(c->header + n + 3, (uint32_t)c->remaining, 3);
      c->header[n + 6] = (uint8_t)type;
      c->header[n + 7] = (uint8_t)stream;
      c->header[n + 8] = (uint8_t)(stream >> 8);
      c->header[n + 9] = (uint8_t)(stream >> 16);
      c->header[n + 10] = (uint8_t)(stream >> 24);
      n += 11;
   }
   if (c->timestamp >= 0xffffff)
   {
      rtmp_be(c->header + n, c->timestamp, 4);
      n += 4;
   }
   c->header_size = n;
   c->header_offset = 0;
   c->in_chunk = c->remaining < c->chunk_size ? c->remaining : c->chunk_size;
}

net_rtmp_chunk_t *net_rtmp_chunk_new(unsigned size)
{
   net_rtmp_chunk_t *c;
   if (!size || size > 0x7fffffff)
      return NULL;
   c = (net_rtmp_chunk_t*)calloc(1, sizeof(*c));
   if (c)
      c->chunk_size = size;
   return c;
}

bool net_rtmp_chunk_size(net_rtmp_chunk_t *c, unsigned size)
{
   if (!c || c->active || !size || size > 0x7fffffff)
      return false;
   c->chunk_size = size;
   return true;
}

bool net_rtmp_chunk_push(net_rtmp_chunk_t *c, unsigned id,
      uint32_t stream, unsigned type, uint32_t timestamp,
      const net_rtmp_span_t *spans, size_t count)
{
   size_t i, total = 0;
   if (!c || c->active || id < 2 || id > 65599 || !type || type > 255
         || count > 3 || (count && !spans))
      return false;
   for (i = 0; i < count; i++)
   {
      if (!spans[i].data || !spans[i].size || spans[i].size > 0xffffff - total)
         return false;
      total += spans[i].size;
   }
   for (i = 0; i < count; i++)
      c->spans[i] = spans[i];
   c->count = count;
   c->index = c->offset = 0;
   c->remaining = total;
   c->timestamp = timestamp;
   c->chunk_id = id;
   c->active = true;
   rtmp_header(c, true, stream, type);
   return true;
}

bool net_rtmp_chunk_get(net_rtmp_chunk_t *c, net_rtmp_span_t *span)
{
   size_t left;
   if (!c || !span || !c->active)
      return false;
   if (c->header_offset < c->header_size)
   {
      span->data = c->header + c->header_offset;
      span->size = c->header_size - c->header_offset;
      return true;
   }
   left = c->spans[c->index].size - c->offset;
   span->data = (const uint8_t*)c->spans[c->index].data + c->offset;
   span->size = left < c->in_chunk ? left : c->in_chunk;
   return true;
}

bool net_rtmp_chunk_consume(net_rtmp_chunk_t *c, size_t size)
{
   net_rtmp_span_t span;
   if (!net_rtmp_chunk_get(c, &span) || size > span.size)
      return false;
   if (!size)
      return true;
   if (c->header_offset < c->header_size)
      c->header_offset += size;
   else
   {
      c->offset += size;
      c->remaining -= size;
      c->in_chunk -= size;
      if (c->offset == c->spans[c->index].size)
      {
         c->index++;
         c->offset = 0;
      }
      if (!c->in_chunk && c->remaining)
         rtmp_header(c, false, 0, 0);
   }
   if (!c->remaining && c->header_offset == c->header_size)
   {
      c->active = false;
      memset(c->spans, 0, sizeof(c->spans));
   }
   return true;
}

bool net_rtmp_chunk_boundary(const net_rtmp_chunk_t *c)
{
   return c && (!c->active || !c->header_offset);
}

void net_rtmp_chunk_free(net_rtmp_chunk_t *c)
{
   free(c);
}
#endif

#if !defined(NET_RTMP_ONLY) || defined(NET_RTMP_WITH_HANDSHAKE)

static void handshake_time(uint8_t *p, uint32_t time)
{
   p[0] = (uint8_t)(time >> 24);
   p[1] = (uint8_t)(time >> 16);
   p[2] = (uint8_t)(time >> 8);
   p[3] = (uint8_t)time;
}

net_rtmp_handshake_t *net_rtmp_handshake_new(
      const uint8_t random[1528], uint32_t time)
{
   net_rtmp_handshake_t *h;
   if (!random)
      return NULL;
   h = (net_rtmp_handshake_t*)calloc(1, sizeof(*h));
   if (!h)
      return NULL;
   h->c1[0] = 3;
   handshake_time(h->c1 + 1, time);
   memcpy(h->c1 + 9, random, 1528);
   return h;
}

bool net_rtmp_handshake_get(net_rtmp_handshake_t *h, net_rtmp_span_t *span)
{
   if (!h || !span || h->failed)
      return false;
   if (h->sent < 1537)
   {
      span->data = h->c1 + h->sent;
      span->size = 1537 - h->sent;
   }
   else if (h->receive_stage >= 2 && h->sent < 3073)
   {
      span->data = h->c2 + (h->sent - 1537);
      span->size = 3073 - h->sent;
   }
   else
      return false;
   return true;
}

bool net_rtmp_handshake_consume(net_rtmp_handshake_t *h, size_t size)
{
   net_rtmp_span_t span;
   if (!net_rtmp_handshake_get(h, &span) || size > span.size)
      return false;
   h->sent += size;
   return true;
}

int net_rtmp_handshake_status(const net_rtmp_handshake_t *h)
{
   if (!h || h->failed)
      return NET_RTMP_HANDSHAKE_ERROR;
   return h->sent == 3073 && h->receive_stage == 3
      ? NET_RTMP_HANDSHAKE_DONE : NET_RTMP_HANDSHAKE_PENDING;
}

int net_rtmp_handshake_feed(net_rtmp_handshake_t *h,
      const void *data, size_t size, size_t *consumed, uint32_t time)
{
   const uint8_t *p = (const uint8_t*)data;
   size_t n, i, start;
   if (consumed)
      *consumed = 0;
   if (!h || h->failed || !consumed || (!data && size))
      return NET_RTMP_HANDSHAKE_ERROR;
   if (!size || h->receive_stage == 3)
      return net_rtmp_handshake_status(h);
   if (!h->receive_stage)
   {
      *consumed = 1;
      if (p[0] != 3)
         goto failed;
      h->receive_stage = 1;
      return NET_RTMP_HANDSHAKE_PENDING;
   }
   n = size < 1536 - h->received ? size : 1536 - h->received;
   if (h->receive_stage == 1)
   {
      memcpy(h->c2 + h->received, p, n);
      h->received += n;
      *consumed = n;
      if (h->received == 1536)
      {
         if (h->c2[4] || h->c2[5] || h->c2[6] || h->c2[7])
            goto failed;
         handshake_time(h->c2 + 4, time);
         h->received = 0;
         h->receive_stage = 2;
      }
   }
   else
   {
      start = h->received;
      for (i = 0; i < n; i++)
      {
         h->received++;
         *consumed = i + 1;
         if ((start + i < 4 || start + i >= 8) && p[i] != h->c1[start + i + 1])
            goto failed;
      }
      if (h->received == 1536)
         h->receive_stage = 3;
   }
   return net_rtmp_handshake_status(h);
failed:
   h->failed = true;
   return NET_RTMP_HANDSHAKE_ERROR;
}

void net_rtmp_handshake_free(net_rtmp_handshake_t *h)
{
   free(h);
}
#endif

#if !defined(NET_RTMP_ONLY) || defined(NET_RTMP_WITH_RECEIVE)

static uint32_t receive_be(const uint8_t *p, unsigned n)
{
   uint32_t value = 0;
   unsigned i;
   for (i = 0; i < n; i++)
      value = (value << 8) | p[i];
   return value;
}

net_rtmp_receive_t *net_rtmp_receive_new(size_t limit, unsigned streams)
{
   net_rtmp_receive_t *r;
   if (!limit || limit > 0xffffff || !streams || streams > 64
         || limit > (size_t)-1 / streams)
      return NULL;
   r = (net_rtmp_receive_t*)calloc(1, sizeof(*r));
   if (!r)
      return NULL;
   r->streams = (struct receive_stream*)calloc(streams, sizeof(*r->streams));
   r->storage = (uint8_t*)malloc(limit * streams);
   if (!r->streams || !r->storage)
   {
      net_rtmp_receive_free(r);
      return NULL;
   }
   r->limit = limit;
   r->count = streams;
   r->chunk_size = 128;
   return r;
}

static bool receive_prepare(net_rtmp_receive_t *r, uint32_t stamp);

static bool receive_select(net_rtmp_receive_t *r)
{
   unsigned i, empty = r->count;
   for (i = 0; i < r->count; i++)
   {
      if (r->streams[i].id == r->id)
         break;
      if (!r->streams[i].id)
         empty = i;
   }
   if (i == r->count)
   {
      if (empty == r->count || r->fmt)
         return false;
      i = empty;
      r->streams[i].id = r->id;
   }
   if (r->fmt && !r->streams[i].valid)
      return false;
   r->current = i;
   r->have = 0;
   r->need = r->fmt == 0 ? 11 : r->fmt == 1 ? 7 : r->fmt == 2 ? 3 : 0;
   r->stage = RECEIVE_HEADER;
   if (!r->need)
   {
      if (!r->streams[i].extended)
         return receive_prepare(r, r->streams[i].stamp);
      r->stage = RECEIVE_EXTENDED;
      r->need = 4;
   }
   return true;
}

static bool receive_prepare(net_rtmp_receive_t *r, uint32_t stamp)
{
   struct receive_stream *s = r->streams + r->current;
   uint32_t length = s->length, stream = s->stream, timestamp, delta;
   unsigned type = s->type;
   if (r->fmt <= 1)
   {
      length = receive_be(r->header + 3, 3);
      type = r->header[6];
   }
   if (!r->fmt)
      stream = (uint32_t)r->header[7] | ((uint32_t)r->header[8] << 8)
         | ((uint32_t)r->header[9] << 16) | ((uint32_t)r->header[10] << 24);
   delta = r->fmt == 3 ? s->delta : stamp;
   timestamp = !r->fmt ? stamp : s->active ? s->timestamp : s->timestamp + delta;
   if (length > r->limit || !type || (s->active &&
            (length != s->length || type != s->type || stream != s->stream
             || timestamp != s->timestamp || (r->fmt && r->fmt != 3 && stamp != s->delta))))
      return false;
   if (!s->active)
      s->used = 0;
   s->length = length;
   s->stream = stream;
   s->timestamp = timestamp;
   s->delta = delta;
   s->type = type;
   s->valid = s->active = true;
   if (r->fmt != 3)
      s->stamp = stamp;
   r->left = length - s->used;
   if (r->left > r->chunk_size)
      r->left = r->chunk_size;
   r->stage = RECEIVE_PAYLOAD;
   if (!length)
   {
      s->active = false;
      r->ready = r->current + 1;
      r->stage = RECEIVE_BASIC;
   }
   return true;
}

int net_rtmp_receive_feed(net_rtmp_receive_t *r,
      const void *data, size_t size, size_t *consumed)
{
   const uint8_t *p = (const uint8_t*)data;
   struct receive_stream *s;
   size_t n;
   uint32_t stamp;
   if (consumed)
      *consumed = 0;
   if (!r || r->failed || r->finished || !consumed || (!data && size))
      return NET_RTMP_RECEIVE_ERROR;
   if (r->ready)
      return NET_RTMP_RECEIVE_MESSAGE;
   if (!size)
      return NET_RTMP_RECEIVE_MORE;
   if (r->stage == RECEIVE_BASIC)
   {
      r->fmt = p[0] >> 6;
      r->id = p[0] & 63;
      *consumed = 1;
      if (r->id >= 2)
      {
         if (!receive_select(r))
            goto failed;
      }
      else
      {
         r->stage = RECEIVE_ID;
         r->have = 0;
         r->need = r->id ? 2 : 1;
      }
      return r->ready ? NET_RTMP_RECEIVE_MESSAGE : NET_RTMP_RECEIVE_MORE;
   }
   if (r->stage == RECEIVE_PAYLOAD)
   {
      s = r->streams + r->current;
      n = size < r->left ? size : r->left;
      if (n > 4096)
         n = 4096;
      memcpy(r->storage + r->limit * r->current + s->used, p, n);
      s->used += n;
      r->left -= n;
      *consumed = n;
      if (!r->left)
         r->stage = RECEIVE_BASIC;
      if (s->used == s->length)
      {
         s->active = false;
         r->ready = r->current + 1;
         return NET_RTMP_RECEIVE_MESSAGE;
      }
      return NET_RTMP_RECEIVE_MORE;
   }
   n = size < r->need - r->have ? size : r->need - r->have;
   memcpy((r->stage == RECEIVE_EXTENDED ? r->extension : r->header) + r->have, p, n);
   r->have += n;
   *consumed = n;
   if (r->have != r->need)
      return NET_RTMP_RECEIVE_MORE;
   if (r->stage == RECEIVE_ID)
   {
      r->id = 64 + r->header[0] + (r->need == 2 ? (unsigned)r->header[1] * 256 : 0);
      if (!receive_select(r))
         goto failed;
      return r->ready ? NET_RTMP_RECEIVE_MESSAGE : NET_RTMP_RECEIVE_MORE;
   }
   s = r->streams + r->current;
   if (r->stage == RECEIVE_HEADER)
   {
      stamp = r->fmt == 3 ? s->stamp : receive_be(r->header, 3);
      if (r->fmt != 3)
         s->extended = stamp == 0xffffff;
      if (s->extended)
      {
         r->stage = RECEIVE_EXTENDED;
         r->have = 0;
         r->need = 4;
         return NET_RTMP_RECEIVE_MORE;
      }
   }
   else
      stamp = receive_be(r->extension, 4);
   if (r->fmt == 3 && stamp != s->stamp)
      goto failed;
   if (!receive_prepare(r, stamp))
      goto failed;
   return r->ready ? NET_RTMP_RECEIVE_MESSAGE : NET_RTMP_RECEIVE_MORE;
failed:
   r->failed = true;
   return NET_RTMP_RECEIVE_ERROR;
}

bool net_rtmp_receive_get(net_rtmp_receive_t *r, net_rtmp_message_t *message)
{
   struct receive_stream *s;
   if (!r || r->failed || !r->ready || !message)
      return false;
   s = r->streams + r->ready - 1;
   message->payload.data = r->storage + r->limit * (r->ready - 1);
   message->payload.size = s->length;
   message->timestamp = s->timestamp;
   message->stream_id = s->stream;
   message->chunk_id = s->id;
   message->type = s->type;
   return true;
}

bool net_rtmp_receive_release(net_rtmp_receive_t *r)
{
   if (!r || r->failed || !r->ready)
      return false;
   r->ready = 0;
   return true;
}

bool net_rtmp_receive_size(net_rtmp_receive_t *r, unsigned size)
{
   if (!r || r->failed || r->finished || r->stage != RECEIVE_BASIC || !size || size > 0x7fffffff)
      return false;
   r->chunk_size = size;
   return true;
}

bool net_rtmp_receive_abort(net_rtmp_receive_t *r, unsigned id)
{
   unsigned i;
   if (!r || r->failed || r->finished || r->stage != RECEIVE_BASIC || id < 2 || id > 65599)
      return false;
   for (i = 0; i < r->count; i++)
      if (r->streams[i].id == id)
      {
         if (r->ready == i + 1)
            return false;
         r->streams[i].active = false;
         r->streams[i].used = 0;
         break;
      }
   return true;
}

bool net_rtmp_receive_finish(net_rtmp_receive_t *r)
{
   unsigned i;
   if (!r || r->failed || r->ready || r->stage != RECEIVE_BASIC)
      return false;
   for (i = 0; i < r->count; i++)
      if (r->streams[i].active)
         return false;
   r->finished = true;
   return true;
}

void net_rtmp_receive_free(net_rtmp_receive_t *r)
{
   if (!r)
      return;
   free(r->streams);
   free(r->storage);
   free(r);
}
#endif

#if !defined(NET_RTMP_ONLY) || defined(NET_RTMP_WITH_CONTROL)

static uint32_t control_read(const uint8_t *p)
{
   return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)
      | ((uint32_t)p[2] << 8) | p[3];
}

static void control_write(uint8_t *p, uint32_t value)
{
   p[0] = (uint8_t)(value >> 24);
   p[1] = (uint8_t)(value >> 16);
   p[2] = (uint8_t)(value >> 8);
   p[3] = (uint8_t)value;
}

net_rtmp_control_t *net_rtmp_control_new(void)
{
   net_rtmp_control_t *c = (net_rtmp_control_t*)calloc(1, sizeof(*c));
   if (c)
      c->limit_type = 2;
   return c;
}

bool net_rtmp_control_received(net_rtmp_control_t *c, size_t size)
{
   if (!c || c->failed)
      return false;
   if ((uint64_t)size > (uint64_t)-1 - c->received)
   {
      c->failed = true;
      return false;
   }
   c->received += size;
   return true;
}

int net_rtmp_control_handle(net_rtmp_control_t *c,
      net_rtmp_receive_t *receive, const net_rtmp_message_t *m)
{
   const uint8_t *p;
   uint32_t value, limit;
   unsigned event, kind;
   if (!c || c->failed || !m)
      return NET_RTMP_CONTROL_ERROR;
   if (m->type < 1 || m->type > 6)
      return NET_RTMP_CONTROL_OTHER;
   p = (const uint8_t*)m->payload.data;
   if (!p || m->stream_id || (m->type != 4 && m->chunk_id != 2))
      goto invalid;
   if (m->type == 4)
   {
      if (m->payload.size < 2)
         goto invalid;
      event = ((unsigned)p[0] << 8) | p[1];
      if (event == 3)
      {
         if (m->payload.size != 10)
            goto invalid;
      }
      else if (event <= 4 || event == 6 || event == 7)
      {
         if (m->payload.size != 6)
            goto invalid;
         if (event == 6)
         {
            if (c->ping_pending)
               return NET_RTMP_CONTROL_BUSY;
            c->ping = control_read(p + 2);
            c->ping_pending = true;
         }
      }
      return NET_RTMP_CONTROL_HANDLED;
   }
   if (m->payload.size != (m->type == 6 ? 5 : 4))
      goto invalid;
   value = control_read(p);
   switch (m->type)
   {
      case 1:
         if (!net_rtmp_receive_size(receive, value))
            goto invalid;
         break;
      case 2:
         if (!net_rtmp_receive_abort(receive, value))
            goto invalid;
         break;
      case 3:
         c->peer_ack = value;
         break;
      case 5:
         if (!value)
            goto invalid;
         c->window = value;
         break;
      case 6:
         kind = p[4];
         if (!value || kind > 2)
            goto invalid;
         if (kind == 2 && c->limit_type != 0)
            break;
         limit = kind == 1 && c->bandwidth && c->bandwidth < value
            ? c->bandwidth : value;
         if (limit != c->bandwidth && c->window_pending)
            return NET_RTMP_CONTROL_BUSY;
         if (limit != c->bandwidth)
         {
            c->response_window = limit;
            c->window_pending = true;
         }
         c->bandwidth = limit;
         c->limit_type = kind == 2 ? 0 : kind;
         break;
   }
   return NET_RTMP_CONTROL_HANDLED;
invalid:
   c->failed = true;
   return NET_RTMP_CONTROL_ERROR;
}

bool net_rtmp_control_get(net_rtmp_control_t *c, net_rtmp_message_t *m)
{
   if (!c || !m || c->failed)
      return false;
   if (!c->borrowed)
   {
      if (c->ping_pending)
      {
         c->output_type = 4;
         c->output[0] = 0;
         c->output[1] = 7;
         control_write(c->output + 2, c->ping);
      }
      else if (c->window_pending)
      {
         c->output_type = 5;
         control_write(c->output, c->response_window);
      }
      else if (c->window && c->received - c->acknowledged >= c->window)
      {
         c->output_type = 3;
         c->output_ack = c->received;
         control_write(c->output, (uint32_t)c->received);
      }
      else
         return false;
      c->borrowed = true;
   }
   m->payload.data = c->output;
   m->payload.size = c->output_type == 4 ? 6 : 4;
   m->type = c->output_type;
   m->chunk_id = 2;
   m->stream_id = 0;
   m->timestamp = 0;
   return true;
}

bool net_rtmp_control_ack(net_rtmp_control_t *c)
{
   if (!c || !c->borrowed)
      return false;
   if (c->output_type == 4)
      c->ping_pending = false;
   else if (c->output_type == 5)
      c->window_pending = false;
   else
      c->acknowledged = c->output_ack;
   c->borrowed = false;
   return true;
}

bool net_rtmp_control_status(const net_rtmp_control_t *c,
      net_rtmp_control_status_t *s)
{
   if (!c || !s || c->failed)
      return false;
   s->received = c->received;
   s->peer_ack = c->peer_ack;
   s->bandwidth = c->bandwidth;
   s->window = c->window;
   return true;
}

bool net_rtmp_control_free(net_rtmp_control_t *c)
{
   if (c && c->borrowed)
      return false;
   free(c);
   return true;
}
#endif

#if !defined(NET_RTMP_ONLY) || defined(NET_RTMP_WITH_COMMAND)

static void command_bytes(struct command_writer *w, const void *data, size_t size)
{
   if (w->failed || size > w->capacity - w->used)
   {
      w->failed = true;
      return;
   }
   memcpy(w->data + w->used, data, size);
   w->used += size;
}

static void command_marker(struct command_writer *w, uint8_t marker)
{
   command_bytes(w, &marker, 1);
}

static void command_string(struct command_writer *w, const char *text, bool property)
{
   size_t size = 0;
   uint8_t length[2];
   if (!text)
   {
      w->failed = true;
      return;
   }
   while (size <= 4096 && text[size])
      size++;
   if (size > 4096)
   {
      w->failed = true;
      return;
   }
   if (!property)
      command_marker(w, 2);
   length[0] = (uint8_t)(size >> 8);
   length[1] = (uint8_t)size;
   command_bytes(w, length, 2);
   command_bytes(w, text, size);
}

static void command_number(struct command_writer *w, uint32_t value)
{
   uint64_t bits = 0;
   uint32_t high = value;
   unsigned bit = 0, i;
   if (value)
   {
      while (high >>= 1)
         bit++;
      bits = ((uint64_t)(1023 + bit) << 52)
         | (((uint64_t)value << (52 - bit)) & (((uint64_t)1 << 52) - 1));
   }
   if (w->failed || w->capacity - w->used < 9)
   {
      w->failed = true;
      return;
   }
   w->data[w->used++] = 0;
   for (i = 0; i < 8; i++)
      w->data[w->used++] = (uint8_t)(bits >> (56 - i * 8));
}

static void command_property(struct command_writer *w, const char *name, const char *value)
{
   command_string(w, name, true);
   command_string(w, value, false);
}

static bool command_caps_valid(const net_rtmp_codec_caps_t *c)
{
   const net_rtmp_codec_capability_t *entry, *previous;
   unsigned i, j, k, count;
   if (!c)
      return true;
   if (c->video_count > 16 || c->audio_count > 16
         || (c->video_count && !c->video) || (c->audio_count && !c->audio))
      return false;
   count = c->video_count + c->audio_count;
   for (i = 0; i < count; i++)
   {
      entry = i < c->video_count ? c->video + i : c->audio + i - c->video_count;
      if (!entry->flags || entry->flags > 7 || entry->fourcc[4])
         return false;
      for (k = 0; k < 4; k++)
         if ((unsigned char)entry->fourcc[k] < 32 || (unsigned char)entry->fourcc[k] > 126)
            return false;
      for (j = 0; j < i; j++)
      {
         previous = j < c->video_count ? c->video + j : c->audio + j - c->video_count;
         if (!memcmp(entry->fourcc, previous->fourcc, 4))
            return false;
      }
   }
   return true;
}

static void command_caps_map(struct command_writer *w, const char *name,
      const net_rtmp_codec_capability_t *entries, unsigned count)
{
   unsigned i;
   if (!count)
      return;
   command_string(w, name, true);
   command_marker(w, 3);
   for (i = 0; i < count; i++)
   {
      command_string(w, entries[i].fourcc, true);
      command_number(w, entries[i].flags);
   }
   command_bytes(w, "\0\0\11", 3);
}

static void command_caps(struct command_writer *w, const net_rtmp_codec_caps_t *c)
{
   unsigned i, count;
   if (!c || !(count = c->video_count + c->audio_count))
      return;
   command_string(w, "fourCcList", true);
   command_marker(w, 10);
   for (i = 4; i; i--)
      command_marker(w, (uint8_t)((uint32_t)count >> ((i - 1) * 8)));
   for (i = 0; i < c->video_count; i++)
      command_string(w, c->video[i].fourcc, false);
   for (i = 0; i < c->audio_count; i++)
      command_string(w, c->audio[i].fourcc, false);
   command_caps_map(w, "videoFourCcInfoMap", c->video, c->video_count);
   command_caps_map(w, "audioFourCcInfoMap", c->audio, c->audio_count);
}

bool net_rtmp_command_encode_caps(enum net_rtmp_command command,
      const net_rtmp_command_config_t *c, const net_rtmp_codec_caps_t *caps,
      void *output, size_t capacity, size_t *size)
{
   static const char *const names[] =
   { "connect", "createStream", "publish", "deleteStream", "releaseStream", "FCPublish" };
   struct command_writer w;
   uint32_t transaction;
   if (size)
      *size = 0;
   if (!size || !c || !output || !capacity || command < NET_RTMP_CONNECT
         || command > NET_RTMP_FC_PUBLISH || (caps && command != NET_RTMP_CONNECT)
         || !command_caps_valid(caps))
      return false;
   transaction = command == NET_RTMP_CONNECT ? 1
      : command == NET_RTMP_PUBLISH || command == NET_RTMP_DELETE_STREAM ? 0 : c->transaction;
   if ((command == NET_RTMP_CREATE_STREAM || command == NET_RTMP_RELEASE_STREAM
            || command == NET_RTMP_FC_PUBLISH) && !transaction)
      return false;
   if (command == NET_RTMP_DELETE_STREAM && !c->stream)
      return false;
   if ((command == NET_RTMP_PUBLISH || command == NET_RTMP_RELEASE_STREAM
            || command == NET_RTMP_FC_PUBLISH) && (!c->name || !*c->name))
      return false;
   if (command == NET_RTMP_CONNECT && (!c->application || !*c->application || !c->url || !*c->url))
      return false;
   w.data = (uint8_t*)output;
   w.capacity = capacity;
   w.used = 0;
   w.failed = false;
   command_string(&w, names[command], false);
   command_number(&w, transaction);
   if (command == NET_RTMP_CONNECT)
   {
      command_marker(&w, 3);
      command_property(&w, "app", c->application);
      command_property(&w, "tcUrl", c->url);
      command_property(&w, "flashVer", "FMLE/3.0 (compatible; RetroArch)");
      command_string(&w, "fpad", true);
      command_bytes(&w, "\1\0", 2);
      command_string(&w, "objectEncoding", true);
      command_number(&w, 0);
      command_caps(&w, caps);
      command_bytes(&w, "\0\0\11", 3);
   }
   else
   {
      command_marker(&w, 5);
      if (command == NET_RTMP_PUBLISH || command == NET_RTMP_RELEASE_STREAM
            || command == NET_RTMP_FC_PUBLISH)
         command_string(&w, c->name, false);
      if (command == NET_RTMP_PUBLISH)
         command_string(&w, "live", false);
      if (command == NET_RTMP_DELETE_STREAM)
         command_number(&w, c->stream);
   }
   if (w.failed)
      return false;
   *size = w.used;
   return true;
}

bool net_rtmp_command_encode(enum net_rtmp_command command,
      const net_rtmp_command_config_t *c, void *output, size_t capacity, size_t *size)
{
   return net_rtmp_command_encode_caps(command, c, NULL, output, capacity, size);
}
#endif

#if !defined(NET_RTMP_ONLY) || defined(NET_RTMP_WITH_REPLY)

static bool reply_take(net_rtmp_reply_t *r, size_t size, const uint8_t **data)
{
   if (size > r->size - r->offset)
      return false;
   *data = r->data + r->offset;
   r->offset += size;
   return true;
}

static uint32_t reply_uint(const uint8_t *p, unsigned size)
{
   uint32_t value = 0;
   unsigned i;
   for (i = 0; i < size; i++)
      value = (value << 8) | p[i];
   return value;
}

static bool reply_text(net_rtmp_reply_t *r, unsigned width, net_rtmp_span_t *text)
{
   const uint8_t *p;
   uint32_t size;
   if (!reply_take(r, width, &p))
      return false;
   size = reply_uint(p, width);
   if (!reply_take(r, size, &p))
      return false;
   text->data = p;
   text->size = size;
   return true;
}

static bool reply_name(net_rtmp_span_t key, const char *name, size_t size)
{
   return key.size == size && !memcmp(key.data, name, size);
}

static bool reply_integer(const uint8_t *p, uint32_t *value)
{
   uint64_t bits = ((uint64_t)reply_uint(p, 4) << 32) | reply_uint(p + 4, 4);
   uint64_t fraction = bits & (((uint64_t)1 << 52) - 1), mantissa;
   unsigned exponent = (unsigned)((bits >> 52) & 2047), shift;
   if (!exponent && !fraction)
   {
      *value = 0;
      return true;
   }
   if ((bits >> 63) || exponent < 1023 || exponent > 1054)
      return false;
   shift = 52 - (exponent - 1023);
   mantissa = ((uint64_t)1 << 52) | fraction;
   if (mantissa & (((uint64_t)1 << shift) - 1))
      return false;
   *value = (uint32_t)(mantissa >> shift);
   return true;
}

net_rtmp_reply_t *net_rtmp_reply_new(void)
{
   return (net_rtmp_reply_t*)calloc(1, sizeof(net_rtmp_reply_t));
}

bool net_rtmp_reply_begin(net_rtmp_reply_t *r, unsigned type, const void *data, size_t size)
{
   const uint8_t *p = (const uint8_t*)data;
   if (!r || r->data || !data || !size || size > 0xffffff
         || (type != 20 && type != 17) || (type == 17 && (size == 1 || p[0])))
      return false;
   r->data = p;
   r->size = size;
   r->offset = type == 17 ? 1 : 0;
   return true;
}

int net_rtmp_reply_step(net_rtmp_reply_t *r)
{
   struct reply_container *parent = NULL, *child;
   net_rtmp_span_t text, key;
   const uint8_t *p;
   unsigned root, marker, field = 0;
   uint32_t value = 0, count = 0;
   bool named;
   key.data = NULL;
   key.size = 0;
   if (!r || !r->data || r->failed)
      return NET_RTMP_REPLY_ERROR;
   if (r->done)
      return NET_RTMP_REPLY_DONE;
   if (r->depth)
   {
      parent = r->stack + r->depth - 1;
      if (!parent->named && !parent->remaining)
      {
         r->depth--;
         return NET_RTMP_REPLY_PROGRESS;
      }
      if (parent->named && !parent->value_pending)
      {
         if (r->size - r->offset >= 3 && !memcmp(r->data + r->offset, "\0\0\11", 3))
         {
            r->offset += 3;
            r->depth--;
            return NET_RTMP_REPLY_PROGRESS;
         }
         if (!reply_text(r, 2, &parent->key))
            goto failed;
         parent->value_pending = true;
         return NET_RTMP_REPLY_PROGRESS;
      }
   }
   else if (r->offset == r->size)
   {
      /* Legacy publishers may receive a name-only callback. */
      if (r->roots < 3 && !(r->roots == 1
               && reply_name(r->info.command, "onFCPublish", 11)))
         goto failed;
      r->done = true;
      return NET_RTMP_REPLY_DONE;
   }
   if (!reply_take(r, 1, &p))
      goto failed;
   marker = p[0];
   root = parent ? parent->root : r->roots++;
   if (parent)
   {
      if (parent->named)
      {
         key = parent->key;
         parent->value_pending = false;
      }
      else
         parent->remaining--;
   }
   if (!r->depth && ((root == 0 && marker != 2 && marker != 12)
            || (root == 1 && marker != 0)))
      goto failed;
   if (r->depth == 1 && root == 3 && parent->named)
   {
      if (reply_name(key, "code", 4))
         field = 1;
      else if (reply_name(key, "level", 5))
         field = 2;
      else if (reply_name(key, "description", 11))
         field = 4;
      if (field && ((r->fields & field) || (marker != 2 && marker != 12)))
         goto failed;
   }
   switch (marker)
   {
      case 0:
         if (!reply_take(r, 8, &p))
            goto failed;
         if (!r->depth && (root == 1 || root == 3))
         {
            if (!reply_integer(p, &value))
               goto failed;
            if (root == 1)
               r->info.transaction = value;
            else
            {
               r->info.stream = value;
               r->info.stream_valid = true;
            }
         }
         break;
      case 1:
         if (!reply_take(r, 1, &p))
            goto failed;
         break;
      case 2:
      case 12:
      case 15:
         if (!reply_text(r, marker == 2 ? 2 : 4, &text))
            goto failed;
         if (!r->depth && root == 0)
            r->info.command = text;
         if (field)
         {
            r->fields |= field;
            if (field == 1)
               r->info.code = text;
            else if (field == 2)
               r->info.level = text;
            else
               r->info.description = text;
         }
         break;
      case 5:
      case 6:
      case 13:
         break;
      case 7:
         if (!reply_take(r, 2, &p) || reply_uint(p, 2) >= r->objects)
            goto failed;
         break;
      case 11:
         if (!reply_take(r, 10, &p))
            goto failed;
         break;
      case 3:
      case 8:
      case 10:
      case 16:
         if (r->depth == 8)
            goto failed;
         named = marker != 10;
         if (marker == 8 || marker == 10)
         {
            if (!reply_take(r, 4, &p))
               goto failed;
            count = reply_uint(p, 4);
            if (!named && count > r->size - r->offset)
               goto failed;
         }
         if (marker == 16 && !reply_text(r, 2, &text))
            goto failed;
         r->objects++;
         child = r->stack + r->depth++;
         child->root = root;
         child->named = named;
         child->value_pending = false;
         child->remaining = count;
         break;
      default:
         goto failed;
   }
   return NET_RTMP_REPLY_PROGRESS;
failed:
   r->failed = true;
   return NET_RTMP_REPLY_ERROR;
}

bool net_rtmp_reply_get(net_rtmp_reply_t *r, net_rtmp_reply_info_t *info)
{
   if (!r || !r->done || r->failed || !info)
      return false;
   *info = r->info;
   return true;
}

void net_rtmp_reply_release(net_rtmp_reply_t *r)
{
   if (r)
      memset(r, 0, sizeof(*r));
}

void net_rtmp_reply_free(net_rtmp_reply_t *r)
{
   free(r);
}
#endif

#if !defined(NET_RTMP_ONLY) || defined(NET_RTMP_WITH_PUBLISH)

static bool publish_length(const char *s, size_t *length)
{
   size_t n = 0;
   if (!s || !*s)
      return false;
   while (n <= 4096 && s[n])
      n++;
   *length = n;
   return n <= 4096;
}

static void publish_fail(net_rtmp_publish_t *p, enum net_rtmp_publish_error error)
{
   if (p->state != NET_RTMP_PUBLISH_FAILED)
   {
      p->state = NET_RTMP_PUBLISH_FAILED;
      p->error = error;
   }
}

static bool publish_command_caps(net_rtmp_publish_t *p, enum net_rtmp_command command,
      const net_rtmp_codec_caps_t *caps)
{
   if (!net_rtmp_command_encode_caps(command, &p->config, caps,
            p->output, sizeof(p->output), &p->output_size))
   {
      publish_fail(p, NET_RTMP_PUBLISH_ERROR_PROTOCOL);
      return false;
   }
   p->command = command;
   p->pending = true;
   return true;
}

static bool publish_command(net_rtmp_publish_t *p, enum net_rtmp_command command)
{
   return publish_command_caps(p, command, NULL);
}

net_rtmp_publish_t *net_rtmp_publish_new_caps(const net_rtmp_publish_config_t *c,
      const net_rtmp_codec_caps_t *caps)
{
   net_rtmp_publish_t *p;
   size_t app, url, name;
   if (!c || !publish_length(c->application, &app) || !publish_length(c->url, &url)
         || !publish_length(c->name, &name))
      return NULL;
   p = (net_rtmp_publish_t*)calloc(1, sizeof(*p));
   if (!p)
      return NULL;
   p->strings = (char*)malloc(app + url + name + 3);
   p->reply = net_rtmp_reply_new();
   if (!p->strings || !p->reply)
   {
      net_rtmp_publish_free(p);
      return NULL;
   }
   memcpy(p->strings, c->application, app + 1);
   memcpy(p->strings + app + 1, c->url, url + 1);
   memcpy(p->strings + app + url + 2, c->name, name + 1);
   p->config.application = p->strings;
   p->config.url = p->strings + app + 1;
   p->config.name = p->strings + app + url + 2;
   p->legacy = c->legacy_commands;
   p->create_transaction = p->legacy ? 4 : 2;
   p->config.transaction = 1;
   if (!publish_command_caps(p, NET_RTMP_CONNECT, caps))
   {
      net_rtmp_publish_free(p);
      return NULL;
   }
   return p;
}

net_rtmp_publish_t *net_rtmp_publish_new(const net_rtmp_publish_config_t *c)
{
   return net_rtmp_publish_new_caps(c, NULL);
}

bool net_rtmp_publish_get(net_rtmp_publish_t *p, net_rtmp_message_t *message)
{
   if (!p || !message || !p->pending || (p->state == NET_RTMP_PUBLISH_FAILED && !p->borrowed))
      return false;
   message->payload.data = p->output;
   message->payload.size = p->output_size;
   message->timestamp = 0;
   message->stream_id = p->command == NET_RTMP_PUBLISH ? p->stream : 0;
   message->chunk_id = 3;
   message->type = 20;
   p->borrowed = true;
   return true;
}

bool net_rtmp_publish_ack(net_rtmp_publish_t *p)
{
   if (!p || !p->pending || !p->borrowed)
      return false;
   p->pending = p->borrowed = false;
   if (p->state == NET_RTMP_PUBLISH_FAILED)
      return true;
   switch (p->command)
   {
      case NET_RTMP_CONNECT:
         p->wait = PUBLISH_CONNECT;
         break;
      case NET_RTMP_RELEASE_STREAM:
         p->config.transaction = 3;
         return publish_command(p, NET_RTMP_FC_PUBLISH);
      case NET_RTMP_FC_PUBLISH:
         p->config.transaction = p->create_transaction;
         return publish_command(p, NET_RTMP_CREATE_STREAM);
      case NET_RTMP_CREATE_STREAM:
         p->wait = PUBLISH_CREATE;
         break;
      case NET_RTMP_PUBLISH:
         p->wait = PUBLISH_START;
         break;
      default:
         publish_fail(p, NET_RTMP_PUBLISH_ERROR_PROTOCOL);
         return false;
   }
   return true;
}

bool net_rtmp_publish_reply(net_rtmp_publish_t *p, const net_rtmp_message_t *message)
{
   if (!p || !message || p->input || p->pending || p->state == NET_RTMP_PUBLISH_FAILED
         || (message->type != 20 && message->type != 17))
      return false;
   if (!net_rtmp_reply_begin(p->reply, message->type, message->payload.data, message->payload.size))
   {
      publish_fail(p, NET_RTMP_PUBLISH_ERROR_PROTOCOL);
      return false;
   }
   p->input_stream = message->stream_id;
   p->input = true;
   return true;
}

static bool publish_text(net_rtmp_span_t text, const char *value)
{
   size_t size = strlen(value);
   return text.size == size && !memcmp(text.data, value, size);
}

static void publish_transition(net_rtmp_publish_t *p, const net_rtmp_reply_info_t *r)
{
   bool result = publish_text(r->command, "_result");
   bool error = publish_text(r->command, "_error") || publish_text(r->level, "error");
   uint32_t expected = p->wait == PUBLISH_CONNECT ? 1 : p->create_transaction;
   if (p->state == NET_RTMP_PUBLISH_NEGOTIATING && p->wait != PUBLISH_START
         && !p->input_stream && r->transaction == expected)
   {
      if (error)
         publish_fail(p, NET_RTMP_PUBLISH_ERROR_REJECTED);
      else if (result && p->wait == PUBLISH_CONNECT)
      {
         if (!publish_text(r->code, "NetConnection.Connect.Success"))
            publish_fail(p, NET_RTMP_PUBLISH_ERROR_PROTOCOL);
         else
         {
            p->config.transaction = p->legacy ? 2 : p->create_transaction;
            publish_command(p, p->legacy ? NET_RTMP_RELEASE_STREAM : NET_RTMP_CREATE_STREAM);
         }
      }
      else if (result)
      {
         if (!r->stream_valid || !r->stream)
            publish_fail(p, NET_RTMP_PUBLISH_ERROR_PROTOCOL);
         else
         {
            p->stream = r->stream;
            p->config.stream = r->stream;
            publish_command(p, NET_RTMP_PUBLISH);
         }
      }
      return;
   }
   if (p->stream && p->input_stream == p->stream && !r->transaction
         && (publish_text(r->command, "onStatus") || publish_text(r->command, "_error")))
   {
      if (error)
         publish_fail(p, NET_RTMP_PUBLISH_ERROR_REJECTED);
      else if (p->wait == PUBLISH_START && publish_text(r->code, "NetStream.Publish.Start"))
         p->state = NET_RTMP_PUBLISH_READY;
   }
}

int net_rtmp_publish_step(net_rtmp_publish_t *p)
{
   net_rtmp_reply_info_t info;
   int result;
   if (!p)
      return NET_RTMP_PUBLISH_ERROR;
   if (p->input)
   {
      if (p->state != NET_RTMP_PUBLISH_FAILED)
      {
         result = net_rtmp_reply_step(p->reply);
         if (result == NET_RTMP_REPLY_PROGRESS)
            return NET_RTMP_PUBLISH_PROGRESS;
         if (result == NET_RTMP_REPLY_ERROR || !net_rtmp_reply_get(p->reply, &info))
            publish_fail(p, NET_RTMP_PUBLISH_ERROR_PROTOCOL);
         else
            publish_transition(p, &info);
      }
      net_rtmp_reply_release(p->reply);
      p->input = false;
      return NET_RTMP_PUBLISH_RELEASE_REPLY;
   }
   if (p->state == NET_RTMP_PUBLISH_FAILED)
      return NET_RTMP_PUBLISH_ERROR;
   return p->state == NET_RTMP_PUBLISH_READY ? NET_RTMP_PUBLISH_ESTABLISHED
      : NET_RTMP_PUBLISH_BUSY;
}

enum net_rtmp_publish_state net_rtmp_publish_status(const net_rtmp_publish_t *p,
      uint32_t *stream, enum net_rtmp_publish_error *error)
{
   if (stream)
      *stream = p ? p->stream : 0;
   if (error)
      *error = p ? p->error : NET_RTMP_PUBLISH_ERROR_PROTOCOL;
   return p ? p->state : NET_RTMP_PUBLISH_FAILED;
}

void net_rtmp_publish_cancel(net_rtmp_publish_t *p)
{
   if (p)
      publish_fail(p, NET_RTMP_PUBLISH_ERROR_CANCELLED);
}

bool net_rtmp_publish_free(net_rtmp_publish_t *p)
{
   if (!p)
      return true;
   if (p->borrowed || p->input)
      return false;
   net_rtmp_reply_free(p->reply);
   free(p->strings);
   free(p);
   return true;
}
#endif

#if !defined(NET_RTMP_ONLY) || defined(NET_RTMP_WITH_SESSION)

net_rtmp_session_t *net_rtmp_session_new_caps(const net_rtmp_publish_config_t *config,
      const uint8_t random[1528], uint32_t time, size_t max_reply, unsigned streams,
      const net_rtmp_codec_caps_t *caps)
{
   net_rtmp_session_t *s = (net_rtmp_session_t*)calloc(1, sizeof(*s));
   if (!s)
      return NULL;
   s->handshake = net_rtmp_handshake_new(random, time);
   s->publish = net_rtmp_publish_new_caps(config, caps);
   s->control = net_rtmp_control_new();
   s->receive = net_rtmp_receive_new(max_reply, streams);
   s->chunk = net_rtmp_chunk_new(128);
   s->media = net_rtmp_chunk_new(128);
   if (!s->handshake || !s->publish || !s->control || !s->receive
         || !s->chunk || !s->media)
   {
      net_rtmp_session_free(s);
      return NULL;
   }
   return s;
}

net_rtmp_session_t *net_rtmp_session_new(const net_rtmp_publish_config_t *config,
      const uint8_t random[1528], uint32_t time, size_t max_reply, unsigned streams)
{
   return net_rtmp_session_new_caps(config, random, time, max_reply, streams, NULL);
}

bool net_rtmp_session_feed(net_rtmp_session_t *s,
      const void *data, size_t size, size_t *used, uint32_t time)
{
   int result;
   if (!used)
      return false;
   *used = 0;
   if (!s || s->state == NET_RTMP_SESSION_FAILED
         || s->state == NET_RTMP_SESSION_FINISHED || (size && !data))
      return false;
   if (s->state == NET_RTMP_SESSION_HANDSHAKE)
      result = net_rtmp_handshake_feed(s->handshake, data, size, used, time);
   else
      result = net_rtmp_receive_feed(s->receive, data, size, used);
   if (result < 0 || !net_rtmp_control_received(s->control, *used))
   {
      s->state = NET_RTMP_SESSION_FAILED;
      return false;
   }
   return true;
}

bool net_rtmp_session_step(net_rtmp_session_t *s)
{
   net_rtmp_span_t span;
   net_rtmp_message_t m;
   int result;
   bool progress = false;
   if (!s || s->state == NET_RTMP_SESSION_FAILED
         || s->state == NET_RTMP_SESSION_FINISHED)
      return false;
   if (s->state == NET_RTMP_SESSION_HANDSHAKE)
   {
      result = net_rtmp_handshake_status(s->handshake);
      if (result == NET_RTMP_HANDSHAKE_ERROR)
         goto invalid;
      if (result != NET_RTMP_HANDSHAKE_DONE)
         return false;
      s->state = NET_RTMP_SESSION_NEGOTIATING;
      return true;
   }
   if (s->owner != SESSION_OUTPUT_NONE && !net_rtmp_chunk_get(s->chunk, &span))
   {
      if (s->owner == SESSION_OUTPUT_CLOSE)
      {
         s->owner = SESSION_OUTPUT_NONE;
         s->state = NET_RTMP_SESSION_FINISHED;
         return true;
      }
      if (s->owner == SESSION_OUTPUT_SIZE)
      {
         result = net_rtmp_chunk_size(s->chunk, s->chunk_size)
            && net_rtmp_chunk_size(s->media, s->chunk_size);
         s->chunk_size = 0;
      }
      else
         result = s->owner == SESSION_OUTPUT_CONTROL
            ? net_rtmp_control_ack(s->control) : net_rtmp_publish_ack(s->publish);
      s->owner = SESSION_OUTPUT_NONE;
      if (!result)
         goto invalid;
      return true;
   }
   if (s->media_active && !s->media_complete
         && !net_rtmp_chunk_get(s->media, &span))
   {
      s->media_complete = true;
      return true;
   }
   if (s->reply)
   {
      result = net_rtmp_publish_step(s->publish);
      if (result == NET_RTMP_PUBLISH_RELEASE_REPLY)
      {
         s->reply = false;
         if (!net_rtmp_receive_release(s->receive))
            goto invalid;
         if (net_rtmp_publish_status(s->publish, NULL, NULL) == NET_RTMP_PUBLISH_FAILED)
            goto invalid;
         if (s->state != NET_RTMP_SESSION_DRAINING
               && net_rtmp_publish_status(s->publish, NULL, NULL) == NET_RTMP_PUBLISH_READY)
            s->state = NET_RTMP_SESSION_READY;
      }
      else if (result != NET_RTMP_PUBLISH_PROGRESS)
         goto invalid;
      return true;
   }
   if (net_rtmp_receive_get(s->receive, &m))
   {
      result = net_rtmp_control_handle(s->control, s->receive, &m);
      if (result == NET_RTMP_CONTROL_ERROR)
         goto invalid;
      if (result == NET_RTMP_CONTROL_HANDLED)
      {
         if (m.type == 3)
         {
            net_rtmp_control_status_t status;
            uint32_t delta;
            if (!net_rtmp_control_status(s->control, &status))
               goto invalid;
            delta = status.peer_ack - s->peer_ack;
            if (delta <= s->sent - s->acknowledged)
            {
               s->acknowledged += delta;
               s->peer_ack = status.peer_ack;
            }
         }
         if (!net_rtmp_receive_release(s->receive))
            goto invalid;
         progress = true;
         goto dispatch;
      }
      if (result == NET_RTMP_CONTROL_OTHER)
      {
         if (m.type != 17 && m.type != 20)
         {
            if (!net_rtmp_receive_release(s->receive))
               goto invalid;
            return true;
         }
         if (s->owner == SESSION_OUTPUT_NONE)
         {
            /* Pending commands must leave before their replies are admitted. */
            if (!net_rtmp_publish_get(s->publish, &m))
            {
               if (!net_rtmp_receive_get(s->receive, &m)
                     || !net_rtmp_publish_reply(s->publish, &m))
                  goto invalid;
               s->reply = true;
               return true;
            }
            /* get borrowed a pending command; stage it below. */
            s->owner = SESSION_OUTPUT_PUBLISH;
            if (!net_rtmp_chunk_push(s->chunk, m.chunk_id, m.stream_id,
                     m.type, m.timestamp, &m.payload, 1))
               goto invalid;
            return true;
         }
      }
   }
dispatch:
   if (s->owner != SESSION_OUTPUT_NONE)
      return progress;
   if (net_rtmp_control_get(s->control, &m))
      s->owner = SESSION_OUTPUT_CONTROL;
   else if (s->chunk_size)
   {
      s->owner = SESSION_OUTPUT_SIZE;
      m.chunk_id = 2;
      m.stream_id = m.timestamp = 0;
      m.type = 1;
      m.payload.data = s->size_bytes;
      m.payload.size = sizeof(s->size_bytes);
   }
   else if (net_rtmp_publish_get(s->publish, &m))
      s->owner = SESSION_OUTPUT_PUBLISH;
   else if (s->state == NET_RTMP_SESSION_DRAINING)
   {
      s->owner = SESSION_OUTPUT_CLOSE;
      m.chunk_id = 3;
      m.stream_id = m.timestamp = 0;
      m.type = 20;
      m.payload.data = s->close_bytes;
      m.payload.size = s->close_size;
   }
   else if (net_rtmp_publish_status(s->publish, NULL, NULL) == NET_RTMP_PUBLISH_FAILED)
      goto invalid;
   else
      return progress;
   if (!net_rtmp_chunk_push(s->chunk, m.chunk_id, m.stream_id,
            m.type, m.timestamp, &m.payload, 1))
      goto invalid;
   return true;
invalid:
   s->state = NET_RTMP_SESSION_FAILED;
   return false;
}

bool net_rtmp_session_get(net_rtmp_session_t *s, net_rtmp_span_t *span)
{
   if (!s || !span)
      return false;
   if (!s->borrowed)
   {
      if (s->state == NET_RTMP_SESSION_FAILED
            || s->state == NET_RTMP_SESSION_FINISHED)
         return false;
      s->handshake_view = s->state == NET_RTMP_SESSION_HANDSHAKE;
      if (s->handshake_view)
      {
         if (!net_rtmp_handshake_get(s->handshake, &s->view))
            return false;
      }
      else
      {
         net_rtmp_control_status_t status;
         uint64_t outstanding = s->sent - s->acknowledged;
         if (!net_rtmp_control_status(s->control, &status)
               || (status.bandwidth && outstanding >= status.bandwidth))
            return false;
         if (!s->media_wire && !net_rtmp_chunk_get(s->chunk, &s->view))
         {
            if (!s->media_active || s->media_complete
                  || !net_rtmp_chunk_get(s->media, &s->view))
               return false;
            s->media_wire = true;
         }
         else if (s->media_wire && !net_rtmp_chunk_get(s->media, &s->view))
            return false;
         if (status.bandwidth && s->view.size > status.bandwidth - outstanding)
            s->view.size = (size_t)(status.bandwidth - outstanding);
      }
      s->borrowed = true;
   }
   *span = s->view;
   return true;
}

bool net_rtmp_session_consume(net_rtmp_session_t *s, size_t size)
{
   if (!s || !s->borrowed || size > s->view.size
         || (uint64_t)size > (uint64_t)-1 - s->sent)
      return false;
   if (!(s->handshake_view ? net_rtmp_handshake_consume(s->handshake, size)
            : net_rtmp_chunk_consume(s->media_wire ? s->media : s->chunk, size)))
      return false;
   s->sent += size;
   s->view.data = (const uint8_t*)s->view.data + size;
   s->view.size -= size;
   if (!s->view.size)
   {
      s->borrowed = false;
      if (s->media_wire && net_rtmp_chunk_boundary(s->media))
         s->media_wire = false;
   }
   return true;
}

bool net_rtmp_session_chunk_size(net_rtmp_session_t *s, unsigned size)
{
   if (!s || s->state != NET_RTMP_SESSION_READY || s->media_active
         || s->chunk_size || !size || size > 0x7fffffff)
      return false;
   s->chunk_size = size;
   s->size_bytes[0] = (uint8_t)(size >> 24);
   s->size_bytes[1] = (uint8_t)(size >> 16);
   s->size_bytes[2] = (uint8_t)(size >> 8);
   s->size_bytes[3] = (uint8_t)size;
   return true;
}

bool net_rtmp_session_media(net_rtmp_session_t *s, unsigned type,
      uint32_t timestamp, const net_rtmp_span_t *spans, size_t count)
{
   uint32_t stream;
   unsigned id = type == 8 ? 4 : type == 9 ? 6 : 5;
   if (!s || s->state != NET_RTMP_SESSION_READY || s->media_active || s->chunk_size
         || (type != 8 && type != 9 && type != 18) || !count
         || net_rtmp_publish_status(s->publish, &stream, NULL)
            != NET_RTMP_PUBLISH_READY
         || !net_rtmp_chunk_push(s->media, id, stream, type, timestamp, spans, count))
      return false;
   s->media_active = true;
   s->media_complete = false;
   return true;
}

bool net_rtmp_session_media_release(net_rtmp_session_t *s)
{
   if (!s || !s->media_active || s->borrowed
         || (!s->media_complete && s->state != NET_RTMP_SESSION_FAILED))
      return false;
   s->media_active = false;
   return true;
}

bool net_rtmp_session_finish(net_rtmp_session_t *s)
{
   net_rtmp_command_config_t config;
   if (!s)
      return false;
   if (s->state == NET_RTMP_SESSION_DRAINING
         || s->state == NET_RTMP_SESSION_FINISHED)
      return true;
   if (s->state != NET_RTMP_SESSION_READY || s->media_active || s->borrowed
         || s->chunk_size)
      return false;
   config.application = config.url = config.name = NULL;
   config.transaction = 0;
   if (net_rtmp_publish_status(s->publish, &config.stream, NULL)
            != NET_RTMP_PUBLISH_READY
         || !net_rtmp_command_encode(NET_RTMP_DELETE_STREAM, &config,
            s->close_bytes, sizeof(s->close_bytes), &s->close_size))
      return false;
   s->state = NET_RTMP_SESSION_DRAINING;
   return true;
}

enum net_rtmp_session_state net_rtmp_session_status(
      const net_rtmp_session_t *s, uint32_t *stream, uint64_t *sent)
{
   if (stream)
      net_rtmp_publish_status(s ? s->publish : NULL, stream, NULL);
   if (sent)
      *sent = s ? s->sent : 0;
   return s ? s->state : NET_RTMP_SESSION_FAILED;
}

void net_rtmp_session_cancel(net_rtmp_session_t *s)
{
   if (s)
      s->state = NET_RTMP_SESSION_FAILED;
}

bool net_rtmp_session_discard(net_rtmp_session_t *s)
{
   if (!s || s->state != NET_RTMP_SESSION_FAILED)
      return false;
   s->borrowed = false;
   return true;
}

bool net_rtmp_session_free(net_rtmp_session_t *s)
{
   if (!s)
      return true;
   if (s->borrowed || s->media_active || s->state == NET_RTMP_SESSION_DRAINING)
      return false;
   net_rtmp_chunk_free(s->chunk);
   net_rtmp_chunk_free(s->media);
   net_rtmp_publish_cancel(s->publish);
   if (s->reply)
      net_rtmp_publish_step(s->publish);
   if (s->owner == SESSION_OUTPUT_PUBLISH)
      net_rtmp_publish_ack(s->publish);
   if (s->owner == SESSION_OUTPUT_CONTROL)
      net_rtmp_control_ack(s->control);
   net_rtmp_publish_free(s->publish);
   net_rtmp_control_free(s->control);
   net_rtmp_receive_free(s->receive);
   net_rtmp_handshake_free(s->handshake);
   free(s);
   return true;
}
#endif

#if !defined(NET_RTMP_ONLY) || defined(NET_RTMP_WITH_SOCKET)

net_rtmp_socket_t *net_rtmp_socket_new(net_rtmp_session_t *session, int fd)
{
   net_rtmp_socket_t *s;
   if (!session || fd < 0
         || net_rtmp_session_status(session, NULL, NULL) == NET_RTMP_SESSION_FAILED)
      return NULL;
   s = (net_rtmp_socket_t*)calloc(1, sizeof(*s));
   if (!s)
      return NULL;
   if (!socket_nonblock(fd))
   {
      free(s);
      return NULL;
   }
   s->session = session;
   s->fd = fd;
   return s;
}

#ifdef HAVE_SSL
net_rtmp_socket_t *net_rtmp_socket_new_tls(net_rtmp_session_t *session,
      int fd, void *ssl)
{
   net_rtmp_socket_t *s;
   if (!ssl)
      return NULL;
   s = net_rtmp_socket_new(session, fd);
   if (s)
      s->ssl = ssl;
   return s;
}
#endif

static void rtmp_socket_fail(net_rtmp_socket_t *s)
{
   s->failed = true;
   net_rtmp_session_cancel(s->session);
   net_rtmp_session_discard(s->session);
}

/* Fills an empty output. False once the session has failed. */
static bool rtmp_socket_fill(net_rtmp_socket_t *s)
{
   net_rtmp_span_t span;
   s->output_at = s->output_size = 0;
   while (s->output_size < sizeof(s->output))
   {
      if (net_rtmp_session_get(s->session, &span))
      {
         size_t left = sizeof(s->output) - s->output_size;
         size_t size = span.size < left ? span.size : left;
         memcpy(s->output + s->output_size, span.data, size);
         if (!net_rtmp_session_consume(s->session, size))
            return false;
         s->output_size += size;
      }
      else if (!net_rtmp_session_step(s->session))
         break;
   }
   return net_rtmp_session_status(s->session, NULL, NULL)
      != NET_RTMP_SESSION_FAILED;
}

/* One write of what is there: what it took, 0 when it would block, or -1.
 * A write that is tried again has the same bytes at the same place, as
 * TLS wants it. */
static ssize_t rtmp_socket_write(net_rtmp_socket_t *s)
{
   size_t left   = s->output_size - s->output_at;
   ssize_t count = 0;
   if (left)
   {
#ifdef HAVE_SSL
      if (s->ssl)
      {
         count = ssl_socket_send_all_nonblocking(s->ssl,
               s->output + s->output_at, left, true);
         if (count > 0)
            s->tls_pending = true;
      }
      else
#endif
         count = socket_send_all_nonblocking(s->fd,
               s->output + s->output_at, left, true);
      if (count < 0 || (size_t)count > left)
         return -1;
      s->output_at += (size_t)count;
   }
   return count;
}

bool net_rtmp_socket_pending(const net_rtmp_socket_t *s)
{
   return s && !s->failed && s->output_at < s->output_size;
}

int net_rtmp_socket_flush(net_rtmp_socket_t *s)
{
   if (!s || s->failed)
      return -1;
   for (;;)
   {
      ssize_t count;
#ifdef HAVE_SSL
      if (s->ssl && s->tls_pending)
      {
         int result = ssl_socket_flush_nonblocking(s->ssl);
         if (result < 0)
            break;
         if (!result)
            return 0;
         s->tls_pending = false;
      }
#endif
      if (s->output_at == s->output_size)
         return 1;
      if ((count = rtmp_socket_write(s)) < 0)
         break;
      if (!count)
         return 0;
   }
   rtmp_socket_fail(s);
   return -1;
}

int net_rtmp_socket_step(net_rtmp_socket_t *s, uint32_t time)
{
   ssize_t count;
   size_t used;
   bool error = false, progress;
   if (!s || s->failed)
      return NET_RTMP_SOCKET_ERROR;
   progress = net_rtmp_session_step(s->session);
   if (net_rtmp_session_status(s->session, NULL, NULL) == NET_RTMP_SESSION_FINISHED)
   {
      int result = net_rtmp_socket_flush(s);
      if (result < 0)
         return NET_RTMP_SOCKET_ERROR;
      return progress ? NET_RTMP_SOCKET_PROGRESS : NET_RTMP_SOCKET_IDLE;
   }
   if (s->offset == s->size)
   {
#ifdef HAVE_SSL
      if (s->ssl)
         count = ssl_socket_receive_all_nonblocking(s->ssl, &error,
               s->input, sizeof(s->input));
      else
#endif
         count = socket_receive_all_nonblocking(s->fd, &error, s->input, sizeof(s->input));
      if (count < 0 || error || (size_t)count > sizeof(s->input))
         goto failed;
      s->offset = 0;
      s->size = (size_t)count;
      if (count)
         progress = true;
   }
   if (s->offset < s->size)
   {
      if (!net_rtmp_session_feed(s->session, s->input + s->offset,
               s->size - s->offset, &used, time))
         goto failed;
      s->offset += used;
      if (used)
         progress = true;
   }
   if (net_rtmp_session_step(s->session))
      progress = true;
   if (net_rtmp_session_status(s->session, NULL, NULL) == NET_RTMP_SESSION_FAILED)
      goto failed;
#ifdef HAVE_SSL
   if (s->ssl && s->tls_pending)
   {
      int result = ssl_socket_flush_nonblocking(s->ssl);
      if (result < 0)
         goto failed;
      if (!result)
         return progress ? NET_RTMP_SOCKET_PROGRESS : NET_RTMP_SOCKET_IDLE;
      s->tls_pending = false;
      progress = true;
   }
#endif
   if (s->output_at == s->output_size && !rtmp_socket_fill(s))
      goto failed;
   if ((count = rtmp_socket_write(s)) < 0)
      goto failed;
   if (count)
      progress = true;
   return progress ? NET_RTMP_SOCKET_PROGRESS : NET_RTMP_SOCKET_IDLE;
failed:
   rtmp_socket_fail(s);
   return NET_RTMP_SOCKET_ERROR;
}

void net_rtmp_socket_free(net_rtmp_socket_t *s)
{
   if (!s)
      return;
   if (net_rtmp_session_status(s->session, NULL, NULL) != NET_RTMP_SESSION_FINISHED)
   {
      net_rtmp_session_cancel(s->session);
      net_rtmp_session_discard(s->session);
   }
   free(s);
}
#endif

#if !defined(NET_RTMP_ONLY) || defined(NET_RTMP_WITH_CLIENT)

static bool client_scheme(const char *url, const char *scheme)
{
   while (*scheme)
      if (((unsigned char)*url++ | 32) != (unsigned char)*scheme++)
         return false;
   return true;
}

static bool client_url(char *parts, char *target, const char **hostname,
      unsigned *port, net_rtmp_publish_config_t *publish, bool secure)
{
   char *host = parts + (secure ? 8 : 7), *app, *name, *end, *digits = NULL;
   char *at;
   app = strchr(host, '/');
   if (!app || app == host)
      return false;
   *app++ = 0;
   name = strchr(app, '/');
   if (!name || name == app || !name[1])
      return false;
   target[name - parts] = 0;
   *name++ = 0;
   if (strchr(host, '@') || strchr(host, '?') || strchr(app, '?'))
      return false;
   if (*host == '[')
   {
      host++;
      end = strchr(host, ']');
      if (!end || end == host || (end[1] && end[1] != ':'))
         return false;
      if (end[1])
         digits = end + 2;
      *end = 0;
   }
   else
   {
      end = strchr(host, ':');
      if (end)
      {
         *end = 0;
         digits = end + 1;
      }
      if (strchr(host, '[') || strchr(host, ']'))
         return false;
   }
   if (!*host || strlen(host) > 1023)
      return false;
   *port = secure ? 443 : 1935;
   if (digits)
   {
      unsigned value = 0;
      if (!*digits)
         return false;
      for (at = digits; *at; at++)
      {
         if (*at < '0' || *at > '9' || value > (65535u - (unsigned)(*at - '0')) / 10)
            return false;
         value = value * 10 + (unsigned)(*at - '0');
      }
      if (!value)
         return false;
      *port = value;
   }
   *hostname = host;
   publish->application = app;
   publish->name = name;
   publish->url = target;
   return true;
}

static void client_close(net_rtmp_client_t *c)
{
   net_rtmp_socket_free(c->transport);
   c->transport = NULL;
#ifdef HAVE_SSL
   if (c->ssl)
   {
      ssl_socket_close(c->ssl);
      ssl_socket_free(c->ssl);
      c->ssl = NULL;
      c->fd = -1;
   }
#endif
   if (c->fd >= 0)
      socket_close(c->fd);
   c->fd = -1;
   net_resolve_free(c->resolver);
   c->resolver = NULL;
   c->address = NULL;
}

void net_rtmp_client_cancel(net_rtmp_client_t *c)
{
   if (!c || c->state == NET_RTMP_CLIENT_FINISHED)
      return;
   client_close(c);
   net_rtmp_session_cancel(c->session);
   c->state = NET_RTMP_CLIENT_FAILED;
}

net_rtmp_client_t *net_rtmp_client_new_caps(const net_rtmp_client_config_t *config,
      const net_rtmp_codec_caps_t *caps)
{
   net_rtmp_client_t *c;
   net_rtmp_publish_config_t publish;
   size_t length = 0, i;
   char *parts, *target;
   unsigned port;
   bool secure;
   if (!config || !config->url || !config->dispatch || !config->random)
      return NULL;
   while (length <= 4096 && config->url[length])
      length++;
   if (length < 7 || length > 4096)
      return NULL;
   for (i = 0; i < length; i++)
      if ((unsigned char)config->url[i] <= 32 || config->url[i] == 127 || config->url[i] == '#')
         return NULL;
   secure = length >= 8 && client_scheme(config->url, "rtmps://");
   if (!secure && !client_scheme(config->url, "rtmp://"))
      return NULL;
#ifndef HAVE_SSL
   if (secure)
      return NULL;
#endif
   c = (net_rtmp_client_t*)calloc(1, sizeof(*c) + 2 * (length + 1));
   if (!c)
      return NULL;
   c->fd = -1;
   c->secure = secure;
   parts = (char*)(c + 1);
   target = parts + length + 1;
   memcpy(parts, config->url, length + 1);
   memcpy(target, config->url, length + 1);
   publish.legacy_commands = config->legacy_commands;
   if (!client_url(parts, target, &c->hostname, &port, &publish, secure))
      goto failed;
   c->session = net_rtmp_session_new_caps(&publish, config->random, config->time,
         config->max_reply, config->streams, caps);
   if (!c->session)
      goto failed;
   c->resolver = net_resolve_new(c->hostname, port, config->dispatch, config->userdata);
   if (!c->resolver)
      goto failed;
   return c;
failed:
   client_close(c);
   net_rtmp_session_free(c->session);
   free(c);
   return NULL;
}

net_rtmp_client_t *net_rtmp_client_new(const net_rtmp_client_config_t *config)
{
   return net_rtmp_client_new_caps(config, NULL);
}

static bool client_connected(net_rtmp_client_t *c)
{
   net_resolve_free(c->resolver);
   c->resolver = NULL;
   c->address = NULL;
   if (c->secure)
      c->state = NET_RTMP_CLIENT_TLS;
   else
   {
      c->transport = net_rtmp_socket_new(c->session, c->fd);
      if (!c->transport)
         return false;
      c->state = NET_RTMP_CLIENT_NEGOTIATING;
   }
   return true;
}

enum net_rtmp_client_state net_rtmp_client_step(net_rtmp_client_t *c,
      uint32_t receive_time, net_rtmp_client_view_t *view)
{
   int result;
   net_rtmp_span_t span;
   enum net_rtmp_session_state state;
   void *addresses = NULL;
   if (!view)
      return NET_RTMP_CLIENT_FAILED;
   view->session = c ? c->session : NULL;
   view->fd = c ? c->fd : -1;
   view->read = view->write = view->again = false;
   if (!c || c->state == NET_RTMP_CLIENT_FAILED || c->state == NET_RTMP_CLIENT_FINISHED)
      return c ? c->state : NET_RTMP_CLIENT_FAILED;
   if (c->state == NET_RTMP_CLIENT_RESOLVING)
   {
      result = net_resolve_poll(c->resolver, &addresses);
      if (result == NET_RESOLVE_ERROR)
         goto failed;
      if (result == NET_RESOLVE_READY)
      {
         c->address = (struct addrinfo*)addresses;
         if (!c->address)
            goto failed;
         c->state = NET_RTMP_CLIENT_CONNECTING;
         view->again = true;
      }
      return c->state;
   }
   if (c->state == NET_RTMP_CLIENT_CONNECTING)
   {
      if (c->fd < 0)
      {
         c->fd = socket(c->address->ai_family, c->address->ai_socktype, c->address->ai_protocol);
         result = c->fd < 0 ? SOCKET_CONNECT_ERROR : socket_connect_begin(c->fd, c->address);
      }
      else
         result = socket_connect_step(c->fd, c->address);
      if (result == SOCKET_CONNECT_ERROR)
      {
         if (c->fd >= 0)
            socket_close(c->fd);
         c->fd = -1;
         c->address = c->address->ai_next;
         if (!c->address)
            goto failed;
         view->again = true;
      }
      else if (result == SOCKET_CONNECT_READY)
      {
         if (!client_connected(c))
            goto failed;
         view->again = true;
      }
      else
         view->write = true;
      view->fd = c->fd;
      return c->state;
   }
#ifdef HAVE_SSL
   if (c->state == NET_RTMP_CLIENT_TLS)
   {
      if (!c->ssl)
         c->ssl = ssl_socket_init(c->fd, c->hostname);
      if (!c->ssl)
         goto failed;
      result = ssl_socket_handshake_step(c->ssl, &view->read, &view->write);
      if (result < 0)
         goto failed;
      if (result > 0)
      {
         c->transport = net_rtmp_socket_new_tls(c->session, c->fd, c->ssl);
         if (!c->transport)
            goto failed;
         c->state = NET_RTMP_CLIENT_NEGOTIATING;
      }
      view->again = result > 0 || (!view->read && !view->write);
      return c->state;
   }
#endif
   if (c->state == NET_RTMP_CLIENT_CLOSING)
   {
      char input[256];
      ssize_t count;
      bool    tls = false;
#ifdef HAVE_SSL
      /* Through TLS the server's end is its close_notify, or the
       * connection gone: either ends the close as the plain EOF does */
      if (c->ssl)
      {
         bool error = false;
         tls        = true;
         count      = ssl_socket_receive_all_nonblocking(c->ssl, &error,
               input, sizeof(input));
         if (error)
            count = 0;
         else if (!count)
            count = -1;
      }
      else
#endif
         count = recv(c->fd, input, sizeof(input), 0);
      if (!count)
      {
         client_close(c);
         c->state = NET_RTMP_CLIENT_FINISHED;
         view->fd = -1;
      }
      else
      {
         if (count < 0 && !tls && !isagain((int)count))
            goto failed;
         view->read = true;
         view->again = count > 0;
#if defined(HAVE_SSL) && defined(HAVE_RETROSSL)
         if (tls)
         {
            bool write = false;
            view->again = ssl_socket_retro_pending(c->ssl, &write)
               || view->again;
         }
#endif
      }
      return c->state;
   }
   result = net_rtmp_socket_step(c->transport, receive_time);
   if (result == NET_RTMP_SOCKET_ERROR)
      goto failed;
   state = net_rtmp_session_status(c->session, NULL, NULL);
   if (state == NET_RTMP_SESSION_FINISHED)
   {
      result = net_rtmp_socket_flush(c->transport);
      if (result < 0)
         goto failed;
      if (result)
      {
         /* Half-closed, then read until the server closes: closing with
          * its last replies unread would reset the connection, and a
          * reset can discard what the server had not read yet - the end
          * of the stream.  Through TLS the close_notify goes first. */
#ifdef HAVE_SSL
         if (c->ssl && ssl_socket_close_notify(c->ssl) != 0)
         {
            client_close(c);
            c->state = NET_RTMP_CLIENT_FINISHED;
            view->fd = -1;
            return c->state;
         }
#endif
#ifdef _WIN32
         if (shutdown(c->fd, SD_SEND))
#else
         if (shutdown(c->fd, SHUT_WR))
#endif
            goto failed;
         c->state = NET_RTMP_CLIENT_CLOSING;
         view->read = view->again = true;
      }
      else
      {
         c->state = NET_RTMP_CLIENT_DRAINING;
         view->write = true;
      }
      return c->state;
   }
   c->state = state == NET_RTMP_SESSION_READY ? NET_RTMP_CLIENT_READY
      : state == NET_RTMP_SESSION_DRAINING ? NET_RTMP_CLIENT_DRAINING : NET_RTMP_CLIENT_NEGOTIATING;
   view->read = true;
   view->again = result == NET_RTMP_SOCKET_PROGRESS;
   view->write = net_rtmp_socket_pending(c->transport)
      || net_rtmp_session_get(c->session, &span);
#if defined(HAVE_SSL) && defined(HAVE_RETROSSL)
   if (c->ssl)
   {
      bool write = false;
      view->again = ssl_socket_retro_pending(c->ssl, &write) || view->again;
      view->write = write || view->write;
   }
#endif
   return c->state;
failed:
   net_rtmp_client_cancel(c);
   view->fd = -1;
   view->read = view->write = view->again = false;
   return NET_RTMP_CLIENT_FAILED;
}

bool net_rtmp_client_free(net_rtmp_client_t *c)
{
   if (!c)
      return true;
   if (c->state != NET_RTMP_CLIENT_FAILED && c->state != NET_RTMP_CLIENT_FINISHED)
      return false;
   if (!net_rtmp_session_free(c->session))
      return false;
   free(c);
   return true;
}
#endif

