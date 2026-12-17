/* Classic single-section PDF reader for uncompressed vector pages. */
#include <formats/rpdf.h>
#include <formats/rjpeg.h>
#include <formats/rjbig2.h>
#include <formats/rjp2.h>
#include <gfx/font/rtt.h>
#include <encodings/deflate.h>
#include "rpdf_font.h"
#include <streams/file_stream.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <math.h>

#define PDF_OBJECTS 65536
struct rpdf_page
{
   unsigned object;
   unsigned rotation;
   unsigned chapter;
   const char *media_box;
};

struct rpdf
{
   char *data;
   size_t size;
   char **packed;
   unsigned *offset;
   struct rpdf_page *page;
   unsigned objects, pages, chapters;
};

static const char *rpdf_space(const char *s)
{
   while (isspace((unsigned char)*s)) s++;
   return s;
}

static int rpdf_number(const char **cursor, unsigned *out)
{
   const char *s = rpdf_space(*cursor);
   unsigned n = 0;
   if (!isdigit((unsigned char)*s)) return 0;
   do {
      if (n > 100000000) return 0;
      n = n * 10 + (*s++ - '0');
   } while (isdigit((unsigned char)*s));
   *out = n;
   *cursor = s;
   return 1;
}

static const char *rpdf_dict_space(const char *s)
{
   for (;;)
   {
      s = rpdf_space(s);
      if (*s != '%')
         return s;
      while (*s && *s != '\r' && *s != '\n')
         s++;
   }
}

static int rpdf_delimiter(char ch)
{
   return !ch || isspace((unsigned char)ch) || strchr("()<>[]{}/%", ch);
}

static const char *rpdf_object(const rpdf_t *p, unsigned id)
{
   unsigned n, gen;
   const char *s;
   if (!id || id >= p->objects) return NULL;
   if (p->packed && p->packed[id]) return p->packed[id];
   if (!p->offset[id]) return NULL;
   s = p->data + p->offset[id];
   if (!rpdf_number(&s, &n) || n != id) return NULL;
   s = rpdf_dict_space(s);
   if (!rpdf_number(&s, &gen) || gen) return NULL;
   s = rpdf_dict_space(s);
   if (strncmp(s, "obj", 3) || !rpdf_delimiter(s[3])) return NULL;
   return rpdf_dict_space(s + 3);
}

static int rpdf_reference(const char **cursor, unsigned *id)
{
   const char *s = rpdf_dict_space(*cursor);
   unsigned number, generation;
   if (!rpdf_number(&s, &number)) return 0;
   s = rpdf_dict_space(s);
   if (!rpdf_number(&s, &generation) || generation) return 0;
   s = rpdf_dict_space(s);
   if (*s != 'R' || !rpdf_delimiter(s[1])) return 0;
   *id = number;
   *cursor = s + 1;
   return 1;
}

/* Skip one complete dictionary value, including indirect references. */
static const char *rpdf_skip_value(const char *s, unsigned depth)
{
   const char *start = s;
   if (!*s || depth > 64)
      return NULL;
   if (*s == '(')
   {
      unsigned nesting = 1;
      while (*++s)
      {
         if (*s == '\\' && s[1])
            s++;
         else if (*s == '(')
            nesting++;
         else if (*s == ')' && !--nesting)
            return s + 1;
      }
      return NULL;
   }
   if (*s == '[' || (*s == '<' && s[1] == '<'))
   {
      int dict = *s == '<';
      s += dict ? 2 : 1;
      for (;;)
      {
         s = rpdf_dict_space(s);
         if (dict && *s == '>' && s[1] == '>')
            return s + 2;
         if (!dict && *s == ']')
            return s + 1;
         if (!(s = rpdf_skip_value(s, depth + 1)))
            return NULL;
      }
   }
   if (*s == '<')
   {
      s = strchr(s + 1, '>');
      return s ? s + 1 : NULL;
   }
   if (*s == '/')
      s++;
   while (!rpdf_delimiter(*s))
      s++;
   if (s == start)
      return NULL;
   if (isdigit((unsigned char)*start))
   {
      const char *gen = rpdf_dict_space(s);
      const char *end = gen;
      while (isdigit((unsigned char)*end))
         end++;
      if (end != gen)
      {
         end = rpdf_dict_space(end);
         if (*end == 'R' && rpdf_delimiter(end[1]))
            return end + 1;
      }
   }
   return s;
}

static int rpdf_hex_digit(unsigned char ch)
{
   if (ch >= '0' && ch <= '9') return ch - '0';
   if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
   if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
   return -1;
}

/* Compare a name without allocating a decoded copy; return its encoded end. */
static const char *rpdf_match_name(const char *s, const char *key)
{
   if (!s || *s++ != '/' || *key++ != '/') return NULL;
   while (*key)
   {
      unsigned char ch = (unsigned char)*s;
      if (rpdf_delimiter((char)ch)) return NULL;
      s++;
      if (ch == '#')
      {
         int high = rpdf_hex_digit((unsigned char)*s++);
         int low;
         if (high < 0) return NULL;
         low = rpdf_hex_digit((unsigned char)*s++);
         if (low < 0) return NULL;
         ch = (unsigned char)((high << 4) | low);
      }
      if (ch != (unsigned char)*key++) return NULL;
   }
   return rpdf_delimiter(*s) ? s : NULL;
}

static const char *rpdf_field(const char *s, const char *key)
{

   if (!s || strncmp(s, "<<", 2))
      return NULL;
   s = rpdf_dict_space(s + 2);
   while (*s == '/')
   {
      const char *matched = rpdf_match_name(s, key);
      if (matched) return rpdf_dict_space(matched);
      s++;
      while (!rpdf_delimiter(*s))
         s++;
      s = rpdf_skip_value(rpdf_dict_space(s), 0);
      if (!s)
         return NULL;
      s = rpdf_dict_space(s);
   }
   return NULL;
}

static int rpdf_stream_length(const rpdf_t *p, const char *dict, unsigned *length)
{
   const char *value = rpdf_field(dict, "/Length");
   const char *ref = value;
   unsigned number, id;
   if (!value) return 0;
   if (rpdf_reference(&ref, &id))
   {
      const char *target = rpdf_object(p, id);
      value = ref;
      if (!target || !rpdf_number(&target, &number) ||
          strncmp(rpdf_dict_space(target), "endobj", 6))
         return 0;
   }
   else if (!rpdf_number(&value, &number))
      return 0;
   value = rpdf_dict_space(value);
   if (*value != '/' && *value != '>') return 0;
   *length = number;
   return 1;
}

static int rpdf_walk(rpdf_t *p, unsigned id, unsigned depth,
      unsigned char *seen, const char *inherited_box, unsigned rotation)
{
   const char *obj, *kids;
   const char *media_box;
   const char *angle;
next_node:
   obj = rpdf_object(p,id);
   if (!obj || depth > 64 || seen[id]) return 0;
   seen[id] = 1;
   media_box = rpdf_field(obj,"/MediaBox");
   if (!media_box)
      media_box = inherited_box;
   angle = rpdf_field(obj, "/Rotate");
   if (angle)
   {
      unsigned degrees;
      const char *ref = angle;
      unsigned angle_id;
      int indirect = rpdf_reference(&ref, &angle_id);
      int negative;
      if (indirect)
      {
         ref = rpdf_dict_space(ref);
         if ((*ref != '/' && *ref != '>') || !(angle = rpdf_object(p, angle_id)))
            return 0;
      }
      negative = *angle == '-';
      if (negative || *angle == '+')
         angle++;
      if (!rpdf_number(&angle, &degrees) || degrees % 90)
         return 0;
      angle = rpdf_dict_space(angle);
      if (indirect ? (strncmp(angle, "endobj", 6) || !rpdf_delimiter(angle[6]))
                   : (*angle != '/' && *angle != '>'))
         return 0;
      rotation = degrees % 360;
      if (negative && rotation)
         rotation = 360 - rotation;
   }
   kids = rpdf_field(obj,"/Kids");
   if (!kids)
   {
      const char *type = rpdf_field(obj, "/Type");
      if (!rpdf_match_name(type, "/Page"))
         return 0;
      p->page[p->pages].rotation = rotation;
      p->page[p->pages].object = id;
      p->page[p->pages].media_box = media_box;
      p->pages++;
      return 1;
   }
   if (*kids != '[')
   {
      unsigned array_id;
      if (!rpdf_reference(&kids, &array_id) ||
          !(kids = rpdf_object(p, array_id)) || *kids != '[')
         return 0;
   }
   kids++;
   while (*(kids = rpdf_dict_space(kids)) != ']')
   {
      unsigned child;
      if (!rpdf_reference(&kids,&child)) return 0;
      if (*rpdf_dict_space(kids) == ']')
      {
         id = child;
         inherited_box = media_box;
         goto next_node;
      }
      if (!rpdf_walk(p,child,depth+1,seen,media_box,rotation)) return 0;
   }
   return 1;
}

void rpdf_close(rpdf_t *p)
{
   if (!p) return;
   if (p->packed)
   {
      unsigned i;
      for (i = 0; i < p->objects; i++) free(p->packed[i]);
      free(p->packed);
   }
   free(p->data);
   free(p->page);
   free(p->offset);
   free(p);
}

