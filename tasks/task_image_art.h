/* Embedded artwork: borrow file bytes; own only decoded metadata. */
#ifndef TASK_IMAGE_ART_H
#define TASK_IMAGE_ART_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <boolean.h>
#include <formats/image.h>
#include "task_image_art_path.h"

typedef struct task_image_art
{
   uint8_t *buffer, *picture, *scratch;
   const uint8_t *payload;
   size_t cursor, offset, size, end, used, capacity, field;
   size_t decode_at, decode_end, decode_out, skip_from, skip_to;
   size_t bounds[16];
   uint32_t serial, sequence;
   unsigned format, version, flags, frame_flags, depth, packets, comments;
   enum image_type_enum type;
   bool continued, tags, decoding, legacy;
} task_image_art_t;

static void task_image_art_free(task_image_art_t *art)
{
   free(art->scratch);
   free(art->picture);
   free(art->buffer);
   art->scratch = art->picture = art->buffer = NULL;
}

static uint32_t task_image_art_u32(const uint8_t *p)
{
   return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)
      | ((uint32_t)p[2] << 8) | p[3];
}

static enum image_type_enum task_image_art_type(const uint8_t *p, size_t n)
{
   if (n >= 8 && !memcmp(p, "\x89PNG\r\n\x1a\n", 8)) return IMAGE_TYPE_PNG;
   if (n >= 3 && p[0] == 255 && p[1] == 216 && p[2] == 255) return IMAGE_TYPE_JPEG;
   return IMAGE_TYPE_NONE;
}

static int task_image_art_select(task_image_art_t *art,
      const uint8_t *p, size_t n, unsigned kind)
{
   enum image_type_enum type = task_image_art_type(p, n);
   if (type != IMAGE_TYPE_NONE && (!art->size || kind == 3))
   {
      art->payload = p; art->size = n; art->type = type;
      if (kind == 3) return 1;
   }
   return 2;
}

static int task_image_art_picture(task_image_art_t *art,
      const uint8_t *p, size_t n)
{
   uint32_t kind, bytes;
   if (n < 32) return -1;
   kind = task_image_art_u32(p); p += 4; n -= 4;
   bytes = task_image_art_u32(p); p += 4; n -= 4;
   if (bytes > n) return -1;
   p += bytes; n -= bytes;
   if (n < 4) return -1;
   bytes = task_image_art_u32(p); p += 4; n -= 4;
   if (bytes > n) return -1;
   p += bytes; n -= bytes;
   if (n < 20) return -1;
   bytes = task_image_art_u32(p + 16); p += 20; n -= 20;
   if (bytes != n) return -1;
   return task_image_art_select(art, p, n, kind);
}

/* One metadata block per call: 0 needs bytes, 2 has more metadata,
 * 1 has artwork, -1 has none or is malformed. Never scan audio frames. */
static int task_image_art_flac(task_image_art_t *art,
      const uint8_t *data, size_t len, size_t avail)
{
   const uint8_t *p;
   size_t at, bytes, end;
   unsigned block, last;
   if (!data || avail > len) return -1;
   if (!art->cursor)
   {
      if (len < 4) return -1;
      if (avail < 4) return 0;
      if (memcmp(data, "fLaC", 4)) return -1;
      art->cursor = 4;
   }
   at = art->cursor;
   if (at > len || len - at < 4) return -1;
   if (avail < at + 4) return 0;
   p = data + at;
   block = p[0] & 127; last = p[0] & 128;
   bytes = ((size_t)p[1] << 16) | ((size_t)p[2] << 8) | p[3];
   at += 4;
   if (bytes > len - at || block == 127
         || (art->cursor == 4 && (block != 0 || bytes != 34))) return -1;
   end = at + bytes;
   if (block == 6)
   {
      int result;
      if (avail < end) return 0;
      result = task_image_art_picture(art, data + at, bytes);
      if (art->payload)
      {
         art->offset = (size_t)(art->payload - data);
         art->payload = NULL;
      }
      if (result != 2) return result;
   }
   art->cursor = end;
   return last ? (art->size ? 1 : -1) : 2;
}

static uint32_t task_image_art_le32(const uint8_t *p)
{
   return ((uint32_t)p[3] << 24) | ((uint32_t)p[2] << 16)
      | ((uint32_t)p[1] << 8) | p[0];
}

