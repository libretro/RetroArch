/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2026 - The RetroArch team
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with RetroArch.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "gfx_thumbnail_match.h"

#define GTM_NONE     ((size_t)-1)
#define GTM_COUNT(a) (sizeof(a) / sizeof((a)[0]))

enum gtm_kind
{
   GTM_SEP = 0,
   GTM_SKIP,
   GTM_LETTERS,
   GTM_FRACTION
};

struct gtm_out
{
   char *s;
   size_t len;
   size_t size;
};

/* U+00C0..U+017F as one ASCII letter; ' ' is punctuation, '*' two letters */
static const char gtm_latin[] =
   "aaaaaa*ceeeeiiii"
   "dnooooo ouuuuy**"
   "aaaaaa*ceeeeiiii"
   "dnooooo ouuuuy*y"
   "aaaaaaccccccccdd"
   "ddeeeeeeeeeegggg"
   "gggghhhhiiiiiiii"
   "ii**jjkkklllllll"
   "lllnnnnnnnnnoooo"
   "oo**rrrrrrssssss"
   "ssttttttuuuuuuuu"
   "uuuuwwyyyzzzzzzs";

static const char *gtm_latin_pair(unsigned cp)
{
   switch (cp)
   {
      case 0xC6:
      case 0xE6:
         return "ae";
      case 0xDE:
      case 0xFE:
         return "th";
      case 0xDF:
         return "ss";
      case 0x132:
      case 0x133:
         return "ij";
      default:
         break;
   }
   return "oe";
}

static enum gtm_kind gtm_char(const unsigned char *s, const unsigned char *e,
      char *out, size_t *out_len, size_t *adv)
{
   unsigned c = s[0];
   *adv       = 1;
   *out_len   = 0;
   if (c < 0x80)
   {
      if (c >= 'A' && c <= 'Z')
         c += 'a' - 'A';
      if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))
      {
         out[0]   = (char)c;
         *out_len = 1;
         return GTM_LETTERS;
      }
      return (c == '\'') ? GTM_SKIP : GTM_SEP;
   }
   if (c >= 0xC2 && c <= 0xC5 && s + 1 < e && (s[1] & 0xC0) == 0x80)
   {
      unsigned cp = ((c & 0x1F) << 6) | (s[1] & 0x3F);
      char m;
      *adv = 2;
      if (cp >= 0xBC && cp <= 0xBE)
      {
         out[0]   = (cp == 0xBE) ? '3' : '1';
         out[1]   = (cp == 0xBD) ? '2' : '4';
         *out_len = 2;
         return GTM_FRACTION;
      }
      if (cp == 0xB2 || cp == 0xB3 || cp == 0xB9)
      {
         out[0]   = (cp == 0xB9) ? '1' : (cp == 0xB2) ? '2' : '3';
         *out_len = 1;
         return GTM_LETTERS;
      }
      if (cp < 0xC0)
         return GTM_SEP;
      m = gtm_latin[cp - 0xC0];
      if (m == ' ')
         return GTM_SEP;
      if (m == '*')
      {
         const char *pair = gtm_latin_pair(cp);
         out[0]   = pair[0];
         out[1]   = pair[1];
         *out_len = 2;
      }
      else
      {
         out[0]   = m;
         *out_len = 1;
      }
      return GTM_LETTERS;
   }
   if (c == 0xE2 && e - s > 2 && s[1] == 0x80)
   {
      unsigned d = s[2];
      if (d == 0x98 || d == 0x99)
      {
         *adv = 3;
         return GTM_SKIP;
      }
      if ((d >= 0x90 && d <= 0x95) || d == 0x9C || d == 0x9D)
      {
         *adv = 3;
         return GTM_SEP;
      }
   }
   out[0]   = (char)c;
   *out_len = 1;
   return GTM_LETTERS;
}

static void gtm_put(struct gtm_out *o, const char *s, size_t n)
{
   size_t room = o->size - 1 - o->len;
   if (n > room)
      n = room;
   memcpy(o->s + o->len, s, n);
   o->len       += n;
   o->s[o->len]  = '\0';
}

/* Unspaced, a space still parts two numbers: "1 & 2" is not "12". */
static void gtm_space(struct gtm_out *o, char c, bool spaced)
{
   if (o->len && (spaced || (c >= '0' && c <= '9'
         && o->s[o->len - 1] >= '0' && o->s[o->len - 1] <= '9')))
      gtm_put(o, " ", 1);
}

/* Appends the next word of [*p, e) to o, after gtm_space. In a title,
 * "][" is the word "ii" (Apple II style).
 * Returns the word's offset in o, GTM_NONE at the end. */
static size_t gtm_token(struct gtm_out *o, const unsigned char **p,
      const unsigned char *e, bool spaced, bool title)
{
   const unsigned char *s = *p;
   size_t at              = GTM_NONE;
   while (s < e)
   {
      char buf[2];
      size_t n, adv;
      enum gtm_kind kind;
      if (title && e - s > 1 && s[0] == ']' && s[1] == '[')
      {
         if (at == GTM_NONE)
         {
            gtm_space(o, 'i', spaced);
            at = o->len;
            gtm_put(o, "ii", 2);
            s += 2;
         }
         break;
      }
      kind = gtm_char(s, e, buf, &n, &adv);
      if ((kind == GTM_SEP || kind == GTM_FRACTION) && at != GTM_NONE)
         break;
      if (kind == GTM_LETTERS || kind == GTM_FRACTION)
      {
         if (at == GTM_NONE)
         {
            gtm_space(o, buf[0], spaced);
            at = o->len;
         }
         if (kind == GTM_FRACTION)
         {
            gtm_put(o, buf, 1);
            gtm_put(o, " ", 1);
            gtm_put(o, buf + 1, 1);
         }
         else
            gtm_put(o, buf, n);
      }
      s += adv;
      if (kind == GTM_FRACTION)
         break;
   }
   *p = s;
   return at;
}

static bool gtm_equal_nocase(const char *a, const char *b, size_t n)
{
   size_t i;
   for (i = 0; i < n; i++)
   {
      unsigned x = (unsigned char)a[i];
      unsigned y = (unsigned char)b[i];
      if (x >= 'A' && x <= 'Z')
         x += 'a' - 'A';
      if (y >= 'A' && y <= 'Z')
         y += 'a' - 'A';
      if (x != y)
         return false;
   }
   return true;
}

/* Start of the next " - ", ": " or "_ " in [s, e), else e.
 * " _ " is a thumbnail's " & ", not its ": ". */
static const char *gtm_segment_end(const char *s, const char *e, size_t *sep)
{
   const char *p;
   for (p = s; p < e; p++)
   {
      if (e - p > 2 && p[0] == ' ' && p[1] == '-' && p[2] == ' ')
      {
         *sep = 3;
         return p;
      }
      if (     e - p > 1 && p[1] == ' '
            && (p[0] == ':' || (p[0] == '_' && (p == s || p[-1] != ' '))))
      {
         *sep = 2;
         return p;
      }
   }
   *sep = 0;
   return e;
}

/* "Legend of Zelda, The": the article, with *cut at the comma. */
static const char *gtm_article(const char *s, const char *e, const char **cut)
{
   static const char articles[][4] = { "the", "an", "a" };
   static const uint8_t lengths[] = { 3, 2, 1 };
   size_t i;
   for (i = 0; i < GTM_COUNT(articles); i++)
   {
      size_t n = lengths[i];
      const char *c;
      if ((size_t)(e - s) <= n + 2)
         continue;
      c = e - n - 2;
      if (c[0] == ',' && c[1] == ' ' && gtm_equal_nocase(c + 2, articles[i], n))
      {
         *cut = c;
         return articles[i];
      }
   }
   return NULL;
}

static bool gtm_is_dropped(const char *s, size_t n)
{
   return (n == 1 && s[0] == 'a')
      || (n == 2 && !memcmp(s, "an", 2))
      || (n == 3 && (!memcmp(s, "the", 3) || !memcmp(s, "and", 3)));
}

struct gtm_code
{
   const char *name;
   uint32_t bits;
   unsigned len;
};

#define GTM_CODE(name, bits) { name, bits, sizeof(name) - 1 }

static const char *gtm_roman(const char *s, size_t n)
{
   static const struct gtm_code romans[] = {
      GTM_CODE("ii", 2), GTM_CODE("iii", 3), GTM_CODE("iv", 4),
      GTM_CODE("vi", 6), GTM_CODE("vii", 7), GTM_CODE("viii", 8),
      GTM_CODE("ix", 9), GTM_CODE("xi", 11), GTM_CODE("xii", 12),
      GTM_CODE("xiii", 13), GTM_CODE("xiv", 14), GTM_CODE("xv", 15),
      GTM_CODE("xvi", 16), GTM_CODE("xvii", 17), GTM_CODE("xviii", 18),
      GTM_CODE("xix", 19), GTM_CODE("xx", 20) };
   static const char *const numbers[] = {
      "", "", "2", "3", "4", "", "6", "7", "8", "9", "",
      "11", "12", "13", "14", "15", "16", "17", "18", "19", "20" };
   size_t i;
   if (n < 2 || n > 5 || (s[0] != 'i' && s[0] != 'v' && s[0] != 'x'))
      return NULL;
   for (i = 0; i < GTM_COUNT(romans); i++)
      if (romans[i].len == n && !memcmp(romans[i].name, s, n))
         return numbers[romans[i].bits];
   return NULL;
}

/* Loose: spaces only between numbers, no articles or "and",
 * II-XX as digits at the end. */
static void gtm_fold_segment(struct gtm_out *o, const char *s, const char *e,
      bool loose, bool title)
{
   const unsigned char *p   = (const unsigned char*)s;
   const unsigned char *end = (const unsigned char*)e;
   size_t last              = GTM_NONE;
   size_t at;
   while ((at = gtm_token(o, &p, end, !loose, title)) != GTM_NONE)
   {
      if (loose && gtm_is_dropped(o->s + at, o->len - at))
      {
         o->len       = at;
         o->s[o->len] = '\0';
         continue;
      }
      last = at;
   }
   if (loose && last != GTM_NONE)
   {
      const char *num = gtm_roman(o->s + last, o->len - last);
      if (num)
      {
         o->len       = last;
         o->s[o->len] = '\0';
         gtm_space(o, num[0], false);
         gtm_put(o, num, strlen(num));
      }
   }
}

static void gtm_fold_title(struct gtm_out *o, const char *s, const char *e,
      bool loose)
{
   size_t sep;
   const char *seg_end = gtm_segment_end(s, e, &sep);
   const char *cut     = seg_end;
   const char *article = gtm_article(s, seg_end, &cut);
   if (article && !loose)
      gtm_put(o, article, (size_t)(seg_end - cut) - 2);
   gtm_fold_segment(o, s, cut, loose, true);
   while (seg_end < e)
   {
      s       = seg_end + sep;
      seg_end = gtm_segment_end(s, e, &sep);
      gtm_fold_segment(o, s, seg_end, loose, true);
   }
}

/* The title ends at the first " (" or " [". */
static const char *gtm_title_end(const char *s, const char *e)
{
   const char *p;
   for (p = s; e - p > 2; p++)
      if (p[1] == ' ' && (p[2] == '(' || p[2] == '['))
         return p + 1;
   return e;
}

static size_t gtm_fold_name(struct gtm_out *o, const char *s,
      const char *tags, const char *e)
{
   size_t tlen;
   gtm_fold_title(o, s, tags, false);
   tlen = o->len;
   if (tags != e)
      gtm_fold_segment(o, tags, e, false, false);
   return tlen;
}

size_t gfx_thumbnail_match_fold(const char *in, char *out, size_t len)
{
   struct gtm_out o;
   const char *end;
   if (!out || !len)
      return 0;
   out[0] = '\0';
   if (!in)
      return 0;
   o.s    = out;
   o.len  = 0;
   o.size = len;
   end = in + strlen(in);
   gtm_fold_name(&o, in, gtm_title_end(in, end), end);
   return o.len;
}

#define GTM_NAME_MAX   1024
#define GTM_MAX_TAGS   16
#define GTM_POOL_FIRST 4096
#define GTM_POOL_BLOCK 65536

#define GTM_STORE  0x01
#define GTM_NOTAGS 0x02
#define GTM_WEST   0x04
#define GTM_EAST   0x08
#define GTM_TAPE   0x10
#define GTM_EURO   0x20
#define GTM_GROUP  0x40

#define GTM_USA    0x00000001UL
#define GTM_EUROPE 0x00000002UL
#define GTM_JAPAN  0x00000004UL
#define GTM_WORLD  0x00000008UL
#define GTM_OTHER  0x80000000UL
/* Japan, Asia, China, Hong Kong, Korea, Taiwan */
#define GTM_EAST_BITS 0x00022914UL
/* European countries, France to Poland; not Europe itself */
#define GTM_EURO_BITS 0x0FDDD600UL