/* A newer entry, including a free entry, shadows every older version. */
static const char *rpdf_xref_entries(rpdf_t *p, const char *s,
      unsigned char *seen, unsigned revision)
{
   while (isdigit((unsigned char)*(s = rpdf_space(s))))
   {
      unsigned first, count, i;
      if (!rpdf_number(&s, &first) || !rpdf_number(&s, &count) ||
          first >= p->objects || !count || count > p->objects - first)
         return NULL;
      for (i = first; i < first + count; i++)
      {
         unsigned gen, offset;
         if (seen[i] == revision || !rpdf_number(&s,&offset) || !rpdf_number(&s,&gen))
            return NULL;
         s = rpdf_space(s);
         if (*s != 'f' && (*s != 'n' || offset >= p->size))
            return NULL;
         if (!seen[i] && *s == 'n')
         {
            if (gen) return NULL;
            p->offset[i] = offset;
         }
         seen[i] = (unsigned char)revision;
         s++;
      }
   }
   return strncmp(s, "trailer", 7) ? NULL : rpdf_dict_space(s+7);
}

static int rpdf_read_stream(const rpdf_t *p, unsigned id,
      const char **data, size_t *size, char **owned);

static int rpdf_uint_field(const char *obj, const char *name, unsigned *n)
{
   const char *s = rpdf_field(obj, name);
   return s && rpdf_number(&s, n) && rpdf_delimiter(*s);
}

/* Reverse PNG prediction in place, removing each row's filter byte. */
static int rpdf_png_rows(unsigned char *bytes,unsigned rows,unsigned stride,unsigned bpp)
{
   unsigned row,col;
   for (row=0;row<rows;row++)
   {
      unsigned char *src=bytes+(size_t)row*(stride+1);
      unsigned char *dst=bytes+(size_t)row*stride;
      const unsigned char *prev=row ? dst-stride : NULL;
      unsigned filter=*src++;
      if (filter>4) return 0;
      for (col=0;col<stride;col++)
      {
         int left=col>=bpp ? dst[col-bpp] : 0;
         int up=prev ? prev[col] : 0;
         int bias=0;
         if (filter==1) bias=left;
         if (filter==2) bias=up;
         if (filter==3) bias=(left+up)/2;
         if (filter==4)
         {
            int corner=prev && col>=bpp ? prev[col-bpp] : 0;
            int value=left+up-corner;
            int dl=abs(value-left),du=abs(value-up),dc=abs(value-corner);
            bias=dl<=du && dl<=dc ? left : du<=dc ? up : corner;
         }
         dst[col]=(unsigned char)(src[col]+bias);
      }
   }
   return 1;
}

/* Read a contiguous, generation-zero cross-reference stream and unpack
 * only the objects selected by its type-2 entries. */
static int rpdf_xref_stream(rpdf_t *p, unsigned offset, const char **trailer)
{
   const char *s = p->data + offset, *data, *obj;
   unsigned first = 0, count, id, gen, widths[3], i, j, stride = 0;
   unsigned *container = NULL, *index = NULL;
   size_t size, total = 0;
   char *owned = NULL;
   int ok = 0;
   unsigned char *seen=NULL;
   unsigned offsets[255], revisions=0;
   for (;;)
   {
      unsigned section_size,saved_offset,predictor;
      const char *parms;
      for (i=0;i<revisions;i++) if (offsets[i]==offset) goto done;
      if (revisions==255) goto done;
      offsets[revisions++]=offset;
      s=p->data+offset;
      if (!rpdf_number(&s, &id) || !rpdf_number(&s, &gen) || gen ||
          strncmp((s = rpdf_space(s)), "obj", 3)) goto done;
      obj = rpdf_dict_space(s+3);
      if (!rpdf_match_name(rpdf_field(obj,"/Type"),"/XRef") ||
          rpdf_field(obj,"/Encrypt") ||
          !rpdf_uint_field(obj,"/Size",&section_size) || !id ||
          id >= section_size || section_size > PDF_OBJECTS) goto done;
      if (!p->objects)
      {
         *trailer=obj;
         p->objects=section_size;
      }
      if (section_size>p->objects) goto done;
      first=0; stride=0;
      count = section_size;
      s = rpdf_field(obj,"/Index");
      if (s && (*s++ != '[' || !rpdf_number(&s,&first) || first >= p->objects ||
          !rpdf_number(&s,&count) || !count || count > p->objects-first || *rpdf_space(s) != ']')) goto done;
      s = rpdf_field(obj,"/W");
      if (!s || *s++ != '[') goto done;
      for (j = 0; j < 3; j++)
      {
         if (!rpdf_number(&s,widths+j) || widths[j] > 4) goto done;
         stride += widths[j];
      }
      if (*rpdf_space(s) != ']' || !stride) goto done;
      if (!seen)
      {
         seen=(unsigned char*)calloc(p->objects,1);
         p->offset = (unsigned*)calloc(p->objects,sizeof(unsigned));
         p->packed = (char**)calloc(p->objects,sizeof(char*));
         container = (unsigned*)calloc(p->objects,sizeof(unsigned));
         index = (unsigned*)calloc(p->objects,sizeof(unsigned));
         if (!seen || !p->offset || !p->packed || !container || !index) goto done;
      }
      saved_offset=p->offset[id];
      p->offset[id] = offset;
      if (!rpdf_read_stream(p,id,&data,&size,&owned)) goto done;
      p->offset[id]=saved_offset;
      parms=rpdf_field(obj,"/DecodeParms");
      if (parms && rpdf_uint_field(parms,"/Predictor",&predictor) && predictor!=1)
      {
         unsigned cols;
         if (!owned || predictor<10 || predictor>15 ||
             !rpdf_uint_field(parms,"/Columns",&cols) || cols!=stride ||
             size!=(size_t)count*(stride+1) ||
             !rpdf_png_rows((unsigned char*)owned,count,stride,1)) goto done;
         size=count*stride;
      }
      if (size!=count*stride) goto done;
      for (i = first; i < first+count; i++)
      {
         unsigned v[3] = {0,0,0};
         for (j = 0; j < 3; j++)
         {
            unsigned k;
            for (k = 0; k < widths[j]; k++) v[j] = v[j]*256 + (unsigned char)*data++;
         }
         if (seen[i]) continue;
         seen[i]=1;
         if (!widths[0]) v[0] = 1;
         if (v[0] == 1 && v[1] < p->size && !v[2]) p->offset[i] = v[1];
         else if (v[0] == 2 && v[1] && v[1] < p->objects)
         {
            container[i] = v[1];
            index[i] = v[2];
         }
         else if (v[0]) goto done;
      }
      free(owned); owned=NULL;
      s=rpdf_field(obj,"/Prev");
      if (!s) break;
      if (!rpdf_number(&s,&offset) || offset>=p->size) goto done;
   }
   for (i = 1; i < p->objects; i++)
   {
      unsigned stream = container[i], count, first, last = 0;
      char *copy;
      if (!stream || p->packed[i]) continue;
      obj = rpdf_object(p,stream);
      free(owned);
      owned = NULL;
      if (!p->offset[stream] || !rpdf_match_name(rpdf_field(obj,"/Type"),"/ObjStm") ||
          !rpdf_uint_field(obj,"/N",&count) || !count || count > p->objects ||
          !rpdf_uint_field(obj,"/First",&first) ||
          !rpdf_read_stream(p,stream,&data,&size,&owned) || first >= size ||
          size > 32*1024*1024-total) goto done;
      total += size;
      copy = (char*)malloc(size+1);
      if (!copy) goto done;
      memcpy(copy,data,size);
      copy[size] = 0;
      s = copy;
      for (j = 0; j < count; j++)
      {
         unsigned n,pos;
         const char *value,*end;
         size_t len;
         if (!rpdf_number(&s,&n) || !rpdf_number(&s,&pos) || s > copy+first ||
             !n || n >= p->objects || pos < last || pos >= size-first) break;
         value = copy+first+pos;
         end = rpdf_skip_value(value,0);
         if (!end) break;
         last = (unsigned)(end-copy-first);
         if (container[n] != stream || index[n] != j) continue;
         len = end-value;
         p->packed[n] = (char*)malloc(len+1);
         if (!p->packed[n]) break;
         memcpy(p->packed[n],value,len);
         p->packed[n][len] = 0;
      }
      free(copy);
      if (j != count || !p->packed[i]) goto done;
   }
   ok = 1;
done:
   free(seen);
   free(container);
   free(index);
   free(owned);
   return ok;
}