static bool task_image_art_syncsafe(const uint8_t *p, size_t *n)
{
   if ((p[0] | p[1] | p[2] | p[3]) & 128) return false;
   *n = ((size_t)p[0] << 21) | ((size_t)p[1] << 14)
      | ((size_t)p[2] << 7) | p[3];
   return true;
}

/* A flagged tag or frame can still be byte-for-byte usable. Borrow
 * the stable transfer until an escape requires private storage. Restart
 * on the next slice so a late escape never causes an unbounded copy. */
static int task_image_art_unsync(task_image_art_t *art, const uint8_t *p,
      uint8_t **storage, size_t start)
{
   uint8_t *out = *storage;
   size_t at = art->decode_at, used = art->decode_out;
   size_t stop = art->decode_end - at;
   if (stop > 65536) stop = 65536;
   stop += at;

   while (at < stop)
   {
      const uint8_t *ff = (const uint8_t*)memchr(p + at, 255, stop - at);
      size_t next = ff ? (size_t)(ff - p) + 1 : stop;
      bool escape;
      while (next < stop && p[next] == 255) next++;
      escape = ff && next < art->decode_end && !p[next];
      if (!out && escape)
      {
         out = (uint8_t*)malloc(art->decode_end);
         if (!out) return -1;
         *storage = out;
         if (art->decode_at != start)
         {
            art->decode_at = art->decode_out = start;
            return 2;
         }
         at = used = start;
      }
      if (out)
      {
         /* Dense escapes cost less in the byte loop below. */
         if (next - at < 16)
         {
            size_t limit = stop - at > 32 ? at + 32 : stop;
            while (at < limit)
            {
               uint8_t c = p[at++];
               out[used++] = c;
               if (c == 255 && at < art->decode_end && !p[at]) at++;
            }
            continue;
         }
         memcpy(out + used, p + at, next - at);
         used += next - at;
      }
      else
         used = next;
      at = next + (escape ? 1 : 0);
   }
   art->decode_at = at;
   art->decode_out = used;
   return at == art->decode_end ? 1 : 2;
}

static int task_image_art_apic(task_image_art_t *art,
      const uint8_t *p, size_t n)
{
   size_t at = 1;
   unsigned encoding, kind;
   if (n < 5) return -1;
   encoding = p[0];
   if (encoding > 3) return -1;
   if (art->version == 2) at += 3;
   else
   {
      while (at < n && p[at]) at++;
      if (at == n) return -1;
      at++;
   }
   if (at >= n) return -1;
   kind = p[at++];
   if (encoding == 1 || encoding == 2)
   {
      while (n - at >= 2 && (p[at] || p[at + 1])) at += 2;
      if (n - at < 2) return -1;
      at += 2;
   }
   else
   {
      while (at < n && p[at]) at++;
      if (at == n) return -1;
      at++;
   }
   return task_image_art_select(art, p + at, n - at, kind);
}

static int task_image_art_frame(task_image_art_t *art, const uint8_t *p, size_t n)
{
   unsigned flags = art->frame_flags;
   if ((art->version == 3 && (flags & 32))
         || (art->version == 4 && (flags & 64)))
   {
      if (!n) return -1;
      p++; n--;
   }
   if (art->version == 4 && (flags & 1))
   {
      size_t ignored;
      if (n < 4 || !task_image_art_syncsafe(p, &ignored)) return -1;
      p += 4; n -= 4;
   }
   return task_image_art_apic(art, p, n);
}

