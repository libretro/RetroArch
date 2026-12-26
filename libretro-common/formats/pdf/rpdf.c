/* Classic single-section PDF reader for uncompressed vector pages. */
#include <formats/rpdf.h>
#include <formats/rjpeg.h>
#include <formats/rjbig2.h>
#include <formats/rjp2.h>
#include <gfx/font/rtt.h>
#include <encodings/deflate.h>
#include <retro_endianness.h>
#include "rpdf_font.h"
#include <streams/file_stream.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <math.h>
#ifdef __MINGW32__
#include <compat/mingw_math.h>
#endif

/* Avoid C99 libm dependencies. If one operand is NaN, keep the other. */
static double rpdf_fmin(double a, double b)
{
   return a < b || b != b ? a : b;
}

static double rpdf_fmax(double a, double b)
{
   return a > b || b != b ? a : b;
}

#define PDF_OBJECTS 65536
struct rpdf_page
{
   unsigned object;
   unsigned rotation;
   unsigned chapter;
   const char *media_box;
   const char *resources;
};

struct rpdf
{
   char *data;
   size_t size;
   char **packed;
   unsigned *offset;
   uint16_t *generation;
   struct rpdf_page *page;
   uint8_t key[16],*decrypted;
   unsigned key_size;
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
   if (!rpdf_number(&s, &gen) || gen != (p->generation ? p->generation[id] : 0)) return NULL;
   s = rpdf_dict_space(s);
   if (strncmp(s, "obj", 3) || !rpdf_delimiter(s[3])) return NULL;
   return rpdf_dict_space(s + 3);
}

static int rpdf_reference(const rpdf_t *p, const char **cursor, unsigned *id)
{
   const char *s = rpdf_dict_space(*cursor);
   unsigned number, generation;
   if (!rpdf_number(&s, &number)) return 0;
   s = rpdf_dict_space(s);
   if (!rpdf_number(&s, &generation) || number >= p->objects ||
       generation != (p->generation ? p->generation[number] : 0)) return 0;
   s = rpdf_dict_space(s);
   if (*s != 'R' || !rpdf_delimiter(s[1])) return 0;
   *id = number;
   *cursor = s + 1;
   return 1;
}