rpdf_t *rpdf_open(const char *path)
{
   rpdf_t *p = (rpdf_t*)calloc(1,sizeof(*p));
   RFILE *f = filestream_open(path,RETRO_VFS_FILE_ACCESS_READ,0);
   int64_t size = f ? filestream_get_size(f) : 0;
   const char *s;
   const char *trailer = NULL, *field;
   const char *catalog = NULL;
   unsigned offset, root, revision, visited[255];
   unsigned char *seen = NULL;
   if (!p || size < 20 || size > 128*1024*1024) goto fail;
   p->size = (size_t)size;
   p->data = (char*)calloc(p->size+1,1);
   if (!p->data || filestream_read(f,p->data,size) != size ||
       memcmp(p->data,"%PDF-",5)) goto fail;

   s = p->data+p->size-9;
   while (s > p->data && strncmp(s,"startxref",9)) s--;
   s += 9;
   if (!rpdf_number(&s,&offset) || offset >= p->size) goto fail;
   s = p->data+offset;
   if (strncmp(s,"xref",4))
   {
      if (!rpdf_xref_stream(p,offset,&trailer)) goto fail;
      catalog = rpdf_field(trailer,"/Root");
      seen = (unsigned char*)calloc(p->objects,1);
      p->page = (struct rpdf_page*)calloc(p->objects,sizeof(*p->page));
      if (!catalog || !seen || !p->page) goto fail;
      goto walk;
   }
   s += 4;
   if (!(trailer = strstr(s, "trailer"))) goto fail;
   trailer = rpdf_dict_space(trailer + 7);
   field = rpdf_field(trailer, "/Size");
   if (!field || !rpdf_number(&field, &p->objects) ||
       !p->objects || p->objects > PDF_OBJECTS) goto fail;
   p->offset = (unsigned*)calloc(p->objects,sizeof(unsigned));
   p->page = (struct rpdf_page*)calloc(p->objects,sizeof(*p->page));
   seen = (unsigned char*)calloc(p->objects,1);
   if (!p->offset || !p->page || !seen) goto fail;
   for (revision = 1; revision <= 255; revision++)
   {
      unsigned previous, i;
      visited[revision - 1] = offset;
      trailer = rpdf_xref_entries(p, s, seen, revision);
      if (!trailer || rpdf_field(trailer, "/Encrypt") ||
          rpdf_field(trailer, "/XRefStm")) goto fail;
      if (!catalog)
         catalog = rpdf_field(trailer, "/Root");
      field = rpdf_field(trailer, "/Prev");
      if (!field) break;
      if (!rpdf_number(&field, &previous) || previous >= p->size) goto fail;
      for (i = 0; i < revision; i++)
         if (visited[i] == previous) goto fail;
      offset = previous;
      s = p->data + offset;
      if (strncmp(s, "xref", 4)) goto fail;
      s += 4;
   }
   if (revision > 255 || !catalog) goto fail;
walk:
   s = catalog;
   memset(seen, 0, p->objects);
   if (!rpdf_reference(&s,&root) || !(s = rpdf_field(rpdf_object(p,root),"/Pages")) ||
       !rpdf_reference(&s,&root) || !rpdf_walk(p,root,0,seen,NULL,0) || !p->pages) goto fail;
   /* Resolve top-level outline destinations to physical pages once. */
   s = catalog;
   if (rpdf_reference(&s, &root))
   {
      unsigned id, i;
      s = rpdf_field(rpdf_object(p, root), "/Outlines");
      if (s && rpdf_reference(&s, &id))
         s = rpdf_field(rpdf_object(p, id), "/First");
      memset(seen, 0, p->objects);
      while (s && rpdf_reference(&s, &id) && id < p->objects && !seen[id])
      {
         const char *item = rpdf_object(p, id);
         const char *dest = rpdf_field(item, "/Dest");
         unsigned page;
         seen[id] |= 1;
         if (!dest)
         {
            dest = rpdf_field(item, "/A");
            if (dest && rpdf_reference(&dest, &page))
               dest = rpdf_object(p, page);
            if (dest)
            {
               const char *kind = rpdf_field(dest, "/S");
               dest = kind && !strncmp(kind, "/GoTo", 5) && rpdf_delimiter(kind[5])
                    ? rpdf_field(dest, "/D") : NULL;
            }
         }
         if (dest && *dest == '[')
         {
            dest++;
            if (rpdf_reference(&dest, &page) && page < p->objects)
               seen[page] |= 2;
         }
         s = rpdf_field(item, "/Next");
      }
      for (i = 0; i < p->pages; i++)
         if (seen[p->page[i].object] & 2)
         {
            p->page[i].chapter = 1;
            p->chapters++;
         }
   }
   free(seen);
   filestream_close(f);
   return p;
fail:
   free(seen);
   if (f) filestream_close(f);
   rpdf_close(p);
   return NULL;
}

unsigned rpdf_chapters(const rpdf_t *p)
{
   return p->chapters;
}

unsigned rpdf_chapter_step(const rpdf_t *p, unsigned page, int next)
{
   unsigned i = page;
   while (next ? i + 1 < p->pages : i > 0)
   {
      i = next ? i + 1 : i - 1;
      if (p->page[i].chapter) return i;
   }
   return page;
}

unsigned rpdf_pages(const rpdf_t *p)
{
   return p->pages;
}

/* PDF numbers use a period regardless of the frontend locale. */
static int rpdf_coordinate(const char **cursor, double *out)
{
   const char *s = rpdf_dict_space(*cursor);
   int negative = *s == '-';
   int digits = 0;
   double value = 0;
   if (*s == '+' || negative)
      s++;
   while (*s >= '0' && *s <= '9')
   {
      value = value * 10 + (*s++ - '0');
      if (value > 100000)
         return 0;
      digits = 1;
   }
   if (*s == '.')
   {
      double place = 0.1;
      s++;
      while (*s >= '0' && *s <= '9')
      {
         value += (*s++ - '0') * place;
         place *= 0.1;
         digits = 1;
      }
   }
   if (!digits || value > 100000)
      return 0;
   *out = negative ? -value : value;
   *cursor = s;
   return 1;
}

/* A content stream has a declared byte length and may end inside a comment. */
static const char *rpdf_content_space(const char *s, const char *end)
{
   while (s < end)
   {
      if (*s == '%')
      {
         do { s++; } while (s < end && *s != '\r' && *s != '\n');
      }
      else if (isspace((unsigned char)*s) || !*s)
         s++;
      else
         break;
   }
   return s;
}

struct rpdf_rect
{
   int left, right, bottom, top, direction;
};

static int rpdf_fill_rects(uint32_t *pixels, unsigned width, unsigned height,
      const struct rpdf_rect *rects, unsigned count, int even_odd, uint32_t color)
{
   int y, x, bottom = (int)height, top = 0, left = (int)width, right = 0;
   unsigned i;
   int *delta;
   for (i = 0; i < count; i++)
   {
      if (rects[i].bottom < bottom) bottom = rects[i].bottom;
      if (rects[i].top > top) top = rects[i].top;
      if (rects[i].left < left) left = rects[i].left;
      if (rects[i].right > right) right = rects[i].right;
   }
   if (left >= right || bottom >= top) return 1;
   if (count == 1)
   {
      for (y = bottom; y < top; y++)
         for (x = left; x < right; x++)
            pixels[(height-1-y)*width+x] = color;
      return 1;
   }
   delta = (int*)malloc((right-left+1)*sizeof(*delta));
   if (!delta) return 0;
   for (y = bottom; y < top; y++)
   {
      int winding = 0;
      memset(delta, 0, (right-left+1)*sizeof(*delta));
      for (i = 0; i < count; i++)
         if (y >= rects[i].bottom && y < rects[i].top)
         {
            delta[rects[i].left-left] += rects[i].direction;
            delta[rects[i].right-left] -= rects[i].direction;
         }
      for (x = left; x < right; x++)
      {
         winding += delta[x-left];
         if (even_odd ? winding % 2 : winding)
            pixels[(height-1-y)*width+x] = color;
      }
   }
   free(delta);
   return 1;
}

static int rpdf_asciihex(const char *s, const char *end, char *out, size_t *size)
{
   int high = -1;
   while (s < end)
   {
      unsigned char ch = (unsigned char)*s++;
      int digit;
      if (ch == '>')
      {
         if (high >= 0) out[(*size)++] = (char)(high << 4);
         return 1;
      }
      if (!ch || isspace(ch)) continue;
      digit = rpdf_hex_digit(ch);
      if (digit < 0) return 0;
      if (high < 0)
         high = digit;
      else
      {
         out[(*size)++] = (char)((high << 4) | digit);
         high = -1;
      }
   }
   return 0;
}

static int rpdf_run_length(const unsigned char *src, size_t len,
      char *out, size_t *wrote)
{
   size_t used = 0;
   while (len)
   {
      unsigned code = *src++;
      size_t count, input;
      len--;
      if (code == 128)
      {
         *wrote = used;
         return 1;
      }
      count = code < 128 ? code + 1 : 257 - code;
      input = code < 128 ? count : 1;
      if (input > len || count > 4*1024*1024 - used)
         return 0;
      if (out)
      {
         if (code < 128) memcpy(out + used, src, count);
         else memset(out + used, *src, count);
      }
      used += count;
      src += input;
      len -= input;
   }
   return 0;
}

static int rpdf_ascii85(const unsigned char *src, size_t len,
      unsigned char *out, size_t capacity, size_t *wrote)
{
   uint64_t value = 0;
   unsigned digits = 0;
   while (len)
   {
      unsigned ch = *src++, bytes = 4, i;
      len--;
      if (!ch || isspace(ch)) continue;
      if (ch == '~')
      {
         if (!len || *src != '>' || digits == 1) return 0;
         if (!digits) return 1;
         bytes = digits - 1;
         while (digits++ < 5) value = value * 85 + 84;
      }
      else if (ch == 'z')
      {
         if (digits) return 0;
      }
      else
      {
         if (ch < '!' || ch > 'u') return 0;
         value = value * 85 + (ch - '!');
         if (++digits < 5) continue;
      }
      if (value > UINT32_MAX || bytes > capacity - *wrote) return 0;
      for (i = 0; i < bytes; i++)
         out[(*wrote)++] = (unsigned char)(value >> (24 - 8*i));
      if (ch == '~') return 1;
      digits = 0;
      value = 0;
   }
   return 0;
}