enum gtm_tier
{
   GTM_T0 = 0,
   GTM_T2,
   GTM_T2B,
   GTM_T3,
   GTM_T3B
};

#if defined(UINTPTR_MAX) && UINTPTR_MAX > 0xffffffffU
#define GTM_CACHE_STEM_HASH
#endif

struct gtm_rec
{
   const char *name;
   const char *key;   /* T2 fold; the title key is its first tlen bytes */
   /* Byte offsets from key, including suffixes shared with it. */
   uint16_t loose_offset;
   uint16_t ident_offset;
   uint32_t region;
   uint16_t stem_len;
   uint16_t tlen;
   uint16_t ltlen;
   uint16_t rev;
   uint8_t disc;
   uint8_t ext_types; /* extension rank, low nibble; type mask, high */
   uint8_t flags;
   uint8_t ntags;
#ifdef GTM_CACHE_STEM_HASH
   /* Uses the four bytes of tail padding on 64-bit targets. */
   uint32_t stem_hash;
#endif
};

#define GTM_LOOSE(r) ((r)->key + (r)->loose_offset)
#define GTM_IDENT(r) ((r)->key + (r)->ident_offset)
#define GTM_EXT(r)   ((unsigned)((r)->ext_types & 0x0F))
#define GTM_TYPES(r) ((unsigned)((r)->ext_types >> 4))

struct gtm_pool
{
   struct gtm_pool *next;
};

/* Both fields are bounded by the 2 KiB tag buffer. */
struct gtm_tag
{
   uint16_t offset;
   uint16_t len;
};

struct gtm_parse
{
   /* Query only. Borrowed until the next reset, or points to stem. */
   const char *query_stem;
   /* Folded lengths are bounded by the fixed buffers below. */
   uint16_t key_len;
   uint16_t loose_len;
   uint16_t ident_len;
   uint16_t tlen;
   uint16_t ltlen;
   uint16_t tag_len;
   struct gtm_tag tags[GTM_MAX_TAGS];
   uint32_t region;
   unsigned rev;
   unsigned disc;
   unsigned ntags;
   uint8_t nident; /* At most GTM_MAX_TAGS (16). */
   bool reordered;
   unsigned flags;
   char key[GTM_NAME_MAX + 8];
   char loose[GTM_NAME_MAX + 8];
   char ident[GTM_NAME_MAX * 2];
   char tagbuf[GTM_NAME_MAX * 2];
};

/* Candidates already have a filename. Only queries need scrub storage. */
struct gtm_query_slot
{
   struct gtm_parse parsed;
   char stem[GTM_NAME_MAX];
};

/* The region an entry is kept to; src is the name it came from. */
struct gtm_want
{
   const char *src;
   size_t len;
   uint32_t region;
   unsigned flags;
};

struct gfx_thumbnail_match_index
{
   struct gtm_rec *recs;
   const struct gtm_rec **by_loose;
   struct gtm_pool *pool;
   uint32_t pool_used;
   uint32_t pool_capacity;
   struct gtm_parse *parse; /* first supported name until finalize begins */
   void *scratch;
   uint32_t *names; /* record + 1 by name hash, until finalize */
   /* Only multi-record indexes sort, after moving the first record. */
   union
   {
      struct gtm_rec first;
      gfx_thumbnail_match_sort_t sort;
   } work;
   size_t count;
   size_t cap;
   size_t names_cap;
   union
   {
      uint32_t first_names[2]; /* Half-full table until a second name arrives */
      size_t filled; /* by_loose entries set during multi-record sorting */
      const struct gtm_rec *single; /* Inline loose order for one record */
   } order;
   unsigned types; /* the types any record has */
   bool finalized;
   bool sorting; /* The ordered scan may not need scratch. */
   bool owns_loose;
   bool distinct_loose; /* At least one title differs after loose folding. */
   bool borrowed_scratch;
   uint8_t inline_used;
   char inline_text[64]; /* Stable across record growth and sorting. */
};


static const struct gtm_code gtm_regions[] = {
   GTM_CODE("USA", 0x00000001UL), GTM_CODE("Europe", 0x00000002UL),
   GTM_CODE("Japan", 0x00000004UL), GTM_CODE("World", 0x00000008UL),
   GTM_CODE("Asia", 0x00000010UL), GTM_CODE("Australia", 0x00000020UL),
   GTM_CODE("Brazil", 0x00000040UL), GTM_CODE("Canada", 0x00000080UL),
   GTM_CODE("China", 0x00000100UL), GTM_CODE("France", 0x00000200UL),
   GTM_CODE("Germany", 0x00000400UL), GTM_CODE("Hong Kong", 0x00000800UL),
   GTM_CODE("Italy", 0x00001000UL), GTM_CODE("Korea", 0x00002000UL),
   GTM_CODE("Netherlands", 0x00004000UL), GTM_CODE("Spain", 0x00008000UL),
   GTM_CODE("Sweden", 0x00010000UL), GTM_CODE("Taiwan", 0x00020000UL),
   GTM_CODE("UK", 0x00040000UL), GTM_CODE("Russia", 0x00080000UL),
   GTM_CODE("Scandinavia", 0x00100000UL), GTM_CODE("Latin America", 0x00200000UL),
   GTM_CODE("Greece", 0x00400000UL), GTM_CODE("Denmark", 0x00800000UL),
   GTM_CODE("Finland", 0x01000000UL), GTM_CODE("Norway", 0x02000000UL),
   GTM_CODE("Portugal", 0x04000000UL), GTM_CODE("Poland", 0x08000000UL),
   GTM_CODE("Mexico", 0x10000000UL), GTM_CODE("Argentina", 0x20000000UL),
   GTM_CODE("India", 0x40000000UL), GTM_CODE("Austria", GTM_OTHER),
   GTM_CODE("Belgium", GTM_OTHER),    GTM_CODE("Croatia", GTM_OTHER),
   GTM_CODE("Czech", GTM_OTHER),    GTM_CODE("Hungary", GTM_OTHER),
   GTM_CODE("Ireland", GTM_OTHER),    GTM_CODE("Israel", GTM_OTHER),
   GTM_CODE("New Zealand", GTM_OTHER),    GTM_CODE("Slovakia", GTM_OTHER),
   GTM_CODE("Switzerland", GTM_OTHER),    GTM_CODE("Turkey", GTM_OTHER),
   GTM_CODE("Ukraine", GTM_OTHER),    GTM_CODE("South Africa", GTM_OTHER),
   GTM_CODE("Chile", GTM_OTHER),    GTM_CODE("Colombia", GTM_OTHER),
   GTM_CODE("Peru", GTM_OTHER),    GTM_CODE("Thailand", GTM_OTHER),
   GTM_CODE("Singapore", GTM_OTHER),    GTM_CODE("Malaysia", GTM_OTHER),
   GTM_CODE("Indonesia", GTM_OTHER),    GTM_CODE("Philippines", GTM_OTHER),
   GTM_CODE("Vietnam", GTM_OTHER),    GTM_CODE("Iceland", GTM_OTHER),
   GTM_CODE("Estonia", GTM_OTHER),    GTM_CODE("Latvia", GTM_OTHER),
   GTM_CODE("Lithuania", GTM_OTHER),    GTM_CODE("Romania", GTM_OTHER),
   GTM_CODE("Bulgaria", GTM_OTHER),    GTM_CODE("Serbia", GTM_OTHER),
   GTM_CODE("Slovenia", GTM_OTHER),    GTM_CODE("United Arab Emirates", GTM_OTHER),
   GTM_CODE("Saudi Arabia", GTM_OTHER),    GTM_CODE("Unknown", GTM_OTHER)
};

/* The GTM_OTHER codes of the Japan/Asia family */
static const struct gtm_code gtm_other_east[] = {
   GTM_CODE("Thailand", GTM_EAST), GTM_CODE("Singapore", GTM_EAST),
   GTM_CODE("Malaysia", GTM_EAST), GTM_CODE("Indonesia", GTM_EAST),
   GTM_CODE("Philippines", GTM_EAST), GTM_CODE("Vietnam", GTM_EAST)
};

/* The GTM_OTHER codes of European countries */
static const struct gtm_code gtm_other_euro[] = {
   GTM_CODE("Austria", GTM_EURO), GTM_CODE("Belgium", GTM_EURO),
   GTM_CODE("Croatia", GTM_EURO), GTM_CODE("Czech", GTM_EURO),
   GTM_CODE("Hungary", GTM_EURO), GTM_CODE("Ireland", GTM_EURO),
   GTM_CODE("Slovakia", GTM_EURO), GTM_CODE("Switzerland", GTM_EURO),
   GTM_CODE("Ukraine", GTM_EURO), GTM_CODE("Iceland", GTM_EURO),
   GTM_CODE("Estonia", GTM_EURO), GTM_CODE("Latvia", GTM_EURO),
   GTM_CODE("Lithuania", GTM_EURO), GTM_CODE("Romania", GTM_EURO),
   GTM_CODE("Bulgaria", GTM_EURO), GTM_CODE("Serbia", GTM_EURO),
   GTM_CODE("Slovenia", GTM_EURO)
};

/* TOSEC country codes, '-'-joined */
static const struct gtm_code gtm_tosec[] = {
   GTM_CODE("US", 0x00000001UL), GTM_CODE("EU", 0x00000002UL), GTM_CODE("JP", 0x00000004UL),
   GTM_CODE("AS", 0x00000010UL), GTM_CODE("AU", 0x00000020UL), GTM_CODE("BR", 0x00000040UL),
   GTM_CODE("CA", 0x00000080UL), GTM_CODE("CN", 0x00000100UL), GTM_CODE("FR", 0x00000200UL),
   GTM_CODE("DE", 0x00000400UL), GTM_CODE("HK", 0x00000800UL), GTM_CODE("IT", 0x00001000UL),
   GTM_CODE("KR", 0x00002000UL), GTM_CODE("NL", 0x00004000UL), GTM_CODE("ES", 0x00008000UL),
   GTM_CODE("SE", 0x00010000UL), GTM_CODE("TW", 0x00020000UL), GTM_CODE("GB", 0x00040000UL),
   GTM_CODE("RU", 0x00080000UL), GTM_CODE("GR", 0x00400000UL), GTM_CODE("DK", 0x00800000UL),
   GTM_CODE("FI", 0x01000000UL), GTM_CODE("NO", 0x02000000UL), GTM_CODE("PT", 0x04000000UL),
   GTM_CODE("PL", 0x08000000UL)
};

/* GoodTools region codes */
static const struct gtm_code gtm_goodtools[] = {
   GTM_CODE("U", 0x00000001UL), GTM_CODE("E", 0x00000002UL), GTM_CODE("J", 0x00000004UL),
   GTM_CODE("W", 0x00000008UL), GTM_CODE("UE", 0x00000003UL), GTM_CODE("JU", 0x00000005UL),
   GTM_CODE("JE", 0x00000006UL), GTM_CODE("JUE", 0x00000007UL), GTM_CODE("A", 0x00000020UL),
   GTM_CODE("B", 0x00000040UL), GTM_CODE("C", 0x00000100UL), GTM_CODE("F", 0x00000200UL),
   GTM_CODE("G", 0x00000400UL), GTM_CODE("I", 0x00001000UL), GTM_CODE("K", 0x00002000UL),
   GTM_CODE("H", 0x00004000UL), GTM_CODE("S", 0x00008000UL)
};

/* The GoodTools codes typed in lowercase: "(i)" is a numeral, "(h)" a hack */
static const struct gtm_code gtm_goodtools_lower[] = {
   GTM_CODE("U", 0x00000001UL), GTM_CODE("E", 0x00000002UL), GTM_CODE("J", 0x00000004UL),
   GTM_CODE("W", 0x00000008UL), GTM_CODE("UE", 0x00000003UL), GTM_CODE("JU", 0x00000005UL),
   GTM_CODE("JE", 0x00000006UL), GTM_CODE("JUE", 0x00000007UL)
};

#define GTM_EXT_ENTRY(s) { s, sizeof(s) - 1 }
static const struct
{
   char suffix[6];
   uint8_t len;
} gtm_exts[] = {
   GTM_EXT_ENTRY(".png"), GTM_EXT_ENTRY(".jpg"), GTM_EXT_ENTRY(".jpeg"),
   GTM_EXT_ENTRY(".bmp"), GTM_EXT_ENTRY(".tga"),
#ifdef HAVE_RWEBP
   GTM_EXT_ENTRY(".webp"),
#endif
#ifdef HAVE_RWEBM
   GTM_EXT_ENTRY(".webm"), GTM_EXT_ENTRY(".mkv"),
#endif
#ifdef HAVE_RMP4
   GTM_EXT_ENTRY(".mp4"),
#endif
   { "", 0 }
};
#undef GTM_EXT_ENTRY

