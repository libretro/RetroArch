#include <formats/ravi.h>
#include <string.h>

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
          !b.pos[1] && m->audio == 100) m->audio = index;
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