static char *rpdf_decode_filter(const char *name, const char *src, size_t len,
      size_t *wrote)
{
   char *out;
   *wrote = 0;
   if (rpdf_match_name(name, "/ASCIIHexDecode"))
   {
      out = (char*)malloc(len/2+2);
      if (out && !rpdf_asciihex(src, src+len, out, wrote))
         goto fail;
   }
   else if (rpdf_match_name(name, "/ASCII85Decode"))
   {
      /* A single z can expand to four bytes. */
      size_t capacity = len < 1024*1024 ? len*4 : 4*1024*1024;
      out = (char*)malloc(capacity + 1);
      if (out && !rpdf_ascii85((const unsigned char*)src, len,
               (unsigned char*)out, capacity, wrote)) goto fail;
   }
   else if (rpdf_match_name(name, "/RunLengthDecode"))
   {
      const unsigned char *bytes = (const unsigned char*)src;
      if (!rpdf_run_length(bytes, len, NULL, wrote)) return NULL;
      out = (char*)malloc(*wrote + 1);
      if (out && !rpdf_run_length(bytes, len, out, wrote)) goto fail;
   }
   else if (rpdf_match_name(name, "/FlateDecode"))
   {
      int status;
      void *stream;
      out = (char*)malloc(4*1024*1024+1);
      if (!out || !(stream = rinflate_new(15))) goto fail;
      rinflate_set_in(stream,(const uint8_t*)src,len);
      rinflate_set_out(stream,(uint8_t*)out,4*1024*1024);
      status = rinflate_process(stream,NULL,wrote);
      rinflate_free(stream);
      if (status != RDEFLATE_PROCESS_END) goto fail;
   }
   else return NULL;
   if (out) out[*wrote] = 0;
   return out;
fail:
   free(out);
   return NULL;
}

static int rpdf_raw_stream(const rpdf_t *p, unsigned id,
      const char **data, size_t *size, int content)
{
   const char *obj = rpdf_object(p,id), *s, *end;
   unsigned length;
   if ((p->packed && id < p->objects && p->packed[id]) || !rpdf_stream_length(p, obj, &length) ||
       !(s = rpdf_skip_value(obj, 0)) ||
       strncmp((s = rpdf_dict_space(s)), "stream", 6)) return 0;
   s += 6;
   if (*s == '\r') s++;
   if (*s++ != '\n' || length > (size_t)(p->data+p->size-s)) return 0;
   end = s+length;
   if (strncmp(rpdf_space(end),"endstream",9))
   {
      unsigned i;
      const char *limit = p->data + p->size;
      /* Some producers count CRLF as one byte in page instructions. */
      if (!content || rpdf_field(obj, "/Filter"))
         return 0;
      end = s;
      for (i = 0; i < length && end < limit; i++, end++)
         if (*end == '\r' && limit - end >= 2 && end[1] == '\n')
            end++;
      if (i != length || strncmp(rpdf_space(end), "endstream", 9))
         return 0;
   }
   *data = s;
   *size = (size_t)(end - s);
   return 1;
}

static int rpdf_read_stream(const rpdf_t *p, unsigned id,
      const char **data, size_t *size, char **owned)
{
   const char *s, *end, *filter, *obj = rpdf_object(p,id);
   char *decoded = NULL;
   if (!rpdf_raw_stream(p,id,&s,size,1)) return 0;
   end = s + *size;
   filter = rpdf_field(obj, "/Filter");
   if (filter)
   {
      unsigned ref, count = 0;
      int array;
      if (rpdf_reference(&filter, &ref) && !(filter = rpdf_object(p, ref)))
         goto fail;
      array = *filter == '[';
      if (array) filter = rpdf_dict_space(filter + 1);
      do
      {
         const char *name = filter;
         size_t wrote;
         char *next;
         if (++count > 16) goto fail;
         if (rpdf_reference(&filter, &ref))
            name = rpdf_object(p, ref);
         else if (*filter == '/')
         {
            filter++;
            while (!rpdf_delimiter(*filter)) filter++;
         }
         else goto fail;
         next = rpdf_decode_filter(name, s, (size_t)(end-s), &wrote);
         if (!next) goto fail;
         free(decoded);
         decoded = next;
         s = decoded;
         end = s + wrote;
         filter = rpdf_dict_space(filter);
      } while (array && *filter != ']');
   }
   *data = s;
   *size = (size_t)(end-s);
   *owned = decoded;
   return 1;
fail:
   free(decoded);
   return 0;
}

/* PDF treats a Contents array as one concatenated stream. */
static int rpdf_read_contents(const rpdf_t *p, const char *refs,
      const char **data, size_t *size, char **owned)
{
   const size_t limit = 32 * 1024 * 1024;
   char *joined = NULL;
   size_t used = 0, capacity = 0;
   unsigned id, count = 0;
   int array = *refs == '[';
   if (array)
      refs = rpdf_dict_space(refs + 1);
   do
   {
      const char *part;
      size_t length;
      char *decoded;
      if (++count > 4096 || !rpdf_reference(&refs, &id))
         goto fail;
      refs = rpdf_dict_space(refs);
      if (!rpdf_read_stream(p, id, &part, &length, &decoded))
         goto fail;
      if (count == 1 && (!array || *refs == ']'))
      {
         *data = part;
         *size = length;
         *owned = decoded;
         return 1;
      }
      if (length > limit - used)
      {
         free(decoded);
         goto fail;
      }
      if (used + length + 1 > capacity)
      {
         size_t next = capacity * 2;
         char *grown;
         if (next < used + length + 1) next = used + length + 1;
         if (next > limit + 1) next = limit + 1;
         grown = (char*)realloc(joined, next);
         if (!grown)
         {
            free(decoded);
            goto fail;
         }
         joined = grown;
         capacity = next;
      }
      memcpy(joined + used, part, length);
      used += length;
      free(decoded);
   } while (*refs != ']');
   joined[used] = 0;
   *data = joined;
   *size = used;
   *owned = joined;
   return 1;
fail:
   free(joined);
   return 0;
}

static const char *rpdf_resolve(const rpdf_t *p, const char *s)
{
   unsigned id;
   return s && rpdf_reference(&s,&id) ? rpdf_object(p,id) : s;
}

static int rpdf_hex_word(const char *s, unsigned *word)
{
   unsigned i;
   *word = 0;
   for (i = 0; i < 4; i++)
   {
      int digit = rpdf_hex_digit((unsigned char)s[i]);
      if (digit < 0) return 0;
      *word = (*word << 4) + digit;
   }
   return 1;
}

/* Cache the Latin subset of a two-byte CID font's bfchar mapping. */
struct rpdf_cmap
{
   unsigned char glyph[65536];
   rtt_font_t face;
   rtt_scratch_t scratch;
   char *font_data;
   int embedded;
   const char *font;
   uint8_t *coverage;
   size_t capacity;
};

static int rpdf_load_cmap(const rpdf_t *p, unsigned id, struct rpdf_cmap *map)
{
   const char *data, *end;
   size_t size;
   char *owned = NULL;
   int inside = 0;
   if (!rpdf_read_stream(p,id,&data,&size,&owned)) return 0;
   end = data+size;
   while (data < end)
   {
      if (end-data >= 11 && !memcmp(data,"beginbfchar",11)) inside = 1;
      if (end-data >= 9 && !memcmp(data,"endbfchar",9)) inside = 0;
      if (inside && end-data >= 6 && *data == '<' && data[5] == '>')
      {
         unsigned cid, ch;
         if (!rpdf_hex_word(data+1,&cid)) break;
         data = rpdf_content_space(data+6,end);
         if (end-data < 2 || *data != '<') break;
         if (end-data >= 6 && data[5] == '>' && rpdf_hex_word(data+1,&ch))
            map->glyph[cid] = ch >= 32 && ch <= 126 ? (unsigned char)ch : '?';
         while (data < end && *data != '>') data++;
         if (data == end) break;
      }
      data++;
   }
   free(owned);
   return 1;
}

/* Identity-H subsets retain the document's glyph indices. Read outlines and
 * advances from the embedded sfnt, including glyphs representing ligatures. */
static void rpdf_load_face(const rpdf_t *p, const char *font, struct rpdf_cmap *map)
{
   const char *kids = rpdf_field(font, "/DescendantFonts");
   const char *desc, *file, *bytes;
   unsigned id;
   size_t size;
   map->font = font;
   if (!rpdf_match_name(rpdf_field(font,"/Encoding"),"/Identity-H") ||
       !kids || *kids++ != '[' || !rpdf_reference(&kids,&id)) return;
   desc = rpdf_object(p,id);
   if (!rpdf_match_name(rpdf_field(desc,"/CIDToGIDMap"),"/Identity")) return;
   desc = rpdf_resolve(p,rpdf_field(desc,"/FontDescriptor"));
   file = rpdf_field(desc,"/FontFile2");
   if (!file) file = rpdf_field(desc,"/FontFile3");
   if (!file || !rpdf_reference(&file,&id) ||
       !rpdf_read_stream(p,id,&bytes,&size,&map->font_data)) return;
   if (map->font_data && size)
   {
      char *compact = (char*)realloc(map->font_data,size);
      if (compact) bytes = map->font_data = compact;
   }
   map->embedded = rtt_init(&map->face,(const uint8_t*)bytes,size,0);
}