static bool gtm_same(const char *a, const char *b, size_t n, bool nocase)
{
   return nocase ? gtm_equal_nocase(a, b, n) : !memcmp(a, b, n);
}

static uint32_t gtm_code_bits(const struct gtm_code *t, size_t count,
      const char *s, size_t n, bool nocase)
{
   size_t i;
   for (i = 0; i < count; i++)
      if (t[i].len == n && gtm_same(t[i].name, s, n, nocase))
         return t[i].bits;
   return 0;
}

/* One code's region families: World is in both, Unknown in neither.
 * A European country also gets GTM_EURO. */
static unsigned gtm_family(uint32_t bits, const char *s, size_t n,
      bool nocase)
{
   if (bits == GTM_OTHER)
   {
      if (n == 7 && gtm_same(s, "Unknown", 7, nocase))
         return 0;
      if (gtm_code_bits(gtm_other_east, GTM_COUNT(gtm_other_east), s, n,
            nocase))
         return GTM_EAST;
      if (gtm_code_bits(gtm_other_euro, GTM_COUNT(gtm_other_euro), s, n,
            nocase))
         return GTM_WEST | GTM_EURO;
      return GTM_WEST;
   }
   return ((bits & (GTM_EAST_BITS | GTM_WORLD)) ? GTM_EAST : 0)
      | ((bits & ~GTM_EAST_BITS) ? GTM_WEST : 0)
      | ((bits & GTM_EURO_BITS) ? GTM_EURO : 0);
}

/* Every sep-separated element of [c, c + n) is in t, else 0.
 * *fam gets their families. */
static uint32_t gtm_code_list(const struct gtm_code *t, size_t count,
      const char *c, size_t n, char sep, unsigned *fam, bool nocase)
{
   const char *e = c + n;
   uint32_t mask = 0;
   unsigned f    = 0;
   while (c < e)
   {
      const char *q = c;
      uint32_t bits;
      while (q < e && *q != sep)
         q++;
      if (!(bits = gtm_code_bits(t, count, c, (size_t)(q - c), nocase)))
         return 0;
      mask |= bits;
      f    |= gtm_family(bits, c, (size_t)(q - c), nocase);
      c     = q;
      if (c < e)
      {
         c++;
         if (sep == ',' && c < e && *c == ' ')
            c++;
      }
   }
   *fam = f;
   return mask;
}

static uint32_t gtm_region(const char *c, size_t n, unsigned *fam,
      bool nocase)
{
   uint32_t mask = gtm_code_list(gtm_regions, GTM_COUNT(gtm_regions), c, n,
         ',', fam, nocase);
   /* TOSEC writes countries in uppercase; lowercase is a language */
   if (!mask && !nocase)
      mask = gtm_code_list(gtm_tosec, GTM_COUNT(gtm_tosec), c, n, '-', fam,
            false);
   if (!mask)
   {
      mask = nocase
         ? gtm_code_bits(gtm_goodtools_lower, GTM_COUNT(gtm_goodtools_lower),
               c, n, true)
         : gtm_code_bits(gtm_goodtools, GTM_COUNT(gtm_goodtools), c, n,
               false);
      *fam = gtm_family(mask, c, n, nocase);
   }
   return mask;
}

static size_t gtm_span_digits(const char *s, size_t n)
{
   size_t i = 0;
   while (i < n && s[i] >= '0' && s[i] <= '9')
      i++;
   return i;
}

static bool gtm_digits(const char *s, size_t n)
{
   return n && gtm_span_digits(s, n) == n;
}

static unsigned gtm_number(const char *s, size_t n)
{
   unsigned v = 0;
   size_t i;
   for (i = 0; i < n && v < 6000; i++)
      v = v * 10 + (unsigned)(s[i] - '0');
   return v;
}

static bool gtm_has_prefix(const char *c, size_t n, const char *p,
      size_t k, bool nocase)
{
   return n >= k && gtm_same(c, p, k, nocase);
}

static bool gtm_has_suffix(const char *c, size_t n, const char *p,
      size_t k, bool nocase)
{
   return n >= k && gtm_same(c + n - k, p, k, nocase);
}

static bool gtm_contains(const char *c, size_t n, const char *p,
      size_t k, bool nocase)
{
   size_t i;
   for (i = 0; i + k <= n; i++)
      if (gtm_same(c + i, p, k, nocase))
         return true;
   return false;
}

/* The literal's length is known where it is written */
#define GTM_HAS_PREFIX(c, n, lit, nocase) \
   gtm_has_prefix(c, n, lit, sizeof(lit) - 1, nocase)
#define GTM_HAS_SUFFIX(c, n, lit, nocase) \
   gtm_has_suffix(c, n, lit, sizeof(lit) - 1, nocase)
#define GTM_CONTAINS(c, n, lit, nocase) \
   gtm_contains(c, n, lit, sizeof(lit) - 1, nocase)

/* A is 1 */
static unsigned gtm_letter(char c, bool nocase)
{
   if (c >= 'A' && c <= 'Z')
      return (unsigned)(c - 'A' + 1);
   if (nocase && c >= 'a' && c <= 'z')
      return (unsigned)(c - 'a' + 1);
   return 0;
}

/* Ignoring case, any two letters would pass, publisher initials too;
 * no "tr" (translation) or "vi" (numeral). */
static const char gtm_langs[] =
   "ar bg bs ca cs da de el en es et fi fr he hr hu it ja ko lt lv nl no pl "
   "pt ro ru sh sk sl sr sv th zh";

/* No-Intro "En,Fr,De"; ignoring case, listed codes in lowercase, also
 * TOSEC's "en-de" */
static bool gtm_language(const char *c, size_t n, bool nocase)
{
   size_t i, j;
   if (n < 2 || (n + 1) % 3)
      return false;
   for (i = 0; i < n; i += 3)
   {
      if (nocase)
      {
         for (j = 0; j + 2 < sizeof(gtm_langs); j += 3)
            if (!memcmp(gtm_langs + j, c + i, 2))
               break;
         if (j + 2 >= sizeof(gtm_langs))
            return false;
      }
      else if (c[i] < 'A' || c[i] > 'Z' || c[i + 1] < 'a' || c[i + 1] > 'z')
         return false;
      if (i + 2 < n && c[i + 2] != ',' && (!nocase || c[i + 2] != '-'))
         return false;
   }
   return true;
}

/* TOSEC "1989", "1989-11", "198x-11-2x" */
static bool gtm_date(const char *c, size_t n)
{
   size_t i;
   if ((n != 4 && n != 7 && n != 10) || (c[0] != '1' && c[0] != '2')
         || c[1] < '0' || c[1] > '9')
      return false;
   for (i = 2; i < n; i++)
   {
      if (i == 4 || i == 7)
      {
         if (c[i] != '-')
            return false;
      }
      else if ((c[i] < '0' || c[i] > '9') && c[i] != 'x')
         return false;
   }
   return true;
}

static bool gtm_alt(const char *c, size_t n, bool nocase)
{
   return (n == 3 && gtm_same(c, "Alt", 3, nocase))
      || (n > 4 && gtm_same(c, "Alt ", 4, nocase)
            && gtm_digits(c + 4, n - 4));
}

/* No-Intro tape "2 sides" */
static bool gtm_sides(const char *c, size_t n, bool nocase)
{
   size_t d = gtm_span_digits(c, n);
   return d && n == d + 6 && gtm_same(c + d, " sides", 6, nocase);
}

/* Redump mastering code "1M" */
static bool gtm_mastering(const char *c, size_t n)
{
   return n > 1 && c[n - 1] == 'M' && gtm_digits(c, n - 1);
}

static bool gtm_store(const char *c, size_t n, bool nocase)
{
   return GTM_CONTAINS(c, n, "Virtual Console", nocase)
      || (n == 13 && gtm_same(c, "Switch Online", 13, nocase))
      || (n == 2 && gtm_same(c, "NP", 2, nocase))
      || GTM_HAS_SUFFIX(c, n, " Collection", nocase);
}

/* Rev 1 and Rev A are 1; v1.1 is 1, v2.00 is 100; PRG1 and REV01 are 1. */
static bool gtm_revision(const char *c, size_t n, unsigned *v, bool nocase)
{
   const char *d;
   size_t k;
   if (GTM_HAS_PREFIX(c, n, "Rev ", nocase))
   {
      if (n == 5 && (*v = gtm_letter(c[4], nocase)))
         return true;
      if (!gtm_digits(c + 4, n - 4))
         return false;
      *v = gtm_number(c + 4, n - 4);
      return true;
   }
   if (     GTM_HAS_PREFIX(c, n, "REV", nocase)
         || GTM_HAS_PREFIX(c, n, "PRG", nocase))
   {
      k = (n > 3 && c[3] == ' ') ? 4 : 3;
      if (!gtm_digits(c + k, n - k))
         return false;
      *v = gtm_number(c + k, n - k);
      return true;
   }
   if (n < 4 || (c[0] != 'v' && c[0] != 'V'))
      return false;
   if (!(d = (const char*)memchr(c, '.', n)))
      return false;
   k = (size_t)(d - c);
   if (!gtm_digits(c + 1, k - 1) || !gtm_digits(d + 1, n - k - 1))
      return false;
   *v = gtm_number(c + 1, k - 1) * 100 + gtm_number(d + 1, n - k - 1);
   if (*v >= 100)
      *v -= 100;
   if (*v > 0xFFFF)
      *v = 0xFFFF;
   return true;
}

/* Disc 1, Disc A, Disk 1 of 2, Side B, Tape 2: A is 1.
 * tape: the word is Side or Tape. */
static bool gtm_disc(const char *c, size_t n, unsigned *v, bool *tape,
      bool nocase)
{
   static const char *const words[] = { "Disc ", "Disk ", "Side ", "Tape " };
   size_t i, k;
   for (i = 0; i < GTM_COUNT(words); i++)
      if (n > 5 && gtm_same(c, words[i], 5, nocase))
         break;
   if (i == GTM_COUNT(words))
      return false;
   *tape = i >= 2;
   c += 5;
   n -= 5;
   if ((*v = gtm_letter(c[0], nocase)))
      k = 1;
   else
   {
      if (!(k = gtm_span_digits(c, n)))
         return false;
      *v = gtm_number(c, k);
   }
   if (*v > 255)
      *v = 255;
   if (k == n)
      return true;
   return GTM_HAS_PREFIX(c + k, n - k, " of ", nocase)
      && gtm_digits(c + k + 4, n - k - 4);
}

/* tag: a tag that folds to nothing, TOSEC's unknown publisher "(-)", is
 * kept as written, so at T3 it never equals no tag. */
static void gtm_identity(struct gtm_parse *p, const char *s, const char *e,
      bool tag)
{
   struct gtm_out o;
   if (     p->nident >= GTM_MAX_TAGS
         || sizeof(p->tagbuf) - p->tag_len < 2)
   {
      p->flags |= GTM_NOTAGS;
      return;
   }
   o.s    = p->tagbuf + p->tag_len;
   o.len  = 0;
   o.size = sizeof(p->tagbuf) - p->tag_len;
   o.s[0] = '\0';
   gtm_fold_segment(&o, s, e, false, false);
   if (!o.len && tag)
      gtm_put(&o, s, (size_t)(e - s));
   if (!o.len)
      return;
   p->tags[p->nident].offset = (uint16_t)p->tag_len;
   p->tags[p->nident].len    = (uint16_t)o.len;
   p->nident++;
   p->tag_len = (uint16_t)(p->tag_len + o.len + 1);
}

/* tosec: a '(' follows directly. Only a TOSEC date, before its publisher,
 * is dropped; a bare year keeps same-titled games apart.
 * false: an identity tag. */
static bool gtm_paren_known(struct gtm_parse *p, const char *c, size_t n,
      bool tosec, bool nocase)
{
   unsigned v    = 0;
   unsigned fam  = 0;
   bool tape     = false;
   uint32_t bits = gtm_region(c, n, &fam, nocase);
   if (bits)
   {
      p->region |= bits;
      p->flags  |= fam;
   }
   else if (gtm_language(c, n, nocase) || (tosec && gtm_date(c, n))
         || gtm_alt(c, n, nocase)
         || gtm_sides(c, n, nocase) || gtm_mastering(c, n)
         || GTM_HAS_SUFFIX(c, n, " Enhanced", nocase)
         || GTM_HAS_SUFFIX(c, n, " Compatible", nocase))
      p->ntags++;
   else if (gtm_store(c, n, nocase))
   {
      p->flags |= GTM_STORE;
      p->ntags++;
   }
   else if (gtm_revision(c, n, &v, nocase))
      p->rev = v;
   else if (!p->disc && gtm_disc(c, n, &v, &tape, nocase))
   {
      p->disc = v;
      if (tape)
         p->flags |= GTM_TAPE;
   }
   else
      return false;
   return true;
}