static int task_image_art_id3(task_image_art_t *art,
      const uint8_t *data, size_t len, size_t avail)
{
   const uint8_t *p, *tag = data;
   size_t at, bytes, header = art->version == 2 ? 6 : 10;
   unsigned flags = 0;
   int result;
   if (!art->cursor)
   {
      if (len < 10) return -1;
      if (avail < 10) return 0;
      art->version = data[3]; art->flags = data[5];
      if (art->version < 2 || art->version > 4 || data[4] == 255
            || !task_image_art_syncsafe(data + 6, &bytes)
            || bytes > len - 10) return -1;
      if ((art->version == 2 && (art->flags & 63))
            || (art->version == 3 && (art->flags & 31))
            || (art->version == 4 && (art->flags & 15))) return -1;
      art->end = 10 + bytes;
      art->cursor = 10;
      header = art->version == 2 ? 6 : 10;
   }
   /* v2.2/2.3 sizes describe the de-unsynchronised tag. */
   if (art->version < 4 && (art->flags & 128))
   {
      if (avail < art->end) return 0;
      if (!art->tags)
      {
         if (!art->decode_end)
         {
            art->decode_at = art->decode_out = 10;
            art->decode_end = art->end;
         }
         result = task_image_art_unsync(art, data, &art->buffer, 10);
         if (result != 1) return result;
         art->end = art->decode_out; art->tags = true;
      }
      if (art->buffer) tag = art->buffer;
      avail = art->end;
   }
   if ((art->flags & 64) && art->cursor == 10)
   {
      if (art->version == 2) return -1; /* Compressed tag. */
      if (art->end < 14) return -1;
      if (avail < 14) return 0;
      if (art->version == 4)
      {
         if (!task_image_art_syncsafe(tag + 10, &bytes) || bytes < 6) return -1;
      }
      else
      {
         bytes = task_image_art_u32(tag + 10);
         if (bytes < 6 || bytes > art->end - 14) return -1;
         bytes += 4;
      }
      if (bytes > art->end - 10) return -1;
      art->cursor += bytes;
   }
   at = art->cursor;
   if (at >= art->end) return art->size ? 1 : -1;
   if (avail <= at) return 0;
   if (!tag[at]) return art->size ? 1 : -1;
   if (art->end - at < header) return -1;
   if (avail - at < header) return 0;
   p = tag + at;
   if (art->version == 2)
      bytes = ((size_t)p[3] << 16) | ((size_t)p[4] << 8) | p[5];
   else
   {
      flags = p[9];
      if (art->version == 4)
      {
         if (!task_image_art_syncsafe(p + 4, &bytes)) return -1;
      }
      else bytes = task_image_art_u32(p + 4);
   }
   at += header;
   if (bytes > art->end - at) return -1;
   if (avail < at + bytes) return 0;
   art->cursor = at + bytes;
   if (memcmp(p, art->version == 2 ? "PIC" : "APIC", art->version == 2 ? 3 : 4)) return 2;
   if ((art->version == 3 && (flags & 192))
         || (art->version == 4 && (flags & 12))) return 2;
   p = tag + at;
   art->frame_flags = flags;
   if (art->version == 4 && ((flags & 2) || (art->flags & 128)))
   {
      art->decode_at = art->decode_out = 0; art->decode_end = bytes;
      art->field = (size_t)(p - data);
      art->decoding = true;
      return 2;
   }
   result = task_image_art_frame(art, p, bytes);
   return result;
}

static int task_image_art_mp4(task_image_art_t *art,
      const uint8_t *data, size_t len, size_t avail)
{
   size_t at = art->cursor, bytes, header = 8, end;
   const uint8_t *p;
   uint64_t wide;
   if (!art->depth) { art->depth = 1; art->bounds[0] = len; }
   while (at == art->bounds[art->depth - 1])
   {
      if (!--art->depth) return art->size ? 1 : -1;
   }
   if (art->flags && art->depth < art->flags) art->flags = 0;
   end = art->bounds[art->depth - 1];
   if (at > end || end - at < 8) return -1;
   if (avail < at + 8) return 0;
   p = data + at;
   bytes = task_image_art_u32(p);
   if (bytes == 1)
   {
      if (end - at < 16) return -1;
      if (avail < at + 16) return 0;
      wide = ((uint64_t)task_image_art_u32(p + 8) << 32)
         | task_image_art_u32(p + 12);
      if (wide > (uint64_t)(end - at)) return -1;
      bytes = (size_t)wide; header = 16;
   }
   else if (!bytes) bytes = end - at;
   if (bytes < header || bytes > end - at) return -1;
   end = at + bytes;
   if (!memcmp(p + 4, "moov", 4) || !memcmp(p + 4, "udta", 4)
         || !memcmp(p + 4, "meta", 4) || !memcmp(p + 4, "ilst", 4)
         || !memcmp(p + 4, "covr", 4))
   {
      if (!memcmp(p + 4, "meta", 4)) header += 4;
      if (header > bytes || art->depth == 16) return -1;
      art->bounds[art->depth++] = end;
      art->cursor = at + header;
   }
   else if (!memcmp(p + 4, "data", 4) && art->flags)
   {
      if (bytes < header + 8) return -1;
      if (avail < end) return 0;
      art->cursor = end;
      return task_image_art_select(art, p + header + 8, bytes - header - 8, 3);
   }
   else
   {
      art->skip_from = at + header; art->skip_to = end;
      art->cursor = end;
   }
   /* Only a covr child may contain artwork data atoms. */
   if (!memcmp(p + 4, "covr", 4)) art->flags = art->depth;
   else if (art->flags && art->depth < art->flags) art->flags = 0;
   return 2;
}