static void rpdf_free_font(struct rpdf_cmap *map)
{
   rtt_scratch_free(&map->scratch);
   free(map->coverage);
   free(map->font_data);
   free(map);
}

static void rpdf_paint_glyph(struct rpdf_cmap *map, unsigned cid,
      double px, double py, double em_x, double em_y, uint32_t color,
      uint32_t *pixels, unsigned width, unsigned height)
{
   float sx = rtt_scale_for_em_to_pixels(&map->face,(float)em_x);
   float sy = rtt_scale_for_em_to_pixels(&map->face,(float)em_y);
   int x0,y0,x1,y1,left,top,right,bottom,x,y;
   size_t needed;
   if (!rtt_glyph_box(&map->face,cid,&x0,&y0,&x1,&y1)) return;
   left = (int)floor(px+x0*sx);
   right = (int)ceil(px+x1*sx);
   top = (int)floor(py-y1*sy);
   bottom = (int)ceil(py-y0*sy);
   if (left < 0) left = 0;
   if (top < 0) top = 0;
   if (right > (int)width) right = width;
   if (bottom > (int)height) bottom = height;
   if (left >= right || top >= bottom) return;
   needed = (size_t)(right-left)*(bottom-top);
   if (needed > map->capacity)
   {
      uint8_t *coverage = (uint8_t*)realloc(map->coverage,needed);
      if (!coverage) return;
      map->coverage = coverage;
      map->capacity = needed;
   }
   rtt_render_glyph_at(&map->face,&map->scratch,map->coverage,right-left,bottom-top,
         right-left,sx,sy,(float)(left-px),(float)(top-py),cid,0);
   for (y=top; y<bottom; y++)
      for (x=left; x<right; x++)
      {
         unsigned a = map->coverage[(y-top)*(right-left)+x-left];
         uint32_t bg = pixels[y*width+x], rgb = 0;
         unsigned shift;
         if (!a) continue;
         for (shift=0; shift<=16; shift+=8)
            rgb |= ((((color>>shift)&255)*a + ((bg>>shift)&255)*(255-a)+127)/255)<<shift;
         pixels[y*width+x] = rgb;
      }
}

struct rpdf_image
{
   unsigned w, h;
   uint32_t *pixels;
};

static bool rpdf_image_size(void *user, unsigned w, unsigned h)
{
   struct rpdf_image *image = (struct rpdf_image*)user;
   if (!w || !h || w != image->w || h != image->h || w > 16777216 / h)
      return false;
   image->pixels = (uint32_t*)malloc((size_t)w*h*sizeof(uint32_t));
   return image->pixels != NULL;
}

static uint8_t *rpdf_image_row(void *user, unsigned y)
{
   struct rpdf_image *image = (struct rpdf_image*)user;
   return (uint8_t*)(image->pixels + y*image->w);
}

/* A single filter can be a name or a one-element filter array. */
static int rpdf_has_filter(const rpdf_t *p, const char *obj, const char *name)
{
   const char *filter = rpdf_resolve(p, rpdf_field(obj, "/Filter"));
   const char *end;
   if (!filter || *filter != '[')
      return rpdf_match_name(filter, name) != NULL;
   filter = rpdf_dict_space(filter + 1);
   end = rpdf_skip_value(filter, 0);
   return end && *rpdf_dict_space(end) == ']' &&
         rpdf_match_name(rpdf_resolve(p, filter), name) != NULL;
}

static uint8_t *rpdf_soft_mask(const rpdf_t *p,const char *ref,
      unsigned *w,unsigned *h)
{
   const char *obj,*data;
   size_t size;
   unsigned id;
   if (!rpdf_reference(&ref,&id)) return NULL;
   obj=rpdf_object(p,id);
   if (!rpdf_match_name(rpdf_field(obj,"/Subtype"),"/Image") ||
       !rpdf_match_name(rpdf_field(obj,"/ColorSpace"),"/DeviceGray") ||
       !rpdf_has_filter(p,obj,"/JBIG2Decode") ||
       rpdf_field(obj,"/DecodeParms") || rpdf_field(obj,"/Decode") ||
       !rpdf_uint_field(obj,"/Width",w) || !rpdf_uint_field(obj,"/Height",h) ||
       !rpdf_raw_stream(p,id,&data,&size,0)) return NULL;
   return rjbig2_decode((const uint8_t*)data,size,*w,*h);
}

static int rpdf_draw_image(const rpdf_t *p, const char *resource,
      double left, double bottom, double sx, double sy,
      uint32_t *pixels, unsigned w, unsigned h)
{
   unsigned id, x, y, jw, jh;
   const char *obj, *data;
   size_t len;
   struct rpdf_image image = {0,0,NULL};
   struct rjpeg_rows rows = {rpdf_image_size,rpdf_image_row,NULL,&image};
   uint8_t *mono = NULL, *mask = NULL;
   unsigned mw=0,mh=0;
   const char *mask_ref;
   rjpeg_t *decoder;
   int ok;
   if (!resource || !rpdf_reference(&resource,&id)) return 0;
   obj = rpdf_object(p,id);
   if (!rpdf_match_name(rpdf_field(obj,"/Subtype"),"/Image") ||
       !rpdf_uint_field(obj,"/Width",&image.w) ||
       !rpdf_uint_field(obj,"/Height",&image.h) ||
       !rpdf_raw_stream(p,id,&data,&len,0)) return 0;
   if (!sx || !sy) return 1;
   if (rpdf_has_filter(p,obj,"/DCTDecode"))
   {
      if (!(decoder = rjpeg_alloc())) return 0;
      ok = rjpeg_decode_rows(decoder,(const uint8_t*)data,len,false,&rows,&jw,&jh);
      rjpeg_free(decoder);
   }
   else if ((rpdf_has_filter(p,obj,"/ASCII85Decode") || rpdf_has_filter(p,obj,"/FlateDecode")) &&
            rpdf_match_name(rpdf_resolve(p,rpdf_field(obj,"/ColorSpace")),"/DeviceRGB"))
   {
      unsigned bits;
      size_t used=0,bytes;
      unsigned char *rgb;
      jw=image.w; jh=image.h;
      if (!rpdf_uint_field(obj,"/BitsPerComponent",&bits) || bits!=8 ||
          !rpdf_image_size(&image,jw,jh)) return 0;
      bytes=(size_t)jw*jh*3;
      /* Expand backwards in the final surface after decoding the RGB bytes. */
      rgb=(unsigned char*)image.pixels;
      if (rpdf_has_filter(p,obj,"/FlateDecode"))
      {
         const char *params=rpdf_field(obj,"/DecodeParms");
         unsigned pred=1,cols=jw,colors=1;
         size_t needed;
         size_t wrote=0;
         void *inflate;
         if (params)
         {
            rpdf_uint_field(params,"/Predictor",&pred);
            rpdf_uint_field(params,"/Columns",&cols);
            rpdf_uint_field(params,"/Colors",&colors);
         }
         needed=bytes+(pred!=1 ? jh : 0);
         inflate=rinflate_new(15);
         ok=0;
         if (inflate && (pred==1 || (pred>=10 && pred<=15 && cols==jw && colors==3)))
         {
            rinflate_set_in(inflate,(const uint8_t*)data,len);
            rinflate_set_out(inflate,rgb,needed);
            ok=rinflate_process(inflate,NULL,&wrote)==RDEFLATE_PROCESS_END &&
                  wrote==needed && (pred==1 || rpdf_png_rows(rgb,jh,jw*3,3));
         }
         if (inflate) rinflate_free(inflate);
      }
      else ok=rpdf_ascii85((const unsigned char*)data,len,rgb,bytes,&used) && used==bytes;
      if (ok)
      {
         size_t i=(size_t)jw*jh;
         while (i--)
            image.pixels[i]=((unsigned)rgb[3*i]<<16)|((unsigned)rgb[3*i+1]<<8)|rgb[3*i+2];
      }
   }
   else if (rpdf_has_filter(p,obj,"/JPXDecode"))
   {
      jw=image.w; jh=image.h;
      image.pixels=rjp2_decode((const uint8_t*)data,len,jw,jh);
      ok=image.pixels!=NULL;
   }
   else if (rpdf_has_filter(p,obj,"/JBIG2Decode") &&
            rpdf_match_name(rpdf_field(obj,"/ColorSpace"),"/DeviceGray") &&
            !rpdf_field(obj,"/Decode") && !rpdf_field(obj,"/DecodeParms"))
   {
      jw = image.w;
      jh = image.h;
      mono = rjbig2_decode((const uint8_t*)data,len,jw,jh);
      ok = mono != NULL;
   }
   else return 0;
   mask_ref=rpdf_field(obj,"/SMask");
   if (ok && mask_ref && !(mask=rpdf_soft_mask(p,mask_ref,&mw,&mh)))
      ok=0;
   if (ok)
      for (y = 0; y < h; y++)
      {
         double v = 1.0 - (h-y-0.5-bottom)/sy;
         if (v >= 0 && v < 1)
            for (x = 0; x < w; x++)
            {
               double u = (x+0.5-left)/sx;
               if (u >= 0 && u < 1)
               {
                  unsigned ix = (unsigned)(u*jw), iy = (unsigned)(v*jh);
                  if (mask)
                  {
                     unsigned mx=(unsigned)(u*mw), my=(unsigned)(v*mh);
                     if (mask[my*((mw+7)/8)+mx/8] & (128u >> (mx%8))) continue;
                  }
                  pixels[y*w+x] = mono ? ((mono[iy*((jw+7)/8)+ix/8] &
                        (128u >> (ix%8))) ? 0 : 0xffffff) : image.pixels[iy*jw+ix];
               }
            }
      }
   free(mask);
   free(mono);
   free(image.pixels);
   return ok;
}