/* A tag unknown as written is tried again ignoring case. "PT-BR" in any
 * case marks a Brazilian translation, not two TOSEC countries.
 * publisher: the TOSEC publisher slot, so "(Magic Disk)" names no disc
 * group. */
static void gtm_paren(struct gtm_parse *p, const char *c, size_t n,
      bool tosec, bool publisher)
{
   if (     (n == 5 && gtm_equal_nocase(c, "pt-br", 5))
         || (     !gtm_paren_known(p, c, n, tosec, false)
               && !gtm_paren_known(p, c, n, tosec, true)))
   {
      if (     !publisher
            && (     GTM_HAS_SUFFIX(c, n, " Disc", true)
                  || GTM_HAS_SUFFIX(c, n, " Disk", true)))
         p->flags |= GTM_GROUP;
      gtm_identity(p, c, c + n, true);
   }
}

/* [!] [a1] [b] [o] [f] [u] [cr Name] are dump flags. */
static void gtm_bracket(struct gtm_parse *p, const char *c, size_t n)
{
   size_t k = 0;
   if (n == 1 && c[0] == '!')
      k = 1;
   else if (n >= 2 && c[0] == 'c' && c[1] == 'r')
      k = 2;
   else if (n >= 1 && (c[0] == 'a' || c[0] == 'b' || c[0] == 'o'
            || c[0] == 'f' || c[0] == 'u'))
      k = 1;
   if (k && (k == n || c[k] == ' ' || gtm_digits(c + k, n - k)))
      p->ntags++;
   else
      gtm_identity(p, c, c + n, true);
}

static void gtm_parse_tags(struct gtm_parse *p, const char *s, const char *e)
{
   bool date = false;
   while (s < e)
   {
      const char *q;
      char open = *s;
      if (open == ' ')
         s++;
      else if (open == '(' || open == '[')
      {
         char close     = (open == '(') ? ')' : ']';
         unsigned depth = 0;
         for (q = s; q < e; q++)
         {
            if (*q == open)
               depth++;
            else if (*q == close && --depth == 0)
               break;
         }
         if (open == '(')
         {
            size_t n   = (size_t)(q - s - 1);
            bool tosec = q + 1 < e && q[1] == '(';
            gtm_paren(p, s + 1, n, tosec, date);
            date       = tosec && gtm_date(s + 1, n);
         }
         else
            gtm_bracket(p, s + 1, (size_t)(q - s - 1));
         s = (q < e) ? q + 1 : e;
      }
      else
      {
         q = s;
         while (q < e && *q != '(' && *q != '[')
            q++;
         gtm_identity(p, s, q, false);
         s = q;
      }
   }
}

/* Only out-of-order tags need a separate joined string. */
static const char *gtm_identity_key(const struct gtm_parse *p)
{
   return p->reordered ? p->ident : p->tagbuf;
}

static void gtm_join_identity(struct gtm_parse *p)
{
   char *dst = p->ident;
   unsigned i, j;
   p->reordered = false;
   if (!p->nident)
   {
      p->tagbuf[0] = '\0';
      p->ident_len = 0;
      return;
   }
   for (i = 1; i < p->nident; i++)
   {
      struct gtm_tag t = p->tags[i];
      for (j = i; j > 0
            && strcmp(p->tagbuf + p->tags[j - 1].offset,
                  p->tagbuf + t.offset) > 0; j--)
      {
         p->tags[j] = p->tags[j - 1];
         p->reordered = true;
      }
      p->tags[j] = t;
   }
   /* Each separator replaces a terminator, so the joined string
    * occupies exactly tag_len bytes in either buffer. */
   p->ident_len = p->tag_len - 1;
   if (!p->reordered)
   {
      /* Each offset follows the preceding tag's terminator. Keep the
       * final terminator and replace only those between tags. */
      for (i = 1; i < p->nident; i++)
         p->tagbuf[p->tags[i].offset - 1] = '\001';
      return;
   }
   for (i = 0; i < p->nident; i++)
   {
      const struct gtm_tag *tag = &p->tags[i];
      if (i)
         *dst++ = '\001';
      memcpy(dst, p->tagbuf + tag->offset, tag->len);
      dst += tag->len;
   }
   *dst = '\0';
}

static void gtm_parse_stem(struct gtm_parse *p, const char *s, size_t len)
{
   struct gtm_out o;
   const char *e = s + len;
   const char *tags = gtm_title_end(s, e);
   p->region     = 0;
   p->rev        = 0;
   p->disc       = 0;
   p->ntags      = 0;
   p->nident     = 0;
   p->flags      = 0;
   p->tag_len    = 0;
   o.s           = p->key;
   o.len         = 0;
   o.size        = sizeof(p->key);
   p->key[0]     = '\0';
   p->tlen       = (uint16_t)gtm_fold_name(&o, s, tags, e);
   p->key_len    = (uint16_t)o.len;
   o.s           = p->loose;
   o.len         = 0;
   o.size        = sizeof(p->loose);
   p->loose[0]   = '\0';
   gtm_fold_title(&o, s, tags, true);
   p->ltlen = (uint16_t)o.len;
   if (tags != e)
   {
      /* Both folds use the same tag rules. Rebuild only if the first
       * key may have truncated the suffix or its leading space differs. */
      if (p->key_len == sizeof(p->key) - 1
            || (p->tlen == 0) != (p->ltlen == 0))
         gtm_fold_segment(&o, tags, e, false, false);
      else
         gtm_put(&o, p->key + p->tlen, p->key_len - p->tlen);
   }
   p->loose_len = (uint16_t)o.len;
   gtm_parse_tags(p, tags, e);
   gtm_join_identity(p);
}

static char *gtm_pool_reserve(gfx_thumbnail_match_index_t *idx,
      size_t bytes)
{
   struct gtm_pool *b = idx->pool;
   char *dst;
   if (bytes > idx->pool_capacity - idx->pool_used)
   {
      uint32_t capacity;
      if (!b && bytes <= sizeof(idx->inline_text) - idx->inline_used)
      {
         dst = idx->inline_text + idx->inline_used;
         idx->inline_used += (uint8_t)bytes;
         return dst;
      }
      /* Stage the first 64 KiB as 4, 20 and 40 KiB. Keep every block
       * end pointer-aligned for the sort workspace. */
      if (!b)
         capacity = GTM_POOL_FIRST;
      else if (idx->pool_capacity == GTM_POOL_FIRST)
         capacity = 20 * 1024;
      else if (idx->pool_capacity == 20 * 1024)
         capacity = 40 * 1024;
      else
         capacity = GTM_POOL_BLOCK;
      if (bytes > capacity)
         capacity = GTM_POOL_BLOCK;
      if (bytes > capacity
            || !(b = (struct gtm_pool*)malloc(sizeof(*b) + capacity)))
         return NULL;
      b->next            = idx->pool;
      idx->pool          = b;
      idx->pool_capacity = capacity;
      idx->pool_used     = 0;
   }
   dst = (char*)(b + 1) + idx->pool_used;
   idx->pool_used += (uint32_t)bytes;
   return dst;
}

static const char *gtm_pool_add(gfx_thumbnail_match_index_t *idx,
      const char *s, size_t len)
{
   char *dst = gtm_pool_reserve(idx, len + 1);
   if (dst)
   {
      memcpy(dst, s, len);
      dst[len] = '\0';
   }
   return dst;
}

/* The three bounded parse buffers together fit in one pool block and
 * in 16-bit offsets. Keep an empty identity at the key terminator. */
static bool gtm_store_keys(gfx_thumbnail_match_index_t *idx,
      struct gtm_rec *r, const struct gtm_parse *p)
{
   const char *ident = gtm_identity_key(p);
   size_t bytes = p->key_len + 1;
   size_t loose = bytes;
   size_t id = p->key_len;
   char *key;
   if (p->loose_len <= p->key_len)
   {
      size_t offset = p->key_len - p->loose_len;
      if ((!offset || p->key[offset - 1] == ' ')
            && !memcmp(p->loose, p->key + offset, p->loose_len))
         loose = offset;
   }
   if (loose == bytes)
      bytes += p->loose_len + 1;
   if (p->ident_len)
   {
      if (p->nident == 1 && p->ident_len <= p->key_len
            && !memcmp(p->key + (p->key_len - p->ident_len), ident, p->ident_len))
         id -= p->ident_len;
      else
      {
         id = bytes;
         bytes += p->ident_len + 1;
      }
   }
   if (!(key = gtm_pool_reserve(idx, bytes)))
      return false;
   memcpy(key, p->key, p->key_len + 1);
   if (loose > p->key_len)
      memcpy(key + loose, p->loose, p->loose_len + 1);
   if (id > p->key_len)
      memcpy(key + id, ident, p->ident_len + 1);
   r->key = key;
   r->loose_offset = (uint16_t)loose;
   r->ident_offset = (uint16_t)id;
   return true;
}

/* Rank of the extension in gtm_exts, -1 when it is not a thumbnail. */
static int gtm_ext(const char *name, size_t len, size_t *stem_len)
{
   int i;
   for (i = 0; gtm_exts[i].len; i++)
   {
      size_t n = gtm_exts[i].len;
      if (len > n && gtm_equal_nocase(name + len - n, gtm_exts[i].suffix, n))
      {
         *stem_len = len - n;
         return i;
      }
   }
   return -1;
}

/* What the menu scrubs before it looks for a file. */
static char gtm_scrub_char(char c)
{
   /* Map & * / : ` " < > ? \\ | to underscores. Preserve UTF-8 bytes. */
   static const unsigned char map[256] = {
        0,   1,   2,   3,   4,   5,   6,   7,   8,   9,  10,  11,  12,  13,  14,  15,
       16,  17,  18,  19,  20,  21,  22,  23,  24,  25,  26,  27,  28,  29,  30,  31,
       32,  33, '_',  35,  36,  37, '_',  39,  40,  41, '_',  43,  44,  45,  46, '_',
       48,  49,  50,  51,  52,  53,  54,  55,  56,  57, '_',  59, '_',  61, '_', '_',
       64,  65,  66,  67,  68,  69,  70,  71,  72,  73,  74,  75,  76,  77,  78,  79,
       80,  81,  82,  83,  84,  85,  86,  87,  88,  89,  90,  91, '_',  93,  94,  95,
      '_',  97,  98,  99, 100, 101, 102, 103, 104, 105, 106, 107, 108, 109, 110, 111,
      112, 113, 114, 115, 116, 117, 118, 119, 120, 121, 122, 123, '_', 125, 126, 127,
      128, 129, 130, 131, 132, 133, 134, 135, 136, 137, 138, 139, 140, 141, 142, 143,
      144, 145, 146, 147, 148, 149, 150, 151, 152, 153, 154, 155, 156, 157, 158, 159,
      160, 161, 162, 163, 164, 165, 166, 167, 168, 169, 170, 171, 172, 173, 174, 175,
      176, 177, 178, 179, 180, 181, 182, 183, 184, 185, 186, 187, 188, 189, 190, 191,
      192, 193, 194, 195, 196, 197, 198, 199, 200, 201, 202, 203, 204, 205, 206, 207,
      208, 209, 210, 211, 212, 213, 214, 215, 216, 217, 218, 219, 220, 221, 222, 223,
      224, 225, 226, 227, 228, 229, 230, 231, 232, 233, 234, 235, 236, 237, 238, 239,
      240, 241, 242, 243, 244, 245, 246, 247, 248, 249, 250, 251, 252, 253, 254, 255
   };
   return (char)map[(unsigned char)c];
}

/* One input has at least len bytes. Stop at the first mismatch,
 * including an early NUL in the other input. */
static bool gtm_scrub_equal(const char *query, const char *name, size_t len)
{
   size_t i;
   for (i = 0; i + 1 < len; i += 2)
      if (gtm_scrub_char(query[i]) != name[i]
            || gtm_scrub_char(query[i + 1]) != name[i + 1])
         break;
   if (i + 1 == len && gtm_scrub_char(query[i]) == name[i])
      i++;
   return i == len;
}

static size_t gtm_clean_prefix(const char *src)
{
   return strcspn(src, "&*/:`\"<>?\\|");
}

static void gtm_parse_query_into(struct gtm_parse *p, char *stem,
      const char *src, size_t len, size_t i)
{
   if (i < len)
   {
      memcpy(stem, src, i);
      stem[i++] = '_';
      for (; i < len; i++)
         stem[i] = gtm_scrub_char(src[i]);
      stem[len] = '\0';
      src = stem;
   }
   p->query_stem = src;
   gtm_parse_stem(p, src, len);
}