static int task_image_art_b64_value(unsigned c)
{
   if (c >= 'A' && c <= 'Z') return (int)c - 'A';
   if (c >= 'a' && c <= 'z') return (int)c - 'a' + 26;
   if (c >= '0' && c <= '9') return (int)c - '0' + 52;
   return c == '+' ? 62 : c == '/' ? 63 : -1;
}

/* Decoding into the owned packet removes an intermediate picture copy. */
static int task_image_art_base64(task_image_art_t *art)
{
   size_t stop = art->decode_end - art->decode_at;
   uint8_t *p = art->buffer;
   if (stop > 65536) stop = 65536;
   stop += art->decode_at;
   while (art->decode_at < stop)
   {
      int a, b, c, d;
      size_t at = art->decode_at;
      if (art->decode_end - at < 4) return -1;
      a = task_image_art_b64_value(p[at]); b = task_image_art_b64_value(p[at + 1]);
      c = task_image_art_b64_value(p[at + 2]); d = task_image_art_b64_value(p[at + 3]);
      if (a < 0 || b < 0 || (c < 0 && p[at + 2] != '=')
            || (d < 0 && p[at + 3] != '=')
            || (c < 0 && (d >= 0 || (b & 15)))
            || (c >= 0 && d < 0 && (c & 3))
            || ((c < 0 || d < 0) && at + 4 != art->decode_end)) return -1;
      p[art->decode_out++] = (uint8_t)((a << 2) | (b >> 4));
      if (c >= 0) p[art->decode_out++] = (uint8_t)((b << 4) | (c >> 2));
      if (d >= 0) p[art->decode_out++] = (uint8_t)((c << 6) | d);
      art->decode_at += 4;
   }
   return art->decode_at == art->decode_end ? 1 : 2;
}

static bool task_image_art_key(const uint8_t *p, size_t n, const char *key)
{
   size_t i, k = strlen(key);
   if (n < k) return false;
   for (i = 0; i < k; i++)
      if ((p[i] >= 'A' && p[i] <= 'Z' ? p[i] + 32 : p[i])
            != (unsigned char)key[i]) return false;
   return true;
}

static int task_image_art_comments(task_image_art_t *art)
{
   const uint8_t *p = art->buffer;
   size_t at = art->field, n, key = 0;
   int result;
   if (art->decoding)
   {
      result = task_image_art_base64(art);
      if (result != 1) return result;
      art->decoding = false;
      n = art->decode_out - art->offset;
      result = art->legacy
         ? task_image_art_select(art, p + art->offset, n, 0)
         : task_image_art_picture(art, p + art->offset, n);
      if (result != 2) return result;
   }
   if (!art->comments) return art->size ? 1 : -1;
   if (at > art->used || art->used - at < 4) return -1;
   n = task_image_art_le32(p + at); at += 4;
   if (n > art->used - at) return -1;
   art->comments--; art->field = at + n;
   if (task_image_art_key(p + at, n, "metadata_block_picture=")) key = 23;
   else if (task_image_art_key(p + at, n, "coverart=")) key = 9;
   if (key)
   {
      art->decode_at = art->decode_out = art->offset = at + key;
      art->decode_end = at + n;
      art->legacy = key == 9; art->decoding = true;
   }
   return 2;
}