/* A one-pixel image stencil is a solid or transparent unit rectangle. */
static const char *rpdf_inline_stencil(const char *s,const char *end,int *paint)
{
   char dict[512];
   const char *start=s,*filter;
   unsigned width,height,bpc;
   int high,low;
   while (s<end)
   {
      s=rpdf_content_space(s,end);
      if (end-s>=2 && !memcmp(s,"ID",2) && rpdf_delimiter(s[2])) break;
      if (s==end || *s!='/') return NULL;
      s=rpdf_skip_value(s,0);
      if (!s || s>=end) return NULL;
      s=rpdf_skip_value(rpdf_content_space(s,end),0);
      if (!s || s>end) return NULL;
   }
   if (end-s<2 || s-start>(int)sizeof(dict)-5) return NULL;
   memcpy(dict,"<<",2);
   memcpy(dict+2,start,s-start);
   memcpy(dict+2+(s-start),">>",3);
   filter=rpdf_field(dict,"/F");
   if (filter && *filter=='[')
   {
      const char *item=rpdf_dict_space(filter+1);
      const char *next=rpdf_skip_value(item,0);
      if (!next || *rpdf_dict_space(next)!=']') return NULL;
      filter=item;
   }
   if (!rpdf_uint_field(dict,"/W",&width) || width!=1 ||
       !rpdf_uint_field(dict,"/H",&height) || height!=1 ||
       !rpdf_uint_field(dict,"/BPC",&bpc) || bpc!=1 ||
       !rpdf_field(dict,"/IM") || strncmp(rpdf_field(dict,"/IM"),"true",4) ||
       rpdf_field(dict,"/D") || !rpdf_match_name(filter,"/AHx")) return NULL;
   s=rpdf_content_space(s+2,end);
   if (s==end || (high=rpdf_hex_digit(*s++))<0) return NULL;
   s=rpdf_content_space(s,end);
   if (s<end && *s!='>')
   {
      low=rpdf_hex_digit(*s++);
      if (low<0) return NULL;
      s=rpdf_content_space(s,end);
   }
   if (s==end || *s++!='>') return NULL;
   s=rpdf_content_space(s,end);
   if (end-s<2 || memcmp(s,"EI",2) || !rpdf_delimiter(s[2])) return NULL;
   *paint=!(high&8);
   return s+2;
}