static void gtm_parse_query(struct gtm_query_slot *p, const char *src, size_t len)
{
   gtm_parse_query_into(&p->parsed, p->stem, src, len, gtm_clean_prefix(src));
}

static int gtm_cmp_span(const char *a, size_t an, const char *b, size_t bn)
{
   int r = memcmp(a, b, an < bn ? an : bn);
   if (r)
      return r;
   if (an == bn)
      return 0;
   return (an < bn) ? -1 : 1;
}

static int gtm_cmp_name(const struct gtm_rec *a, const struct gtm_rec *b)
{
   int r = gtm_cmp_span(a->name, a->stem_len, b->name, b->stem_len);
   if (r)
      return r;
   if (GTM_EXT(a) != GTM_EXT(b))
      return (int)GTM_EXT(a) - (int)GTM_EXT(b);
   return strcmp(a->name, b->name);
}

static int gtm_cmp_title(const void *pa, const void *pb)
{
   const struct gtm_rec *a = (const struct gtm_rec*)pa;
   const struct gtm_rec *b = (const struct gtm_rec*)pb;
   int r = gtm_cmp_span(a->key, a->tlen, b->key, b->tlen);
   return r ? r : gtm_cmp_name(a, b);
}

static int gtm_cmp_loose(const void *pa, const void *pb)
{
   const struct gtm_rec *a = *(const struct gtm_rec *const*)pa;
   const struct gtm_rec *b = *(const struct gtm_rec *const*)pb;
   int r = gtm_cmp_span(GTM_LOOSE(a), a->ltlen, GTM_LOOSE(b), b->ltlen);
   return r ? r : gtm_cmp_name(a, b);
}

gfx_thumbnail_match_index_t *gfx_thumbnail_match_index_new(void)
{
   gfx_thumbnail_match_index_t *idx = (gfx_thumbnail_match_index_t*)
         calloc(1, sizeof(*idx));
   if (idx)
   {
      idx->recs = &idx->work.first;
      idx->cap  = 1;
   }
   return idx;
}

static uint32_t gtm_hash(const char *s, size_t len)
{
   /* Bucket numbers are local to this index, so native byte order is
    * fine. Pool strings need not be aligned. Mix the high bits down
    * before masking into a power-of-two table. */
   uint32_t h = 2166136261U ^ (uint32_t)len;
   while (len >= sizeof(uint32_t))
   {
      uint32_t word;
      memcpy(&word, s, sizeof(word));
      h = (h ^ word) * 16777619U;
      s += sizeof(word);
      len -= sizeof(word);
   }
   while (len--)
      h = (h ^ (unsigned char)*s++) * 16777619U;
   h ^= h >> 16;
   h *= 0x7feb352dU;
   return h ^ (h >> 15);
}

static size_t gtm_name_length(const struct gtm_rec *r)
{
   return r->stem_len + gtm_exts[GTM_EXT(r)].len;
}

/* Only for names already known to be unique. */
static uint32_t *gtm_empty_slot(const gfx_thumbnail_match_index_t *idx,
      uint32_t hash)
{
   size_t mask = idx->names_cap - 1;
   size_t i    = hash & mask;
   while (idx->names[i])
      i = (i + 1) & mask;
   return &idx->names[i];
}

/* Look up before growing: a duplicate at half load needs no new slot. */
static uint32_t *gtm_name_slot(gfx_thumbnail_match_index_t *idx,
      const char *s, size_t len, size_t stem_len, uint32_t hash,
      uint32_t *same_stem)
{
   size_t i;
   size_t cap = idx->names_cap ? idx->names_cap : GTM_COUNT(idx->order.first_names);
   uint32_t *old = idx->names;
   uint32_t *slots = old ? old : idx->order.first_names;
   i = hash & (cap - 1);
   while (slots[i])
   {
      const struct gtm_rec *r = &idx->recs[slots[i] - 1];
      if (r->stem_len == stem_len
#ifdef GTM_CACHE_STEM_HASH
            && r->stem_hash == hash
#endif
            && !memcmp(r->name, s, stem_len))
      {
         if (gtm_name_length(r) == len
               && !memcmp(r->name + stem_len, s + stem_len, len - stem_len))
            return &slots[i];
         /* Keep the index across table growth and record reallocations. */
         *same_stem = slots[i];
      }
      i = (i + 1) & (cap - 1);
   }
   if (idx->count < cap / 2)
      return &slots[i];
   if (cap > (size_t)-1 / 2)
      return NULL;
   cap = !old ? 64 : cap < 512 ? 512 : cap * 2;
   if (!(slots = (uint32_t*)calloc(cap, sizeof(*slots))))
      return NULL;
   idx->names = slots;
   idx->names_cap = cap;
   for (i = 0; i < idx->count; i++)
   {
      const struct gtm_rec *r = &idx->recs[i];
#ifdef GTM_CACHE_STEM_HASH
      uint32_t h = r->stem_hash;
#else
      uint32_t h = gtm_hash(r->name, r->stem_len);
#endif
      *gtm_empty_slot(idx, h) = (uint32_t)(i + 1);
   }
   free(old);
   return gtm_empty_slot(idx, hash);
}

static void gtm_record_metadata(struct gtm_rec *r, const struct gtm_parse *p,
      size_t stem_len, int ext, unsigned types)
{
   r->region    = p->region;
   r->stem_len  = (uint16_t)stem_len;
   r->tlen      = p->tlen;
   r->ltlen     = p->ltlen;
   r->rev       = (uint16_t)p->rev;
   r->disc      = (uint8_t)p->disc;
   r->ext_types = (uint8_t)(ext | (types << 4));
   r->flags     = (uint8_t)p->flags;
   r->ntags     = (uint8_t)(p->ntags > 255 ? 255 : p->ntags);
}

bool gfx_thumbnail_match_index_add_types(gfx_thumbnail_match_index_t *idx,
      const char *name, unsigned types)
{
   struct gtm_parse *p;
   struct gtm_rec *r;
   uint32_t *slot;
   uint32_t hash;
   uint32_t same_stem = 0;
   size_t len;
   size_t stem_len = 0;
   int ext;
   types &= GFX_THUMBNAIL_MATCH_ALL_TYPES;
   if (!idx || !name || !types)
      return false;
   p = idx->parse;
   if (!p && (idx->finalized || idx->sorting))
      return false;
   len = strlen(name);
   ext = gtm_ext(name, len, &stem_len);
   if (ext < 0 || !stem_len || stem_len >= GTM_NAME_MAX)
      return true;
   if (!p)
   {
      if (!(p = (struct gtm_parse*)malloc(sizeof(*p))))
         return false;
      idx->parse = p;
   }
   hash = gtm_hash(name, stem_len);
   if (!(slot = gtm_name_slot(idx, name, len, stem_len, hash, &same_stem)))
      return false;
   /* Listed in another folder already: one record for both */
   if (*slot)
   {
      r             = &idx->recs[*slot - 1];
      r->ext_types |= (uint8_t)(types << 4);
      idx->types   |= types;
      return true;
   }
   if (idx->count == idx->cap)
   {
      size_t cap           = idx->cap == 1 ? 32
            : idx->cap < 256 ? 256 : idx->cap * 2;
      struct gtm_rec *recs = (struct gtm_rec*)realloc(idx->cap == 1 ? NULL : idx->recs,
            cap * sizeof(*recs));
      if (!recs)
         return false;
      if (idx->cap == 1)
         recs[0] = idx->work.first;
      idx->recs = recs;
      idx->cap  = cap;
   }
   r = &idx->recs[idx->count];
   if (same_stem)
   {
      /* Only the filename and artwork types depend on the extension. */
      *r = idx->recs[same_stem - 1];
      if (!(r->name = gtm_pool_add(idx, name, len)))
         return false;
      r->ext_types = (uint8_t)(ext | (types << 4));
      goto publish;
   }
   gtm_parse_stem(p, name, stem_len);
   if (     !(r->name = gtm_pool_add(idx, name, len))
         || !gtm_store_keys(idx, r, p))
      return false;
   gtm_record_metadata(r, p, stem_len, ext, types);
   /* Both orders break ties by filename. Shared title spans therefore
    * need neither a pointer array nor a second sort. */
   if (r->loose_offset || r->ltlen != r->tlen)
      idx->distinct_loose = true;
publish:
#ifdef GTM_CACHE_STEM_HASH
   r->stem_hash = hash;
#endif
   *slot        = (uint32_t)(++idx->count);
   idx->types  |= types;
   return true;
}

bool gfx_thumbnail_match_index_add(gfx_thumbnail_match_index_t *idx,
      const char *name)
{
   return gfx_thumbnail_match_index_add_types(idx, name, 1);
}

void gfx_thumbnail_match_sort_begin(gfx_thumbnail_match_sort_t *s,
      void *base, void *scratch, size_t count, size_t size,
      int (*cmp)(const void *a, const void *b))
{
   s->cmp   = cmp;
   s->base  = (char*)base;
   s->src   = (char*)base;
   s->dst   = (char*)scratch;
   s->count = count;
   s->size  = size;
   s->width = count >= 16 ? 0 : 1;
   s->i     = 0;
   s->mid   = 0;
   s->j     = 0;
   s->hi    = 0;
   s->k     = 0;
   s->moved = 0;
}

#define GTM_INSERT_SIZE 64

/* Move the next entry left through the sorted prefix, one bounded
 * rotation per step. Equal entries stay ahead of it. */
static void gtm_insert_next(gfx_thumbnail_match_sort_t *s)
{
   char entry[GTM_INSERT_SIZE];
   size_t size = s->size;
   size_t lo = s->i < GFX_THUMBNAIL_MATCH_SORT_STEP
         ? 0 : s->i - (GFX_THUMBNAIL_MATCH_SORT_STEP - 1);
   size_t hi = s->i;
   size_t start = lo;
   char *last = s->base + hi * size;
   while (lo < hi)
   {
      size_t mid = lo + (hi - lo) / 2;
      if (s->cmp(s->base + mid * size, last) <= 0)
         lo = mid + 1;
      else
         hi = mid;
   }
   if (lo < s->i)
   {
      char *dst = s->base + lo * size;
      memcpy(entry, last, size);
      memmove(dst + size, dst, (s->i - lo) * size);
      memcpy(dst, entry, size);
      s->moved += s->i - lo + 1;
      s->i = lo;
   }
   if (!lo || lo > start)
      s->i = ++s->width;
}