static int task_image_art_ogg(task_image_art_t *art,
      const uint8_t *data, size_t len, size_t avail)
{
   size_t at = art->cursor, header, bytes = 0, i, body;
   const uint8_t *p;
   if (art->tags) return task_image_art_comments(art);
   if (at > len || len - at < 27) return -1;
   if (avail < at + 27) return 0;
   p = data + at;
   if (memcmp(p, "OggS", 4) || p[4] || (p[5] & 248)) return -1;
   if (!at)
   {
      if (!(p[5] & 2) || (p[5] & 1)) return -1;
      art->serial = task_image_art_le32(p + 14);
      art->sequence = task_image_art_le32(p + 18);
   }
   if (task_image_art_le32(p + 14) != art->serial
         || task_image_art_le32(p + 18) != art->sequence
         || ((p[5] & 1) != 0) != art->continued) return -1;
   header = 27 + p[26];
   if (header > len - at) return -1;
   if (avail < at + header) return 0;
   for (i = 0; i < p[26]; i++) bytes += p[27 + i];
   if (bytes > len - at - header) return -1;
   if (avail < at + header + bytes) return 0;
   body = at + header;
   for (i = 0; i < p[26]; i++)
   {
      size_t n = p[27 + i];
      if (art->packets == 1)
      {
         /* Consecutive laces of this packet share one contiguous page
          * span. Grow once and copy the span once. The assembled packet
          * stays writable for in-place base64 decoding. */
         while (p[27 + i] == 255 && i + 1 < p[26])
         {
            i++;
            n += p[27 + i];
         }
         if (n > (size_t)-1 - art->used) return -1;
         if (art->used + n > art->capacity)
         {
            size_t cap = art->capacity ? art->capacity : 4096;
            uint8_t *grown;
            while (cap < art->used + n)
            {
               if (cap > (size_t)-1 / 2) return -1;
               cap *= 2;
            }
            grown = (uint8_t*)realloc(art->buffer, cap);
            if (!grown) return -1;
            art->buffer = grown; art->capacity = cap;
         }
         memcpy(art->buffer + art->used, data + body, n); art->used += n;
      }
      else if (!art->packets && !art->continued)
      {
         if (n >= 8 && !memcmp(data + body, "OpusHead", 8)) art->version = 1;
         else if (n >= 7 && !memcmp(data + body, "\1vorbis", 7)) art->version = 2;
         else return -1;
      }
      body += n; art->continued = p[27 + i] == 255;
      if (!art->continued && ++art->packets == 2)
      {
         size_t start = art->version == 1 ? 8 : 7, vendor;
         const uint8_t *tag = art->buffer;
         if (art->used < start + 8 || memcmp(tag,
                  art->version == 1 ? "OpusTags" : "\3vorbis", start)) return -1;
         vendor = task_image_art_le32(tag + start); start += 4;
         if (vendor > art->used - start - 4) return -1;
         start += vendor;
         art->comments = task_image_art_le32(tag + start);
         art->field = start + 4; art->tags = true;
         return 2;
      }
   }
   art->cursor = at + header + bytes; art->sequence++;
   return 2;
}

/* Xbox 360 title resources. Only read directly addressable bytes from
 * plain or basic (zero-filled) images. Never execute the image. */