static uint32_t *rpdf_render_scaled(const rpdf_t *p,unsigned page,int *width,int *height, double scale)
{
   const char *obj, *s, *end;
   unsigned w,h;
   size_t length;
   double x_min, y_min, x_max, y_max;
   struct rpdf_graphics_state
   {
      uint32_t color;
      int font_size;
      double leading;
      double char_spacing;
      double word_spacing;
      double rise;
      int invisible_text;
      double sx, sy, tx, ty;
      const char *font;
      double text_size;
      unsigned font_stream;
      int cid_string;
   } state = {0, 12, 0, 0, 0, 0, 0, 1, 1, 0, 0, NULL, 12, 0, 0}, saved[64];
   unsigned saved_count = 0;
   uint32_t *pixels;
   double args[6];
   unsigned n = 0;
   char *decoded = NULL;
   double text_x=0, text_y=0, line_x=0, text_dir_y=1;
   int in_text=0;
   unsigned map_count = 0;
   struct rpdf_cmap *maps[32];
   const char *resources, *fonts;
   char resource_name[128] = {0};
   struct rpdf_rect first_rect, *rects = &first_rect;
   unsigned rect_count = 0, capacity = 1;
   if (page >= p->pages) return NULL;
   obj = rpdf_object(p,p->page[page].object);
   resources = rpdf_resolve(p,rpdf_field(obj,"/Resources"));
   fonts = rpdf_resolve(p,rpdf_field(resources,"/Font"));
   s = p->page[page].media_box;
   if (s && *s != '[')
   {
      unsigned box_id;
      if (!rpdf_reference(&s, &box_id))
         return NULL;
      s = rpdf_object(p, box_id);
   }
   if (!s || *s++ != '[' || !rpdf_coordinate(&s, &x_min) ||
       !rpdf_coordinate(&s, &y_min) || !rpdf_coordinate(&s, &x_max) ||
       !rpdf_coordinate(&s, &y_max) || *rpdf_dict_space(s) != ']' ||
       x_max <= x_min || y_max <= y_min)
      return NULL;
   /* Keep the same maximum surface dimensions for large-format pages. */
   while (scale > 1 && (scale*(x_max-x_min)>4096 || scale*(y_max-y_min)>4096))
      scale--;
   if (scale*(x_max-x_min)>4096) scale=4096/(x_max-x_min);
   if (scale*(y_max-y_min)>4096) scale=4096/(y_max-y_min);
   state.sx = state.sy = scale;
   x_min *= scale;
   y_min *= scale;
   x_max *= scale;
   y_max *= scale;
   w = (unsigned)ceil(x_max - x_min);
   h = (unsigned)ceil(y_max - y_min);
   s = rpdf_field(obj,"/Contents");
   if (s && isdigit((unsigned char)*s))
   {
      const char *ref = s;
      const char *target;
      unsigned id;
      if (!rpdf_reference(&ref, &id) || !(target = rpdf_object(p, id)))
         return NULL;
      if (*target == '[' || !strncmp(target, "null", 4))
         s = target;
   }
   if (!s || (!strncmp(s, "null", 4) && rpdf_delimiter(s[4])) ||
       (*s == '[' && *rpdf_dict_space(s + 1) == ']'))
   {
      /* A uniform page only needs its final dimensions. */
      unsigned rotation = p->page[page].rotation;
      pixels = (uint32_t*)malloc(w*h*sizeof(*pixels));
      if (!pixels)
         return NULL;
      memset(pixels, 255, w*h*sizeof(*pixels));
      *width  = rotation % 180 ? (int)h : (int)w;
      *height = rotation % 180 ? (int)w : (int)h;
      return pixels;
   }
   if (!rpdf_read_contents(p, s, &s, &length, &decoded))
      return NULL;
   end = s + length;
   pixels = (uint32_t*)malloc(w*h*sizeof(*pixels));
   if (!pixels) goto fail;
   memset(pixels,255,w*h*sizeof(*pixels));
   while ((s = rpdf_content_space(s, end)) < end)
   {
      const char *token = s;
      /* Large image placement matrices are valid. Keep the smaller
       * coordinate budget for text and vector rasterization. */
      if ((fabs(state.sx)>256 || fabs(state.sy)>256) && *s != '/' &&
          *s != 'Q' && !(end-s >= 2 && !memcmp(s,"BI",2)) && !(end-s >= 2 && !memcmp(s,"Do",2))) goto fail;
      /* Marked-content properties annotate the following drawing commands. */
      if (!n && end-s >= 2 && !memcmp(s,"<<",2))
      {
         const char *after = rpdf_skip_value(s,0);
         if (!after || after > end) goto fail;
         s = rpdf_content_space(after,end);
         if (end-s < 3 || memcmp(s,"BDC",3) || !rpdf_delimiter(s[3])) goto fail;
         s += 3;
         continue;
      }
      if (in_text && (*s == '(' || (*s == '<' && !state.cid_string)))
      {
         int hex = *s == '<';
         const char *closing = ++s;
         const char *op;
         double pen;
         int baseline;
         int bitmap_size = (int)ceil(state.font_size*scale);
         unsigned nesting = 1;
         if (hex)
            closing = (const char*)memchr(s, '>', (size_t)(end-s));
         else while (closing < end)
         {
            if (*closing == '\\' && closing + 1 < end)
               closing++;
            else if (*closing == '(')
               nesting++;
            else if (*closing == ')' && !--nesting)
               break;
            closing++;
         }
         if (!closing || closing == end)
            goto fail;
         op = rpdf_content_space(closing + 1, end);
         if (op < end && (*op == '\'' || *op == '"'))
         {
            if (*op == '"')
            {
               if (n != 2) goto fail;
               state.word_spacing = args[0];
               state.char_spacing = args[1];
               n = 0;
            }
            else if (n)
               goto fail;
            if (fabs(text_y)>100000) goto fail;
            text_x = line_x;
            text_y -= state.leading;
            op++;
         }
         else if (!n && end-op >= 2 && !memcmp(op, "Tj", 2))
            op += 2;
         else
            goto fail;
         if (op < end && !rpdf_delimiter(*op))
            goto fail;
         pen = text_x;
         baseline = (int)floor(scale*(text_y + state.rise) - y_min);
         while (s < closing)
         {
            unsigned ch=(unsigned char)*s++;
            int dx,dy;
            if (hex)
            {
               int high, low = 0;
               if (isspace((unsigned char)ch) || !ch) continue;
               high = rpdf_hex_digit((unsigned char)ch);
               while (s < closing && (isspace((unsigned char)*s) || !*s))
                  s++;
               if (s < closing)
                  low = rpdf_hex_digit((unsigned char)*s++);
               if (high < 0 || low < 0) goto fail;
               ch = (unsigned)((high << 4) | low);
            }
            else if (ch == '\\')
            {
               if (s == closing) goto fail;
               ch = (unsigned char)*s++;
               if (ch == '\r' || ch == '\n')
               {
                  if (ch == '\r' && s < closing && *s == '\n') s++;
                  continue;
               }
               if (ch >= '0' && ch <= '7')
               {
                  unsigned digits = 1;
                  ch -= '0';
                  while (digits < 3 && s < closing && *s >= '0' && *s <= '7')
                  {
                     ch = ch * 8 + (*s++ - '0');
                     digits++;
                  }
                  ch &= 255;
               }
               else if (!state.invisible_text && (ch == 'n' || ch == 'r' || ch == 't' ||
                        ch == 'b' || ch == 'f'))
                  goto fail; /* No glyph for these control bytes. */
            }
            if (!state.invisible_text && (ch < 32 || ch > 126)) goto fail;
            if (!state.invisible_text && pen*scale < x_max && pen*scale+bitmap_size>=x_min && baseline+bitmap_size>=0 && baseline-bitmap_size<(int)h)
            for (dy=0;dy<bitmap_size;dy++)
               for (dx=0;dx<(bitmap_size+1)/2;dx++)
               {
                  int bit=(dy*10/bitmap_size)*5+(dx*10/bitmap_size);
                  int px=(int)floor(pen*scale-x_min)+dx, py=(int)h-baseline-bitmap_size*8/10+dy;
                  if (px>=0 && px<(int)w && py>=0 && py<(int)h &&
                      (rpdf_font[ch-32][bit/8] & (1u<<(bit%8))))
                     pixels[py*w+px]=state.color;
               }
            pen += (state.font_size*6+5)/10 + state.char_spacing;
            if (ch == ' ')
               pen += state.word_spacing;
         }
         s = op;
         text_x=pen;
         continue;
      }
      if (in_text && (*s == '[' || *s == '<') && state.font_stream)
      {
         unsigned i;
         int array = *s == '[';
         double pen = text_x;
         for (i = 0; i < map_count && maps[i]->font != state.font; i++) {}
         if (i == map_count)
         {
            if (i == 32 || !(maps[i] = (struct rpdf_cmap*)calloc(1,sizeof(*maps[i])))) goto fail;
            map_count++;
            rpdf_load_face(p,state.font,maps[i]);
            if (!rpdf_load_cmap(p,state.font_stream,maps[i])) goto fail;
         }
         if (array) s++;
         while ((s = rpdf_content_space(s,end)) < end && *s != ']')
         {
            if (*s == '<')
            {
               s++;
               while (s < end && *s != '>')
               {
                  unsigned cid, ch;
                  int x,y,dx,dy;
                  int height_px = (int)ceil(fabs(state.sy)*state.font_size);
                  int width_px = (int)ceil(fabs(state.sx)*state.font_size*0.5);
                  double px = state.tx+state.sx*pen-x_min;
                  double py = h-(state.ty+state.sy*text_y-y_min);
                  if (end-s < 4 || !rpdf_hex_word(s,&cid) || height_px > scale*256 || width_px > scale*256 ||
                      fabs(px)>1000000 || fabs(py)>1000000) goto fail;
                  if (maps[i]->embedded && cid < (unsigned)maps[i]->face.num_glyphs)
                  {
                     int advance, bearing;
                     if (!state.invisible_text)
                        rpdf_paint_glyph(maps[i],cid,px,py,
                              fabs(state.sx)*state.text_size,fabs(state.sy)*state.text_size,
                              state.color,pixels,w,h);
                     rtt_glyph_hmetrics(&maps[i]->face,cid,&advance,&bearing);
                     pen += state.text_size*advance/maps[i]->face.units_per_em + state.char_spacing;
                     s += 4;
                     continue;
                  }
                  ch = maps[i]->glyph[cid];
                  if (!ch) ch = '?';
                  s += 4;
                  x = (int)floor(px);
                  y = (int)floor(py-height_px*0.8);
                  if (!state.invisible_text)
                     for (dy=0; dy<height_px; dy++)
                        for (dx=0; dx<width_px; dx++)
                        {
                           int bit = dy*10/height_px*5 + dx*5/width_px;
                           if ((unsigned)(x+dx)<w && (unsigned)(y+dy)<h &&
                               (rpdf_font[ch-32][bit/8] & (1u<<(bit%8))))
                              pixels[(y+dy)*w+x+dx] = state.color;
                        }
                  pen += state.font_size*0.55 + state.char_spacing;
               }
               if (s == end) goto fail;
               s++;
            }
            else
            {
               double adjust;
               if (!rpdf_coordinate(&s,&adjust) || s>end) goto fail;
               pen -= adjust*state.text_size/1000;
            }
            if (!array) break;
         }
         if (s == end) goto fail;
         s = rpdf_content_space(s+array,end);
         if (end-s < 2 || memcmp(s,array ? "TJ" : "Tj",2) || !rpdf_delimiter(s[2])) goto fail;
         s += 2;
         text_x = pen;
         continue;
      }
      if (!in_text && !n && *s=='[')
      {
         const char *dash_end=rpdf_skip_value(s,0);
         double phase;
         if (!dash_end || dash_end>end) goto fail;
         s=rpdf_content_space(dash_end,end);
         if (!rpdf_coordinate(&s,&phase) || s>end) goto fail;
         s=rpdf_content_space(s,end);
         if (s==end || *s++!='d' || !rpdf_delimiter(*s)) goto fail;
         continue;
      }
      /* A slash starts a name; all other delimiters end regular tokens. */
      if (*s == '/') s++;
      while (s < end && !rpdf_delimiter(*s)) s++;
      if (s == token) goto fail;
      if (s-token == 1 && *token == 'q' && !n)
      {
         if (saved_count == sizeof(saved) / sizeof(saved[0]))
            goto fail;
         saved[saved_count++] = state;
      }
      else if (s-token == 1 && *token == 'Q' && !n)
      {
         if (!saved_count)
            goto fail;
         state = saved[--saved_count];
      }
      else if (!n && s-token==3 && !memcmp(token,"EMC",3)) {}
      else if (in_text && state.invisible_text && s-token==2 &&
               ((!memcmp(token,"Tz",2) && n==1) || (!memcmp(token,"Tm",2) && n==6)))
      {
         if (n==6) { line_x=text_x=args[4]; text_y=args[5]; }
      }
      else if (s-token==2 && !memcmp(token,"BT",2) && !n)
      {
         in_text=1;
         line_x=text_x=text_y=0;
         text_dir_y=1;
      }
      else if (s-token==2 && !memcmp(token,"ET",2) && !n) in_text=0;
      else if (*token=='/' && !n)
      {
         if ((size_t)(s-token) >= sizeof(resource_name)) goto fail;
         memcpy(resource_name,token,s-token);
         resource_name[s-token] = 0;
         continue;
      }
      else if (!in_text && !n && s-token==2 && !memcmp(token,"BI",2))
      {
         int paint;
         s=rpdf_inline_stencil(s,end,&paint);
         if (!s) goto fail;
         if (paint)
         {
            double ax=state.tx-x_min, bx=ax+state.sx;
            double ay=h-(state.ty-y_min), by=ay-state.sy;
            int x,y,left=(int)ceil((ax<bx ? ax : bx)-0.5);
            int right=(int)ceil((ax>bx ? ax : bx)-0.5);
            int top=(int)ceil((ay<by ? ay : by)-0.5);
            int bottom=(int)ceil((ay>by ? ay : by)-0.5);
            if (left<0) left=0;
            if (right>(int)w) right=(int)w;
            if (top<0) top=0;
            if (bottom>(int)h) bottom=(int)h;
            for (y=top;y<bottom;y++)
               for (x=left;x<right;x++) pixels[y*w+x]=state.color;
         }
      }
      else if (!in_text && !n && s-token==2 && !memcmp(token,"Do",2))
      {
         const char *images = rpdf_resolve(p,rpdf_field(resources,"/XObject"));
         if (!rpdf_draw_image(p,rpdf_field(images,resource_name),state.tx-x_min,
                  state.ty-y_min,state.sx,state.sy,pixels,w,h)) goto fail;
      }
      else if (s-token==2 && !memcmp(token,"cm",2) && n==6 &&
               args[1]==0 && args[2]==0)
      {
         state.tx += state.sx*args[4];
         state.ty += state.sy*args[5];
         state.sx *= args[0];
         state.sy *= args[3];
         if (fabs(state.sx)>65536 || fabs(state.sy)>65536 ||
             fabs(state.tx)>1000000 || fabs(state.ty)>1000000) goto fail;
      }
      else if (in_text && s-token==2 && !memcmp(token,"Tf",2) && n==1 &&
               args[0]>=1 && args[0]<=128)
      {
         const char *font = rpdf_resolve(p,rpdf_field(fonts,resource_name));
         const char *map = rpdf_field(font,"/ToUnicode");
         state.font = font;
         state.text_size = args[0];
         state.font_stream = 0;
         if (map) rpdf_reference(&map,&state.font_stream);
         state.cid_string = state.font_stream &&
               rpdf_match_name(rpdf_field(font,"/Encoding"),"/Identity-H");
         state.font_size=(int)args[0];
      }
      else if (in_text && s-token == 2 && !memcmp(token,"Tr",2) && n == 1)
      {
         if (args[0] != 0 && args[0] != 3) goto fail;
         state.invisible_text = args[0] == 3;
      }
      else if (in_text && s-token == 2 && !memcmp(token,"Ts",2) && n == 1)
         state.rise = args[0];
      else if (in_text && s-token == 2 && !memcmp(token,"Tc",2) && n == 1)
         state.char_spacing = args[0];
      else if (in_text && s-token == 2 && !memcmp(token,"Tw",2) && n == 1)
         state.word_spacing = args[0];
      else if (in_text && s-token == 2 && !memcmp(token,"TL",2) && n == 1)
         state.leading = args[0];
      else if (in_text && s-token == 2 && token[0] == 'T' &&
               (token[1] == 'd' || token[1] == 'D') && n == 2)
      {
         if (fabs(line_x)>100000 || fabs(text_y)>100000) goto fail;
         if (token[1] == 'D')
            state.leading = -args[1];
         line_x += args[0];
         text_x = line_x;
         text_y += text_dir_y*args[1];
      }
      else if (in_text && s-token == 2 && !memcmp(token,"T*",2) && !n)
      {
         if (fabs(text_y)>100000) goto fail;
         text_x = line_x;
         text_y -= state.leading;
      }
      else if (s-token==2 && !memcmp(token,"Tm",2) && n==6 &&
               args[0]==1 && args[1]==0 && args[2]==0 && (args[3]==1 || args[3]==-1))
      {
         line_x=text_x=args[4];
         text_y=args[5];
         text_dir_y=args[3];
      }
      else if (!n && s-token==2 && (!memcmp(token,"cs",2) || !memcmp(token,"CS",2)))
      {
         const char *spaces=rpdf_resolve(p,rpdf_field(resources,"/ColorSpace"));
         const char *space=rpdf_resolve(p,rpdf_field(spaces,resource_name));
         if (!rpdf_match_name(space,"/DeviceRGB") && !rpdf_match_name(space,"/DeviceGray"))
            goto fail;
      }
      else if (s-token==3 && !memcmp(token,"scn",3) && (n==3 || n==1))
      {
         unsigned j;
         for (j=0;j<n;j++) if (args[j]<0 || args[j]>1) goto fail;
         state.color=n==1 ? (unsigned)(args[0]*255)*0x10101u :
            ((unsigned)(args[0]*255)<<16)|((unsigned)(args[1]*255)<<8)|(unsigned)(args[2]*255);
      }
      else if ((s-token==3 && !memcmp(token,"SCN",3) && (n==1 || n==3)) ||
               (s-token==1 && n==1 && (*token=='J' || *token=='j' || *token=='M'))) {}
      else if (!n && s-token==2 && !memcmp(token,"B*",2))
      {
         if (!rpdf_fill_rects(pixels,w,h,rects,rect_count,1,state.color)) goto fail;
         rect_count=0;
      }
      else if (s-token==1 && *token=='g' && n==1 && args[0]>=0 && args[0]<=1)
         state.color=(unsigned)(args[0]*255)*0x010101u;
      else if (s-token == 2 && !memcmp(token,"rg",2) && n==3)
      {
         if (args[0]<0 || args[0]>1 || args[1]<0 || args[1]>1 || args[2]<0 || args[2]>1) goto fail;
         state.color = ((unsigned)(args[0]*255)<<16) | ((unsigned)(args[1]*255)<<8) | (unsigned)(args[2]*255);
      }
      else if (s-token == 1 && *token == 'k' && n == 4)
      {
         unsigned channel;
         uint32_t rgb = 0;
         if (args[3] < 0 || args[3] > 1) goto fail;
         for (channel = 0; channel < 3; channel++)
         {
            double ink = args[channel] + args[3];
            if (args[channel] < 0 || args[channel] > 1) goto fail;
            rgb = (rgb << 8) | (ink >= 1 ? 0u : (unsigned)((1-ink)*255));
         }
         state.color = rgb;
      }
      else if (s-token == 2 && !memcmp(token,"re",2) && n==4)
      {
         int x0 = (int)floor(state.tx + state.sx*args[0] - x_min);
         int y0 = (int)floor(state.ty + state.sy*args[1] - y_min);
         int x1 = (int)floor(state.tx + state.sx*(args[0] + args[2]) - x_min);
         int y1 = (int)floor(state.ty + state.sy*(args[1] + args[3]) - y_min);
         struct rpdf_rect rect;
         rect.direction = (x1 < x0) == (y1 < y0) ? 1 : -1;
         rect.left = x0 < x1 ? x0 : x1;
         rect.right = x0 < x1 ? x1 : x0;
         rect.bottom = y0 < y1 ? y0 : y1;
         rect.top = y0 < y1 ? y1 : y0;
         if (rect.left < 0) rect.left = 0;
         if (rect.bottom < 0) rect.bottom = 0;
         if (rect.right > (int)w) rect.right = (int)w;
         if (rect.top > (int)h) rect.top = (int)h;
         if (rect.left < rect.right && rect.bottom < rect.top)
         {
            if (rect_count == capacity)
            {
               struct rpdf_rect *grown;
               if (capacity >= 4096) goto fail;
               grown = (struct rpdf_rect*)realloc(rects == &first_rect ? NULL : rects,
                     2 * capacity * sizeof(*rects));
               if (!grown) goto fail;
               if (capacity == 1) grown[0] = first_rect;
               rects = grown;
               capacity *= 2;
            }
            rects[rect_count++] = rect;
         }
      }
      /* Non-rectangular clipping and strokes are currently omitted. */
      else if ((s-token==1 && ((*token=='m' && n==2) || (*token=='l' && n==2) ||
               (*token=='c' && n==6) || (*token=='w' && n==1) ||
               (*token=='W' && !n) || (*token=='h' && !n))) ||
               (s-token==2 && ((!memcmp(token,"gs",2) && !n) ||
               (!memcmp(token,"W*",2) && !n) || (!memcmp(token,"RG",2) && n==3))))
         n = 0;
      else if (!n && s-token == 1 && (*token == 'n' || *token == 'S'))
         rect_count = 0;
      else if (!n && ((s-token == 1 && (*token == 'f' || *token == 'F')) ||
                      (s-token == 2 && !memcmp(token,"f*",2))))
      {
         if (!rpdf_fill_rects(pixels, w, h, rects, rect_count, s-token == 2, state.color))
            goto fail;
         rect_count = 0;
      }
      else
      {
         const char *after = token;
         double value;
         if (n == 6 || !rpdf_coordinate(&after, &value) || after != s)
            goto fail;
         args[n++]=value;
         continue;
      }
      n=0;
   }
   if (n || saved_count) goto fail;
   if (p->page[page].rotation == 180)
   {
      unsigned i, count = w * h;
      for (i = 0; i < count / 2; i++)
      {
         uint32_t tmp = pixels[i];
         pixels[i] = pixels[count - 1 - i];
         pixels[count - 1 - i] = tmp;
      }
   }
   else if (p->page[page].rotation)
   {
      unsigned x, y;
      uint32_t *rotated = (uint32_t*)malloc(w*h*sizeof(*rotated));
      if (!rotated)
         goto fail;
      for (y = 0; y < h; y++)
         for (x = 0; x < w; x++)
         {
            unsigned dst = p->page[page].rotation == 90
                  ? x*h + h-1-y : (w-1-x)*h + y;
            rotated[dst] = pixels[y*w+x];
         }
      free(pixels);
      pixels = rotated;
      x = w;
      w = h;
      h = x;
   }
   *width=(int)w;
   *height=(int)h;
   while (map_count) rpdf_free_font(maps[--map_count]);
   if (rects != &first_rect) free(rects);
   free(decoded);
   return pixels;
fail:
   while (map_count) rpdf_free_font(maps[--map_count]);
   if (rects != &first_rect) free(rects);
   free(decoded);
   free(pixels);
   return NULL;
}

uint32_t *rpdf_render(const rpdf_t *p,unsigned page,int *width,int *height)
{
   return rpdf_render_scaled(p,page,width,height,1);
}

uint32_t *rpdf_render_view(const rpdf_t *pdf, unsigned page, unsigned zoom,
      int *width, int *height)
{
   uint32_t *pixels;
   int w, h, vw, vh, left, top, y;
   if (zoom > RPDF_MAX_ZOOM) return NULL;
   pixels = rpdf_render_scaled(pdf,page,&w,&h,3);
   if (!pixels) return NULL;
   vw = 2*w / (2+(int)zoom);
   vh = 2*h / (2+(int)zoom);
   if (!vw) vw = 1;
   if (!vh) vh = 1;
   left = (w-vw)/2;
   top = (h-vh)/2;
   if (zoom)
      for (y = 0; y < vh; y++)
         memmove(pixels+y*vw, pixels+(top+y)*w+left, vw*sizeof(*pixels));
   *width = vw;
   *height = vh;
   return pixels;
}