/* Skip one complete dictionary value, including indirect references. */
static const char *rpdf_skip_bounded(const char *s, unsigned depth,const char *limit)
{
   const char *start = s;
   if (!*s || depth > 64)
      return NULL;
   if (*s == '(')
   {
      unsigned nesting = 1;
      while (limit ? ++s<limit : *++s!=0)
      {
         if (*s == '\\' && (limit ? s+1<limit : s[1]!=0))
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
         if (!(s = rpdf_skip_bounded(s, depth + 1,limit)))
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

static const char *rpdf_skip_value(const char *s,unsigned depth)
{
   return rpdf_skip_bounded(s,depth,NULL);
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

static const char *rpdf_bounded_field(const char *s,const char *key,const char *limit)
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
      s = rpdf_skip_bounded(rpdf_dict_space(s),0,limit);
      if (!s)
         return NULL;
      s = rpdf_dict_space(s);
   }
   return NULL;
}

static const char *rpdf_field(const char *s,const char *key)
{
   return rpdf_bounded_field(s,key,NULL);
}

static int rpdf_stream_length(const rpdf_t *p, const char *dict, unsigned *length)
{
   const char *value = rpdf_field(dict, "/Length");
   const char *ref = value;
   unsigned number, id;
   if (!value) return 0;
   if (rpdf_reference(p,&ref, &id))
   {
      const char *target = rpdf_object(p, id);
      value = ref;
      if (!target || !rpdf_number(&target, &number) ||
          (p->packed && p->packed[id] ? *rpdf_dict_space(target)!=0 :
           strncmp(rpdf_dict_space(target), "endobj", 6)))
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
      unsigned char *seen, const char *inherited_box, const char *crop_box, unsigned rotation,const char *resources)
{
   const char *obj, *kids;
   const char *media_box;
   const char *angle;
next_node:
   obj = rpdf_object(p,id);
   if (!obj || depth > 64 || seen[id]) return 0;
   seen[id] = 1;
   {
      const char *local=rpdf_field(obj,"/Resources");
      if (local) resources=local;
   }
   {
      const char *local_crop=rpdf_field(obj,"/CropBox");
      if (local_crop) crop_box=local_crop;
   }
   media_box = rpdf_field(obj,"/MediaBox");
   if (!media_box)
      media_box = inherited_box;
   angle = rpdf_field(obj, "/Rotate");
   if (angle)
   {
      unsigned degrees;
      const char *ref = angle;
      unsigned angle_id;
      int indirect = rpdf_reference(p,&ref, &angle_id);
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
      p->page[p->pages].media_box = crop_box ? crop_box : media_box;
      p->page[p->pages].resources=resources;
      p->pages++;
      return 1;
   }
   if (*kids != '[')
   {
      unsigned array_id;
      if (!rpdf_reference(p,&kids, &array_id) ||
          !(kids = rpdf_object(p, array_id)) || *kids != '[')
         return 0;
   }
   kids++;
   while (*(kids = rpdf_dict_space(kids)) != ']')
   {
      unsigned child;
      if (!rpdf_reference(p,&kids,&child)) return 0;
      if (*rpdf_dict_space(kids) == ']')
      {
         id = child;
         inherited_box = media_box;
         goto next_node;
      }
      if (!rpdf_walk(p,child,depth+1,seen,media_box,crop_box,rotation,resources)) return 0;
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
   free(p->decrypted);
   free(p->data);
   free(p->page);
   free(p->generation);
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
          first >= p->objects || count > p->objects - first)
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
            if (gen > 65535) return NULL;
            if (gen && !p->generation)
            {
               p->generation=(uint16_t*)calloc(p->objects,sizeof(*p->generation));
               if (!p->generation) return NULL;
            }
            if (p->generation) p->generation[i]=(uint16_t)gen;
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
      const char *parms, *ranges;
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
          id >= (p->objects ? p->objects : section_size) || section_size > PDF_OBJECTS) goto done;
      if (!p->objects)
      {
         *trailer=obj;
         p->objects=section_size;
      }
      if (section_size>p->objects) goto done;
      first=0; stride=0;
      count = section_size;
      s = rpdf_field(obj,"/Index");
      ranges = s;
      if (ranges)
      {
         unsigned last=0;
         if (*s++!='[') goto done;
         count=0;
         while (*(s=rpdf_space(s))!=']')
         {
            unsigned start,num;
            if (!rpdf_number(&s,&start) || !rpdf_number(&s,&num) || !num ||
                start<last || start>=section_size || num>section_size-start) goto done;
            last=start+num; count+=num;
         }
         if (!count) goto done;
         ranges++;
      }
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
         if (!p->offset) p->offset = (unsigned*)calloc(p->objects,sizeof(unsigned));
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
      while (count)
      {
      unsigned run=count;
      if (ranges && (!rpdf_number(&ranges,&first) || !rpdf_number(&ranges,&run))) goto done;
      count-=run;
      for (i = first; i < first+run; i++)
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
         /* Literal strings in packed objects may contain zero bytes. */
         end = rpdf_skip_bounded(value,0,copy+size);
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

#include "rpdf_security.h"

rpdf_t *rpdf_open(const char *path)
{
   rpdf_t *p = (rpdf_t*)calloc(1,sizeof(*p));
   RFILE *f = filestream_open(path,RETRO_VFS_FILE_ACCESS_READ,0);
   int64_t size = f ? filestream_get_size(f) : 0;
   const char *s;
   const char *trailer = NULL, *field;
   const char *catalog = NULL,*security=NULL,*ids=NULL;
   unsigned supplement=0;
   unsigned offset, root, revision, visited[255];
   unsigned char *seen = NULL;
   if (!p || size < 20 || size > 256*1024*1024) goto fail;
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
   field = rpdf_bounded_field(trailer,"/Size",p->data+p->size);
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
      if (!trailer) goto fail;
      if (!security) security=rpdf_bounded_field(trailer,"/Encrypt",p->data+p->size);
      if (!ids) ids=rpdf_bounded_field(trailer,"/ID",p->data+p->size);
      field=rpdf_bounded_field(trailer,"/XRefStm",p->data+p->size);
      if (field && (supplement || !rpdf_number(&field,&supplement) || supplement>=p->size)) goto fail;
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
   if (security && !rpdf_unlock(p,security,ids)) goto fail;
   if (supplement && !rpdf_xref_stream(p,supplement,&trailer)) goto fail;
walk:
   s = catalog;
   memset(seen, 0, p->objects);
   if (!rpdf_reference(p,&s,&root) || !(s = rpdf_field(rpdf_object(p,root),"/Pages")) ||
       !rpdf_reference(p,&s,&root) || !rpdf_walk(p,root,0,seen,NULL,NULL,0,NULL) || !p->pages) goto fail;
   /* Resolve top-level outline destinations to physical pages once. */
   s = catalog;
   if (rpdf_reference(p,&s, &root))
   {
      unsigned id, i;
      s = rpdf_field(rpdf_object(p, root), "/Outlines");
      if (s && rpdf_reference(p,&s, &id))
         s = rpdf_field(rpdf_object(p, id), "/First");
      memset(seen, 0, p->objects);
      while (s && rpdf_reference(p,&s, &id) && id < p->objects && !seen[id])
      {
         const char *item = rpdf_object(p, id);
         const char *dest = rpdf_field(item, "/Dest");
         unsigned page;
         seen[id] |= 1;
         if (!dest)
         {
            dest = rpdf_field(item, "/A");
            if (dest && rpdf_reference(p,&dest, &page))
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
            if (rpdf_reference(p,&dest, &page) && page < p->objects)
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

uint64_t rpdf_file_size(const rpdf_t *p)
{
   return p->size;
}

unsigned rpdf_pages(const rpdf_t *p)
{
   return p->pages;
}

/* PDF numbers use a period regardless of the frontend locale. */
static int rpdf_coordinate_limit(const char **cursor, double *out, double limit)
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
      if (value > limit)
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
   if (!digits || value > limit)
      return 0;
   *out = negative ? -value : value;
   *cursor = s;
   return 1;
}

static int rpdf_coordinate(const char **cursor, double *out)
{
   return rpdf_coordinate_limit(cursor,out,100000);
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

#include "rpdf_path.h"
#include "rpdf_fax.h"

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
      size_t capacity=65536;
      out=NULL;
      do
      {
         char *grown=(char*)realloc(out,capacity+1);
         if (!grown) goto fail;
         out=grown;
         if (!(stream=rinflate_new(15))) goto fail;
         rinflate_set_in(stream,(const uint8_t*)src,len);
         rinflate_set_out(stream,(uint8_t*)out,capacity);
         status=rinflate_process(stream,NULL,wrote);
         rinflate_free(stream);
         if (status==RDEFLATE_PROCESS_END || *wrote!=capacity) break;
         capacity*=2;
      } while (capacity<=32*1024*1024);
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
       !(s = rpdf_skip_bounded(obj,0,p->data+p->size)) ||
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
   if (p->decrypted && !p->decrypted[id] &&
       !rpdf_match_name(rpdf_field(obj,"/Type"),"/XRef") &&
       !rpdf_match_name(rpdf_field(obj,"/Type"),"/Metadata"))
      rpdf_unlock_stream(p,id,(char*)s,(size_t)(end-s));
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
      if (rpdf_reference(p,&filter, &ref) && !(filter = rpdf_object(p, ref)))
         goto fail;
      array = *filter == '[';
      if (array) filter = rpdf_dict_space(filter + 1);
      do
      {
         const char *name = filter;
         size_t wrote;
         char *next;
         if (++count > 16) goto fail;
         if (rpdf_reference(p,&filter, &ref))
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
      if (++count > 4096 || !rpdf_reference(p,&refs, &id))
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
   return s && rpdf_reference(p,&s,&id) ? rpdf_object(p,id) : s;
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
   unsigned short simple_gid[256];
   double widths[256];
   rtt_font_t face;
   rtt_scratch_t scratch;
   char *font_data;
   int embedded;
   int oblique;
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
       !kids || *kids++ != '[' || !rpdf_reference(p,&kids,&id)) return;
   desc = rpdf_object(p,id);
   if (!rpdf_match_name(rpdf_field(desc,"/CIDToGIDMap"),"/Identity")) return;
   desc = rpdf_resolve(p,rpdf_field(desc,"/FontDescriptor"));
   file = rpdf_field(desc,"/FontFile2");
   if (!file) file = rpdf_field(desc,"/FontFile3");
   if (!file || !rpdf_reference(p,&file,&id) ||
       !rpdf_read_stream(p,id,&bytes,&size,&map->font_data)) return;
   if (map->font_data && size)
   {
      char *compact = (char*)realloc(map->font_data,size);
      if (compact) bytes = map->font_data = compact;
   }
   map->embedded = rtt_init_glyphs(&map->face,(const uint8_t*)bytes,size);
}

/* Standard CFF string IDs used by Latin PDF simple-font encodings. */
static const char *const rpdf_sid_name[] = {
   "/.notdef", "/space", "/exclam", "/quotedbl", "/numbersign", "/dollar", "/percent", "/ampersand",
   "/quoteright", "/parenleft", "/parenright", "/asterisk", "/plus", "/comma", "/hyphen", "/period",
   "/slash", "/zero", "/one", "/two", "/three", "/four", "/five", "/six",
   "/seven", "/eight", "/nine", "/colon", "/semicolon", "/less", "/equal", "/greater",
   "/question", "/at", "/A", "/B", "/C", "/D", "/E", "/F",
   "/G", "/H", "/I", "/J", "/K", "/L", "/M", "/N",
   "/O", "/P", "/Q", "/R", "/S", "/T", "/U", "/V",
   "/W", "/X", "/Y", "/Z", "/bracketleft", "/backslash", "/bracketright", "/asciicircum",
   "/underscore", "/quoteleft", "/a", "/b", "/c", "/d", "/e", "/f",
   "/g", "/h", "/i", "/j", "/k", "/l", "/m", "/n",
   "/o", "/p", "/q", "/r", "/s", "/t", "/u", "/v",
   "/w", "/x", "/y", "/z", "/braceleft", "/bar", "/braceright", "/asciitilde",
   "/exclamdown", "/cent", "/sterling", "/fraction", "/yen", "/florin", "/section", "/currency",
   "/quotesingle", "/quotedblleft", "/guillemotleft", "/guilsinglleft", "/guilsinglright", "/fi", "/fl", "/endash",
   "/dagger", "/daggerdbl", "/periodcentered", "/paragraph", "/bullet", "/quotesinglbase", "/quotedblbase", "/quotedblright",
   "/guillemotright", "/ellipsis", "/perthousand", "/questiondown", "/grave", "/acute", "/circumflex", "/tilde",
   "/macron", "/breve", "/dotaccent", "/dieresis", "/ring", "/cedilla", "/hungarumlaut", "/ogonek",
   "/caron", "/emdash", "/AE", "/ordfeminine", "/Lslash", "/Oslash", "/OE", "/ordmasculine",
   "/ae", "/dotlessi", "/lslash", "/oslash", "/oe", "/germandbl", "/onesuperior", "/logicalnot",
   "/mu", "/trademark", "/Eth", "/onehalf", "/plusminus", "/Thorn", "/onequarter", "/divide",
   "/brokenbar", "/degree", "/thorn", "/threequarters", "/twosuperior", "/registered", "/minus", "/eth",
   "/multiply", "/threesuperior", "/copyright", "/Aacute", "/Acircumflex", "/Adieresis", "/Agrave", "/Aring",
   "/Atilde", "/Ccedilla", "/Eacute", "/Ecircumflex", "/Edieresis", "/Egrave", "/Iacute", "/Icircumflex",
   "/Idieresis", "/Igrave", "/Ntilde", "/Oacute", "/Ocircumflex", "/Odieresis", "/Ograve", "/Otilde",
   "/Scaron", "/Uacute", "/Ucircumflex", "/Udieresis", "/Ugrave", "/Yacute", "/Ydieresis", "/Zcaron",
   "/aacute", "/acircumflex", "/adieresis", "/agrave", "/aring", "/atilde", "/ccedilla", "/eacute",
   "/ecircumflex", "/edieresis", "/egrave", "/iacute", "/icircumflex", "/idieresis", "/igrave", "/ntilde",
   "/oacute", "/ocircumflex", "/odieresis", "/ograve", "/otilde", "/scaron", "/uacute", "/ucircumflex",
   "/udieresis", "/ugrave", "/yacute", "/ydieresis", "/zcaron"
};
static const unsigned short rpdf_sid_unicode[] = {
   0, 32, 33, 34, 35, 36, 37, 38,
   8217, 40, 41, 42, 43, 44, 45, 46,
   47, 48, 49, 50, 51, 52, 53, 54,
   55, 56, 57, 58, 59, 60, 61, 62,
   63, 64, 65, 66, 67, 68, 69, 70,
   71, 72, 73, 74, 75, 76, 77, 78,
   79, 80, 81, 82, 83, 84, 85, 86,
   87, 88, 89, 90, 91, 92, 93, 94,
   95, 8216, 97, 98, 99, 100, 101, 102,
   103, 104, 105, 106, 107, 108, 109, 110,
   111, 112, 113, 114, 115, 116, 117, 118,
   119, 120, 121, 122, 123, 124, 125, 126,
   161, 162, 163, 8260, 165, 402, 167, 164,
   39, 8220, 171, 8249, 8250, 64257, 64258, 8211,
   8224, 8225, 183, 182, 8226, 8218, 8222, 8221,
   187, 8230, 8240, 191, 96, 180, 710, 732,
   175, 728, 729, 168, 730, 184, 733, 731,
   711, 8212, 198, 170, 321, 216, 338, 186,
   230, 305, 322, 248, 339, 223, 185, 172,
   181, 8482, 208, 189, 177, 222, 188, 247,
   166, 176, 254, 190, 178, 174, 8722, 240,
   215, 179, 169, 193, 194, 196, 192, 197,
   195, 199, 201, 202, 203, 200, 205, 206,
   207, 204, 209, 211, 212, 214, 210, 213,
   352, 218, 219, 220, 217, 221, 376, 381,
   225, 226, 228, 224, 229, 227, 231, 233,
   234, 235, 232, 237, 238, 239, 236, 241,
   243, 244, 246, 242, 245, 353, 250, 251,
   252, 249, 253, 255, 382
};
static const unsigned short rpdf_winansi_sid[256] = {
   0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0,
   1, 2, 3, 4, 5, 6, 7, 104,
   9, 10, 11, 12, 13, 14, 15, 16,
   17, 18, 19, 20, 21, 22, 23, 24,
   25, 26, 27, 28, 29, 30, 31, 32,
   33, 34, 35, 36, 37, 38, 39, 40,
   41, 42, 43, 44, 45, 46, 47, 48,
   49, 50, 51, 52, 53, 54, 55, 56,
   57, 58, 59, 60, 61, 62, 63, 64,
   124, 66, 67, 68, 69, 70, 71, 72,
   73, 74, 75, 76, 77, 78, 79, 80,
   81, 82, 83, 84, 85, 86, 87, 88,
   89, 90, 91, 92, 93, 94, 95, 0,
   0, 0, 117, 101, 118, 121, 112, 113,
   126, 122, 192, 107, 142, 0, 199, 0,
   0, 65, 8, 105, 119, 116, 111, 137,
   127, 153, 221, 108, 148, 0, 228, 198,
   0, 96, 97, 98, 103, 100, 160, 102,
   131, 170, 139, 106, 151, 0, 165, 128,
   161, 156, 164, 169, 125, 152, 115, 114,
   133, 150, 143, 120, 158, 155, 163, 123,
   174, 171, 172, 176, 173, 175, 138, 177,
   181, 178, 179, 180, 185, 182, 183, 184,
   154, 186, 190, 187, 188, 191, 189, 168,
   141, 196, 193, 194, 195, 197, 157, 149,
   203, 200, 201, 205, 202, 204, 144, 206,
   210, 207, 208, 209, 214, 211, 212, 213,
   167, 215, 219, 216, 217, 220, 218, 159,
   147, 225, 222, 223, 224, 226, 162, 227
};

#include "rpdf_sans.h"

#include "rpdf_serif.h"

/* Standard Times advances in thousandths of an em, indexed by
 * WinAnsi byte minus 32. Base 14 fonts may omit the Widths array. */
static const unsigned short rpdf_times_widths[4][224] = {
   { /* Times-Roman */
      250, 333, 408, 500, 500, 833, 778, 180, 333, 333, 500, 564,
      250, 333, 250, 278, 500, 500, 500, 500, 500, 500, 500, 500,
      500, 500, 278, 278, 564, 564, 564, 444, 921, 722, 667, 667,
      722, 611, 556, 722, 722, 333, 389, 722, 611, 889, 722, 722,
      556, 722, 667, 556, 611, 722, 722, 944, 722, 722, 611, 333,
      278, 333, 469, 500, 333, 444, 500, 444, 500, 444, 333, 500,
      500, 278, 278, 500, 278, 778, 500, 500, 500, 500, 333, 389,
      278, 500, 500, 722, 500, 500, 444, 480, 200, 480, 541, 350,
      500, 350, 333, 500, 444, 1000, 500, 500, 333, 1000, 556, 333,
      889, 350, 611, 350, 350, 333, 333, 444, 444, 350, 500, 1000,
      333, 980, 389, 333, 722, 350, 444, 722, 250, 333, 500, 500,
      500, 500, 200, 500, 333, 760, 276, 500, 564, 333, 760, 333,
      400, 564, 300, 300, 333, 500, 453, 250, 333, 300, 310, 500,
      750, 750, 750, 444, 722, 722, 722, 722, 722, 722, 889, 667,
      611, 611, 611, 611, 333, 333, 333, 333, 722, 722, 722, 722,
      722, 722, 722, 564, 722, 722, 722, 722, 722, 722, 556, 500,
      444, 444, 444, 444, 444, 444, 667, 444, 444, 444, 444, 444,
      278, 278, 278, 278, 500, 500, 500, 500, 500, 500, 500, 564,
      500, 500, 500, 500, 500, 500, 500, 500
   },
   { /* Times-Italic */
      250, 333, 420, 500, 500, 833, 778, 214, 333, 333, 500, 675,
      250, 333, 250, 278, 500, 500, 500, 500, 500, 500, 500, 500,
      500, 500, 333, 333, 675, 675, 675, 500, 920, 611, 611, 667,
      722, 611, 611, 722, 722, 333, 444, 667, 556, 833, 667, 722,
      611, 722, 611, 500, 556, 722, 611, 833, 611, 556, 556, 389,
      278, 389, 422, 500, 333, 500, 500, 444, 500, 444, 278, 500,
      500, 278, 278, 444, 278, 722, 500, 500, 500, 500, 389, 389,
      278, 500, 444, 667, 444, 444, 389, 400, 275, 400, 541, 350,
      500, 350, 333, 500, 556, 889, 500, 500, 333, 1000, 500, 333,
      944, 350, 556, 350, 350, 333, 333, 556, 556, 350, 500, 889,
      333, 980, 389, 333, 667, 350, 389, 556, 250, 389, 500, 500,
      500, 500, 275, 500, 333, 760, 276, 500, 675, 333, 760, 333,
      400, 675, 300, 300, 333, 500, 523, 250, 333, 300, 310, 500,
      750, 750, 750, 500, 611, 611, 611, 611, 611, 611, 889, 667,
      611, 611, 611, 611, 333, 333, 333, 333, 722, 667, 722, 722,
      722, 722, 722, 675, 722, 722, 722, 722, 722, 556, 611, 500,
      500, 500, 500, 500, 500, 500, 667, 444, 444, 444, 444, 444,
      278, 278, 278, 278, 500, 500, 500, 500, 500, 500, 500, 675,
      500, 500, 500, 500, 500, 444, 500, 444
   },
   { /* Times-Bold */
      250, 333, 555, 500, 500, 1000, 833, 278, 333, 333, 500, 570,
      250, 333, 250, 278, 500, 500, 500, 500, 500, 500, 500, 500,
      500, 500, 333, 333, 570, 570, 570, 500, 930, 722, 667, 722,
      722, 667, 611, 778, 778, 389, 500, 778, 667, 944, 722, 778,
      611, 778, 722, 556, 667, 722, 722, 1000, 722, 722, 667, 333,
      278, 333, 581, 500, 333, 500, 556, 444, 556, 444, 333, 500,
      556, 278, 333, 556, 278, 833, 556, 500, 556, 556, 444, 389,
      333, 556, 500, 722, 500, 500, 444, 394, 220, 394, 520, 350,
      500, 350, 333, 500, 500, 1000, 500, 500, 333, 1000, 556, 333,
      1000, 350, 667, 350, 350, 333, 333, 500, 500, 350, 500, 1000,
      333, 1000, 389, 333, 722, 350, 444, 722, 250, 333, 500, 500,
      500, 500, 220, 500, 333, 747, 300, 500, 570, 333, 747, 333,
      400, 570, 300, 300, 333, 556, 540, 250, 333, 300, 330, 500,
      750, 750, 750, 500, 722, 722, 722, 722, 722, 722, 1000, 722,
      667, 667, 667, 667, 389, 389, 389, 389, 722, 722, 778, 778,
      778, 778, 778, 570, 778, 722, 722, 722, 722, 722, 611, 556,
      500, 500, 500, 500, 500, 500, 722, 444, 444, 444, 444, 444,
      278, 278, 278, 278, 500, 556, 500, 500, 500, 500, 500, 570,
      500, 556, 556, 556, 556, 500, 556, 500
   },
   { /* Times-BoldItalic */
      250, 389, 555, 500, 500, 833, 778, 278, 333, 333, 500, 570,
      250, 333, 250, 278, 500, 500, 500, 500, 500, 500, 500, 500,
      500, 500, 333, 333, 570, 570, 570, 500, 832, 667, 667, 667,
      722, 667, 667, 722, 778, 389, 500, 667, 611, 889, 722, 722,
      611, 722, 667, 556, 611, 722, 667, 889, 667, 611, 611, 333,
      278, 333, 570, 500, 333, 500, 500, 444, 500, 444, 333, 500,
      556, 278, 278, 500, 278, 778, 556, 500, 500, 500, 389, 389,
      278, 556, 444, 667, 500, 444, 389, 348, 220, 348, 570, 350,
      500, 350, 333, 500, 500, 1000, 500, 500, 333, 1000, 556, 333,
      944, 350, 611, 350, 350, 333, 333, 500, 500, 350, 500, 1000,
      333, 1000, 389, 333, 722, 350, 389, 611, 250, 389, 500, 500,
      500, 500, 220, 500, 333, 747, 266, 500, 606, 333, 747, 333,
      400, 570, 300, 300, 333, 576, 500, 250, 333, 300, 300, 500,
      750, 750, 750, 500, 667, 667, 667, 667, 667, 667, 944, 667,
      667, 667, 667, 667, 389, 389, 389, 389, 722, 722, 722, 722,
      722, 722, 722, 570, 722, 722, 722, 722, 722, 611, 611, 500,
      500, 500, 500, 500, 500, 500, 722, 444, 444, 444, 444, 444,
      278, 278, 278, 278, 500, 556, 500, 500, 500, 500, 500, 570,
      500, 556, 556, 556, 556, 444, 500, 444
   },
};

/* A Type 1 subset can carry its encoding and advances separately from
 * its PostScript outlines. Match the family after the PDF subset tag. */
static const uint8_t *rpdf_serif_substitute(const char *font,size_t *size,
      const unsigned short **advances)
{
   static const struct {
      const char *name;
      const uint8_t *bytes;
      size_t size;
   } faces[] = {
      {"Times-Roman",rpdf_serif_regular,sizeof(rpdf_serif_regular)},
      {"Times-Italic",rpdf_serif_italic,sizeof(rpdf_serif_italic)},
      {"Times-Bold",rpdf_serif_bold,sizeof(rpdf_serif_bold)},
      {"Times-BoldItalic",rpdf_serif_bolditalic,sizeof(rpdf_serif_bolditalic)},
      {"NimbusRomNo9L-Regu",rpdf_serif_regular,sizeof(rpdf_serif_regular)},
      {"NimbusRomNo9L-ReguItal",rpdf_serif_italic,sizeof(rpdf_serif_italic)},
      {"NimbusRomNo9L-Medi",rpdf_serif_bold,sizeof(rpdf_serif_bold)},
      {"NimbusRomNo9L-MediItal",rpdf_serif_bolditalic,sizeof(rpdf_serif_bolditalic)}
   };
   const char *name=rpdf_field(font,"/BaseFont");
   unsigned i;
   if (!name || *name++!='/') return NULL;
   for (i=0;i<6 && name[i]>='A' && name[i]<='Z';i++) {}
   if (i==6 && name[i]=='+') name+=7;
   for (i=0;i<sizeof(faces)/sizeof(faces[0]);i++)
   {
      size_t n=strlen(faces[i].name);
      if (!strncmp(name,faces[i].name,n) && rpdf_delimiter(name[n]))
      {
         if (i>=4 && !rpdf_field(font,"/Widths")) return NULL;
         if (advances && i<4) *advances=rpdf_times_widths[i];
         if (size) *size=faces[i].size;
         return faces[i].bytes;
      }
   }
   return NULL;
}

static int rpdf_standard_sans(const char *font)
{
   const char *name=rpdf_field(font,"/BaseFont");
   if (rpdf_match_name(name,"/ArialMT") || rpdf_match_name(name,"/Arial-ItalicMT")) return 1;
   if (rpdf_match_name(name,"/Arial-BoldMT") || rpdf_match_name(name,"/Arial-BoldItalicMT")) return 2;
   if (rpdf_match_name(name,"/Helvetica-Oblique")) return 1;
   if (rpdf_match_name(name,"/Helvetica-BoldOblique")) return 2;
   if (rpdf_match_name(name,"/Courier")) return 3;
   if (rpdf_match_name(name,"/Symbol")) return 4;
   if (rpdf_match_name(name,"/Helvetica")) return 1;
   if (rpdf_match_name(name,"/Helvetica-Bold")) return 2;
   return 0;
}

static int rpdf_sans_face(struct rpdf_cmap *map,int style)
{
   const uint8_t *data=style==2 ? rpdf_sans_bold : rpdf_sans_regular;
   size_t len=style==2 ? sizeof(rpdf_sans_bold) : sizeof(rpdf_sans_regular);
   size_t size=style==2 ? RPDF_SANS_BOLD_SIZE : RPDF_SANS_REGULAR_SIZE;
   size_t written=0;
   void *stream=rinflate_new(15);
   int ok=0;
   if (!stream) return 0;
   map->font_data=(char*)malloc(size+1);
   if (map->font_data)
   {
      rinflate_set_in(stream,data,len);
      rinflate_set_out(stream,(uint8_t*)map->font_data,size+1);
      ok=rinflate_process(stream,NULL,&written)==RDEFLATE_PROCESS_END &&
         written==size && rtt_init(&map->face,(uint8_t*)map->font_data,size,0);
   }
   rinflate_free(stream);
   return ok;
}

static int rpdf_simple_face(const rpdf_t *p,const char *font,struct rpdf_cmap *map)
{
   const char *desc=rpdf_resolve(p,rpdf_field(font,"/FontDescriptor"));
   const char *cff=rpdf_field(desc,"/FontFile3");
   const char *file=cff ? cff : rpdf_field(desc,"/FontFile2");
   const char *widths=rpdf_resolve(p,rpdf_field(font,"/Widths"));
   const char *bytes;
   unsigned short sid[391];
   unsigned first,i,id,flags=0;
   const uint8_t *substitute=NULL;
   const unsigned short *advances=NULL;
   int encoded,style=rpdf_standard_sans(font);
   size_t size;
   rpdf_uint_field(desc,"/Flags",&flags);
   encoded=!cff && (((flags&4) && !rpdf_field(font,"/Encoding")) ||
         rpdf_match_name(rpdf_field(font,"/Encoding"),"/MacRomanEncoding"));
   map->font=font;
   if (!file) substitute=rpdf_serif_substitute(font,&size,&advances);
   if (!file && !substitute && !rpdf_standard_sans(font))
   {
      for (i=0;i<256;i++)
      {
         map->simple_gid[i]=rpdf_sid_unicode[rpdf_winansi_sid[i]];
         map->widths[i]=600;
      }
      goto widths_only;
   }
   if (substitute)
   {
      if (!rtt_init_cff(&map->face,substitute,size,sid,391)) return 0;
   }
   else if (!file)
   {
      const char *base=rpdf_field(font,"/BaseFont");
      if (!rpdf_sans_face(map,style)) return 0;
      map->oblique=rpdf_match_name(base,"/Arial-ItalicMT") ||
            rpdf_match_name(base,"/Arial-BoldItalicMT") ||
            rpdf_match_name(base,"/Helvetica-Oblique") ||
            rpdf_match_name(base,"/Helvetica-BoldOblique");
   }
   else if (!rpdf_reference(p,&file,&id) ||
       !rpdf_read_stream(p,id,&bytes,&size,&map->font_data)) return 0;
   else if (cff)
   {
      if (!rtt_init_cff(&map->face,(const uint8_t*)bytes,size,sid,391)) return 0;
   }
   else if (!(encoded ? rtt_init_encoded(&map->face,(const uint8_t*)bytes,size) :
         rtt_init(&map->face,(const uint8_t*)bytes,size,0))) return 0;
   for (i=0;i<256;i++)
   {
      unsigned name=rpdf_winansi_sid[i];
      map->simple_gid[i]=(cff || substitute) ? sid[name] : rtt_find_glyph(&map->face,encoded ? i : rpdf_sid_unicode[name]);
      map->widths[i]=advances && i>=32 ? advances[i-32] : 500;
      if (advances && i==127) map->simple_gid[i]=sid[rpdf_winansi_sid[149]];
      if (!file && !substitute)
      {
         int advance,bearing;
         if (i==127) map->simple_gid[i]=rtt_find_glyph(&map->face,0x2022);
         if (style==4 && i==174)
         {
            map->simple_gid[i]=rtt_find_glyph(&map->face,0x2192);
            map->widths[i]=987;
            continue;
         }
         if (style==3)
         {
            map->widths[i]=600;
            continue;
         }
         rtt_glyph_hmetrics(&map->face,map->simple_gid[i],&advance,&bearing);
         map->widths[i]=floor(1000.0*advance/map->face.units_per_em+0.5);
      }
   }
   {
      const char *enc=rpdf_resolve(p,rpdf_field(font,"/Encoding"));
      const char *diff=rpdf_field(enc,"/Differences");
      unsigned code=0;
      if (diff && *diff++=='[')
         while (*(diff=rpdf_dict_space(diff))!=']')
         {
            if (*diff=='/')
            {
               unsigned name;
               const char *after=rpdf_skip_value(diff,0);
               if (code>=256 || !after) return 0;
               for (name=0;name<sizeof(rpdf_sid_unicode)/sizeof(*rpdf_sid_unicode);name++)
                  if (rpdf_match_name(diff,rpdf_sid_name[name])) break;
               if (name<sizeof(rpdf_sid_unicode)/sizeof(*rpdf_sid_unicode))
                  map->simple_gid[code]=(cff || substitute) ? sid[name] : rtt_find_glyph(&map->face,rpdf_sid_unicode[name]);
               else if (cff || substitute)
                  map->simple_gid[code]=(unsigned short)rtt_cff_named_glyph(&map->face,diff+1,after-diff-1);
               code++;
               diff=after;
            }
            else if (!rpdf_number(&diff,&code) || code>=256) return 0;
         }
   }
widths_only:
   if (widths && *widths++=='[' && rpdf_uint_field(font,"/FirstChar",&first))
      for (i=first;i<256 && rpdf_coordinate(&widths,&map->widths[i]);i++) {}
   return 1;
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

static void rpdf_affine_glyph(struct rpdf_cmap *map,unsigned glyph,
      double xx,double xy,double yx,double yy,double px,double py,
      uint32_t color,uint32_t *pixels,unsigned w,unsigned h)
{
   double sx=hypot(xx,xy),sy=hypot(yx,yy),det;
   int x0,x1,y0,y1,bw,bh,left,right,top,bottom,x,y;
   double l=1e30,r=-1e30,t=1e30,b=-1e30;
   size_t needed;
   unsigned i;
   if (!sx || !sy || sx>4096 || sy>4096 || fabs(px)>1000000 || fabs(py)>1000000) return;
   if (xx>0 && yy>0 && !xy && !yx)
   {
      rpdf_paint_glyph(map,glyph,px,py,sx,sy,color,pixels,w,h);
      return;
   }
   xx/=sx; xy/=sx; yx/=sy; yy/=sy;
   det=xx*yy-xy*yx;
   if (fabs(det)<1e-8 || !rtt_glyph_box(&map->face,glyph,&x0,&y0,&x1,&y1)) return;
   sx=rtt_scale_for_em_to_pixels(&map->face,(float)sx);
   sy=rtt_scale_for_em_to_pixels(&map->face,(float)sy);
   x0=(int)floor(x0*sx); x1=(int)ceil(x1*sx);
   y0=(int)floor(y0*sy); y1=(int)ceil(y1*sy);
   bw=x1-x0; bh=y1-y0;
   if (bw<=0 || bh<=0 || bw>4096 || bh>4096) return;
   needed=(size_t)bw*bh;
   if (needed>map->capacity)
   {
      uint8_t *grown=(uint8_t*)realloc(map->coverage,needed);
      if (!grown) return;
      map->coverage=grown; map->capacity=needed;
   }
   rtt_render_glyph_at(&map->face,&map->scratch,map->coverage,bw,bh,bw,
         (float)sx,(float)sy,(float)x0,(float)-y1,glyph,0);
   for (i=0;i<4;i++)
   {
      double u=i&1 ? x1 : x0,v=i&2 ? y1 : y0;
      double dx=px+xx*u+yx*v,dy=py-xy*u-yy*v;
      l=rpdf_fmin(l,dx); r=rpdf_fmax(r,dx); t=rpdf_fmin(t,dy); b=rpdf_fmax(b,dy);
   }
   left=rpdf_bound(floor(l),0,w); right=rpdf_bound(ceil(r),0,w);
   top=rpdf_bound(floor(t),0,h); bottom=rpdf_bound(ceil(b),0,h);
   for (y=top;y<bottom;y++)
      for (x=left;x<right;x++)
      {
         double dx=x+0.5-px,dy=py-y-0.5;
         double u=(yy*dx-yx*dy)/det-x0,v=y1-(xx*dy-xy*dx)/det;
         if (u>=0 && u<bw && v>=0 && v<bh)
            pixels[y*w+x]=rpdf_blend(pixels[y*w+x],color,map->coverage[(int)v*bw+(int)u],0);
      }
}

static int rpdf_bound(double value,int lo,int hi);

/* Return one decoded PDF string byte, zero at its delimiter, or -1 on error. */
static int rpdf_text_byte(const char **cursor,const char *end,int hex,
      int *depth,unsigned *value)
{
   const char *s=*cursor;

   while (s<end)
   {
      unsigned ch=(unsigned char)*s++;
      if (hex)
      {
         int high,low=0;
         if (isspace(ch)) continue;
         if (ch=='>') { *cursor=s; return 0; }
         high=rpdf_hex_digit(ch);
         while (s<end && isspace((unsigned char)*s)) s++;
         if (s==end) return -1;
         if (*s!='>') low=rpdf_hex_digit(*s++);
         if (high<0 || low<0) return -1;
         ch=(high<<4)|low;
      }
      else if (ch==')' && !--*depth) { *cursor=s; return 0; }
      else if (ch=='(') (*depth)++;
      else if (ch==92)
      {
         unsigned n;
         if (s==end) return -1;
         ch=(unsigned char)*s++;
         if (ch==13 || ch==10) { if (ch==13 && s<end && *s==10) s++; continue; }
         if (ch>='0' && ch<='7')
         {
            ch-='0';
            for (n=1;n<3 && s<end && *s>='0' && *s<='7';n++)
               ch=ch*8+(*s++-'0');
            ch&=255;
         }
         else if (ch=='n') ch=10;
         else if (ch=='r') ch=13;
         else if (ch=='b') ch=8;
         else if (ch=='f') ch=12;
         else if (ch=='t') ch=9;
      }
      *value=ch;
      *cursor=s;
      return 1;
   }
   return -1;
}

static int rpdf_simple_string(const char **cursor,const char *end,
      struct rpdf_cmap *map,double *pen,double size,double spacing,double word,
      double xx,double xy,double yx,double yy,double origin_x,double origin_y,
      uint32_t color,int visible,uint32_t *pixels,unsigned w,unsigned h)
{
   const char *s=*cursor;
   int hex=*s++=='<',depth=1,status;
   unsigned ch;
   if (map->oblique)
   {
      yx+=0.21256*xx;
      yy+=0.21256*xy;
   }
   while ((status=rpdf_text_byte(&s,end,hex,&depth,&ch))>0)
   {
      if (visible && map->simple_gid[ch])
      {
         double x=origin_x+xx*(*pen),y=origin_y-xy*(*pen);
         if (map->face.data)
            rpdf_affine_glyph(map,map->simple_gid[ch],xx*size,xy*size,yx*size,yy*size,
               x,y,color,pixels,w,h);
         else
         {
            unsigned glyph=map->simple_gid[ch],row,col;
            double cell_x=xx*size/10,cell_y=yy*size/10;
            if (glyph<32 || glyph>126) glyph='?';
            if (cell_x>0 && cell_y>0 && cell_x<410 && cell_y<410 && fabs(x)<1000000 && fabs(y)<1000000)
               for (row=0;row<10;row++)
                  for (col=0;col<5;col++)
                  {
                     unsigned bit=row*5+col;
                     int left,right,top,bottom,dx,dy;
                     if (!(rpdf_font[glyph-32][bit/8]&(1u<<(bit%8)))) continue;
                     left=rpdf_bound(floor(x+col*cell_x),0,w);
                     right=rpdf_bound(ceil(x+(col+1)*cell_x),0,w);
                     top=rpdf_bound(floor(y+((int)row-8)*cell_y),0,h);
                     bottom=rpdf_bound(ceil(y+((int)row-7)*cell_y),0,h);
                     for (dy=top;dy<bottom;dy++)
                        for (dx=left;dx<right;dx++) pixels[dy*w+dx]=color;
                  }
         }
      }
      *pen+=map->widths[ch]*size/1000+spacing+(ch==' ' ? word : 0);
   }
   *cursor=s;
   return status==0;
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

/* Reduce oversized scan rows as they arrive, keeping the PDF image budget. */
struct rpdf_jpeg_scan
{
   struct rpdf_image *image;
   unsigned step,width,height;
};

static bool rpdf_scan_size(void *user,unsigned w,unsigned h)
{
   struct rpdf_jpeg_scan *scan=(struct rpdf_jpeg_scan*)user;
   unsigned step=1;
   if (w!=scan->image->w || h!=scan->image->h || !w || !h) return false;
   while (((w-1)/step+1)>16777216/((h-1)/step+1)) step*=2;
   scan->step=step;
   scan->width=(w-1)/step+1;
   scan->height=(h-1)/step+1;
   scan->image->w=scan->width;
   scan->image->h=scan->height;
   return rpdf_image_size(scan->image,scan->width,scan->height);
}

static uint8_t *rpdf_scan_row(void *user,unsigned y)
{
   struct rpdf_jpeg_scan *scan=(struct rpdf_jpeg_scan*)user;
   return scan->step==1 ? rpdf_image_row(scan->image,y) : NULL;
}

static void rpdf_scan_done(void *user,unsigned y,const uint8_t *bytes)
{
   struct rpdf_jpeg_scan *scan=(struct rpdf_jpeg_scan*)user;
   unsigned x,step=scan->step;
#ifdef MSB_FIRST
   if (y%step==0)
#else
   if (step>1 && y%step==0)
#endif
   {
      uint32_t *dst=scan->image->pixels+(y/step)*scan->width;
      for (x=0;x<scan->width;x++)
      {
#ifdef MSB_FIRST
         const uint8_t *p=bytes+4*x*step;
         dst[x]=(uint32_t)p[0] | ((uint32_t)p[1]<<8)
               | ((uint32_t)p[2]<<16) | ((uint32_t)p[3]<<24);
#else
         memcpy(dst+x,bytes+4*x*step,4);
#endif
      }
   }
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
      unsigned *w,unsigned *h,int *gray)
{
   const char *obj,*data;
   size_t size;
   unsigned id;
   if (!rpdf_reference(p,&ref,&id)) return NULL;
   obj=rpdf_object(p,id);
   if (rpdf_has_filter(p,obj,"/FlateDecode") &&
       rpdf_match_name(rpdf_field(obj,"/ColorSpace"),"/DeviceGray"))
   {
      unsigned bits;
      char *owned=NULL;
      if (!rpdf_uint_field(obj,"/BitsPerComponent",&bits) || bits!=8 ||
          !rpdf_uint_field(obj,"/Width",w) || !rpdf_uint_field(obj,"/Height",h) ||
          !*h || !*w || *w>16777216 / *h ||
          !rpdf_read_stream(p,id,&data,&size,&owned)) return NULL;
      if (size!=(size_t)*w * *h) { free(owned); return NULL; }
      *gray=1;
      return (uint8_t*)owned;
   }
   if (!rpdf_match_name(rpdf_field(obj,"/Subtype"),"/Image") ||
       !rpdf_match_name(rpdf_field(obj,"/ColorSpace"),"/DeviceGray") ||
       !rpdf_has_filter(p,obj,"/JBIG2Decode") ||
       rpdf_field(obj,"/DecodeParms") || rpdf_field(obj,"/Decode") ||
       !rpdf_uint_field(obj,"/Width",w) || !rpdf_uint_field(obj,"/Height",h) ||
       !rpdf_raw_stream(p,id,&data,&size,0)) return NULL;
   return rjbig2_decode((const uint8_t*)data,size,*w,*h);
}

static unsigned rpdf_components(const rpdf_t *p,const char *space)
{
   const char *profile;
   unsigned n=0;
   space=rpdf_resolve(p,space);
   if (rpdf_match_name(space,"/DeviceRGB")) return 3;
   if (rpdf_match_name(space,"/DeviceGray")) return 1;
   if (rpdf_match_name(space,"/DeviceCMYK")) return 4;
   if (space && *space=='[' && (profile=rpdf_match_name(rpdf_dict_space(space+1),"/ICCBased")))
      rpdf_uint_field(rpdf_resolve(p,rpdf_dict_space(profile)),"/N",&n);
   return n;
}

/* A screen can reproduce DeviceN process colorants directly in CMYK. */
static unsigned rpdf_process_inks(const char *space,unsigned inks[4])
{
   static const char *names[]={"/Cyan","/Magenta","/Yellow","/Black"};
   const char *s;
   unsigned count=0,i;
   if (!space || *space++!='[' ||
       !(s=rpdf_match_name(rpdf_dict_space(space),"/DeviceN"))) return 0;
   s=rpdf_dict_space(s);
   if (*s++!='[') return 0;
   while (*(s=rpdf_dict_space(s))!=']')
   {
      if (count==4) return 0;
      for (i=0;i<4;i++) if (rpdf_match_name(s,names[i])) break;
      if (i==4) return 0;
      inks[count++]=i;
      s+=strlen(names[i]);
   }
   return rpdf_match_name(rpdf_dict_space(s+1),"/DeviceCMYK") ? count : 0;
}

static uint32_t rpdf_sample_color(const uint8_t *sample,unsigned n)
{
   unsigned i,color=0;
   if (n==1) return *sample*0x010101u;
   for (i=0;i<3;i++)
   {
      unsigned value=sample[i];
      if (n==4) value=(255-value)*(255-sample[3])/255;
      color=color*256+value;
   }
   return color;
}

static int rpdf_numbers(const char *s,double *values,unsigned count)
{
   unsigned i;
   if (!s || *s++!='[') return 0;
   for (i=0;i<count;i++) if (!rpdf_coordinate(&s,values+i)) return 0;
   return *rpdf_dict_space(s)==']';
}

/* Sample a one-input PDF function once, before scanning the shading pixels. */
static int rpdf_function_table(const rpdf_t *p,const char *ref,unsigned n,
      uint8_t table[256][4],unsigned depth)
{
   const char *fn=rpdf_resolve(p,ref);
   unsigned type,i,k;
   if (!fn || depth>3 || !n || n>4 || !rpdf_uint_field(fn,"/FunctionType",&type)) return 0;
   if (type==2)
   {
      double a[4]={0},b[4]={1,1,1,1},power;
      const char *e=rpdf_field(fn,"/N"),*c0=rpdf_field(fn,"/C0"),*c1=rpdf_field(fn,"/C1");
      if (!e || !rpdf_coordinate(&e,&power) || power<=0 ||
          (c0 && !rpdf_numbers(c0,a,n)) || (c1 && !rpdf_numbers(c1,b,n))) return 0;
      for (i=0;i<256;i++)
         for (k=0;k<n;k++)
            table[i][k]=(uint8_t)(255*rpdf_fmin(1,rpdf_fmax(0,a[k]+pow(i/255.0,power)*(b[k]-a[k])) )+0.5);
   }
   else if (type==0)
   {
      const char *data;
      char *owned=NULL;
      unsigned id,bits,count;
      size_t length;
      double size,decode[8]={0,1,0,1,0,1,0,1},encode[2];
      if (!rpdf_reference(p,&ref,&id) || !rpdf_numbers(rpdf_field(fn,"/Size"),&size,1) ||
          size<1 || size!=floor(size) || !rpdf_uint_field(fn,"/BitsPerSample",&bits) ||
          (bits!=8 && bits!=16)) return 0;
      count=(unsigned)size; encode[0]=0; encode[1]=count-1;
      if ((rpdf_field(fn,"/Decode") && !rpdf_numbers(rpdf_field(fn,"/Decode"),decode,n*2)) ||
          (rpdf_field(fn,"/Encode") && !rpdf_numbers(rpdf_field(fn,"/Encode"),encode,2)) ||
          !rpdf_read_stream(p,id,&data,&length,&owned)) return 0;
      if (length<(size_t)count*n*(bits/8)) { free(owned); return 0; }
      for (i=0;i<256;i++)
      {
         double t=rpdf_fmin(count-1,rpdf_fmax(0,encode[0]+(encode[1]-encode[0])*i/255));
         unsigned lo=(unsigned)t,hi=lo+1<count ? lo+1 : lo;
         for (k=0;k<n;k++)
         {
            const uint8_t *l=(const uint8_t*)data+(lo*n+k)*(bits/8);
            const uint8_t *h=(const uint8_t*)data+(hi*n+k)*(bits/8);
            double a=bits==8 ? l[0]/255.0 : (256*l[0]+l[1])/65535.0;
            double b=bits==8 ? h[0]/255.0 : (256*h[0]+h[1])/65535.0;
            double v=decode[2*k]+(decode[2*k+1]-decode[2*k])*(a+(b-a)*(t-lo));
            table[i][k]=(uint8_t)(255*rpdf_fmin(1,rpdf_fmax(0,v))+0.5);
         }
      }
      free(owned);
   }
   else if (type==3)
   {
      const char *f=rpdf_field(fn,"/Functions"),*bounds=rpdf_field(fn,"/Bounds"),*enc=rpdf_field(fn,"/Encode");
      unsigned parts=0;
      double left=0;
      if (!f || *f++!='[' || !bounds || *bounds++!='[' || !enc || *enc++!='[') return 0;
      while (*(f=rpdf_dict_space(f))!=']')
      {
         uint8_t child[256][4];
         const char *after=rpdf_skip_value(f,0);
         double right=1,a,b;
         if (!after || ++parts>64 || !rpdf_function_table(p,f,n,child,depth+1) ||
             !rpdf_coordinate(&enc,&a) || !rpdf_coordinate(&enc,&b)) return 0;
         f=rpdf_dict_space(after);
         if (*f!=']' && !rpdf_coordinate(&bounds,&right)) return 0;
         if (right<left || right>1) return 0;
         for (i=0;i<256;i++)
         {
            double t=i/255.0,u;
            if (t<left || t>right) continue;
            u=right>left ? (t-left)/(right-left) : 0;
            memcpy(table[i],child[(unsigned)(255*rpdf_fmin(1,rpdf_fmax(0,a+(b-a)*u))+0.5)],n);
         }
         left=right;
      }
      if (!parts) return 0;
   }
   else return 0;
   return 1;
}


static int rpdf_indexed_image(const rpdf_t *p,unsigned id,const char *space,
      struct rpdf_image *image)
{
   uint8_t palette[1024];
   unsigned high,i,count,bits,ref,channels,stride;
   const char *s,*data,*obj=rpdf_object(p,id);
   char *owned=NULL;
   size_t length;
   if (!space || *space++!='[' ||
       !(s=rpdf_match_name(rpdf_dict_space(space),"/Indexed"))) return 0;
   s=rpdf_dict_space(s);
   channels=rpdf_components(p,s);
   if ((channels!=1 && channels!=3 && channels!=4) || !(s=rpdf_skip_value(s,0))) return 0;
   s=rpdf_dict_space(s);
   if (!rpdf_number(&s,&high) || high>255) return 0;
   count=(high+1)*channels;
   s=rpdf_dict_space(s);
   if (*s=='(' || *s=='<')
   {
      int hex=*s++=='<',depth=1,status;
      unsigned ch;
      i=0;
      while ((status=rpdf_text_byte(&s,p->data+p->size,hex,&depth,&ch))>0)
      {
         if (i>=count) return 0;
         palette[i++]=(uint8_t)ch;
      }
      if (status<0 || i!=count) return 0;
   }
   else
   {
      if (!rpdf_reference(p,&s,&ref) || !rpdf_read_stream(p,ref,&data,&length,&owned)) return 0;
      if (length<count) { free(owned); return 0; }
      memcpy(palette,data,count);
      free(owned); owned=NULL;
   }
   if (*rpdf_dict_space(s)!=']') return 0;
   s=rpdf_bounded_field(obj,"/BitsPerComponent",p->data+p->size);
   if (!s || !rpdf_number(&s,&bits)) return 0;
   if ((bits!=8 && bits!=4 && bits!=2 && bits!=1) || !rpdf_image_size(image,image->w,image->h) ||
       !rpdf_read_stream(p,id,&data,&length,&owned)) return 0;
   stride=(image->w*bits+7)/8;
   if (length!=(size_t)stride*image->h) { free(owned); return 0; }
   for (i=0;i<image->w*image->h;i++)
   {
      unsigned bit=(i%image->w)*bits;
      unsigned index=((uint8_t)data[(i/image->w)*stride+bit/8]>>(8-bits-bit%8))&((1u<<bits)-1);
      const uint8_t *rgb=palette+channels*(index>high ? high : index);
      image->pixels[i]=rpdf_sample_color(rgb,channels);
   }
   free(owned);
   return 1;
}

static int rpdf_draw_image(const rpdf_t *p, const char *resource,
      double left, double bottom, double sx, double sy,double shear_x,double shear_y,
      struct rpdf_clip clip,unsigned opacity,int blend,
      uint32_t *pixels, unsigned w, unsigned h)
{
   unsigned id, x, y, jw, jh;
   const char *obj, *data;
   size_t len;
   struct rpdf_image image = {0,0,NULL};
   struct rpdf_jpeg_scan scan;
   struct rjpeg_rows rows;
   uint8_t *mono = NULL, *mask = NULL;
   unsigned mw=0,mh=0;
   int gray_mask=0;
   const char *mask_ref;
   rjpeg_t *decoder;
   int ok;
   scan.image  = &image;
   scan.step   = 0;
   scan.width  = 0;
   scan.height = 0;
   rows.size   = rpdf_scan_size;
   rows.row    = rpdf_scan_row;
   rows.done   = rpdf_scan_done;
   rows.user   = &scan;
   if (!resource || !rpdf_reference(p,&resource,&id)) return 0;
   obj = rpdf_object(p,id);
   if (!rpdf_match_name(rpdf_field(obj,"/Subtype"),"/Image") ||
       !rpdf_uint_field(obj,"/Width",&image.w) ||
       !rpdf_uint_field(obj,"/Height",&image.h) ||
       !rpdf_raw_stream(p,id,&data,&len,0)) return 0;
   if (fabs(sx*sy-shear_x*shear_y)<1e-12) return 1;
   if (rpdf_has_filter(p,obj,"/DCTDecode"))
   {
      if (!(decoder = rjpeg_alloc())) return 0;
      ok = rjpeg_decode_rows(decoder,(const uint8_t*)data,len,false,&rows,&jw,&jh);
      rjpeg_free(decoder);
      jw=scan.width; jh=scan.height;
   }
   else if ((rpdf_has_filter(p,obj,"/ASCII85Decode") || rpdf_has_filter(p,obj,"/FlateDecode")) &&
            rpdf_components(p,rpdf_field(obj,"/ColorSpace"))>0)
   {
      unsigned bits, components=rpdf_components(p,rpdf_field(obj,"/ColorSpace"));
      size_t used=0,bytes;
      unsigned char *rgb;
      jw=image.w; jh=image.h;
      if (!rpdf_uint_field(obj,"/BitsPerComponent",&bits) || bits!=8 ||
          !rpdf_image_size(&image,jw,jh)) return 0;
      bytes=(size_t)jw*jh*components;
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
         if (needed+(pred==1) > (size_t)jw*jh*sizeof(*image.pixels))
         {
            rgb=(unsigned char*)malloc(needed+(pred==1));
            if (!rgb) { free(image.pixels); return 0; }
         }
         inflate=rinflate_new(15);
         ok=0;
         if (inflate && (pred==1 || (pred>=10 && pred<=15 && cols==jw && colors>0)))
         {
            rinflate_set_in(inflate,(const uint8_t*)data,len);
            /* Some producers append an ASCIIHex end marker to RGB samples. */
            rinflate_set_out(inflate,rgb,needed+(pred==1));
            ok=rinflate_process(inflate,NULL,&wrote)==RDEFLATE_PROCESS_END &&
                  (wrote==needed || (pred==1 && wrote==needed+1 && rgb[needed]=='>')) &&
                  (pred==1 || rpdf_png_rows(rgb,jh,jw*components,components));
         }
         if (inflate) rinflate_free(inflate);
      }
      else ok=rpdf_ascii85((const unsigned char*)data,len,rgb,bytes,&used) && used==bytes;
      if (ok)
      {
         size_t i=(size_t)jw*jh;
         while (i--)
            image.pixels[i]=rpdf_sample_color(rgb+components*i,components);
      }
      if (rgb!=(unsigned char*)image.pixels) free(rgb);
   }
   else if (rpdf_has_filter(p,obj,"/FlateDecode"))
   {
      jw=image.w; jh=image.h;
      ok=rpdf_indexed_image(p,id,rpdf_field(obj,"/ColorSpace"),&image);
   }
   else if (rpdf_has_filter(p,obj,"/CCITTFaxDecode"))
   {
      const char *params=rpdf_resolve(p,rpdf_field(obj,"/DecodeParms"));
      const char *k=rpdf_field(params,"/K"),*align=rpdf_field(params,"/EncodedByteAlign");
      const char *black=rpdf_field(params,"/BlackIs1");
      unsigned columns=1728;
      double group;
      jw=image.w; jh=image.h;
      rpdf_uint_field(params,"/Columns",&columns);
      if (!k || !rpdf_coordinate(&k,&group) || group>=0 || columns!=jw) return 0;
      mono=rpdf_fax_g4((const uint8_t*)data,len,jw,jh,align && !strncmp(align,"true",4),
            black && !strncmp(black,"true",4));
      ok=mono!=NULL;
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
   if (ok && mask_ref && !(mask=rpdf_soft_mask(p,mask_ref,&mw,&mh,&gray_mask)))
      ok=0;
   if (ok)
      for (y=h-clip.top;y<h-(unsigned)clip.bottom;y++)
      {
         double dy=h-y-0.5-bottom,det=sx*sy-shear_x*shear_y;
         for (x=clip.left;x<(unsigned)clip.right;x++)
            {
               double dx=x+0.5-left;
               double u=(sy*dx-shear_x*dy)/det;
               double v=1-(sx*dy-shear_y*dx)/det;
               if (u>=0 && u<1 && v>=0 && v<1 && rpdf_inside_clip(&clip,x,h-1-y))
               {
                  unsigned ix = (unsigned)(u*jw), iy = (unsigned)(v*jh);
                  unsigned alpha=255;
                  uint32_t color;
                  if (mask)
                  {
                     unsigned mx=(unsigned)(u*mw), my=(unsigned)(v*mh);
                     if (gray_mask) alpha=mask[my*mw+mx];
                     else if (mask[my*((mw+7)/8)+mx/8] & (128u >> (mx%8))) continue;
                  }
                  color = mono ? ((mono[iy*((jw+7)/8)+ix/8] &
                        (128u >> (ix%8))) ? 0 : 0xffffff) : image.pixels[iy*jw+ix];
                  pixels[y*w+x]=rpdf_blend(pixels[y*w+x],color,alpha*opacity/255,blend);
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
       rpdf_field(dict,"/D") || (filter && !rpdf_match_name(filter,"/AHx"))) return NULL;
   if (!filter)
   {
      s+=2;
      if (s==end || !isspace((unsigned char)*s)) return NULL;
      if (*s++==13 && s<end && *s==10) s++;
      if (s==end) return NULL;
      *paint=!((unsigned char)*s++ & 128);
      s=rpdf_content_space(s,end);
      return end-s>=2 && !memcmp(s,"EI",2) && rpdf_delimiter(s[2]) ? s+2 : NULL;
   }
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

/* Concentric radial stroke defined by a one-dimensional RGB sample table. */
static int rpdf_radial_pattern(const rpdf_t *p,const char *pattern,double scale,
      double x_min,double y_min,struct rpdf_radial *gradient)
{
   const char *sh=rpdf_resolve(p,rpdf_field(pattern,"/Shading"));
   const char *fn=rpdf_resolve(p,rpdf_field(sh,"/Function"));
   const char *list=rpdf_field(fn,"/Functions"),*data,*sizes,*matrix=rpdf_field(pattern,"/Matrix");
   unsigned id,type,bits,count,i;
   double m[6],c[6];
   const char *coords=rpdf_field(sh,"/Coords");
   size_t length;
   char *owned=NULL;
   if (!rpdf_uint_field(sh,"/ShadingType",&type) || type!=3 ||
       !rpdf_match_name(rpdf_field(sh,"/ColorSpace"),"/DeviceRGB") ||
       !list || *list++!='[' || !rpdf_reference(p,&list,&id) ||
       !coords || *coords++!='[' || !matrix || *matrix++!='[') return 0;
   for (i=0;i<6;i++) if (!rpdf_coordinate(&matrix,&m[i]) || !rpdf_coordinate(&coords,&c[i])) return 0;
   if (m[1] || m[2] || !m[0] || !m[3] || c[0]!=c[3] || c[1]!=c[4] || c[2] || c[5]<=0) return 0;
   fn=rpdf_object(p,id);
   sizes=rpdf_field(fn,"/Size");
   if (!sizes || *sizes++!='[' || !rpdf_number(&sizes,&count) || !count || count>256 ||
       !rpdf_uint_field(fn,"/BitsPerSample",&bits) || bits!=8 ||
       !rpdf_read_stream(p,id,&data,&length,&owned)) return 0;
   if (length!=count*3) { free(owned); return 0; }
   memcpy(gradient->samples,data,length);
   free(owned);
   gradient->count=count;
   gradient->cx=(m[0]*c[0]+m[4])*scale-x_min;
   gradient->cy=(m[3]*c[1]+m[5])*scale-y_min;
   gradient->rx=m[0]*c[5]*scale;
   gradient->ry=m[3]*c[5]*scale;
   return 1;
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
      int embedded_simple;
      double shear_x, shear_y, line_width, text_scale;
      const char *fill_space,*stroke_space;
      uint32_t stroke;
      struct rpdf_radial gradient;
      struct rpdf_clip clip;
      unsigned alpha;
      int blend;
      const uint32_t *mask;
   } *state=NULL, *saved=NULL;
   unsigned saved_capacity=0;
   struct rpdf_form_frame {
      struct rpdf_graphics_state state;
      const char *resume,*end,*resources,*fonts;
      char *owned;
      unsigned floor;
      uint32_t *parent_pixels;
      int making_mask;
   } *forms=NULL;
   struct rpdf_shading_tables {
      uint8_t values[256][4], tints[256][4];
      uint32_t colors[256];
   } *tables=NULL;
   unsigned form_count=0, calls=0,mask_count=0;
   uint32_t *masks[16];
   const char *invoke=NULL;
   int making_mask=0;
   unsigned saved_count = 0;
   uint32_t *pixels;
   double args[6];
   unsigned n = 0;
   char *decoded = NULL;
   double text_x=0, text_y=0, line_x=0;
   double ta=1,tb=0,tc=0,td=1,line_y=0;
   int in_text=0;
   unsigned map_count = 0;
   struct rpdf_cmap *maps[32];
   const char *resources, *fonts;
   char resource_name[128] = {0};
   struct rpdf_path path = {0};
   struct rpdf_clip_mask *clip_head=NULL;
   int pending_clip = 0;
   if (page >= p->pages) return NULL;
   obj = rpdf_object(p,p->page[page].object);
   resources = rpdf_resolve(p,p->page[page].resources);
   fonts = rpdf_resolve(p,rpdf_field(resources,"/Font"));
   s = p->page[page].media_box;
   if (s && *s != '[')
   {
      unsigned box_id;
      if (!rpdf_reference(p,&s, &box_id))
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
      if (!rpdf_reference(p,&ref, &id) || !(target = rpdf_object(p, id)))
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
   state = (struct rpdf_graphics_state*)calloc(1,sizeof(*state));
   if (!pixels || !state) goto fail;
   state->sx = state->sy = scale;
   state->font_size = 12;
   state->text_size = 12;
   state->clip.right = w; state->clip.top = h;
   state->text_scale=1; state->alpha=255; state->line_width=1;
   memset(pixels,255,w*h*sizeof(*pixels));
   for (;;)
   {
      s=rpdf_content_space(s,end);
      if (s==end)
      {
         struct rpdf_form_frame *frame;
         if (!form_count) break;
         frame=&forms[--form_count];
         free(frame->owned);
         if (frame->parent_pixels)
         {
            if (frame->making_mask) frame->state.mask=pixels;
            else
            {
               unsigned k;
               for (k=0;k<w*h;k++)
                  frame->parent_pixels[k]=rpdf_blend(frame->parent_pixels[k],pixels[k],
                        frame->state.mask[k]&255,0);
               free(pixels);
            }
            pixels=frame->parent_pixels;
         }
         if (n || saved_count!=frame->floor) goto fail;
         s=frame->resume; end=frame->end; resources=frame->resources;
         fonts=frame->fonts; *state=frame->state;
         rpdf_release_clips(&clip_head,state->clip.mask);
         continue;
      }

   {
      const char *token = s;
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
      if (in_text && state->font && !state->cid_string && (*s=='[' || *s=='(' || *s=='<') &&
          (state->embedded_simple || (*s=='[' && !state->invisible_text &&
            rpdf_match_name(rpdf_field(state->font,"/Subtype"),"/Type1"))))
      {
         unsigned i;
         double pen=0;
         int array=*s=='[';
         double xx=state->sx*ta+state->shear_x*tb,xy=state->shear_y*ta+state->sy*tb;
         double yx=state->sx*tc+state->shear_x*td,yy=state->shear_y*tc+state->sy*td;
         if (!array)
         {
            const char *op=rpdf_skip_bounded(s,0,end);
            if (!op) goto fail;
            op=rpdf_content_space(op,end);
            if (op<end && (*op==39 || *op==34))
            {
               if (*op==34)
               {
                  if (n!=2) goto fail;
                  state->word_spacing=args[0]; state->char_spacing=args[1]; n=0;
               }
               else if (n) goto fail;
               text_x=line_x; text_y-=state->leading;
            }
         }
         for (i=0;i<map_count && maps[i]->font!=state->font;i++) {}
         if (i==map_count)
         {
            /* Only the current text operation borrows a cached face. */
            if (i==sizeof(maps)/sizeof(maps[0]))
            {
               i=--map_count;
               rpdf_free_font(maps[i]);
            }
            if (!(maps[i]=(struct rpdf_cmap*)calloc(1,sizeof(*maps[i])))) goto fail;
            map_count++;
            if (!rpdf_simple_face(p,state->font,maps[i])) goto fail;
         }
         if (array) s++;
         do
         {
            s=rpdf_content_space(s,end);
            if (s==end) goto fail;
            if (array && *s==']') { s++; break; }
            if (*s=='(' || *s=='<')
            {
               if (!rpdf_simple_string(&s,end,maps[i],&pen,state->text_size,state->char_spacing,
                     state->word_spacing,xx*state->text_scale,xy*state->text_scale,yx,yy,state->tx+state->sx*text_x+state->shear_x*text_y+yx*state->rise-x_min,
                     h-(state->ty+state->sy*text_y+state->shear_y*text_x+yy*state->rise-y_min),
                     state->color,!state->invisible_text,pixels,w,h)) goto fail;
            }
            else
            {
               double adjust;
               if (!array || !rpdf_coordinate(&s,&adjust) || s>end) goto fail;
               pen-=adjust*state->text_size/1000;
            }
         } while (array);
         s=rpdf_content_space(s,end);
         if (!array && s<end && (*s==39 || *s==34)) s++;
         else
         {
            if (end-s<2 || memcmp(s,array ? "TJ" : "Tj",2)) goto fail;
            s+=2;
         }
         text_x+=ta*pen*state->text_scale; text_y+=tb*pen*state->text_scale;
         continue;
      }
      if (in_text && state->invisible_text && *s=='[' && !state->font_stream)
      {
         /* An OCR layer can position invisible words with TJ as well as Tj. */
         const char *after=rpdf_skip_bounded(s,0,end);
         if (!after || after>end) goto fail;
         s=rpdf_content_space(after,end);
         if (end-s<2 || memcmp(s,"TJ",2) || !rpdf_delimiter(s[2])) goto fail;
         s+=2;
         continue;
      }
      if (in_text && !state->cid_string && (*s == '(' || *s == '<'))
      {
         int hex = *s == '<';
         const char *closing = ++s;
         const char *op;
         double pen;
         int baseline;
         int bitmap_size = (int)ceil(state->font_size*scale);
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
               state->word_spacing = args[0];
               state->char_spacing = args[1];
               n = 0;
            }
            else if (n)
               goto fail;
            if (fabs(text_y)>100000) goto fail;
            text_x = line_x;
            text_y -= state->leading;
            op++;
         }
         else if (!n && end-op >= 2 && !memcmp(op, "Tj", 2))
            op += 2;
         else
            goto fail;
         if (op < end && !rpdf_delimiter(*op))
            goto fail;
         pen = text_x;
         baseline = (int)floor(state->ty + state->sy*(text_y + state->rise) - y_min);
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
               else if (!state->invisible_text && (ch == 'n' || ch == 'r' || ch == 't' ||
                        ch == 'b' || ch == 'f'))
                  goto fail; /* No glyph for these control bytes. */
            }
            if (!state->invisible_text && (ch < 32 || ch > 126)) goto fail;
            if (!state->invisible_text && state->tx+pen*state->sx < x_max && state->tx+pen*state->sx+bitmap_size>=x_min && baseline+bitmap_size>=0 && baseline-bitmap_size<(int)h)
            for (dy=0;dy<bitmap_size;dy++)
               for (dx=0;dx<(bitmap_size+1)/2;dx++)
               {
                  int bit=(dy*10/bitmap_size)*5+(dx*10/bitmap_size);
                  int px=(int)floor(state->tx+pen*state->sx-x_min)+dx, py=(int)h-baseline-bitmap_size*8/10+dy;
                  if (px>=0 && px<(int)w && py>=0 && py<(int)h &&
                      (rpdf_font[ch-32][bit/8] & (1u<<(bit%8))))
                     pixels[py*w+px]=state->color;
               }
            pen += (state->font_size*6+5)/10 + state->char_spacing;
            if (ch == ' ')
               pen += state->word_spacing;
         }
         s = op;
         text_x=pen;
         continue;
      }
      if (in_text && (*s == '[' || *s == '<' || *s == '(') && (state->cid_string || state->font_stream))
      {
         unsigned i;
         int array = *s == '[';
         double pen = text_x;
         for (i = 0; i < map_count && maps[i]->font != state->font; i++) {}
         if (i == map_count)
         {
            /* Only the current text operation borrows a cached face. */
            if (i==sizeof(maps)/sizeof(maps[0]))
            {
               i=--map_count;
               rpdf_free_font(maps[i]);
            }
            if (!(maps[i] = (struct rpdf_cmap*)calloc(1,sizeof(*maps[i])))) goto fail;
            map_count++;
            rpdf_load_face(p,state->font,maps[i]);
            if (state->font_stream && !rpdf_load_cmap(p,state->font_stream,maps[i])) goto fail;
         }
         if (array) s++;
         while ((s = rpdf_content_space(s,end)) < end && *s != ']')
         {
            if (*s == '<' || *s == '(')
            {
               int hex=*s++=='<',depth=1,status;
               unsigned high,low;
               while ((status=rpdf_text_byte(&s,end,hex,&depth,&high))>0)
               {
                  unsigned cid, ch;
                  int x,y,dx,dy;
                  int height_px = (int)ceil(fabs(state->sy)*state->font_size);
                  int width_px = (int)ceil(fabs(state->sx)*state->font_size*0.5);
                  double px = state->tx+state->sx*pen-x_min;
                  double py = h-(state->ty+state->sy*text_y-y_min);
                  if (rpdf_text_byte(&s,end,hex,&depth,&low)!=1) goto fail;
                  cid=(high<<8)|low;
                  if (height_px > scale*256 || width_px > scale*256 ||
                      fabs(px)>1000000 || fabs(py)>1000000) goto fail;
                  if (maps[i]->embedded && cid < (unsigned)maps[i]->face.num_glyphs)
                  {
                     int advance, bearing;
                     if (!state->invisible_text)
                        rpdf_paint_glyph(maps[i],cid,px,py,
                              fabs(state->sx)*state->text_size,fabs(state->sy)*state->text_size,
                              state->color,pixels,w,h);
                     rtt_glyph_hmetrics(&maps[i]->face,cid,&advance,&bearing);
                     pen += state->text_size*advance/maps[i]->face.units_per_em + state->char_spacing;
                     continue;
                  }
                  ch = maps[i]->glyph[cid];
                  if (!ch) ch = '?';
                  x = (int)floor(px);
                  y = (int)floor(py-height_px*0.8);
                  if (!state->invisible_text)
                     for (dy=0; dy<height_px; dy++)
                        for (dx=0; dx<width_px; dx++)
                        {
                           int bit = dy*10/height_px*5 + dx*5/width_px;
                           if ((unsigned)(x+dx)<w && (unsigned)(y+dy)<h &&
                               (rpdf_font[ch-32][bit/8] & (1u<<(bit%8))))
                              pixels[(y+dy)*w+x+dx] = state->color;
                        }
                  pen += state->font_size*0.55 + state->char_spacing;
               }
               if (status<0) goto fail;
            }
            else
            {
               double adjust;
               if (!rpdf_coordinate(&s,&adjust) || s>end) goto fail;
               pen -= adjust*state->text_size/1000;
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
         if (saved_count==saved_capacity)
         {
            unsigned capacity=saved_capacity ? saved_capacity*2 : 8;
            struct rpdf_graphics_state *grown;
            if (capacity>4096) goto fail;
            grown=(struct rpdf_graphics_state*)realloc(saved,capacity*sizeof(*saved));
            if (!grown) goto fail;
            saved=grown; saved_capacity=capacity;
         }
         saved[saved_count++] = *state;
      }
      else if (s-token == 1 && *token == 'Q' && !n)
      {
         if (!saved_count || (form_count && saved_count==forms[form_count-1].floor))
            goto fail;
         *state = saved[--saved_count];
         rpdf_release_clips(&clip_head,state->clip.mask);
      }
      else if (!n && s-token==2 && (!memcmp(token,"BX",2) || !memcmp(token,"EX",2))) {}
      else if (!n && s-token==2 && !memcmp(token,"sh",2))
      {
         const char *shadings=rpdf_resolve(p,rpdf_field(resources,"/Shading"));
         const char *sh=rpdf_resolve(p,rpdf_field(shadings,resource_name));
         const char *space=rpdf_resolve(p,rpdf_field(sh,"/ColorSpace"));
         const char *sep=space && *space=='[' ? rpdf_match_name(rpdf_dict_space(space+1),"/Separation") : NULL;
         unsigned n=rpdf_components(p,space),type,i;
         double c[6],box[4],det=state->sx*state->sy-state->shear_x*state->shear_y;
         int boxed=rpdf_numbers(rpdf_field(sh,"/BBox"),box,4),x,y;
         if (!tables && !(tables=(struct rpdf_shading_tables*)malloc(sizeof(*tables)))) goto fail;
         if (sep)
         {
            const char *alt=rpdf_skip_value(rpdf_dict_space(sep),0),*tint;
            if (!alt) goto fail;
            alt=rpdf_dict_space(alt); n=rpdf_components(p,alt);
            tint=rpdf_skip_value(alt,0);
            if (!tint || !rpdf_function_table(p,rpdf_dict_space(tint),n,tables->tints,0)) goto fail;
         }
         if (!rpdf_uint_field(sh,"/ShadingType",&type) || (type!=2 && type!=3) ||
             !rpdf_numbers(rpdf_field(sh,"/Coords"),c,type==2 ? 4 : 6) ||
             !rpdf_function_table(p,rpdf_field(sh,"/Function"),sep ? 1 : n,tables->values,0) ||
             fabs(det)<1e-12) goto fail;
         if (type==2 && c[0]==c[2] && c[1]==c[3]) goto fail;
         if (type==3 && (c[0]!=c[3] || c[1]!=c[4] || c[2]==c[5])) goto fail;
         for (i=0;i<256;i++) tables->colors[i]=rpdf_sample_color(sep ? tables->tints[tables->values[i][0]] : tables->values[i],n);
         for (y=state->clip.bottom;y<state->clip.top;y++)
            for (x=state->clip.left;x<state->clip.right;x++)
            {
               double dx=x+0.5+x_min-state->tx,dy=y+0.5+y_min-state->ty;
               double u=(state->sy*dx-state->shear_x*dy)/det,v=(state->sx*dy-state->shear_y*dx)/det,t;
               if ((boxed && (u<box[0] || u>box[2] || v<box[1] || v>box[3])) ||
                   !rpdf_inside_clip(&state->clip,x,y)) continue;
               u-=c[0]; v-=c[1];
               if (type==3) t=(hypot(u,v)-c[2])/(c[5]-c[2]);
               else t=(u*(c[2]-c[0])+v*(c[3]-c[1]))/
                     ((c[2]-c[0])*(c[2]-c[0])+(c[3]-c[1])*(c[3]-c[1]));
               pixels[(h-1-y)*w+x]=tables->colors[(unsigned)(rpdf_fmin(1,rpdf_fmax(0,t))*255+0.5)];
            }
      }
      else if (!n && ((s-token==3 && (!memcmp(token,"BDC",3) || !memcmp(token,"BMC",3))) ||
               (s-token==2 && !memcmp(token,"ri",2)))) {}
      else if (!n && s-token==3 && !memcmp(token,"EMC",3)) {}
      else if (in_text && state->invisible_text && s-token==2 &&
               ((!memcmp(token,"Tz",2) && n==1) || (!memcmp(token,"Tm",2) && n==6)))
      {
         if (n==6) { line_x=text_x=args[4]; line_y=text_y=args[5]; ta=args[0]; tb=args[1]; tc=args[2]; td=args[3]; }
      }
      else if (s-token==2 && !memcmp(token,"BT",2) && !n)
      {
         in_text=1;
         line_x=text_x=text_y=0;
         ta=td=1; tb=tc=line_y=0;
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
            double ax=state->tx-x_min, bx=ax+state->sx;
            double ay=h-(state->ty-y_min), by=ay-state->sy;
            int x,y,left=(int)ceil((ax<bx ? ax : bx)-0.5);
            int right=(int)ceil((ax>bx ? ax : bx)-0.5);
            int top=(int)ceil((ay<by ? ay : by)-0.5);
            int bottom=(int)ceil((ay>by ? ay : by)-0.5);
            if (left<state->clip.left) left=state->clip.left;
            if (right>state->clip.right) right=state->clip.right;
            if (top<(int)h-state->clip.top) top=(int)h-state->clip.top;
            if (bottom>(int)h-state->clip.bottom) bottom=(int)h-state->clip.bottom;
            for (y=top;y<bottom;y++)
               for (x=left;x<right;x++)
                  if (rpdf_inside_clip(&state->clip,x,h-1-y))
                     pixels[y*w+x]=rpdf_blend(pixels[y*w+x],state->color,state->alpha,state->blend);
         }
      }
      else if (!in_text && !n && s-token==2 && !memcmp(token,"Do",2))
      {
         const char *images = rpdf_resolve(p,rpdf_field(resources,"/XObject"));
         const char *ref=rpdf_field(images,resource_name);
         const char *item=rpdf_resolve(p,ref);
         if (rpdf_match_name(rpdf_field(item,"/Subtype"),"/Form")) invoke=ref;
         else if (!rpdf_draw_image(p,ref,state->tx-x_min,
                  state->ty-y_min,state->sx,state->sy,state->shear_x,state->shear_y,
                  state->clip,state->alpha,state->blend,pixels,w,h)) goto fail;
      }
      else if (s-token==2 && !memcmp(token,"cm",2) && n==6)
      {
         double a=state->sx, b=state->shear_y, c=state->shear_x, d=state->sy;
         state->tx += a*args[4]+c*args[5];
         state->ty += b*args[4]+d*args[5];
         state->sx=a*args[0]+c*args[1]; state->shear_y=b*args[0]+d*args[1];
         state->shear_x=a*args[2]+c*args[3]; state->sy=b*args[2]+d*args[3];
         if (fabs(state->shear_x)>65536 || fabs(state->shear_y)>65536) goto fail;
         if (fabs(state->sx)>65536 || fabs(state->sy)>65536 ||
             fabs(state->tx)>1000000 || fabs(state->ty)>1000000) goto fail;
      }
      else if (s-token==2 && !memcmp(token,"Tf",2) && n==1 &&
               args[0]>=1 && args[0]<=128)
      {
         const char *font = rpdf_resolve(p,rpdf_field(fonts,resource_name));
         const char *map = rpdf_field(font,"/ToUnicode");
         const char *desc=rpdf_resolve(p,rpdf_field(font,"/FontDescriptor"));
         const char *cff=rpdf_resolve(p,rpdf_field(desc,"/FontFile3"));
         state->embedded_simple=rpdf_serif_substitute(font,NULL,NULL) ||
               (rpdf_standard_sans(font) && !rpdf_field(desc,"/FontFile3") &&
                !rpdf_field(desc,"/FontFile2") && !rpdf_field(desc,"/FontFile")) ||
               (rpdf_match_name(rpdf_field(font,"/Subtype"),"/Type1") &&
               rpdf_match_name(rpdf_field(cff,"/Subtype"),"/Type1C")) ||
               (rpdf_match_name(rpdf_field(font,"/Subtype"),"/TrueType") && rpdf_field(desc,"/FontFile2"));
         state->font = font;
         state->text_size = args[0];
         state->font_stream = 0;
         if (map) rpdf_reference(p,&map,&state->font_stream);
         state->cid_string = rpdf_match_name(rpdf_field(font,"/Encoding"),"/Identity-H") != NULL;
         state->font_size=(int)args[0];
      }
      else if (s-token==2 && !memcmp(token,"Tz",2) && n==1)
         state->text_scale=args[0]/100;
      else if (s-token == 2 && !memcmp(token,"Tr",2) && n == 1)
      {
         if (args[0]<0 || args[0]>3) goto fail;
         state->invisible_text = args[0] == 3;
      }
      else if (s-token == 2 && !memcmp(token,"Ts",2) && n == 1)
         state->rise = args[0];
      else if (s-token == 2 && !memcmp(token,"Tc",2) && n == 1)
         state->char_spacing = args[0];
      else if (s-token == 2 && !memcmp(token,"Tw",2) && n == 1)
         state->word_spacing = args[0];
      else if (s-token == 2 && !memcmp(token,"TL",2) && n == 1)
         state->leading = args[0];
      else if (in_text && s-token == 2 && token[0] == 'T' &&
               (token[1] == 'd' || token[1] == 'D') && n == 2)
      {
         if (fabs(line_x)>100000 || fabs(text_y)>100000) goto fail;
         if (token[1] == 'D')
            state->leading = -args[1];
         line_x += ta*args[0]+tc*args[1];
         line_y += tb*args[0]+td*args[1];
         text_x = line_x;
         text_y=line_y;
      }
      else if (in_text && s-token == 2 && !memcmp(token,"T*",2) && !n)
      {
         if (fabs(text_y)>100000) goto fail;
         text_x = line_x;
         line_x-=tc*state->leading; line_y-=td*state->leading;
         text_x=line_x; text_y=line_y;
      }
      else if (s-token==2 && !memcmp(token,"Tm",2) && n==6)
      {
         line_x=text_x=args[4];
         text_y=args[5];
         ta=args[0]; tb=args[1]; tc=args[2]; td=args[3]; line_y=text_y;
      }
      else if (!n && s-token==2 && !memcmp(token,"CS",2) &&
               !strcmp(resource_name,"/Pattern")) {}
      else if (!n && s-token==3 && !memcmp(token,"SCN",3))
      {
         const char *patterns=rpdf_resolve(p,rpdf_field(resources,"/Pattern"));
         if (!rpdf_radial_pattern(p,rpdf_resolve(p,rpdf_field(patterns,resource_name)),
                  scale,x_min,y_min,&state->gradient)) goto fail;
      }
      else if (!n && s-token==2 && (!memcmp(token,"cs",2) || !memcmp(token,"CS",2)))
      {
         const char *spaces=rpdf_resolve(p,rpdf_field(resources,"/ColorSpace"));
         const char *space=rpdf_resolve(p,rpdf_field(spaces,resource_name));
         if (!space)
         {
            if (!strcmp(resource_name,"/DeviceGray")) space="/DeviceGray";
            else if (!strcmp(resource_name,"/DeviceCMYK")) space="/DeviceCMYK";
            else if (!strcmp(resource_name,"/DeviceRGB")) space="/DeviceRGB";
         }
         {
         unsigned inks[4];
         if (!space || (!rpdf_components(p,space) && !rpdf_process_inks(space,inks) &&
               !(*space=='[' && rpdf_match_name(rpdf_dict_space(space+1),"/Separation")))) goto fail;
         if (*token=='c') state->fill_space=space;
         else state->stroke_space=space;
         }
      }
      else if ((s-token==3 || s-token==2) && n==2 &&
               (!memcmp(token,"scn",s-token) || !memcmp(token,"SCN",s-token)))
      {
         unsigned inks[4],i;
         uint8_t cmyk[4]={0};
         const char *space=*token=='s' ? state->fill_space : state->stroke_space;
         if (rpdf_process_inks(space,inks)!=n) goto fail;
         for (i=0;i<n;i++) cmyk[inks[i]]=(uint8_t)(255*rpdf_fmin(1,rpdf_fmax(0,args[i])));
         if (*token=='s') state->color=rpdf_sample_color(cmyk,4);
         else { state->stroke=rpdf_sample_color(cmyk,4); state->gradient.count=0; }
      }
      else if (((s-token==2 && (!memcmp(token,"sc",2) || !memcmp(token,"SC",2))) || (s-token==3 && (!memcmp(token,"scn",3) || !memcmp(token,"SCN",3)))) && (n==3 || n==1))
      {
         const char *space=*token=='s' ? state->fill_space : state->stroke_space;
         uint32_t color;
         unsigned j;
         for (j=0;j<n;j++) if (args[j]<0 || args[j]>1) goto fail;
         color=n==1 ? (unsigned)(args[0]*255)*0x10101u :
            ((unsigned)(args[0]*255)<<16)|((unsigned)(args[1]*255)<<8)|(unsigned)(args[2]*255);
         if (n==1 && space && *space=='[')
         {
            const char *sep=rpdf_match_name(rpdf_dict_space(space+1),"/Separation");
            if (sep)
            {
               const char *alt=rpdf_skip_value(rpdf_dict_space(sep),0);
               const char *fn;
               unsigned channels,type;
               if (!alt) goto fail;
               alt=rpdf_dict_space(alt); channels=rpdf_components(p,alt);
               fn=rpdf_skip_value(alt,0);
               if (!fn) goto fail;
               if (rpdf_match_name(rpdf_dict_space(sep),"/All") && channels==4)
               {
                  uint8_t sample[4];
                  memset(sample,(int)(args[0]*255),sizeof(sample));
                  color=rpdf_sample_color(sample,4);
               }
               else if (channels==1)
                  color=(unsigned)((1-args[0])*255)*0x10101u;
               else
               {
                  unsigned id;
                  const char *data;
                  char *owned=NULL;
                  size_t len;
                  if (!rpdf_reference(p,&fn,&id) ||
                      !rpdf_uint_field(rpdf_object(p,id),"/FunctionType",&type) || type!=0 ||
                      (channels!=3 && channels!=4) || !rpdf_read_stream(p,id,&data,&len,&owned)) goto fail;
                  if (len<channels) { free(owned); goto fail; }
                  color=rpdf_sample_color((const uint8_t*)data+
                        channels*(size_t)(args[0]*(len/channels-1)+0.5),channels);
                  free(owned);
               }
            }
         }
         if (*token=='s') state->color=color;
         else { state->stroke=color; state->gradient.count=0; }
      }
      else if ((s-token==3 && !memcmp(token,"SCN",3) && (n==1 || n==3)) ||
               (s-token==1 && n==1 && (*token=='J' || *token=='j' || *token=='M' || *token=='i'))) {}
      else if (s-token==1 && *token=='g' && n==1 && args[0]>=0 && args[0]<=1)
         state->color=(unsigned)(args[0]*255)*0x010101u;
      else if (s-token == 2 && !memcmp(token,"rg",2) && n==3)
      {
         if (args[0]<0 || args[0]>1 || args[1]<0 || args[1]>1 || args[2]<0 || args[2]>1) goto fail;
         state->color = ((unsigned)(args[0]*255)<<16) | ((unsigned)(args[1]*255)<<8) | (unsigned)(args[2]*255);
      }
      else if (n==4 && ((s-token==1 && (*token=='k' || *token=='K')) || (((s-token==2 && (!memcmp(token,"sc",2) || !memcmp(token,"SC",2))) || (s-token==3 && (!memcmp(token,"scn",3) || !memcmp(token,"SCN",3)))))))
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
         if (*token=='K' || *token=='S') { state->stroke=rgb; state->gradient.count=0; }
         else state->color=rgb;
      }
      else if ((s-token==2 && !memcmp(token,"re",2) && n==4) ||
               (s-token==1 && (((*token=='m' || *token=='l') && n==2) ||
                 (*token=='c' && n==6) || ((*token=='v' || *token=='y') && n==4))))
      {
         struct rpdf_point pts[4];
         unsigned i, count=n/2;
         int rect=s-token==2;
         if (rect) count=4;
         for (i=0;i<count;i++)
         {
            double x=rect ? args[0]+((i==1 || i==2) ? args[2] : 0) : args[2*i];
            double y=rect ? args[1]+(i>=2 ? args[3] : 0) : args[2*i+1];
            pts[i].x=state->tx+state->sx*x+state->shear_x*y-x_min;
            pts[i].y=state->ty+state->shear_y*x+state->sy*y-y_min;
         }
         if (rect || *token=='m')
         {
            if (path.active && (path.current.x!=path.start.x || path.current.y!=path.start.y))
            {
               if (!rpdf_edge_to(&path,path.start)) goto fail;
               path.edges[path.count-1].implicit=1;
            }
            path.active=1; path.start=path.current=pts[0];
            if (rect && (!rpdf_edge_to(&path,pts[1]) || !rpdf_edge_to(&path,pts[2]) ||
                    !rpdf_edge_to(&path,pts[3]) || !rpdf_edge_to(&path,pts[0]))) goto fail;
         }
         else if (*token=='l') { if (!rpdf_edge_to(&path,pts[0])) goto fail; }
         else if (!rpdf_cubic(&path,*token=='v' ? path.current : pts[0],
                   *token=='c' || *token=='y' ? pts[1] : pts[0],pts[count-1],0)) goto fail;
      }
      else if (s-token==1 && *token=='h' && !n)
      { if (path.active && !rpdf_edge_to(&path,path.start)) goto fail; }
      else if (!n && (*token=='W') && (s-token==1 || (s-token==2 && token[1]=='*')))
         pending_clip=s-token==2 ? 2 : 1;
      else if (!n && ((s-token==1 && strchr("nfFSBsb",*token)) ||
               (s-token==2 && strchr("fBb",*token) && token[1]=='*')))
      {
         if (*token!='S' && path.active && !rpdf_edge_to(&path,path.start)) goto fail;
         if (strchr("fFBb",*token) && !rpdf_fill_path(&path,state->clip,pixels,w,h,state->color,
                  state->alpha,state->blend,s-token==2)) goto fail;
         if (strchr("SsBb",*token))
            rpdf_stroke_path(&path,state->clip,pixels,w,h,state->stroke,
                  state->line_width*hypot(state->sx,state->shear_y),state->alpha,state->blend,&state->gradient);
         if (pending_clip && !rpdf_intersect_clip(&path,&state->clip,pending_clip==2,&clip_head)) goto fail;
         pending_clip=0; path.count=0; path.active=0;
      }
      else if (s-token==1 && *token=='w' && n==1) state->line_width=fabs(args[0]);
      else if (s-token==1 && *token=='G' && n==1 && args[0]>=0 && args[0]<=1)
      { state->gradient.count=0; state->stroke=(unsigned)(args[0]*255)*0x10101u; }
      else if (s-token==2 && !memcmp(token,"RG",2) && n==3)
      {
         unsigned i;
         for (i=0;i<3;i++) if (args[i]<0 || args[i]>1) goto fail;
         state->gradient.count=0;
         state->stroke=((unsigned)(args[0]*255)<<16)|((unsigned)(args[1]*255)<<8)|(unsigned)(args[2]*255);
      }
      else if (!n && s-token==2 && !memcmp(token,"gs",2))
      {
         const char *states=rpdf_resolve(p,rpdf_field(resources,"/ExtGState"));
         const char *gs=rpdf_resolve(p,rpdf_field(states,resource_name));
         const char *ca=rpdf_field(gs,"/ca"), *bm=rpdf_field(gs,"/BM");
         double alpha;
         if (ca && rpdf_coordinate(&ca,&alpha) && alpha>=0 && alpha<=1)
            state->alpha=(unsigned)(alpha*255+0.5);
         {
            const char *sm=rpdf_field(gs,"/SMask");
            if (rpdf_match_name(sm,"/None")) state->mask=NULL;
            else if (sm)
            {
               const char *mask=rpdf_resolve(p,sm);
               if (!rpdf_match_name(rpdf_field(mask,"/S"),"/Luminosity") ||
                   !(invoke=rpdf_field(mask,"/G"))) goto fail;
               making_mask=1;
            }
         }
         if (bm) state->blend=rpdf_match_name(bm,"/Multiply") ? 1 :
               rpdf_match_name(bm,"/HardLight") ? 2 : 0;
      }
      else
      {
         const char *after = token;
         double value;
         const char *op=rpdf_content_space(s,end);
         int rect_height=n==3 && end-op>=2 && !memcmp(op,"re",2) && rpdf_delimiter(op[2]);
         if (n == 6 || !rpdf_coordinate_limit(&after, &value,rect_height ? 1000000 : 100000) || after != s)
            goto fail;
         args[n++]=value;
         continue;
      }
      if (invoke)
      {
         const char *ref=invoke,*item=rpdf_resolve(p,ref);
            unsigned id;
            struct rpdf_form_frame *frame;
            const char *local=rpdf_resolve(p,rpdf_field(item,"/Resources"));
            if (form_count==16 || ++calls>4096 || !rpdf_reference(p,&ref,&id)) goto fail;
            if (!forms && !(forms=(struct rpdf_form_frame*)malloc(16*sizeof(*forms)))) goto fail;
            frame=&forms[form_count];
            frame->parent_pixels=NULL;
            frame->making_mask=making_mask;
            frame->end=end; frame->resume=s; frame->state=*state;
            frame->resources=resources; frame->fonts=fonts; frame->floor=saved_count;
            if (!rpdf_read_stream(p,id,&s,&length,&frame->owned)) goto fail;
            form_count++;
            if (making_mask || state->mask)
            {
               uint32_t *layer;
               if (making_mask && (mask_count==16 || (size_t)(mask_count+1)*w*h>32*1024*1024)) goto fail;
               layer=(uint32_t*)calloc((size_t)w*h,sizeof(*layer));
               if (!layer) goto fail;
               if (making_mask) masks[mask_count++]=layer;
               else memcpy(layer,pixels,(size_t)w*h*sizeof(*layer));
               frame->parent_pixels=pixels;
               pixels=layer;
               state->mask=NULL;
            }
            end=s+length;
            if (local) { resources=local; fonts=rpdf_resolve(p,rpdf_field(local,"/Font")); }
         invoke=NULL; making_mask=0;
      }
      n=0;
   }
   }
   /* Page graphics state is discarded here, including unmatched saves. */
   if (n) goto fail;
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
   while (mask_count) free(masks[--mask_count]);
   rpdf_release_clips(&clip_head,NULL);
   free(state);
   free(tables);
   free(forms);
   free(saved);
   free(path.edges);
   free(decoded);
   return pixels;
fail:
   while (form_count)
   {
      struct rpdf_form_frame *frame=&forms[--form_count];
      free(frame->owned);
      if (frame->parent_pixels)
      {
         if (!frame->making_mask) free(pixels);
         pixels=frame->parent_pixels;
      }
   }
   while (map_count) rpdf_free_font(maps[--map_count]);
   while (mask_count) free(masks[--mask_count]);
   rpdf_release_clips(&clip_head,NULL);
   free(state);
   free(tables);
   free(forms);
   free(saved);
   free(path.edges);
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