/* Each merge pass swaps the source and destination arrays. */
bool gfx_thumbnail_match_sort_step(gfx_thumbnail_match_sort_t *s)
{
   size_t left = GFX_THUMBNAIL_MATCH_SORT_STEP;
   size_t size = s->size;
   size_t k;
   if (s->width >= s->count && s->src == s->base)
      return false;
   /* Width zero checks for an already ordered array without moving it.
    * Charge each comparison to the same budget as a merge operation. */
   if (!s->width)
   {
      size_t i = s->i;
      size_t n = s->count - 1 - i;
      const char *p = s->src + i * size;
      const char *end = p + (n < left ? n : left) * size;
      while (p < end && s->cmp(p, p + size) <= 0)
         p += size;
      if (p == end)
      {
         if (n <= left)
            s->width = s->count;
         else
            s->i += left;
         return true;
      }
      i = (size_t)(p - s->src) / size;
      left -= i - s->i;
      s->i = i;
      /* Each insertion can shift the whole prefix. Limit the suffix
       * to at most the number of full merge passes it replaces. */
      if (size <= GTM_INSERT_SIZE
            && s->count - (i + 1) <= (s->count >= 256 ? 8u : 1u))
      {
         s->width = i + 1;
         s->i = s->width;
         return true;
      }
      left--;
      s->width = 1;
      if (!s->dst)
         return true;
   }
   if (!s->hi && s->width > 1)
   {
      gtm_insert_next(s);
      return true;
   }
   /* The bit length of count - 1 is the number of merge passes.
    * For an odd pass count, sort pairs in place to finish in base. */
   if (!s->hi && s->count >= 16)
   {
      size_t bits = s->count - 1;
      while (bits >= 4)
         bits >>= 2;
      if (bits == 1)
      {
         /* Skip complete pairs in the ordered prefix. */
         if (!s->k)
            s->k = (s->i + 1) & ~(size_t)1;
         while (s->k + 1 < s->count)
         {
            char *p = s->base + s->k * size;
            if (left < 2)
               return true;
            if (s->cmp(p, p + size) > 0)
            {
               memcpy(s->dst, p, size);
               memmove(p, p + size, size);
               memcpy(p + size, s->dst, size);
               s->moved += 2;
            }
            s->k += 2;
            left -= 2;
         }
         s->k = 0;
         s->width = 2;
      }
   }
   k = s->k;
   for (;;)
   {
      size_t n;
      if (k == s->hi)
      {
         if (s->hi == s->count)
         {
            char *t = s->src;
            s->src  = s->dst;
            s->dst  = t;
            if (s->width < s->count)
               s->width *= 2;
            if (s->width >= s->count && s->src == s->base)
               break;
            k = 0;
         }
         s->i   = k;
         s->mid = (s->count - s->i > s->width) ? s->i + s->width : s->count;
         s->j   = s->mid;
         s->hi  = (s->count - s->j > s->width) ? s->j + s->width : s->count;
         /* Probe larger runs for a block copy. Only a strictly smaller
          * right run may cross the left one without breaking stability. */
         if (s->width >= 16 && s->mid < s->hi && left >= 2)
         {
            left -= 2;
            if (s->cmp(s->src + (s->mid - 1) * size,
                     s->src + s->mid * size) <= 0)
               s->j = s->mid = s->hi;
            else if (s->hi - s->j <= left
                  && s->cmp(s->src + (s->hi - 1) * size,
                     s->src + s->i * size) < 0)
            {
               n = s->hi - s->j;
               memcpy(s->dst + k * size, s->src + s->j * size, n * size);
               s->j = s->hi;
               k += n;
               s->moved += n;
               left -= n;
            }
         }
         continue;
      }
      if (!left)
         break;
      if (s->i < s->mid && s->j < s->hi)
      {
         const char *src = s->src + s->i * size;
         const char *right = s->src + s->j * size;
         char *dst = s->dst + k * size;
         if (s->cmp(src, right) <= 0)
            s->i++;
         else
         {
            src = right;
            s->j++;
         }
         if (size == sizeof(struct gtm_rec))
            memcpy(dst, src, sizeof(struct gtm_rec));
         else if (size == sizeof(struct gtm_rec*))
            memcpy(dst, src, sizeof(struct gtm_rec*));
         else if (size == 2 * sizeof(void*))
            memcpy(dst, src, 2 * sizeof(void*));
         else
            memcpy(dst, src, size);
         n = 1;
      }
      else
      {
         /* One run is spent: the rest of the other goes as a block. */
         size_t *from = (s->i < s->mid) ? &s->i : &s->j;
         size_t end   = (s->i < s->mid) ? s->mid : s->hi;
         n            = (end - *from < left) ? end - *from : left;
         memcpy(s->dst + k * size, s->src + *from * size, n * size);
         *from       += n;
      }
      k        += n;
      s->moved += n;
      left     -= n;
   }
   s->k = k;
   return true;
}

static void gtm_finalize_single(gfx_thumbnail_match_index_t *idx)
{
   idx->order.single = idx->recs;
   idx->by_loose  = &idx->order.single;
   idx->finalized = true;
}

bool gfx_thumbnail_match_index_finalize_step(gfx_thumbnail_match_index_t *idx)
{
   if (!idx || idx->finalized)
      return false;
   if (!idx->sorting)
   {
      /* Both merge passes can reuse the parser's allocation when
       * the larger record array fits. Transfer ownership to scratch. */
      if (idx->count > 1
            && idx->count <= sizeof(*idx->parse) / sizeof(*idx->recs))
         idx->scratch = idx->parse;
      else
         free(idx->parse);
      /* At full capacity the half-loaded filename table can be an
       * exact fit for the loose order. Sorting overwrites every slot. */
      if (idx->distinct_loose && idx->count > 1 && idx->count == idx->cap
            && idx->names_cap * sizeof(*idx->names)
               == idx->count * sizeof(*idx->by_loose))
      {
         idx->by_loose = (const struct gtm_rec**)(void*)idx->names;
         idx->owns_loose = true;
      }
      else
         free(idx->names);
      idx->parse     = NULL;
      idx->names     = NULL;
      idx->names_cap = 0;
      idx->order.filled = 0;
      if (idx->count == 1)
      {
         gtm_finalize_single(idx);
         return false;
      }
      if (idx->count)
      {
         size_t pool_end = idx->pool_capacity;
         /* Records cannot grow after sorting starts. Their unused tail
          * is pointer-aligned and outside both merge ranges. */
         if (idx->distinct_loose
               && idx->count <= (idx->cap - idx->count) * sizeof(*idx->recs)
                  / sizeof(*idx->by_loose))
            idx->by_loose = (const struct gtm_rec**)(idx->recs + idx->count);
         else if (idx->distinct_loose && !idx->owns_loose)
         {
            size_t bytes = idx->count * sizeof(*idx->by_loose);
            /* Listing has ended. Work back from the pointer-aligned
             * block end since the last string may end on any byte. */
            if (idx->pool && bytes <= pool_end - idx->pool_used)
            {
               pool_end -= bytes;
               idx->by_loose = (const struct gtm_rec**)(void*)(
                     (char*)(idx->pool + 1) + pool_end);
            }
            else
            {
               idx->by_loose = (const struct gtm_rec**)malloc(bytes);
               if (idx->by_loose)
                  idx->owns_loose = true;
               else
                  idx->count = 0;
            }
         }
         /* Leave any loose pointers at the end untouched by both passes. */
         if (idx->count && !idx->scratch)
         {
            size_t bytes = idx->count * sizeof(*idx->recs);
            if (idx->pool && bytes <= pool_end - idx->pool_used)
            {
               idx->scratch = (char*)(idx->pool + 1) + pool_end - bytes;
               idx->borrowed_scratch = true;
            }
         }
      }
      if (!idx->count)
      {
         free(idx->scratch);
         idx->scratch   = NULL;
         idx->types     = 0;
         idx->finalized = true;
         return false;
      }
      idx->sorting = true;
      gfx_thumbnail_match_sort_begin(&idx->work.sort, idx->recs, idx->scratch,
            idx->count, sizeof(*idx->recs), gtm_cmp_title);
   }
   /* Without reusable space the ordered scan yields at its first
    * inversion. If only the loose order needs merging, allocate just
    * the pointer-sized workspace for that pass. */
   if (!idx->scratch && idx->work.sort.width == 1)
   {
      idx->scratch = malloc(idx->count * idx->work.sort.size);
      if (!idx->scratch)
      {
         idx->count = 0;
         idx->types = 0;
         idx->sorting = false;
         idx->finalized = true;
         return false;
      }
      idx->work.sort.dst = (char*)idx->scratch;
   }
   if (gfx_thumbnail_match_sort_step(&idx->work.sort))
      return true;
   /* The titles are sorted; the loose order points at them. */
   if (idx->by_loose && idx->order.filled < idx->count)
   {
      size_t i = idx->order.filled;
      size_t end = (idx->count - i > GFX_THUMBNAIL_MATCH_SORT_STEP)
         ? i + GFX_THUMBNAIL_MATCH_SORT_STEP : idx->count;
      for (; i < end; i++)
         idx->by_loose[i] = &idx->recs[i];
      idx->order.filled = end;
      if (end == idx->count)
      {
         /* An ordered title pass may leave room for both pointer arrays
          * in the unused records. Borrow the second until the merge ends. */
         if (!idx->scratch && idx->count <= (idx->cap - idx->count)
               * sizeof(*idx->recs) / (2 * sizeof(*idx->by_loose)))
         {
            idx->scratch = (char*)(idx->recs + idx->count)
                  + idx->count * sizeof(*idx->by_loose);
            idx->borrowed_scratch = true;
         }
         gfx_thumbnail_match_sort_begin(&idx->work.sort, (void*)idx->by_loose,
               idx->scratch, idx->count, sizeof(*idx->by_loose),
               gtm_cmp_loose);
      }
      return true;
   }
   /* Different folds can still have the same ordering. The ordered
    * scan then completes without moving any of the initial pointers. */
   if (idx->by_loose && !idx->work.sort.moved)
   {
      if (idx->owns_loose)
         free((void*)idx->by_loose);
      idx->owns_loose = false;
      idx->by_loose = NULL;
   }
   if (!idx->borrowed_scratch)
      free(idx->scratch);
   idx->scratch   = NULL;
   idx->sorting   = false;
   idx->finalized = true;
   return false;
}

void gfx_thumbnail_match_index_finalize(gfx_thumbnail_match_index_t *idx)
{
   while (gfx_thumbnail_match_index_finalize_step(idx));
}

size_t gfx_thumbnail_match_index_count(const gfx_thumbnail_match_index_t *idx)
{
   return idx ? idx->count : 0;
}

unsigned gfx_thumbnail_match_index_types(const gfx_thumbnail_match_index_t *idx)
{
   return idx ? idx->types : 0;
}

void gfx_thumbnail_match_index_free(gfx_thumbnail_match_index_t *idx)
{
   struct gtm_pool *b;
   if (!idx)
      return;
   b = idx->pool;
   while (b)
   {
      struct gtm_pool *next = b->next;
      free(b);
      b = next;
   }
   if (idx->owns_loose)
      free((void*)idx->by_loose);
   if (idx->cap > 1)
      free(idx->recs);
   free(idx->names);
   free(idx->parse);
   if (!idx->borrowed_scratch)
      free(idx->scratch);
   free(idx);
}

/* Both searches return count for a miss, even within the sorted range. */
static size_t gtm_first_title(const gfx_thumbnail_match_index_t *idx,
      const char *t, size_t n)
{
   size_t lo = 0;
   size_t hi = idx->count;
   size_t found = hi;
   while (lo < hi)
   {
      size_t mid = lo + (hi - lo) / 2;
      int cmp = gtm_cmp_span(idx->recs[mid].key, idx->recs[mid].tlen, t, n);
      if (cmp < 0)
         lo = mid + 1;
      else
      {
         if (!cmp)
            found = mid;
         hi = mid;
      }
   }
   return found;
}

static size_t gtm_first_loose(const gfx_thumbnail_match_index_t *idx,
      const char *t, size_t n)
{
   size_t lo = 0;
   size_t hi = idx->count;
   size_t found = hi;
   while (lo < hi)
   {
      size_t mid = lo + (hi - lo) / 2;
      const struct gtm_rec *r = idx->by_loose ? idx->by_loose[mid] : &idx->recs[mid];
      int cmp = gtm_cmp_span(GTM_LOOSE(r), r->ltlen, t, n);
      if (cmp < 0)
         lo = mid + 1;
      else
      {
         if (!cmp)
            found = mid;
         hi = mid;
      }
   }
   return found;
}

/* T0 (the scrubbed query is a stem) and T2 (same T2 key, non-empty title). */
static const struct gtm_rec *gtm_find_exact(
      const gfx_thumbnail_match_index_t *idx, const struct gtm_parse *q,
      size_t len, unsigned types, const struct gtm_rec *skip,
      unsigned *tier, size_t i)
{
   const struct gtm_rec *key_hit  = NULL;
   const struct gtm_rec *case_hit = NULL;
   for (; i < idx->count; i++)
   {
      const struct gtm_rec *r = &idx->recs[i];
      if (gtm_cmp_span(r->key, r->tlen, q->key, q->tlen))
         break;
      if (r == skip || !(GTM_TYPES(r) & types) || strcmp(r->key, q->key))
         continue;
      if (r->stem_len == len && !memcmp(r->name, q->query_stem, len))
      {
         *tier = GTM_T0;
         return r;
      }
      if (!key_hit)
         key_hit = r;
      if (     !case_hit && r->stem_len == len
            && gtm_equal_nocase(r->name, q->query_stem, len))
         case_hit = r;
   }
   *tier = GTM_T2;
   if (!q->tlen)
      return NULL;
   return case_hit ? case_hit : key_hit;
}

/* T2b: same loose key; refused when the hits are different T2 titles. */
static enum gfx_thumbnail_match_status gtm_find_loose(
      const gfx_thumbnail_match_index_t *idx, const struct gtm_parse *q,
      unsigned types, const struct gtm_rec *skip, const struct gtm_rec **hit, size_t i)
{
   *hit = NULL;
   if (!q->ltlen)
      return GFX_THUMBNAIL_MATCH_NONE;
   for (; i < idx->count; i++)
   {
      const struct gtm_rec *r = idx->by_loose ? idx->by_loose[i] : &idx->recs[i];
      if (gtm_cmp_span(GTM_LOOSE(r), r->ltlen, q->loose, q->ltlen))
         break;
      if (     r == skip || !(GTM_TYPES(r) & types)
            || strcmp(GTM_LOOSE(r), q->loose))
         continue;
      if (!*hit)
         *hit = r;
      else if (gtm_cmp_span(r->key, r->tlen, (*hit)->key, (*hit)->tlen))
      {
         *hit = NULL;
         return GFX_THUMBNAIL_MATCH_REFUSED;
      }
   }
   return *hit ? GFX_THUMBNAIL_MATCH_FOUND : GFX_THUMBNAIL_MATCH_NONE;
}

