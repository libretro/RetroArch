#include <formats/ravi.h>
#include <string.h>
#include <stdlib.h>

static uint32_t le32(const uint8_t *p)
{
   return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* Return a bounded payload and advance past the RIFF word padding. */
static int chunk(ravi_span *s, const uint8_t **id, ravi_span *body)
{
   size_t left, n;
   if (s->pos == s->end) return 0;
   left = s->end - s->pos;
   if (left < 8) return -1;
   *id = s->pos;
   n = le32(s->pos + 4);
   if (n > left - 8 || (n & 1) > left - 8 - n) return -1;
   body->pos = s->pos + 8;
   body->end = body->pos + n;
   s->pos = body->end + (n & 1);
   return 1;
}

static int list(const uint8_t *id, ravi_span *s, const char *type)
{
   if (memcmp(id, "LIST", 4) || s->end - s->pos < 4 ||
       memcmp(s->pos, type, 4)) return 0;
   s->pos += 4;
   return 1;
}

static int stream(ravi_movie *m, ravi_span s, unsigned index)
{
   ravi_span b;
   const uint8_t *id, *h = NULL;
   int r;
   while ((r = chunk(&s, &id, &b)) > 0)
   {
      size_t n = b.end - b.pos;
      if (!memcmp(id, "strh", 4) && n >= 48) h = b.pos;
      if (!h || memcmp(id, "strf", 4)) continue;
      if (!memcmp(h,"vids",4) && n >= 40 && m->video == 100 &&
          (!memcmp(b.pos+16,"DX50",4) || !memcmp(b.pos+16,"DIVX",4) ||
           !memcmp(b.pos+16,"XVID",4) || !memcmp(b.pos+16,"FMP4",4)))
      {
         m->width = le32(b.pos+4);
         m->height = le32(b.pos+8);
         m->scale = le32(h+20);
         m->rate = le32(h+24);
         m->video = index;
      }
      if (!memcmp(h,"auds",4) && n >= 16 && b.pos[0] == 0x55 &&
          !b.pos[1] && m->audio == 100)
      {
         m->audio = index;
         m->audio_bps = le32(b.pos + 8);
      }
   }
   return r == 0;
}

int ravi_open(ravi_movie *m, const uint8_t *data, size_t size)
{
   ravi_span root, b, t;
   const uint8_t *id;
   unsigned index = 0;
   int r;
   memset(m, 0, sizeof(*m));
   m->video = m->audio = 100;
   if (size < 12 || memcmp(data,"RIFF",4) || memcmp(data+8,"AVI ",4) ||
       le32(data+4) < 4 || le32(data+4) > size-8) return 0;
   root.pos = data+12;
   root.end = data+8+le32(data+4);
   while ((r = chunk(&root,&id,&b)) > 0)
   {
      if (list(id,&b,"movi")) m->movie = b;
      else if (list(id,&b,"hdrl"))
      {
         while ((r = chunk(&b,&id,&t)) > 0)
            if (list(id,&t,"strl") && (index >= 100 || !stream(m,t,index++)))
               return 0;
         if (r < 0) return 0;
      }
   }
   return !r && m->movie.pos && m->video < 100 && m->width && m->height &&
          m->width <= 8192 && m->height <= 8192 && m->scale && m->rate;
}

enum ravi_packet_type ravi_next(ravi_movie *m, const uint8_t **data, size_t *size)
{
   ravi_span b;
   const uint8_t *id;
   for (;;)
   {
      unsigned index;
      int in_record = m->record.pos != m->record.end;
      int r = chunk(in_record ? &m->record : &m->movie,&id,&b);
      if (r <= 0) return r ? RAVI_ERROR : RAVI_END;
      if (!in_record && list(id,&b,"rec ")) { m->record = b; continue; }
      if (id[0] < '0' || id[0] > '9' || id[1] < '0' || id[1] > '9') continue;
      index = (id[0]-'0')*10 + id[1]-'0';
      *data = b.pos;
      *size = b.end-b.pos;
      if (index == m->video && !memcmp(id+2,"dc",2)) return RAVI_VIDEO;
      if (index == m->audio && !memcmp(id+2,"wb",2)) return RAVI_AUDIO;
   }
}

/* Read only the stream headers and legacy index. For unindexed files
 * walk the chunk headers and retain the first picture as a safe start. */
void ravi_index_free(ravi_index *idx)
{
   free(idx->video);
   free(idx->audio);
   memset(idx, 0, sizeof(*idx));
}

static int add_entry(ravi_index *idx, const uint8_t *id, uint64_t offset,
      uint32_t size, int key)
{
   unsigned track, count;
   ravi_entry **entries, *entry;
   if (id[0] < '0' || id[0] > '9' || id[1] < '0' || id[1] > '9') return 1;
   track = (id[0] - '0') * 10 + id[1] - '0';
   if (track == idx->movie.video && !memcmp(id + 2, "dc", 2))
   {
      entries = &idx->video;
      count = idx->videos;
      if (size > 32 * 1024 * 1024) return 0;
      if (size > idx->largest_packet) idx->largest_packet = size;
   }
   else if (track == idx->movie.audio && !memcmp(id + 2, "wb", 2) && size)
   {
      entries = &idx->audio;
      count = idx->audios;
      if (size > UINT32_MAX - idx->audio_bytes) return 0;
   }
   else return 1;
   /* Limit both index arrays to 32 MiB each, even with bogus lengths. */
   if (offset > UINT32_MAX || count >= 2097152) return 0;
   if (!count || (count >= 256 && !(count & (count - 1))))
   {
      size_t capacity = count ? count * 2 : 256;
      entry = (ravi_entry*)realloc(*entries, capacity * sizeof(*entry));
      if (!entry) return 0;
      *entries = entry;
      idx->allocated += (capacity - count) * sizeof(*entry);
   }
   entry = *entries + count;
   entry->offset = (uint32_t)offset;
   entry->size = size;
   entry->key = key && size;
   entry->audio_pos = idx->audio_bytes;
   if (entries == &idx->video)
      idx->videos++;
   else
   {
      idx->audios++;
      idx->audio_bytes += size;
   }
   return 1;
}

int ravi_index_open(ravi_index *idx, ravi_read_at read_at, void *user, uint64_t size)
{
   uint8_t header[12], *block = NULL;
   uint64_t pos = 12, end, first = 0, last = 0, table = 0, table_end = 0;
   unsigned index = 0;
   memset(idx, 0, sizeof(*idx));
   idx->movie.audio = idx->movie.video = 100;
   if (!read_at || size < 12 || read_at(user, 0, header, 12) != 12 ||
       memcmp(header, "RIFF", 4) || memcmp(header + 8, "AVI ", 4)) return 0;
   end = 8ULL + le32(header + 4);
   if (end > size) return 0;
   while (pos + 8 <= end)
   {
      uint32_t n;
      if (read_at(user, pos, header, 8) != 8) goto fail;
      n = le32(header + 4);
      pos += 8;
      if (n > end - pos) goto fail;
      if (!memcmp(header, "LIST", 4) && n >= 4)
      {
         if (read_at(user, pos, header, 4) != 4) goto fail;
         if (!memcmp(header, "hdrl", 4))
         {
            ravi_span s, t;
            const uint8_t *id;
            int r;
            if (n > 4194304 || !(block = (uint8_t*)malloc(n))) goto fail;
            if (read_at(user, pos, block, n) != n) goto fail;
            s.pos = block + 4;
            s.end = block + n;
            while ((r = chunk(&s, &id, &t)) > 0)
               if (list(id, &t, "strl") &&
                   (index >= 100 || !stream(&idx->movie, t, index++))) goto fail;
            if (r < 0) goto fail;
            free(block);
            block = NULL;
         }
         else if (!memcmp(header, "movi", 4))
         {
            first = pos + 4;
            last = pos + n;
         }
      }
      else if (!memcmp(header, "idx1", 4) && n && !(n % 16))
      {
         table = pos;
         table_end = pos + n;
      }
      pos += (uint64_t)n + (n & 1);
   }
   if (!first || idx->movie.video >= 100 || !idx->movie.width ||
       !idx->movie.height || idx->movie.width > 8192 || idx->movie.height > 8192 ||
       !idx->movie.scale || idx->movie.rate < idx->movie.scale ||
       idx->movie.rate > 240ULL * idx->movie.scale) goto fail;
   if (table)
   {
      uint64_t base = first - 4;
      block = (uint8_t*)malloc(65536);
      if (!block) goto fail;
      for (pos = table; pos < table_end; )
      {
         size_t i, n = table_end - pos > 65536 ? 65536 : (size_t)(table_end - pos);
         if (read_at(user, pos, block, n) != (int64_t)n) goto fail;
         if (pos == table && le32(block + 8) >= first)
         {
            uint32_t off = le32(block + 8);
            if (read_at(user, off, header, 8) == 8 && !memcmp(header, block, 4)
                  && le32(header + 4) == le32(block + 12)) base = 0;
         }
         for (i = 0; i < n; i += 16)
         {
            const uint8_t *e = block + i;
            uint64_t off = base + le32(e + 8);
            uint32_t bytes = le32(e + 12);
            if (le32(e + 4) & 1) continue; /* indexed record list */
            if (off < first || off + 8 + bytes > last ||
                !add_entry(idx, e, off + 8, bytes, le32(e + 4) & 16)) goto fail;
         }
         pos += n;
      }
      free(block);
      block = NULL;
   }
   else
   {
      uint64_t record_end = last;
      for (pos = first; pos + 8 <= last; )
      {
         uint32_t bytes;
         if (pos == record_end) record_end = last;
         if (read_at(user, pos, header, 8) != 8) goto fail;
         bytes = le32(header + 4);
         pos += 8;
         if (pos + bytes > record_end) goto fail;
         if (!memcmp(header, "LIST", 4) && bytes >= 4 && record_end == last &&
             read_at(user, pos, header + 8, 4) == 4 && !memcmp(header + 8, "rec ", 4))
         {
            record_end = pos + bytes;
            pos += 4;
            continue;
         }
         if (!add_entry(idx, header, pos, bytes, 0)) goto fail;
         pos += (uint64_t)bytes + (bytes & 1);
      }
   }
   if (idx->videos) return 1;
fail:
   free(block);
   ravi_index_free(idx);
   return 0;
}