static int task_image_art_xex(task_image_art_t *art,
      const uint8_t *data, size_t len, size_t avail)
{
   size_t i, at, size, table, used, free_slots;
   const uint8_t *db;
   if (!art->offset)
   {
      size_t head, count, resources = 0, format = 0, bytes, info;
      uint32_t base = 0;
      if (len < 24) return -1;
      if (avail < 24) return 0;
      head = task_image_art_u32(data + 8);
      count = task_image_art_u32(data + 20);
      if (head < 24 || head > len || head > 1048576 ||
            count > 256 || count > (head - 24) / 8) return -1;
      if (avail < head) return 0;
      for (i = 24; i < 24 + count * 8; i += 8)
      {
         uint32_t value = task_image_art_u32(data + i + 4);
         switch (task_image_art_u32(data + i))
         {
            case 0x2ff: resources = value; break;
            case 0x3ff: format = value; break;
            case 0x10201: base = value; break;
         }
      }
      if (!base || !resources || resources > head - 4 ||
            !format || format > head - 8) return -1;
      bytes = task_image_art_u32(data + resources);
      info = task_image_art_u32(data + format);
      if (bytes < 20 || bytes > head - resources || (bytes - 4) % 16 ||
            bytes > 4 + 128 * 16 || info < 8 || info > head - format ||
            task_image_art_u32(data + format + 4) > 1) return -1;
      /* Title resources are named with eight hexadecimal digits. */
      for (i = resources + 4; i < resources + bytes; i += 16)
      {
         size_t j;
         uint32_t address = task_image_art_u32(data + i + 8);
         for (j = 0; j < 8; j++)
         {
            unsigned c = data[i + j];
            if (!(c >= '0' && c <= '9') &&
                  !((c | 32) >= 'a' && (c | 32) <= 'f')) break;
         }
         if (j == 8 && address >= base) break;
      }
      if (i == resources + bytes) return -1;
      at = task_image_art_u32(data + i + 8) - base;
      size = task_image_art_u32(data + i + 12);
      if (size < 24 || size > 16777216) return -1;
      if (data[format + 7] == 1)
      {
         size_t pos = 0;
         if (info % 8 || info > 65536) return -1;
         for (i = format + 8; i < format + info; i += 8)
         {
            size_t raw = task_image_art_u32(data + i);
            size_t zeros = task_image_art_u32(data + i + 4);
            if (raw > len - head - pos) return -1;
            if (at < raw)
            {
               if (size > raw - at) return -1;
               at += pos;
               break;
            }
            pos += raw;
            at -= raw;
            if (at < zeros) return -1;
            at -= zeros;
         }
         if (i == format + info) return -1;
      }
      if (at > len - head || size > len - head - at) return -1;
      art->offset = head + at;
      art->end = art->offset + size;
      art->skip_from = head;
      art->skip_to = art->offset;
   }
   at = art->offset;
   size = art->end - at;
   if (avail < at + 24) return 0;
   db = data + at;
   if (memcmp(db, "XDBF", 4)) return -1;
   table = task_image_art_u32(db + 8);
   used = task_image_art_u32(db + 12);
   free_slots = task_image_art_u32(db + 16);
   if (used > table || used > 16384 || table > (size - 24) / 18 ||
         free_slots > (size - 24 - table * 18) / 8) return -1;
   if (avail < at + 24 + used * 18) return 0;
   for (i = 0; i < used; i++)
   {
      const uint8_t *entry = db + 24 + i * 18;
      /* Image section 2, title icon ID 0x8000, not achievement art. */
      if (!memcmp(entry, "\0\2\0\0\0\0\0\0\x80\0", 10))
      {
         size_t start = 24 + table * 18 + free_slots * 8;
         size_t off = task_image_art_u32(entry + 10);
         size_t n = task_image_art_u32(entry + 14);
         if (off > size - start || n > size - start - off || n > 1048576)
            return -1;
         if (avail < at + start + off + n) return 0;
         return task_image_art_select(art, db + start + off, n, 3) == 1 ? 1 : -1;
      }
   }
   return -1;
}

/* 0 needs bytes, 2 made bounded progress, 1 found artwork, -1 absent/invalid.
 * skip ranges are permanently unreferenced container payloads. */
static int task_image_art_scan(task_image_art_t *art,
      const uint8_t *data, size_t len, size_t avail)
{
   if (!data || avail > len) return -1;
   if (!art->format)
   {
      if (len < 4) return -1;
      if (avail < 4) return 0;
      if (!memcmp(data, "XEX2", 4)) art->format = 5;
      else if (!memcmp(data, "fLaC", 4)) art->format = 1;
      else if (!memcmp(data, "ID3", 3)) art->format = 2;
      else if (!memcmp(data, "OggS", 4)) art->format = 3;
      else
      {
         if (len < 8) return -1;
         if (avail < 8) return 0;
         if (memcmp(data + 4, "ftyp", 4)) return -1;
         art->format = 4;
      }
   }
   if (art->format == 5) return task_image_art_xex(art, data, len, avail);
   if (art->format == 1) return task_image_art_flac(art, data, len, avail);
   if (art->format == 2)
   {
      if (art->decoding)
      {
         const uint8_t *old = art->payload;
         const uint8_t *frame = data + art->field;
         int result = task_image_art_unsync(art, frame, &art->scratch, 0);
         if (result != 1) return result;
         art->decoding = false;
         result = task_image_art_frame(art, art->scratch ? art->scratch : frame,
               art->decode_out);
         if (old != art->payload)
         {
            free(art->picture); art->picture = art->scratch;
         }
         else free(art->scratch);
         art->scratch = NULL;
         return result;
      }
      return task_image_art_id3(art, data, len, avail);
   }
   if (art->format == 3) return task_image_art_ogg(art, data, len, avail);
   return task_image_art_mp4(art, data, len, avail);
}
#endif