/* A region tag of [s, e) lists the k-byte name. */
static bool gtm_lists_region(const char *s, const char *e, const char *name,
      size_t k)
{
   for (s = gtm_title_end(s, e); s < e; s++)
   {
      const char *c = s + 1;
      const char *q = c;
      unsigned fam;
      if (*s != '(')
         continue;
      while (q < e && *q != ')')
         q++;
      if (q == e)
         break;
      if (gtm_code_list(gtm_regions, GTM_COUNT(gtm_regions), c,
            (size_t)(q - c), ',', &fam, true))
         while (c < q)
         {
            const char *t = c;
            while (t < q && *t != ',')
               t++;
            if ((size_t)(t - c) == k && gtm_equal_nocase(c, name, k))
               return true;
            c = t;
            if (c < q)
               c++;
            if (c < q && *c == ' ')
               c++;
         }
      s = q;
   }
   return false;
}

/* Both name one GTM_OTHER country; Unknown only when unknown is set. */
static bool gtm_other_shared(const char *a, size_t an, const char *b,
      size_t bn, bool unknown)
{
   size_t i;
   for (i = 0; i < GTM_COUNT(gtm_regions); i++)
   {
      const char *name = gtm_regions[i].name;
      size_t k         = gtm_regions[i].len;
      if (     gtm_regions[i].bits == GTM_OTHER
            && (unknown || strcmp(name, "Unknown"))
            && gtm_lists_region(a, a + an, name, k)
            && gtm_lists_region(b, b + bn, name, k))
         return true;
   }
   return false;
}

/* GTM_OTHER countries overlap by name. Europe overlaps a European
 * country, not the other way round. */
static unsigned gtm_region_rel(const struct gtm_rec *r,
      const struct gtm_want *w)
{
   uint32_t s = r->region & w->region;
   if (     (s & GTM_OTHER)
         && !gtm_other_shared(w->src, w->len, r->name, r->stem_len, true))
      s &= ~GTM_OTHER;
   if (s == w->region)
      return (r->region == w->region) ? 0 : 1;
   return (s || ((w->flags & GTM_EURO) && (r->region & GTM_EUROPE))) ? 2 : 3;
}

/* World (or no region), USA, Europe, Japan, the rest. */
static unsigned gtm_region_order(uint32_t c)
{
   if (!c || (c & GTM_WORLD))
      return 0;
   if (c & GTM_USA)
      return 1;
   if (c & GTM_EUROPE)
      return 2;
   return (c & GTM_JAPAN) ? 3 : 4;
}

static unsigned gtm_rev_rank(unsigned c, unsigned q)
{
   if (c == q)
      return 0;
   if (!c)
      return 1;
   return 2 + ((c > q) ? c - q : q - c);
}

/* A query without a disc ranks no disc, then the lowest. */
static unsigned gtm_disc_rank(unsigned c, unsigned q)
{
   if (c == q)
      return 0;
   if (q)
      return 1;
   return c;
}

/* Both have a region family and share none. */
static unsigned gtm_crosses(unsigned c, unsigned q)
{
   c &= GTM_WEST | GTM_EAST;
   q &= GTM_WEST | GTM_EAST;
   return (unsigned)(c && q && !(c & q));
}

/* First difference wins: region family, store tags, region, revision,
 * disc, extra tags, length, bytes. rank: the region ranked against. */
static bool gtm_better(const struct gtm_rec *a, const struct gtm_rec *b,
      const struct gtm_parse *q, const struct gtm_want *rank)
{
   unsigned qs = q->flags & GTM_STORE;
   unsigned x  = gtm_crosses(a->flags, rank->flags);
   unsigned y  = gtm_crosses(b->flags, rank->flags);
   if (x != y)
      return x < y;
   x = (unsigned)((a->flags & GTM_STORE) != qs);
   y = (unsigned)((b->flags & GTM_STORE) != qs);
   if (x != y)
      return x < y;
   x = gtm_region_rel(a, rank);
   y = gtm_region_rel(b, rank);
   if (x != y)
      return x < y;
   x = gtm_region_order(a->region);
   y = gtm_region_order(b->region);
   if (x != y)
      return x < y;
   x = gtm_rev_rank(a->rev, q->rev);
   y = gtm_rev_rank(b->rev, q->rev);
   if (x != y)
      return x < y;
   x = gtm_disc_rank(a->disc, q->disc);
   y = gtm_disc_rank(b->disc, q->disc);
   if (x != y)
      return x < y;
   if (a->ntags != b->ntags)
      return a->ntags < b->ntags;
   if (a->stem_len != b->stem_len)
      return a->stem_len < b->stem_len;
   return gtm_cmp_name(a, b) < 0;
}

/* Equal identity tags; the same disc, or a candidate without one.
 * A query without a disc (an m3u label) also takes disc 1, and any
 * Disc/Disk when a tag names its disc group, "(NOD Disc)". */
static bool gtm_same_game(const struct gtm_rec *r, const struct gtm_parse *q)
{
   return !(r->flags & GTM_NOTAGS)
      && (r->disc == q->disc || !r->disc || (!q->disc && r->disc == 1)
         || (!q->disc && (q->flags & GTM_GROUP) && !(r->flags & GTM_TAPE)))
      && !strcmp(GTM_IDENT(r), gtm_identity_key(q));
}

/* Strict: r shares w's region, is World or untagged, or is Europe for a
 * European country. Unknown counts as untagged. */
static bool gtm_region_ok(const struct gtm_rec *r, const struct gtm_want *w)
{
   uint32_t shared;
   if (     !w
         || !(w->flags & (GTM_WEST | GTM_EAST))
         || !(r->flags & (GTM_WEST | GTM_EAST))
         || ((w->region | r->region) & GTM_WORLD)
         || ((w->flags & GTM_EURO) && (r->region & GTM_EUROPE)))
      return true;
   shared = w->region & r->region;
   if (shared & ~GTM_OTHER)
      return true;
   return shared
      && gtm_other_shared(w->src, w->len, r->name, r->stem_len, false);
}

/* T3: same title key, non-empty. */
static const struct gtm_rec *gtm_find_tagged(
      const gfx_thumbnail_match_index_t *idx, const struct gtm_parse *q,
      const struct gtm_want *want, const struct gtm_want *rank,
      unsigned types, const struct gtm_rec *skip, size_t i)
{
   const struct gtm_rec *best = NULL;
   if (!q->tlen)
      return NULL;
   for (; i < idx->count; i++)
   {
      const struct gtm_rec *r = &idx->recs[i];
      if (gtm_cmp_span(r->key, r->tlen, q->key, q->tlen))
         break;
      if (     r != skip && (GTM_TYPES(r) & types)
            && gtm_same_game(r, q) && gtm_region_ok(r, want)
            && (!best || gtm_better(r, best, q, rank)))
         best = r;
   }
   return best;
}

/* T3b: same loose title; refused when the hits are different T2 titles,
 * those outside the wanted region too. */
static enum gfx_thumbnail_match_status gtm_find_tagged_loose(
      const gfx_thumbnail_match_index_t *idx, const struct gtm_parse *q,
      const struct gtm_want *want, const struct gtm_want *rank,
      unsigned types, const struct gtm_rec *skip, const struct gtm_rec **hit, size_t i)
{
   const struct gtm_rec *first = NULL;
   *hit = NULL;
   if (!q->ltlen)
      return GFX_THUMBNAIL_MATCH_NONE;
   for (; i < idx->count; i++)
   {
      const struct gtm_rec *r = idx->by_loose ? idx->by_loose[i] : &idx->recs[i];
      if (gtm_cmp_span(GTM_LOOSE(r), r->ltlen, q->loose, q->ltlen))
         break;
      if (r == skip || !(GTM_TYPES(r) & types) || !gtm_same_game(r, q))
         continue;
      if (!first)
         first = r;
      else if (gtm_cmp_span(r->key, r->tlen, first->key, first->tlen))
      {
         *hit = NULL;
         return GFX_THUMBNAIL_MATCH_REFUSED;
      }
      if (gtm_region_ok(r, want) && (!*hit || gtm_better(r, *hit, q, rank)))
         *hit = r;
   }
   return *hit ? GFX_THUMBNAIL_MATCH_FOUND : GFX_THUMBNAIL_MATCH_NONE;
}

/* Lower bounds depend only on the parsed query and index. */
struct gtm_positions
{
   size_t title;
   size_t loose;
};

/* q: @query (len bytes) parsed. types: the folders searched.
 * want: the region T3 and T3b keep to, NULL for any; a query without a
 * region of its own ranks by it.
 * skip: a record to leave out (the measurement's held-out name). */
static enum gfx_thumbnail_match_status gtm_find_parsed(
      const gfx_thumbnail_match_index_t *idx, const struct gtm_parse *q,
      const char *query, size_t len, unsigned types,
      const struct gtm_want *want, const struct gtm_rec **hit,
      unsigned *tier, const struct gtm_rec *skip,
      struct gtm_positions *pos)
{
   struct gtm_want own;
   const struct gtm_want *rank;
   enum gfx_thumbnail_match_status st = GFX_THUMBNAIL_MATCH_NONE;
   unsigned t                         = GTM_T0;
   own.src    = query;
   own.len    = len;
   own.region = q->region;
   own.flags  = q->flags;
   rank       = (want && !(q->flags & (GTM_WEST | GTM_EAST))) ? want : &own;
   if (pos->title == GTM_NONE)
      pos->title = gtm_first_title(idx, q->key, q->tlen);
   if (!(*hit = gtm_find_exact(idx, q, len, types, skip, &t, pos->title)))
   {
      t  = GTM_T2B;
      if (pos->loose == GTM_NONE && q->ltlen)
         pos->loose = gtm_first_loose(idx, q->loose, q->ltlen);
      st = gtm_find_loose(idx, q, types, skip, hit, pos->loose);
   }
   if (     !*hit && st != GFX_THUMBNAIL_MATCH_REFUSED
         && !(q->flags & GTM_NOTAGS))
   {
      t = GTM_T3;
      if (!(*hit = gtm_find_tagged(idx, q, want, rank, types, skip, pos->title)))
      {
         t  = GTM_T3B;
         st = gtm_find_tagged_loose(idx, q, want, rank, types, skip, hit, pos->loose);
      }
   }
   if (*hit)
      st = GFX_THUMBNAIL_MATCH_FOUND;
   if (tier)
      *tier = t;
   return st;
}

static enum gfx_thumbnail_match_status gtm_find(
      const gfx_thumbnail_match_index_t *idx, const char *query,
      const struct gtm_want *want, const struct gtm_rec **hit,
      unsigned *tier, const struct gtm_rec *skip)
{
   struct gtm_parse *q;
   enum gfx_thumbnail_match_status st = GFX_THUMBNAIL_MATCH_NONE;
   struct gtm_positions pos = { GTM_NONE, GTM_NONE };
   size_t len, prefix, extra;
   *hit = NULL;
   if (tier)
      *tier = GTM_T0;
   if (!idx || !idx->finalized || !idx->count || !query)
      return st;
   /* A one-shot lookup needs trailing storage only for a scrubbed name. */
   prefix = gtm_clean_prefix(query);
   len = query[prefix] ? prefix + 1 + strlen(query + prefix + 1) : prefix;
   if (!len || len >= GTM_NAME_MAX)
      return st;
   extra = prefix < len ? len + 1 : 0;
   if (!(q = (struct gtm_parse*)malloc(sizeof(*q) + extra)))
      return st;
   gtm_parse_query_into(q, (char*)(q + 1), query, len, prefix);
   st = gtm_find_parsed(idx, q, query, len, GFX_THUMBNAIL_MATCH_ALL_TYPES,
         want, hit, tier, skip, &pos);
   free(q);
   return st;
}

enum gfx_thumbnail_match_status gfx_thumbnail_match_find(
      const gfx_thumbnail_match_index_t *idx, const char *query,
      const char **out)
{
   const struct gtm_rec *hit;
   enum gfx_thumbnail_match_status st = gtm_find(idx, query, NULL, &hit,
         NULL, NULL);
   if (out)
      *out = hit ? hit->name : NULL;
   return st;
}

/* Each string is parsed on first use and kept, as is the region the
 * strict rule keeps to, for every find until the next _set. */
struct gfx_thumbnail_match_query
{
   const char * const *queries;
   struct gtm_query_slot *parses;
   uint16_t *lens;    /* valid stem lengths, zero for invalid queries */
   size_t *same;      /* the first query equal to this one */
   uint8_t *state;    /* GTM_Q_* */
   uint8_t *last;     /* gfx_thumbnail_match_status */
   struct gtm_want want;
   size_t count;
   size_t cap;
   size_t want_next;  /* queries looked at for the region */
   bool other_regions;
   bool has_want;
};

#define GTM_Q_UNPARSED 0
#define GTM_Q_PARSED   1
#define GTM_Q_INVALID  2

gfx_thumbnail_match_query_t *gfx_thumbnail_match_query_new(void)
{
   return (gfx_thumbnail_match_query_t*)calloc(1,
         sizeof(gfx_thumbnail_match_query_t));
}

void gfx_thumbnail_match_query_free(gfx_thumbnail_match_query_t *q)
{
   if (!q)
      return;
   free(q->parses);
   free(q);
}

/* A new set discards every parse. Keep the small lookup arrays after
 * the parses, including an optional final parse for a single candidate.
 * Place the size_t indices first to retain alignment for odd counts. */
static bool gtm_query_grow(gfx_thumbnail_match_query_t *q,
      size_t count, bool candidate)
{
   const size_t bytes = sizeof(*q->parses) + sizeof(*q->lens)
         + sizeof(*q->same) + sizeof(*q->state) + sizeof(*q->last);
   const size_t extra = candidate ? sizeof(struct gtm_parse) : 0;
   struct gtm_query_slot *parses;
   if (count > ((size_t)-1 - extra) / bytes
         || !(parses = (struct gtm_query_slot*)malloc(count * bytes + extra)))
      return false;
   free(q->parses);
   q->parses = parses;
   q->same   = (size_t*)((char*)(parses + count) + extra);
   q->lens   = (uint16_t*)(q->same + count);
   q->state  = (uint8_t*)(q->lens + count);
   q->last   = q->state + count;
   q->cap    = count;
   return true;
}

static uint16_t gtm_query_length(const char *query)
{
   size_t len = query ? strlen(query) : 0;
   return len < GTM_NAME_MAX ? (uint16_t)len : 0;
}

static bool gtm_query_set(gfx_thumbnail_match_query_t *q,
      const char * const *queries, size_t num_queries, bool other_regions,
      bool unique, const size_t *lengths)
{
   size_t i, j;
   if (!q)
      return false;
   q->count = 0;
   if (!queries)
      num_queries = 0;
   if (num_queries > q->cap && !gtm_query_grow(q, num_queries, false))
      return false;
   q->queries       = queries;
   q->count         = num_queries;
   q->other_regions = other_regions;
   q->has_want      = false;
   q->want_next     = 0;
   for (i = 0; i < num_queries; i++)
   {
      size_t len = lengths ? lengths[i] : gtm_query_length(queries[i]);
      q->lens[i]  = len < GTM_NAME_MAX ? (uint16_t)len : 0;
      q->state[i] = q->lens[i] ? GTM_Q_UNPARSED : GTM_Q_INVALID;
      q->same[i]  = i;
      if (unique || q->state[i] == GTM_Q_INVALID)
         continue;
      /* A label-less entry's label is its file name: parsed once */
      for (j = 0; j < i; j++)
         if (q->lens[j] == len && !memcmp(queries[j], queries[i], len))
         {
            q->same[i] = j;
            break;
         }
   }
   return true;
}

bool gfx_thumbnail_match_query_set(gfx_thumbnail_match_query_t *q,
      const char * const *queries, size_t num_queries, bool other_regions)
{
   return gtm_query_set(q, queries, num_queries, other_regions, false, NULL);
}

bool gfx_thumbnail_match_query_set_unique(gfx_thumbnail_match_query_t *q,
      const char * const *queries, size_t num_queries, bool other_regions)
{
   return gtm_query_set(q, queries, num_queries, other_regions, true, NULL);
}

bool gfx_thumbnail_match_query_set_prefixes(gfx_thumbnail_match_query_t *q,
      const char * const *queries, const size_t *lengths, size_t num_queries,
      bool other_regions)
{
   return gtm_query_set(q, queries, num_queries, other_regions, true, lengths);
}

bool gfx_thumbnail_match_query_is_exact(gfx_thumbnail_match_query_t *q,
      size_t i, const char *found)
{
   size_t k, len;
   if (!q || i >= q->count || !found)
      return false;
   k = q->same[i];
   if (q->state[k] == GTM_Q_INVALID)
      return false;
   len = q->lens[k];
   /* An earlier query may have won. Leave the deferred stem untouched. */
   if (q->state[k] == GTM_Q_UNPARSED)
   {
      if (!gtm_scrub_equal(q->queries[k], found, len))
         return false;
   }
   else if (strncmp(found, q->parses[k].parsed.query_stem, len))
      return false;
   return    found[len] == '.'
          && !strchr(found + len + 1, '.');
}

/* The parse of query @i, or NULL for one too long, empty or absent. */
static const struct gtm_parse *gtm_query_parse(gfx_thumbnail_match_query_t *q,
      size_t i)
{
   size_t k = q->same[i];
   if (q->state[k] == GTM_Q_UNPARSED)
   {
      gtm_parse_query(&q->parses[k], q->queries[k], q->lens[k]);
      q->state[k] = GTM_Q_PARSED;
   }
   return (q->state[k] == GTM_Q_PARSED) ? &q->parses[k].parsed : NULL;
}

/* The strict rule's region: that of the first query with one, Unknown
 * aside. Looked for once, up to the query that has it. */
static const struct gtm_want *gtm_query_want(gfx_thumbnail_match_query_t *q)
{
   if (q->other_regions)
      return NULL;
   while (!q->has_want && q->want_next < q->count)
   {
      size_t i                  = q->want_next++;
      const struct gtm_parse *p = gtm_query_parse(q, i);
      if (p && (p->flags & (GTM_WEST | GTM_EAST)))
      {
         q->want.src    = q->queries[i];
         q->want.len    = q->lens[i];
         q->want.region = p->region;
         q->want.flags  = p->flags;
         q->has_want    = true;
      }
   }
   return q->has_want ? &q->want : NULL;
}

enum gfx_thumbnail_match_status gfx_thumbnail_match_query_find(
      const gfx_thumbnail_match_index_t *idx, gfx_thumbnail_match_query_t *q,
      unsigned types, const char **out)
{
   const struct gtm_want *w;
   const struct gtm_rec *hit          = NULL;
   enum gfx_thumbnail_match_status st = GFX_THUMBNAIL_MATCH_NONE;
   size_t i;
   if (out)
      *out = NULL;
   /* Leave lazy queries untouched when no record can match. */
   if (!q || !idx || !idx->finalized || !idx->count || !(idx->types & types))
      return st;
   w = gtm_query_want(q);
   for (i = 0; i < q->count; i++)
   {
      const struct gtm_parse *p;
      if (!q->queries[i])
         continue;
      /* The same string as an earlier one answers as it did */
      if (q->same[i] != i)
      {
         st = (enum gfx_thumbnail_match_status)q->last[q->same[i]];
         continue;
      }
      st = GFX_THUMBNAIL_MATCH_NONE;
      if ((p = gtm_query_parse(q, i)))
      {
         struct gtm_positions pos = { GTM_NONE, GTM_NONE };
         st = gtm_find_parsed(idx, p, q->queries[i], q->lens[i], types, w,
               &hit, NULL, NULL, &pos);
      }
      q->last[i] = (uint8_t)st;
      if (st == GFX_THUMBNAIL_MATCH_FOUND)
         break;
   }
   if (out && hit)
      *out = hit->name;
   return st;
}

void gfx_thumbnail_match_query_find_types(
      const gfx_thumbnail_match_index_t *idx, gfx_thumbnail_match_query_t *q,
      const char **out)
{
   const struct gtm_want *w;
   unsigned type, pending;
   size_t i;
   for (type = 0; type < GFX_THUMBNAIL_MATCH_TYPES; type++)
      out[type] = NULL;
   if (!q || !idx || !idx->finalized || !idx->count || !idx->types)
      return;
   pending = idx->types;
   w = gtm_query_want(q);
   for (i = 0; pending && i < q->count; i++)
   {
      const struct gtm_parse *p;
      struct gtm_positions pos = { GTM_NONE, GTM_NONE };
      if (!q->queries[i] || q->same[i] != i || !(p = gtm_query_parse(q, i)))
         continue;
      /* Each folder keeps its first hit even if others need a fallback. */
      for (type = 0; type < GFX_THUMBNAIL_MATCH_TYPES; type++)
      {
         const struct gtm_rec *hit = NULL;
         unsigned bit = 1u << type;
         if ((pending & bit) && gtm_find_parsed(idx, p, q->queries[i],
                  q->lens[i], bit, w, &hit, NULL, NULL, &pos)
               == GFX_THUMBNAIL_MATCH_FOUND)
         {
            out[type] = hit->name;
            pending &= ~bit;
         }
         if (pos.title == idx->count && pos.loose == idx->count)
            break;
      }
   }
}

enum gfx_thumbnail_match_status gfx_thumbnail_match_find_first(
      const gfx_thumbnail_match_index_t *idx, const char * const *queries,
      size_t num_queries, bool other_regions, const char **out)
{
   enum gfx_thumbnail_match_status st = GFX_THUMBNAIL_MATCH_NONE;
   gfx_thumbnail_match_query_t q = {0};
   if (out)
      *out = NULL;
   if (!idx || !idx->finalized || !idx->count || !queries || !num_queries)
      return st;
   /* Only the parse block needs heap storage for a single lookup. */
   if (gfx_thumbnail_match_query_set(&q, queries, num_queries, other_regions))
      st = gfx_thumbnail_match_query_find(idx, &q,
            GFX_THUMBNAIL_MATCH_ALL_TYPES, out);
   free(q.parses);
   return st;
}

/* Keep the temporary index and parser state off the exact-match path. */
static bool gtm_single_fuzzy(const char *name, size_t stem_len, int ext,
      const char * const *queries, size_t num_queries, bool other_regions)
{
   gfx_thumbnail_match_index_t idx = {0};
   gfx_thumbnail_match_query_t q = {0};
   struct gtm_rec *rec = &idx.work.first;
   struct gtm_parse *p;
   size_t lengths[2] = {0};
   bool matched;
   /* Reject invalid label and fallback lengths before reserving parses.
    * Reuse the lengths for duplicate detection and query setup. */
   if (num_queries <= 2)
   {
      size_t i;
      for (i = 0; i < num_queries; i++)
         lengths[i] = gtm_query_length(queries[i]);
      if (num_queries == 2)
      {
         if (!lengths[0])
         {
            queries++;
            lengths[0] = lengths[1];
            num_queries = 1;
         }
         else if (!lengths[1] || (lengths[0] == lengths[1]
                  && !memcmp(queries[0], queries[1], lengths[0])))
            num_queries = 1;
      }
      if (!lengths[0])
         return false;
   }
   if (!gtm_query_grow(&q, num_queries, true))
      return false;

   /* Both sort orders contain just this record. Borrow its strings
    * until the synchronous lookup returns. */
   p = (struct gtm_parse*)(q.parses + num_queries);
   gtm_parse_stem(p, name, stem_len);
   gtm_record_metadata(rec, p, stem_len, ext, 1);
   rec->name     = name;
   rec->key = (const char*)p + offsetof(struct gtm_parse, key);
   rec->loose_offset = offsetof(struct gtm_parse, loose)
         - offsetof(struct gtm_parse, key);
   rec->ident_offset = (uint16_t)((p->reordered
         ? offsetof(struct gtm_parse, ident) : offsetof(struct gtm_parse, tagbuf))
         - offsetof(struct gtm_parse, key));
   idx.recs      = rec;
   idx.count     = 1;
   idx.types     = 1;
   gtm_finalize_single(&idx);
   matched = gtm_query_set(&q, queries, num_queries, other_regions,
               num_queries <= 2, num_queries <= 2 ? lengths : NULL)
         && gfx_thumbnail_match_query_find(&idx, &q,
               GFX_THUMBNAIL_MATCH_ALL_TYPES, NULL) == GFX_THUMBNAIL_MATCH_FOUND;
   free(q.parses);
   return matched;
}

bool gfx_thumbnail_match_single(const char *name, const char * const *queries,
      size_t num_queries, bool other_regions)
{
   size_t stem_len = 0;
   int ext;
   if (!name || !queries || !num_queries)
      return false;
   ext = gtm_ext(name, strlen(name), &stem_len);
   if (ext < 0 || !stem_len || stem_len >= GTM_NAME_MAX)
      return false;

   /* With one candidate the label and fallback filename can only select
    * the same record. Either exact match suffices regardless of region. */
   if (num_queries <= 2)
   {
      size_t j;
      for (j = 0; j < num_queries; j++)
      {
         const char *query = queries[j];
         if (query && gtm_scrub_equal(query, name, stem_len) && !query[stem_len])
            return true;
      }
   }
   return gtm_single_fuzzy(name, stem_len, ext, queries, num_queries, other_regions);
}
