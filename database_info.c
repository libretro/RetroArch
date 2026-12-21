/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *  Copyright (C) 2016-2019 - Brad Parker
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

#include <stdio.h>
#include <stdint.h>

#include <compat/strl.h>
#include <compat/posix_string.h>
#include <retro_endianness.h>
#include <file/file_path.h>
#include <lists/string_list.h>
#include <lists/dir_list.h>
#include <string/stdstring.h>
#include <streams/interface_stream.h>

#include "libretro-db/libretrodb.h"
#include "libretro-db/rmsgpack.h"

#include "core_info.h"
#include "database_info.h"
#include "manual_content_scan.h"

int database_info_build_query_enum(char *s, size_t len,
      enum database_query_type type,
      const char *path)
{
   /* Build queries of the shape {'KEY':"PATH"} (or {'KEY':PATH}
    * for numeric/rating fields, or the DEVELOPER glob form).
    *
    * Pre-this-rewrite each case unrolled the per-character
    * writes with s[++_len]= and then a path strlcpy followed
    * by another short s[++_len]= chain.  None of those writes
    * was bounded against len; if the caller's buffer was
    * smaller than the prefix's length the writes ran off the
    * end of s, and after the path strlcpy the trailing
    * s[_len]='"';s[++_len]='}' sequence could OOB-write up to
    * 3 bytes when path filled s.  Naively replacing the chain
    * with _len += strlcpy(s+_len, lit, len-_len) does not
    * help: strlcpy returns strlen(source) regardless of
    * truncation, so on overflow _len passes len and the next
    * (len - _len) underflows size_t, producing an
    * unbounded-size strlcpy and the same OOB.
    *
    * Use strlcpy_append (libretro-common/string/stdstring.c),
    * which is bound-checked and clamps *pos to len - 1 on
    * truncation, so subsequent calls in the chain short-
    * circuit safely.  The caller checks the final return
    * value to detect any truncation in the chain. */
   size_t _len = 0;

   if (!s || len == 0)
      return -1;

   switch (type)
   {
      case DATABASE_QUERY_ENTRY:
         strlcpy_append(s, len, &_len, "{'name':\"");
         strlcpy_append(s, len, &_len, path);
         if (strlcpy_append(s, len, &_len, "\"}"))
            return -1;
         break;
      case DATABASE_QUERY_ENTRY_PUBLISHER:
         strlcpy_append(s, len, &_len, "{'publisher':\"");
         strlcpy_append(s, len, &_len, path);
         if (strlcpy_append(s, len, &_len, "\"}"))
            return -1;
         break;
      case DATABASE_QUERY_ENTRY_DEVELOPER:
         strlcpy_append(s, len, &_len, "{'developer':glob('*");
         strlcpy_append(s, len, &_len, path);
         if (strlcpy_append(s, len, &_len, "*')}"))
            return -1;
         break;
      case DATABASE_QUERY_ENTRY_ORIGIN:
         strlcpy_append(s, len, &_len, "{'origin':\"");
         strlcpy_append(s, len, &_len, path);
         if (strlcpy_append(s, len, &_len, "\"}"))
            return -1;
         break;
      case DATABASE_QUERY_ENTRY_FRANCHISE:
         strlcpy_append(s, len, &_len, "{'franchise':\"");
         strlcpy_append(s, len, &_len, path);
         if (strlcpy_append(s, len, &_len, "\"}"))
            return -1;
         break;
      case DATABASE_QUERY_ENTRY_RATING:
         strlcpy_append(s, len, &_len, "{'esrb_rating':\"");
         strlcpy_append(s, len, &_len, path);
         if (strlcpy_append(s, len, &_len, "\"}"))
            return -1;
         break;
      case DATABASE_QUERY_ENTRY_BBFC_RATING:
         /* Pre-rewrite this case wrote s[++_len] = '"' after
          * the path strlcpy instead of s[_len] = '"', leaving
          * the strlcpy's NUL terminator embedded in the query
          * and silently breaking BBFC searches.  Fix while
          * rewriting. */
         strlcpy_append(s, len, &_len, "{'bbfc_rating':\"");
         strlcpy_append(s, len, &_len, path);
         if (strlcpy_append(s, len, &_len, "\"}"))
            return -1;
         break;
      case DATABASE_QUERY_ENTRY_ELSPA_RATING:
         strlcpy_append(s, len, &_len, "{'elspa_rating':\"");
         strlcpy_append(s, len, &_len, path);
         if (strlcpy_append(s, len, &_len, "\"}"))
            return -1;
         break;
      case DATABASE_QUERY_ENTRY_ESRB_RATING:
         strlcpy_append(s, len, &_len, "{'esrb_rating':\"");
         strlcpy_append(s, len, &_len, path);
         if (strlcpy_append(s, len, &_len, "\"}"))
            return -1;
         break;
      case DATABASE_QUERY_ENTRY_PEGI_RATING:
         strlcpy_append(s, len, &_len, "{'pegi_rating':\"");
         strlcpy_append(s, len, &_len, path);
         if (strlcpy_append(s, len, &_len, "\"}"))
            return -1;
         break;
      case DATABASE_QUERY_ENTRY_CERO_RATING:
         strlcpy_append(s, len, &_len, "{'cero_rating':\"");
         strlcpy_append(s, len, &_len, path);
         if (strlcpy_append(s, len, &_len, "\"}"))
            return -1;
         break;
      case DATABASE_QUERY_ENTRY_ENHANCEMENT_HW:
         strlcpy_append(s, len, &_len, "{'enhancement_hw':\"");
         strlcpy_append(s, len, &_len, path);
         if (strlcpy_append(s, len, &_len, "\"}"))
            return -1;
         break;
      case DATABASE_QUERY_ENTRY_EDGE_MAGAZINE_RATING:
         strlcpy_append(s, len, &_len, "{'edge_rating':");
         strlcpy_append(s, len, &_len, path);
         if (strlcpy_append(s, len, &_len, "}"))
            return -1;
         break;
      case DATABASE_QUERY_ENTRY_EDGE_MAGAZINE_ISSUE:
         strlcpy_append(s, len, &_len, "{'edge_issue':");
         strlcpy_append(s, len, &_len, path);
         if (strlcpy_append(s, len, &_len, "}"))
            return -1;
         break;
      case DATABASE_QUERY_ENTRY_FAMITSU_MAGAZINE_RATING:
         strlcpy_append(s, len, &_len, "{'famitsu_rating':");
         strlcpy_append(s, len, &_len, path);
         if (strlcpy_append(s, len, &_len, "}"))
            return -1;
         break;
      case DATABASE_QUERY_ENTRY_RELEASEDATE_MONTH:
         strlcpy_append(s, len, &_len, "{'releasemonth':");
         strlcpy_append(s, len, &_len, path);
         if (strlcpy_append(s, len, &_len, "}"))
            return -1;
         break;
      case DATABASE_QUERY_ENTRY_RELEASEDATE_YEAR:
         strlcpy_append(s, len, &_len, "{'releaseyear':");
         strlcpy_append(s, len, &_len, path);
         if (strlcpy_append(s, len, &_len, "}"))
            return -1;
         break;
      case DATABASE_QUERY_ENTRY_MAX_USERS:
         strlcpy_append(s, len, &_len, "{'users':");
         strlcpy_append(s, len, &_len, path);
         if (strlcpy_append(s, len, &_len, "}"))
            return -1;
         break;
      case DATABASE_QUERY_ENTRY_GENRE:
         strlcpy_append(s, len, &_len, "{'genre':\"");
         strlcpy_append(s, len, &_len, path);
         if (strlcpy_append(s, len, &_len, "\"}"))
            return -1;
         break;
      case DATABASE_QUERY_ENTRY_REGION:
         strlcpy_append(s, len, &_len, "{'region':\"");
         strlcpy_append(s, len, &_len, path);
         if (strlcpy_append(s, len, &_len, "\"}"))
            return -1;
         break;
      case DATABASE_QUERY_NONE:
         strlcpy_append(s, len, &_len, "{'':':\"");
         strlcpy_append(s, len, &_len, path);
         if (strlcpy_append(s, len, &_len, "\"}"))
            return -1;
         break;
   }

   return 0;
}

/*
 * NOTE: Allocates memory, it is the caller's responsibility to free the
 * memory after it is no longer required.
 */
char *bin_to_hex_alloc(const uint8_t *data, size_t len)
{
   size_t i;
   char *ret = (char*)malloc(len * 2 + 1);

   if (len && !ret)
      return NULL;

   ret[0] = '\0';
   for (i = 0; i < len; i++)
      snprintf(ret+i * 2, 3, "%02X", data[i]);
   return ret;
}

static int database_cursor_iterate(libretrodb_cursor_t *cur,
      database_info_t *db_info)
{
   size_t i;
   int rv;
   struct rmsgpack_dom_value item;

   /* 2: a budget ran out between records, none read */
   if ((rv = libretrodb_cursor_read_item(cur, &item)) != 0)
      return rv == LIBRETRODB_CURSOR_YIELD ? 2 : -1;

   if (item.type != RDT_MAP)
   {
      rmsgpack_dom_value_free(&item);
      return 1;
   }

   db_info->analog_supported       = -1;
   db_info->rumble_supported       = -1;
   db_info->coop_supported         = -1;

   for (i = 0; i < item.val.map.len; i++)
   {
      struct rmsgpack_dom_value *key = &item.val.map.items[i].key;
      struct rmsgpack_dom_value *val = &item.val.map.items[i].value;
      const char *str;
      const char *val_string;
      size_t      str_len;

      if (!key || !val)
         continue;

      if (key->type != RDT_STRING)
         continue;

      if (!(str = key->val.string.buff))
         continue;
      str_len = strlen(str);

      /* Only read the string member when the value actually holds a
       * string.  string.buff, binary.buff, map.items and array.items
       * all sit at the same offset in the union, so a field stored
       * with an unexpected type used to hand the strdup()s below a
       * pointer to the wrong kind of data - the raw bytes of a binary
       * field, or the first bytes of a map's pair array - which then
       * went into the playlist label verbatim.
       *
       * The scalar types are harmless in practice (uint_/int_ sit at
       * offset 0, so buff reads the calloc'd zero and the
       * "val_string &&" tests below reject it), and the readers
       * NUL-terminate their buffers, so this is a correctness problem
       * rather than a memory-safety one - but nothing bounds the walk
       * over a map's pair array, which is not guaranteed to contain a
       * zero byte.
       *
       * The md5 and sha1 fields already gate on val->type; the string
       * fields simply never did. */
      /* Binary counts as well as string.  The readers allocate
       * len + 1 and write the terminator, so a binary field holding
       * text is a valid C string - and "serial" is stored that way in
       * every database shipped: 27056 binary and 0 string in
       * Sony - PlayStation 2, 26957 and 0 in Sony - PlayStation,
       * 1949 and 0 in Nintendo - Nintendo Entertainment System.
       *
       * Rejecting it, as this did briefly, left db_info->serial NULL,
       * and the scanner's serial match tests that pointer before it
       * compares - so every disc system stopped matching while the
       * crc-based ones carried on working.
       *
       * What actually needed excluding is a map or an array: their
       * items pointer sits at the same offset in the union and the
       * strdup() walks it looking for a zero byte that need not be
       * there. */
      val_string = (val->type == RDT_STRING || val->type == RDT_BINARY)
         ? val->val.string.buff
         : NULL;

      switch (str_len)
      {
         case 3:
            if (memcmp(str, "crc", 3) == 0)
            {
               if (val->type == RDT_BINARY)
               {
                  switch (val->val.binary.len)
                  {
                     case 1:
                        db_info->crc32 = *(uint8_t*)val->val.binary.buff;
                        break;
                     case 2:
                        db_info->crc32 = swap_if_little16(
                              *(uint16_t*)val->val.binary.buff);
                        break;
                     case 4:
                        db_info->crc32 = swap_if_little32(
                              *(uint32_t*)val->val.binary.buff);
                        break;
                     default:
                        db_info->crc32 = 0;
                        break;
                  }
               }
            }
            else if (memcmp(str, "md5", 3) == 0)
            {
               if (val->type == RDT_BINARY)
                  db_info->md5 = bin_to_hex_alloc(
                        (uint8_t*)val->val.binary.buff,
                        val->val.binary.len);
            }
            break;

         case 4:
            if (memcmp(str, "name", 4) == 0)
            {
               if (val_string && *val_string)
                  db_info->name = strdup(val_string);
            }
            else if (memcmp(str, "size", 4) == 0)
               db_info->size = (uint64_t)val->val.uint_;
            else if (memcmp(str, "coop", 4) == 0)
               db_info->coop_supported = (int)val->val.uint_;
            else if (memcmp(str, "tags", 4) == 0)
            {
               if (val_string && *val_string)
                  db_info->tags = strdup(val_string);
            }
            else if (memcmp(str, "sha1", 4) == 0)
            {
               if (val->type == RDT_BINARY)
                  db_info->sha1 = bin_to_hex_alloc(
                        (uint8_t*)val->val.binary.buff,
                        val->val.binary.len);
            }
            break;

         case 5:
            if (memcmp(str, "genre", 5) == 0)
            {
               if (val_string && *val_string)
                  db_info->genre = strdup(val_string);
            }
            else if (memcmp(str, "score", 5) == 0)
            {
               if (val_string && *val_string)
                  db_info->score = strdup(val_string);
            }
            else if (memcmp(str, "media", 5) == 0)
            {
               if (val_string && *val_string)
                  db_info->media = strdup(val_string);
            }
            else if (memcmp(str, "users", 5) == 0)
               db_info->max_users = (unsigned)val->val.uint_;
            break;

         case 6:
            if (memcmp(str, "serial", 6) == 0)
            {
               if (val_string && *val_string)
                  db_info->serial = strdup(val_string);
            }
            else if (memcmp(str, "region", 6) == 0)
            {
               if (val_string && *val_string)
                  db_info->region = strdup(val_string);
            }
            else if (memcmp(str, "pacing", 6) == 0)
            {
               if (val_string && *val_string)
                  db_info->pacing = strdup(val_string);
            }
            else if (memcmp(str, "visual", 6) == 0)
            {
               if (val_string && *val_string)
                  db_info->visual = strdup(val_string);
            }
            else if (memcmp(str, "origin", 6) == 0)
            {
               if (val_string && *val_string)
                  db_info->origin = strdup(val_string);
            }
            else if (memcmp(str, "rumble", 6) == 0)
               db_info->rumble_supported = (int)val->val.uint_;
            else if (memcmp(str, "analog", 6) == 0)
               db_info->analog_supported = (int)val->val.uint_;
            break;

         case 7:
            if (memcmp(str, "setting", 7) == 0)
            {
               if (val_string && *val_string)
                  db_info->setting = strdup(val_string);
            }
            break;

         case 8:
            if (memcmp(str, "category", 8) == 0)
            {
               if (val_string && *val_string)
                  db_info->category = strdup(val_string);
            }
            else if (memcmp(str, "language", 8) == 0)
            {
               if (val_string && *val_string)
                  db_info->language = strdup(val_string);
            }
            else if (memcmp(str, "controls", 8) == 0)
            {
               if (val_string && *val_string)
                  db_info->controls = strdup(val_string);
            }
            else if (memcmp(str, "artstyle", 8) == 0)
            {
               if (val_string && *val_string)
                  db_info->artstyle = strdup(val_string);
            }
            else if (memcmp(str, "gameplay", 8) == 0)
            {
               if (val_string && *val_string)
                  db_info->gameplay = strdup(val_string);
            }
            else if (memcmp(str, "rom_name", 8) == 0)
            {
               /* The filtered read takes rom_name; this one skips it. */
            }
            break;

         case 9:
            if (memcmp(str, "publisher", 9) == 0)
            {
               if (val_string && *val_string)
                  db_info->publisher = strdup(val_string);
            }
            else if (memcmp(str, "developer", 9) == 0)
            {
               if (val_string && *val_string)
                  db_info->developer = strdup(val_string);
            }
            else if (memcmp(str, "narrative", 9) == 0)
            {
               if (val_string && *val_string)
                  db_info->narrative = strdup(val_string);
            }
            else if (memcmp(str, "vehicular", 9) == 0)
            {
               if (val_string && *val_string)
                  db_info->vehicular = strdup(val_string);
            }
            else if (memcmp(str, "franchise", 9) == 0)
            {
               if (val_string && *val_string)
                  db_info->franchise = strdup(val_string);
            }
            break;

         case 10:
            if (memcmp(str, "edge_issue", 10) == 0)
               db_info->edge_magazine_issue = (unsigned)val->val.uint_;
            break;

         case 11:
            if (memcmp(str, "description", 11) == 0)
            {
               if (val_string && *val_string)
                  db_info->description = strdup(val_string);
            }
            else if (memcmp(str, "perspective", 11) == 0)
            {
               if (val_string && *val_string)
                  db_info->perspective = strdup(val_string);
            }
            else if (memcmp(str, "bbfc_rating", 11) == 0)
            {
               if (val_string && *val_string)
                  db_info->bbfc_rating = strdup(val_string);
            }
            else if (memcmp(str, "esrb_rating", 11) == 0)
            {
               if (val_string && *val_string)
                  db_info->esrb_rating = strdup(val_string);
            }
            else if (memcmp(str, "cero_rating", 11) == 0)
            {
               if (val_string && *val_string)
                  db_info->cero_rating = strdup(val_string);
            }
            else if (memcmp(str, "pegi_rating", 11) == 0)
            {
               if (val_string && *val_string)
                  db_info->pegi_rating = strdup(val_string);
            }
            else if (memcmp(str, "edge_rating", 11) == 0)
               db_info->edge_magazine_rating = (unsigned)val->val.uint_;
            else if (memcmp(str, "tgdb_rating", 11) == 0)
               db_info->tgdb_rating = (unsigned)val->val.uint_;
            else if (memcmp(str, "edge_review", 11) == 0)
            {
               if (val_string && *val_string)
                  db_info->edge_magazine_review = strdup(val_string);
            }
            else if (memcmp(str, "releaseyear", 11) == 0)
               db_info->releaseyear = (unsigned)val->val.uint_;
            break;

         case 12:
            if (memcmp(str, "elspa_rating", 12) == 0)
            {
               if (val_string && *val_string)
                  db_info->elspa_rating = strdup(val_string);
            }
            else if (memcmp(str, "releasemonth", 12) == 0)
               db_info->releasemonth = (unsigned)val->val.uint_;
            else if (memcmp(str, "achievements", 12) == 0)
               db_info->achievements = (int)val->val.uint_;
            break;

         case 14:
            if (memcmp(str, "famitsu_rating", 14) == 0)
               db_info->famitsu_magazine_rating = (unsigned)val->val.uint_;
            else if (memcmp(str, "enhancement_hw", 14) == 0)
            {
               if (val_string && *val_string)
                  db_info->enhancement_hw = strdup(val_string);
            }
            break;

         case 17:
            if (memcmp(str, "console_exclusive", 17) == 0)
               db_info->console_exclusive = (int)val->val.uint_;
            break;

         case 18:
            if (memcmp(str, "platform_exclusive", 18) == 0)
               db_info->platform_exclusive = (int)val->val.uint_;
            break;

         default:
            break;
      }
   }

   rmsgpack_dom_value_free(&item);

   return 0;
}

/**
 * database_cursor_iterate_filtered:
 *
 * Like database_cursor_iterate, but only extracts fields specified
 * by the @fields bitmask. Skips strdup/allocation for unrequested
 * fields, eliminating ~30 unnecessary strdup+free per record when
 * only a few fields are needed (e.g. scanner needs crc+name+serial+size).
 *
 * @fields: Bitmask of DB_EXTRACT_* flags. 0 = extract all.
 */
/* Extract @fields from an already-read record.  Split out of
 * database_cursor_iterate_filtered() below so the crc-index path,
 * which reads records by offset rather than through a cursor, fills
 * database_info_t through exactly the same code.
 *
 * Returns 0 when the record was a map and was extracted, 1 otherwise.
 * Does not free @item; the caller owns it. */
/* One field of a record, @str (@str_len octets) its key, into
 * @db_info if @fields asks for it */
static void database_info_fill_field(database_info_t *db_info,
      unsigned fields, const char *str, size_t str_len,
      const struct rmsgpack_dom_value *val)
{
   switch (str_len)
   {
      case 3:
         if ((fields & DB_EXTRACT_CRC) && memcmp(str, "crc", 3) == 0)
         {
            if (val->type == RDT_BINARY)
            {
               switch (val->val.binary.len)
               {
                  case 1:  db_info->crc32 = *(uint8_t*)val->val.binary.buff; break;
                  case 2:  db_info->crc32 = swap_if_little16(*(uint16_t*)val->val.binary.buff); break;
                  case 4:  db_info->crc32 = swap_if_little32(*(uint32_t*)val->val.binary.buff); break;
                  default: db_info->crc32 = 0; break;
               }
            }
         }
         else if ((fields & DB_EXTRACT_MD5) && memcmp(str, "md5", 3) == 0)
         {
            if (val->type == RDT_BINARY)
               db_info->md5 = bin_to_hex_alloc(
                     (uint8_t*)val->val.binary.buff, val->val.binary.len);
         }
         break;

      case 4:
         if ((fields & DB_EXTRACT_NAME) && memcmp(str, "name", 4) == 0)
         {
            /* Gate on the stored type: string.buff, binary.buff and
             * map.items share an offset in the union, so a
             * mistyped field otherwise strdup()s the wrong kind of
             * data straight into the playlist label.  Matches the
             * md5/sha1 handling above. */
            if (val->type == RDT_STRING)
            {
               const char *vs = val->val.string.buff;
               if (vs && *vs)
                  db_info->name = strdup(vs);
            }
         }
         else if ((fields & DB_EXTRACT_SIZE) && memcmp(str, "size", 4) == 0)
         {
            if (val->type == RDT_UINT)
               db_info->size = val->val.uint_;
            else if (val->type == RDT_INT && val->val.int_ >= 0)
               db_info->size = (uint64_t)val->val.int_;
         }
         else if ((fields & DB_EXTRACT_SHA1) && memcmp(str, "sha1", 4) == 0)
         {
            if (val->type == RDT_BINARY)
               db_info->sha1 = bin_to_hex_alloc(
                     (uint8_t*)val->val.binary.buff, val->val.binary.len);
         }
         break;

      case 6:
         if ((fields & DB_EXTRACT_SERIAL) && memcmp(str, "serial", 6) == 0)
         {
            /* Stored as binary in every shipped database; see the
             * note on val_string in database_info_fill_from_dom's
             * sibling above. */
            if (val->type == RDT_STRING || val->type == RDT_BINARY)
            {
               const char *vs = val->val.string.buff;
               if (vs && *vs)
                  db_info->serial = strdup(vs);
            }
         }
         else if (   (fields & DB_EXTRACT_REGION)
                  && memcmp(str, "region", 6) == 0)
         {
            if (val->type == RDT_STRING || val->type == RDT_BINARY)
            {
               const char *vs = val->val.string.buff;
               if (vs && *vs)
                  db_info->region = strdup(vs);
            }
         }
         break;

      case 8:
         if (   (fields & DB_EXTRACT_ROM_NAME)
             && memcmp(str, "rom_name", 8) == 0)
         {
            if (val->type == RDT_STRING)
            {
               const char *vs = val->val.string.buff;
               if (vs && *vs)
                  db_info->rom_name = strdup(vs);
            }
         }
         break;

      default:
         break;
   }
}

/* Whether database_info_fill_field() takes the field named @str under
 * @fields, so a record walk need read only those values */
static int database_info_field_wanted(unsigned fields, const char *str,
      size_t str_len)
{
   switch (str_len)
   {
      case 3:
         return    ((fields & DB_EXTRACT_CRC) && !memcmp(str, "crc", 3))
                || ((fields & DB_EXTRACT_MD5) && !memcmp(str, "md5", 3));
      case 4:
         return    ((fields & DB_EXTRACT_NAME) && !memcmp(str, "name", 4))
                || ((fields & DB_EXTRACT_SIZE) && !memcmp(str, "size", 4))
                || ((fields & DB_EXTRACT_SHA1) && !memcmp(str, "sha1", 4));
      case 6:
         return    ((fields & DB_EXTRACT_SERIAL) && !memcmp(str, "serial", 6))
                || ((fields & DB_EXTRACT_REGION) && !memcmp(str, "region", 6));
      case 8:
         return (fields & DB_EXTRACT_ROM_NAME) && !memcmp(str, "rom_name", 8);
      default:
         break;
   }
   return 0;
}

static int database_info_fill_from_dom(struct rmsgpack_dom_value *item,
      database_info_t *db_info, unsigned fields)
{
   size_t i;

   if (item->type != RDT_MAP)
      return 1;

   db_info->analog_supported = -1;
   db_info->rumble_supported = -1;
   db_info->coop_supported   = -1;

   for (i = 0; i < item->val.map.len; i++)
   {
      struct rmsgpack_dom_value *key = &item->val.map.items[i].key;
      struct rmsgpack_dom_value *val = &item->val.map.items[i].value;

      if (!key || !val || key->type != RDT_STRING || !key->val.string.buff)
         continue;
      database_info_fill_field(db_info, fields, key->val.string.buff,
            key->val.string.len, val);
   }

   return 0;
}

static int database_cursor_iterate_filtered(libretrodb_cursor_t *cur,
      database_info_t *db_info, unsigned fields)
{
   int rv;
   struct rmsgpack_dom_value item;

   /* Fall back to full extraction if no mask specified */
   if (fields == 0)
      return database_cursor_iterate(cur, db_info);

   if ((rv = libretrodb_cursor_read_item(cur, &item)) != 0)
      return rv == LIBRETRODB_CURSOR_YIELD ? 2 : -1;

   rv = database_info_fill_from_dom(&item, db_info, fields);
   rmsgpack_dom_value_free(&item);
   return rv;
}

static int database_cursor_open(libretrodb_t *db,
      libretrodb_cursor_t *cur, const char *path, const char *query)
{
   const char *err       = NULL;
   libretrodb_query_t *q = NULL;

   if ((libretrodb_open(path, db, false)) != 0)
      return -1;

   if (query)
      q = (libretrodb_query_t*)libretrodb_query_compile(db, query,
      strlen(query), &err);

   if (err || (libretrodb_cursor_open(db, cur, q)) != 0)
   {
      if (q)
         libretrodb_query_free(q);
      libretrodb_close(db);
      return -1;
   }

   if (q)
      libretrodb_query_free(q);

   return 0;
}

/* Types 'cue' and 'gdi' are prioritized */
static bool type_is_prioritized(const char *path)
{
   const char *ext = path_get_extension(path);
   if (ext)
   {
      char e0, e1, e2;

      /* ext[1] and ext[2] were read before anything established the
       * string was that long, and path_get_extension() returns a
       * pointer to the terminator for a path with no extension - a
       * three byte read past the end of the string, on every element
       * of the qsort() comparator below. */
      if (!ext[0] || !ext[1] || !ext[2] || ext[3] != '\0')
         return false;

      e0 = ext[0] | 0x20;
      e1 = ext[1] | 0x20;
      e2 = ext[2] | 0x20;

      return (e0 == 'c' && e1 == 'u' && e2 == 'e')
          || (e0 == 'g' && e1 == 'd' && e2 == 'i');
   }
   return false;
}

static int dir_entry_compare(const void *left, const void *right)
{
   const struct string_list_elem *le = (const struct string_list_elem*)left;
   const struct string_list_elem *re = (const struct string_list_elem*)right;
   bool                            l = type_is_prioritized(le->data);
   bool                            r = type_is_prioritized(re->data);

   return (int) r - (int) l;
}

database_info_handle_t *database_info_dir_init(const char *dir,
      enum database_type type, char *file_exts,
      bool show_hidden_files, bool recursive, bool include_archive,
      struct string_list **content_list)
{
   core_info_list_t *core_info_list = NULL;
   struct string_list       *list   = NULL;
   database_info_handle_t     *db   = (database_info_handle_t*)
      malloc(sizeof(*db));

   if (!db)
      return NULL;

   /* File list will include all supported files, 
    * unless extension list is given */
   if (!file_exts || !*file_exts)
      core_info_get_list(&core_info_list);

   if (!(list = dir_list_new(dir, core_info_list ? core_info_list->all_ext : file_exts,
         false, show_hidden_files,
         include_archive, recursive)))
   {
      free(db);
      return NULL;
   }

   /* dir list prioritize */
   qsort(list->elems, list->size, sizeof(*list->elems), dir_entry_compare);

   db->status             = DATABASE_STATUS_ITERATE;
   db->type               = type;
   *content_list          = list;

   return db;
}

database_info_handle_t *database_info_dir_init_from_list(
      enum database_type type, struct string_list *list)
{
   database_info_handle_t *db = (database_info_handle_t*)
      malloc(sizeof(*db));

   if (!db)
      return NULL;

   /* dir list prioritize - same cue/gdi ordering as
    * database_info_dir_init() */
   qsort(list->elems, list->size, sizeof(*list->elems),
         dir_entry_compare);

   db->status = DATABASE_STATUS_ITERATE;
   db->type   = type;

   return db;
}

database_info_handle_t *database_info_file_init(const char *path,
      enum database_type type, retro_task_t *task, struct string_list **content_list)
{
   union string_list_elem_attr attr;
   struct string_list        *list  = NULL;
   database_info_handle_t      *db  = (database_info_handle_t*)
      malloc(sizeof(*db));

   if (!db)
      return NULL;

   if (!(list = string_list_new()))
   {
      free(db);
      return NULL;
   }

   attr.i                 = 0;
   string_list_append(list, path, attr);

   db->status             = DATABASE_STATUS_ITERATE;
   db->type               = type;
   *content_list          = list;

   return db;
}

void database_info_free(database_info_handle_t *db)
{
/*   if (db)
      string_list_free(db->list);*/
}



/* ------------------------------------------------------------------
 * CRC index
 *
 * The scanner asks each database the same question once per content
 * file - does it hold this crc - and every one of those is a full
 * cursor walk.  Walking once up front and keeping crc -> record
 * offset turns the repeats into a binary search.
 *
 * Entries are sorted by crc so a lookup finds the run of records
 * sharing one.  Matches are then re-sorted by offset before the list
 * is built, because the query path returns records in file order and
 * the scanner takes the first entry that matches; reproducing that
 * order is what makes the two paths interchangeable.
 * ------------------------------------------------------------------ */

/* uint32 offset rather than uint64: paired with the key this packs to
 * 8 bytes where a uint64 would pad the pair to 16, halving what an
 * index costs.  The largest database shipped today is 7.3 MB, so the
 * range is not close to being a constraint, and db_crc_collect()
 * refuses to index anything that would not fit. */
struct db_crc_entry
{
   uint32_t offset;
   uint32_t crc;
};

struct database_info_crc_index
{
   struct db_crc_entry *entries;
   size_t               count;
   char                *rdb_path;
   /* Size range of the indexed records, collected during the same
    * walk.  The scanner otherwise pays two more walks per database
    * for exactly this. */
   uint64_t             size_min;
   uint64_t             size_max;
   bool                 have_size;
   /* (size << 3) | kind of each record named for an archive, sorted,
    * when arc_have; bit kind of arc_unsized is set when a record of
    * that kind has no size.  See db_arc_kind(). */
   uint64_t            *arc_keys;
   size_t               arc_count;
   uint8_t              arc_unsized;
   bool                 arc_have;
   /* One buffered stream on the database, opened on the first hit
    * and kept for the index's lifetime.  A hit reads one record at a
    * known offset; opening the file twice per hit (libretrodb_open
    * for the header, then a fresh 64 KB window in libretrodb_read_at)
    * cost 1214 opens and 36 MB of reads for 607 matches on a 300 KB
    * database.  Opened lazily so that only databases which actually
    * match content hold a file handle - a scan can index every
    * claimed database, and console fd tables are small. */
   intfstream_t        *fd;
};

/* The records a hit reads back are a few hundred bytes; the window
 * only needs to cover the largest one, not the file. */
#define DB_INDEX_READ_WINDOW (16 * 1024)

static intfstream_t *db_index_stream_open(const char *rdb_path)
{
   intfstream_t *fd = intfstream_open_buffered(rdb_path,
         DB_INDEX_READ_WINDOW);
   if (!fd)
      fd = intfstream_open_file(rdb_path, RETRO_VFS_FILE_ACCESS_READ,
            RETRO_VFS_FILE_ACCESS_HINT_NONE);
   return fd;
}

static int db_index_read_at(intfstream_t *fd, uint64_t offset,
      struct rmsgpack_dom_value *out)
{
   if (intfstream_seek(fd, (int64_t)offset,
            RETRO_VFS_SEEK_POSITION_START) < 0)
      return -1;
   return (rmsgpack_dom_read(fd, out) < 0) ? -1 : 0;
}

static void database_info_fields_free(database_info_t *info);

/* The fields @fields asks for, of the record at @offset, read in
 * place: only their values are parsed, every other one is stepped
 * over. What database_info_fill_from_dom() would fill from the record
 * read whole. 0 when filled, 1 when the record is not a map, -1 on a
 * read error (@db_info left empty). */
typedef struct db_index_fill
{
   database_info_t *db_info;
   unsigned fields;
} db_index_fill_t;

static int db_index_fill_want(void *ud, const char *key, size_t key_len)
{
   return database_info_field_wanted(((db_index_fill_t*)ud)->fields,
         key, key_len);
}

static int db_index_fill_take(void *ud, const char *key, size_t key_len,
      rmsgpack_reader_t *rd)
{
   db_index_fill_t *f = (db_index_fill_t*)ud;
   struct rmsgpack_dom_value val;
   if (rmsgpack_dom_read_from(rd, &val) < 0)
      return -1;
   database_info_fill_field(f->db_info, f->fields, key, key_len, &val);
   rmsgpack_dom_value_free(&val);
   return 0;
}

static int db_index_fill_at(intfstream_t *fd, uint64_t offset,
      database_info_t *db_info, unsigned fields)
{
   db_index_fill_t f;
   int rv;
   if (intfstream_seek(fd, (int64_t)offset,
            RETRO_VFS_SEEK_POSITION_START) < 0)
      return -1;
   f.db_info                 = db_info;
   f.fields                  = fields;
   db_info->analog_supported = -1;
   db_info->rumble_supported = -1;
   db_info->coop_supported   = -1;
   if ((rv = rmsgpack_read_map_select(fd, ~(uint64_t)0,
               db_index_fill_want, db_index_fill_take, &f)) == 0)
      return 0;
   database_info_fields_free(db_info);
   memset(db_info, 0, sizeof(*db_info));
   return rv == 2 ? 1 : -1;
}

static void db_index_stream_close(intfstream_t *fd)
{
   if (!fd)
      return;
   intfstream_close(fd);
   free(fd);
}

static int db_crc_by_crc(const void *a, const void *b)
{
   uint32_t x = ((const struct db_crc_entry*)a)->crc;
   uint32_t y = ((const struct db_crc_entry*)b)->crc;
   if (x < y) return -1;
   if (x > y) return  1;
   return 0;
}

static int db_crc_by_offset(const void *a, const void *b)
{
   uint64_t x = ((const struct db_crc_entry*)a)->offset;
   uint64_t y = ((const struct db_crc_entry*)b)->offset;
   if (x < y) return -1;
   if (x > y) return  1;
   return 0;
}

struct db_crc_build
{
   struct db_crc_entry *entries;
   size_t               count;
   size_t               capacity;
   size_t               max_bytes;
   uint64_t             size_min;
   uint64_t             size_max;
   bool                 have_size;
   bool                 failed;
};

static int db_crc_collect(void *ctx, const uint8_t *key, size_t key_len,
      uint64_t offset, const uint64_t *aux)
{
   struct db_crc_build *b = (struct db_crc_build*)ctx;

   if (aux)
   {
      if (!b->have_size)
      {
         b->size_min  = *aux;
         b->size_max  = *aux;
         b->have_size = true;
      }
      else
      {
         if (*aux < b->size_min) b->size_min = *aux;
         if (*aux > b->size_max) b->size_max = *aux;
      }
   }

   /* Only fixed 4-byte crcs are indexable.  Anything else - including
    * a record that carries a size but no crc at all, which arrives
    * here with a zero-length key so its size still counts towards the
    * range above - is left to the query path. */
   if (key_len != 4)
      return 0;

   /* Offsets are held in 32 bits; a database large enough to exceed
    * that is handed to the query path rather than indexed wrongly. */
   if (offset > (uint64_t)0xFFFFFFFFu)
   {
      b->failed = true;
      return 1;
   }

   if (b->count == b->capacity)
   {
      size_t cap = b->capacity ? b->capacity * 2 : 1024;
      struct db_crc_entry *tmp;

      /* Give up rather than exceed the caller's allowance.  A partial
       * index would be worse than none: it would miss matches without
       * saying so. */
      if (b->max_bytes && cap * sizeof(*b->entries) > b->max_bytes)
      {
         b->failed = true;
         return 1;
      }

      if (!(tmp = (struct db_crc_entry*)
               realloc(b->entries, cap * sizeof(*tmp))))
      {
         b->failed = true;
         return 1;                        /* stop the scan */
      }
      b->entries  = tmp;
      b->capacity = cap;
   }

   b->entries[b->count].crc    = ((uint32_t)key[0] << 24)
                               | ((uint32_t)key[1] << 16)
                               | ((uint32_t)key[2] <<  8)
                               |  (uint32_t)key[3];
   b->entries[b->count].offset = (uint32_t)offset;
   b->count++;
   return 0;
}

/* Hands a finished, sorted build's entries to a new index. */
static database_info_crc_index_t *db_crc_index_finish(
      struct db_crc_build *b, const char *rdb_path)
{
   database_info_crc_index_t *idx =
      (database_info_crc_index_t*)calloc(1, sizeof(*idx));

   if (!idx)
      return NULL;

   if (!(idx->rdb_path = strdup(rdb_path)))
   {
      free(idx);
      return NULL;
   }

   idx->entries   = b->entries;
   idx->count     = b->count;
   idx->size_min  = b->size_min;
   idx->size_max  = b->size_max;
   idx->have_size = b->have_size;
   b->entries     = NULL;
   return idx;
}

/* The archive types a rom_name can end in.  A kind is the place here
 * plus one; 0 is none. */
static const char *const db_arc_exts[] = { "zip", "7z", "apk", "rar", "zst", "pkg" };

static unsigned db_arc_kind(const char *ext)
{
   unsigned i;

   if (!ext || !*ext)
      return 0;
   for (i = 0; i < sizeof(db_arc_exts) / sizeof(db_arc_exts[0]); i++)
      if (string_is_equal_noncase(ext, db_arc_exts[i]))
         return i + 1;
   return 0;
}

static int db_arc_by_key(const void *a, const void *b)
{
   uint64_t x = *(const uint64_t*)a;
   uint64_t y = *(const uint64_t*)b;
   if (x < y) return -1;
   if (x > y) return  1;
   return 0;
}

struct db_arc_build
{
   uint64_t *keys;
   size_t    count;
   size_t    capacity;
   size_t    max_bytes;
   uint8_t   unsized;
   bool      failed;
};

static void db_arc_collect(struct db_arc_build *b, const char *name,
      size_t name_len, const uint64_t *size)
{
   const char *dot;
   unsigned    kind;

   /* An unnamed CRC record could be a package. */
   if (!name_len || !(dot = strrchr(name, '.')))
   {
      b->unsized |= (uint8_t)(1u << db_arc_kind("pkg"));
      return;
   }
   if (!(kind = db_arc_kind(dot + 1)))
      return;
   /* A size the key cannot hold counts as none: read whole. */
   if (!size || (*size >> 61))
   {
      b->unsized |= (uint8_t)(1u << kind);
      return;
   }
   if (b->count == b->capacity)
   {
      size_t    cap = b->capacity ? b->capacity * 2 : 256;
      uint64_t *tmp;

      if (   (b->max_bytes && cap * sizeof(*b->keys) > b->max_bytes)
          || !(tmp = (uint64_t*)realloc(b->keys, cap * sizeof(*tmp))))
      {
         b->failed = true;
         return;
      }
      b->keys     = tmp;
      b->capacity = cap;
   }
   b->keys[b->count++] = (*size << 3) | kind;
}

bool database_info_crc_index_may_hold_archive(
      const database_info_crc_index_t *idx, const char *ext, uint64_t size)
{
   unsigned kind = db_arc_kind(ext);
   uint64_t key;
   size_t   lo   = 0;
   size_t   hi;

   if (   !idx || !idx->arc_have || !kind || !size || (size >> 61)
       || (idx->arc_unsized & (1u << kind)))
      return true;
   key = (size << 3) | kind;
   hi  = idx->arc_count;
   while (lo < hi)
   {
      size_t mid = lo + ((hi - lo) / 2);
      if (idx->arc_keys[mid] < key)
         lo = mid + 1;
      else
         hi = mid;
   }
   return lo < idx->arc_count && idx->arc_keys[lo] == key;
}

bool database_info_crc_index_size_range(
      const database_info_crc_index_t *idx, int64_t *min, int64_t *max)
{
   if (!idx || !idx->have_size || !min || !max)
      return false;
   *min = (int64_t)idx->size_min;
   *max = (int64_t)idx->size_max;
   return true;
}

size_t database_info_crc_index_bytes(const database_info_crc_index_t *idx)
{
   if (!idx)
      return 0;
   return idx->count * sizeof(*idx->entries)
      + idx->arc_count * sizeof(*idx->arc_keys) + sizeof(*idx);
}

void database_info_crc_index_free(database_info_crc_index_t *idx)
{
   if (!idx)
      return;
   db_index_stream_close(idx->fd);
   free(idx->entries);
   free(idx->arc_keys);
   free(idx->rdb_path);
   free(idx);
}

size_t database_info_crc_index_count(const database_info_crc_index_t *idx)
{
   return idx ? idx->count : 0;
}

/* Append every entry whose crc is @crc, returning the new count, or
 * (size_t)-1 if the run does not fit.  Truncating instead would hand
 * the caller a shorter list than the query path returns for the same
 * crc, which is a wrong answer rather than a slow one - databases do
 * carry placeholder keys shared by hundreds of records. */
static size_t db_crc_gather(const database_info_crc_index_t *idx,
      uint32_t crc, struct db_crc_entry *out, size_t have, size_t cap)
{
   size_t lo = 0;
   size_t hi = idx->count;

   while (lo < hi)
   {
      size_t mid = lo + ((hi - lo) / 2);
      if (idx->entries[mid].crc < crc)
         lo = mid + 1;
      else
         hi = mid;
   }

   while (lo < idx->count && idx->entries[lo].crc == crc)
   {
      if (have >= cap)
         return (size_t)-1;
      out[have++] = idx->entries[lo++];
   }

   return have;
}

bool database_info_list_lookup_crc(database_info_list_t *list,
      database_info_crc_index_t *idx, const char *rdb_path,
      uint32_t crc, uint32_t archive_crc, unsigned fields)
{
   /* Working set for one lookup.  A run longer than this is handed
    * back to the query path rather than truncated - see
    * db_crc_gather().  It is not rare: at least one shipped database
    * carries a placeholder serial shared by hundreds of records, and
    * assuming a bounded run was always enough is what silently
    * shortened those results before. */
   struct db_crc_entry   hits[32];
   database_info_t      *items = NULL;
   size_t                found = 0;
   size_t                i, kept = 0;

   if (!list)
      return false;
   list->list  = NULL;
   list->count = 0;
   if (!idx)
      return false;

   /* The caller keys its index cache by database position, and that
    * position moves when a matched database is promoted.  Refuse an
    * index that belongs to a different database rather than answering
    * with another system's records: the query path then runs, which
    * is slow but right. */
   if (rdb_path && idx->rdb_path && strcmp(rdb_path, idx->rdb_path))
      return false;

   found = db_crc_gather(idx, crc, hits, found,
         sizeof(hits) / sizeof(hits[0]));
   if (found != (size_t)-1 && archive_crc && archive_crc != crc)
      found = db_crc_gather(idx, archive_crc, hits, found,
            sizeof(hits) / sizeof(hits[0]));

   /* Too many records share this crc to answer from the index; let
    * the query path, which has no such bound, handle it. */
   if (found == (size_t)-1)
      return false;

   if (found == 0)
      return true;                  /* empty result, as a miss returns */

   /* File order, so the scanner sees what the query path showed it. */
   if (found > 1)
      qsort(hits, found, sizeof(hits[0]), db_crc_by_offset);

   if (!(items = (database_info_t*)calloc(found, sizeof(*items))))
      return false;

   if (!idx->fd && !(idx->fd = db_index_stream_open(idx->rdb_path)))
   {
      free(items);
      return false;
   }

   for (i = 0; i < found; i++)
      if (db_index_fill_at(idx->fd, hits[i].offset, &items[kept],
               fields) == 0)
         kept++;

   list->list  = items;
   list->count = kept;
   return true;
}

database_info_list_t *database_info_list_new_crc(
      database_info_crc_index_t *idx, const char *rdb_path,
      uint32_t crc, uint32_t archive_crc, unsigned fields)
{
   database_info_list_t *list = (database_info_list_t*)malloc(sizeof(*list));
   if (list && !database_info_list_lookup_crc(list, idx, rdb_path,
            crc, archive_crc, fields))
   {
      free(list);
      return NULL;
   }
   return list;
}

/* ------------------------------------------------------------------
 * Serial index
 *
 * Disc content is matched on serial rather than crc, and that lookup
 * walks the database exactly like the crc one did.  Same treatment,
 * with one difference: a serial is variable-length, so the index
 * keeps a hash rather than the bytes and the candidate records are
 * read back and compared exactly.  A collision therefore costs an
 * extra record read, never a wrong answer.
 * ------------------------------------------------------------------ */

/* See struct db_crc_entry for why the offset is 32-bit. */
struct db_serial_entry
{
   uint32_t offset;
   uint32_t hash;
};

struct database_info_serial_index
{
   struct db_serial_entry *entries;
   size_t                  count;
   char                   *rdb_path;
   intfstream_t           *fd;       /* see database_info_crc_index */
};

static uint32_t db_serial_hash(const uint8_t *key, size_t len)
{
   uint32_t h = 5381;
   size_t   i;
   for (i = 0; i < len; i++)
      h = ((h << 5) + h) + key[i];
   return h;
}

/* Typed rather than punning the leading field: the previous version
 * read the first eight bytes as a uint64, which only worked while the
 * offset happened to be that wide and would silently have compared
 * offset and key together once it was not. */
static int db_serial_by_offset(const void *a, const void *b)
{
   uint32_t x = ((const struct db_serial_entry*)a)->offset;
   uint32_t y = ((const struct db_serial_entry*)b)->offset;
   if (x < y) return -1;
   if (x > y) return  1;
   return 0;
}

static int db_serial_by_hash(const void *a, const void *b)
{
   uint32_t x = ((const struct db_serial_entry*)a)->hash;
   uint32_t y = ((const struct db_serial_entry*)b)->hash;
   if (x < y) return -1;
   if (x > y) return  1;
   return 0;
}

struct db_serial_build
{
   struct db_serial_entry *entries;
   size_t                  count;
   size_t                  capacity;
   size_t                  max_bytes;
   bool                    failed;
};

static int db_serial_collect(void *ctx, const uint8_t *key, size_t key_len,
      uint64_t offset, const uint64_t *aux)
{
   struct db_serial_build *b = (struct db_serial_build*)ctx;
   (void)aux;

   if (!key_len)
      return 0;

   /* A record can carry the key more than once; one entry per record
    * is enough because the lookup reads the record back anyway. */
   if (b->count && b->entries[b->count - 1].offset == (uint32_t)offset)
      return 0;

   /* See db_crc_collect(). */
   if (offset > (uint64_t)0xFFFFFFFFu)
   {
      b->failed = true;
      return 1;
   }

   if (b->count == b->capacity)
   {
      size_t cap = b->capacity ? b->capacity * 2 : 1024;
      struct db_serial_entry *tmp;

      /* See db_crc_collect(). */
      if (b->max_bytes && cap * sizeof(*b->entries) > b->max_bytes)
      {
         b->failed = true;
         return 1;
      }

      if (!(tmp = (struct db_serial_entry*)
               realloc(b->entries, cap * sizeof(*tmp))))
      {
         b->failed = true;
         return 1;
      }
      b->entries  = tmp;
      b->capacity = cap;
   }

   b->entries[b->count].hash   = db_serial_hash(key, key_len);
   b->entries[b->count].offset = (uint32_t)offset;
   b->count++;
   return 0;
}

/* Hands a finished, sorted build's entries to a new index. */
static database_info_serial_index_t *db_serial_index_finish(
      struct db_serial_build *b, const char *rdb_path)
{
   database_info_serial_index_t *idx =
      (database_info_serial_index_t*)calloc(1, sizeof(*idx));

   if (!idx)
      return NULL;

   if (!(idx->rdb_path = strdup(rdb_path)))
   {
      free(idx);
      return NULL;
   }

   idx->entries = b->entries;
   idx->count   = b->count;
   b->entries   = NULL;
   return idx;
}

/* The three builds, fed by one walk.  Each may grow to the whole
 * budget, so a build of all three can hold three times it until the
 * split at the end. */
struct db_index_build
{
   struct db_crc_build    crc;
   struct db_serial_build serial;
   struct db_arc_build    arc;
   bool                   want_crc;
   bool                   want_serial;
   bool                   want_setfp;
   bool                   want_arc;
   bool                   has_serial;
};

static int db_index_collect(void *ctx, const uint8_t *key, size_t key_len,
      const uint8_t *serial, size_t serial_len, const char *name,
      size_t name_len, uint64_t offset, const uint64_t *aux)
{
   struct db_index_build *b = (struct db_index_build*)ctx;

   /* The walk reads set_fpm1 where it reads the serial.  A record can
    * carry both fingerprints; each indexes it, once when they agree, as
    * for a set with no clones. */
   if (b->want_setfp)
   {
      if (!b->crc.failed)
         db_crc_collect(&b->crc, key, key_len, offset, NULL);
      if (   !b->crc.failed
          && !(   key_len == serial_len
               && !memcmp(key, serial, key_len)))
         db_crc_collect(&b->crc, serial, serial_len, offset, NULL);
      return b->crc.failed;
   }
   if (serial_len)
      b->has_serial = true;
   if (b->want_crc && !b->crc.failed)
      db_crc_collect(&b->crc, key, key_len, offset, aux);
   if (b->want_arc && !b->arc.failed)
      db_arc_collect(&b->arc, name, name_len, aux);
   if (b->want_serial && !b->serial.failed)
      db_serial_collect(&b->serial, serial, serial_len, offset, NULL);

   /* A build that fails stops collecting; the walk stops once every
    * build it feeds has. */
   return    (!b->want_crc    || b->crc.failed)
          && (!b->want_serial || b->serial.failed);
}

/* A bottom-up merge sort that stops after a given number of entries
 * and resumes where it stopped.  Each pass merges pairs of runs of
 * @width from one array into the other: @lo is the pair being merged,
 * @i and @j its cursors.  Stable, so equal keys keep their file
 * order. */
struct db_sort
{
   void   *tmp;
   size_t  width;
   size_t  lo;
   size_t  i;
   size_t  j;
};

/* Moves up to @entries entries.  True once *@base is sorted, or when
 * the scratch array cannot be had, which sets *@failed.  The scratch
 * holds @cap entries, as *@base does, so that a build's capacity stays
 * true of whichever array the sort ends in. */
static bool db_sort_step(struct db_sort *s, void **base, size_t n,
      size_t cap, size_t size, int (*cmp)(const void*, const void*),
      size_t entries, bool *failed)
{
   if (n < 2)
      return true;

   if (!s->tmp)
   {
      if (!(s->tmp = malloc(cap * size)))
      {
         *failed = true;
         return true;
      }
      s->width = 1;
      s->lo    = 0;
      s->i     = 0;
      s->j     = 1;
   }

   while (entries)
   {
      const char *src = (const char*)*base;
      char       *dst = (char*)s->tmp;
      size_t      mid = (s->lo + s->width < n) ? s->lo + s->width : n;
      size_t      hi  = (mid + s->width < n) ? mid + s->width : n;

      for (; entries && (s->i < mid || s->j < hi); entries--)
      {
         size_t k = s->i + s->j - mid;

         if (   s->j >= hi
             || (   s->i < mid
                 && cmp(src + s->j * size, src + s->i * size) >= 0))
            memcpy(dst + k * size, src + s->i++ * size, size);
         else
            memcpy(dst + k * size, src + s->j++ * size, size);
      }
      if (s->i < mid || s->j < hi)
         return false;

      if ((s->lo = hi) >= n)
      {
         /* A pass is done: the runs are now in the other array. */
         void *t   = *base;
         *base     = s->tmp;
         s->tmp    = t;
         s->lo     = 0;
         s->width *= 2;
         if (s->width >= n)
         {
            free(s->tmp);
            s->tmp = NULL;
            return true;
         }
      }
      s->i = s->lo;
      s->j = (s->lo + s->width < n) ? s->lo + s->width : n;
   }
   return false;
}

enum db_index_phase
{
   DB_INDEX_WALK = 0,
   DB_INDEX_SORT_CRC,
   DB_INDEX_SORT_SERIAL,
   DB_INDEX_SORT_ARC,
   DB_INDEX_DONE,
   DB_INDEX_FAILED
};

struct database_info_index_job
{
   struct db_index_build  b;
   struct db_sort         sort;
   libretrodb_scan_t     *scan;
   char                  *rdb_path;
   size_t                 max_bytes;
   unsigned               phase;     /* enum db_index_phase */
};

database_info_index_job_t *database_info_index_job_new(
      const char *rdb_path, size_t max_bytes, unsigned want)
{
   database_info_index_job_t *job;
   libretrodb_t              *db;

   if (   !rdb_path || !*rdb_path
       || !(want & (DATABASE_INFO_INDEX_CRC | DATABASE_INFO_INDEX_SERIAL)))
      return NULL;
   if (!(job = (database_info_index_job_t*)calloc(1, sizeof(*job))))
      return NULL;

   job->b.want_crc         = (want & DATABASE_INFO_INDEX_CRC)    != 0;
   job->b.want_serial      = (want & DATABASE_INFO_INDEX_SERIAL) != 0;
   job->b.want_setfp       = job->b.want_crc
      && (want & DATABASE_INFO_INDEX_SETFP) != 0;
   if (job->b.want_setfp)
      job->b.want_serial   = false;
   job->b.want_arc         = job->b.want_crc && !job->b.want_setfp
      && (want & DATABASE_INFO_INDEX_ARCHIVE_SIZES) != 0;
   job->b.arc.max_bytes    = max_bytes;
   job->b.crc.max_bytes    = max_bytes;
   job->b.serial.max_bytes = max_bytes;
   job->max_bytes          = max_bytes;

   if (   !(job->rdb_path = strdup(rdb_path))
       || !(db = libretrodb_new()))
   {
      database_info_index_job_free(job);
      return NULL;
   }
   if (libretrodb_open(rdb_path, db, false) == 0)
   {
      if (job->b.want_setfp)
         job->scan = libretrodb_scan_begin(db,
               "set_fp1", "set_fpm1", NULL, NULL);
      else
         job->scan = libretrodb_scan_begin(db,
               job->b.want_crc ? "crc" : NULL,
               (want & (DATABASE_INFO_INDEX_SERIAL
                      | DATABASE_INFO_INDEX_HAS_SERIAL)) ? "serial" : NULL,
               job->b.want_crc ? "size" : NULL,
               job->b.want_arc ? "rom_name" : NULL);
      libretrodb_close(db);
   }
   libretrodb_free(db);

   if (!job->scan)
   {
      database_info_index_job_free(job);
      return NULL;
   }
   return job;
}

bool database_info_index_job_step(database_info_index_job_t *job,
      unsigned records, size_t entries)
{
   struct db_index_build *b = &job->b;

   switch (job->phase)
   {
      case DB_INDEX_WALK:
         {
            int rv = libretrodb_scan_step(job->scan, records,
                  db_index_collect, b);

            if (rv > 0)
               return false;
            libretrodb_scan_end(job->scan);
            job->scan  = NULL;
            job->phase = (rv < 0) ? DB_INDEX_FAILED : DB_INDEX_SORT_CRC;
            return rv < 0;
         }
      case DB_INDEX_SORT_CRC:
         if (b->want_crc && !b->crc.failed)
         {
            void *base = b->crc.entries;
            bool  done = db_sort_step(&job->sort, &base, b->crc.count,
                  b->crc.capacity, sizeof(*b->crc.entries), db_crc_by_crc,
                  entries, &b->crc.failed);

            b->crc.entries = (struct db_crc_entry*)base;
            if (!done)
               return false;
         }
         job->phase = DB_INDEX_SORT_SERIAL;
         return false;
      case DB_INDEX_SORT_SERIAL:
         if (b->want_serial && !b->serial.failed)
         {
            void *base = b->serial.entries;
            bool  done = db_sort_step(&job->sort, &base, b->serial.count,
                  b->serial.capacity, sizeof(*b->serial.entries),
                  db_serial_by_hash, entries, &b->serial.failed);

            b->serial.entries = (struct db_serial_entry*)base;
            if (!done)
               return false;
         }
         job->phase = DB_INDEX_SORT_ARC;
         return false;
      case DB_INDEX_SORT_ARC:
         if (b->want_arc && !b->arc.failed)
         {
            void *base = b->arc.keys;
            bool  done = db_sort_step(&job->sort, &base, b->arc.count,
                  b->arc.capacity, sizeof(*b->arc.keys), db_arc_by_key,
                  entries, &b->arc.failed);

            b->arc.keys = (uint64_t*)base;
            if (!done)
               return false;
         }
         job->phase = DB_INDEX_DONE;
         return true;
      default:
         break;
   }
   return true;
}

void database_info_index_job_finish(database_info_index_job_t *job,
      database_info_crc_index_t **crc,
      database_info_serial_index_t **serial, bool *has_serial)
{
   if (crc)
      *crc        = NULL;
   if (serial)
      *serial     = NULL;
   if (has_serial)
      *has_serial = false;

   if (job && job->phase == DB_INDEX_DONE)
   {
      struct db_index_build *b    = &job->b;
      size_t                 left = job->max_bytes;

      if (crc && b->want_crc && !b->crc.failed)
         *crc = db_crc_index_finish(&b->crc, job->rdb_path);
      /* Sizes that would go over the budget are dropped, and the archives
       * they would have gated are read whole. */
      if (   crc && *crc && b->want_arc && !b->arc.failed
          && (   !job->max_bytes
              ||   database_info_crc_index_bytes(*crc)
                 + b->arc.count * sizeof(*b->arc.keys) <= job->max_bytes))
      {
         (*crc)->arc_keys    = b->arc.keys;
         (*crc)->arc_count   = b->arc.count;
         (*crc)->arc_unsized = b->arc.unsized;
         (*crc)->arc_have    = true;
         b->arc.keys         = NULL;
      }

      /* The serial index gets what the crc index leaves. */
      if (job->max_bytes && crc && *crc)
      {
         size_t used = database_info_crc_index_bytes(*crc);
         left        = (used < job->max_bytes)
            ? job->max_bytes - used : 0;
      }

      if (   serial
          && b->want_serial
          && !b->serial.failed
          && (   !job->max_bytes
              || (   left
                  && b->serial.capacity * sizeof(*b->serial.entries)
                     <= left)))
         *serial = db_serial_index_finish(&b->serial, job->rdb_path);

      if (has_serial)
         *has_serial = b->has_serial;
   }
   database_info_index_job_free(job);
}

void database_info_index_job_free(database_info_index_job_t *job)
{
   if (!job)
      return;
   libretrodb_scan_end(job->scan);
   free(job->sort.tmp);
   free(job->b.crc.entries);
   free(job->b.serial.entries);
   free(job->b.arc.keys);
   free(job->rdb_path);
   free(job);
}

size_t database_info_serial_index_bytes(
      const database_info_serial_index_t *idx)
{
   if (!idx)
      return 0;
   return idx->count * sizeof(*idx->entries) + sizeof(*idx);
}

void database_info_serial_index_free(database_info_serial_index_t *idx)
{
   if (!idx)
      return;
   db_index_stream_close(idx->fd);
   free(idx->entries);
   free(idx->rdb_path);
   free(idx);
}

size_t database_info_serial_index_count(
      const database_info_serial_index_t *idx)
{
   return idx ? idx->count : 0;
}

/* True when @item carries @serial in a "serial" field. */
static bool db_record_has_serial(struct rmsgpack_dom_value *item,
      const char *serial, size_t serial_len)
{
   size_t i;

   if (item->type != RDT_MAP)
      return false;

   for (i = 0; i < item->val.map.len; i++)
   {
      struct rmsgpack_dom_value *k = &item->val.map.items[i].key;
      struct rmsgpack_dom_value *v = &item->val.map.items[i].value;

      if (   !k || !v
          || k->type != RDT_STRING || !k->val.string.buff
          || strcmp(k->val.string.buff, "serial"))
         continue;

      if (   v->type == RDT_BINARY
          && v->val.binary.len == serial_len
          && v->val.binary.buff
          && memcmp(v->val.binary.buff, serial, serial_len) == 0)
         return true;

      if (   v->type == RDT_STRING
          && v->val.string.buff
          && strlen(v->val.string.buff) == serial_len
          && memcmp(v->val.string.buff, serial, serial_len) == 0)
         return true;
   }

   return false;
}

database_info_list_t *database_info_list_new_serial(
      database_info_serial_index_t *idx, const char *rdb_path,
      const char *serial, unsigned fields)
{
   /* See database_info_list_new_crc(): a run too long to hold goes to
    * the query path rather than being cut short. */
   struct db_serial_entry hits[32];
   database_info_list_t  *list  = NULL;
   database_info_t       *items = NULL;
   size_t                 serial_len;
   uint32_t               want;
   size_t                 lo, hi, found = 0, i, kept = 0;

   if (!idx || !serial || !*serial)
      return NULL;

   /* See database_info_list_new_crc(). */
   if (rdb_path && idx->rdb_path && strcmp(rdb_path, idx->rdb_path))
      return NULL;

   serial_len = strlen(serial);
   want       = db_serial_hash((const uint8_t*)serial, serial_len);

   lo = 0;
   hi = idx->count;
   while (lo < hi)
   {
      size_t mid = lo + ((hi - lo) / 2);
      if (idx->entries[mid].hash < want)
         lo = mid + 1;
      else
         hi = mid;
   }

   while (lo < idx->count && idx->entries[lo].hash == want)
   {
      /* Same rule as the crc index: a run too long to hold is handed
       * back to the query path rather than truncated.  Placeholder
       * serials shared by hundreds of records do occur. */
      if (found >= sizeof(hits) / sizeof(hits[0]))
         return NULL;
      hits[found++] = idx->entries[lo++];
   }

   if (!(list = (database_info_list_t*)calloc(1, sizeof(*list))))
      return NULL;

   if (found == 0)
      return list;

   if (found > 1)
      qsort(hits, found, sizeof(hits[0]), db_serial_by_offset);

   if (!(items = (database_info_t*)calloc(found, sizeof(*items))))
   {
      free(list);
      return NULL;
   }

   if (!idx->fd && !(idx->fd = db_index_stream_open(idx->rdb_path)))
   {
      free(items);
      free(list);
      return NULL;
   }

   for (i = 0; i < found; i++)
   {
      struct rmsgpack_dom_value item;

      if (db_index_read_at(idx->fd, hits[i].offset, &item) != 0)
         continue;

      /* The index matched a hash; this is where it is made exact. */
      if (   db_record_has_serial(&item, serial, serial_len)
          && database_info_fill_from_dom(&item, &items[kept], fields) == 0)
         kept++;

      rmsgpack_dom_value_free(&item);
   }

   list->list  = items;
   list->count = kept;
   return list;
}

database_info_list_t *database_info_list_new(
      const char *rdb_path, const char *query)
{
   return database_info_list_new_filtered(rdb_path, query, 0);
}

/* A database read a record at a time, for a caller that must not
 * hold a frame for a large database. */
static void database_info_fields_free(database_info_t *info);

struct database_info_list_read
{
   libretrodb_t *db;
   libretrodb_cursor_t *cur;
   database_info_t *items;
   database_info_name_t *names;
   struct rmsgpack_string_pool *pool;
   size_t count;
   size_t capacity;
   unsigned fields;
   /* No query: only the names, for the Database Manager's browse.
    * Each record's map is scanned for the "name" key alone, about a
    * tenth of the work of the full extraction. */
   bool names_only;
   bool names_unordered;
   bool failed;
};

void database_info_list_read_abort(database_info_list_read_t *r)
{
   size_t i;
   if (!r)
      return;
   if (r->items)
      for (i = 0; i < r->count; i++)
         database_info_fields_free(&r->items[i]);
   rmsgpack_string_pool_free(r->pool);
   free(r->names);
   free(r->items);
   if (r->db)
   {
      libretrodb_cursor_close(r->cur);
      libretrodb_close(r->db);
      libretrodb_free(r->db);
   }
   if (r->cur)
      libretrodb_cursor_free(r->cur);
   free(r);
}

static bool database_info_read_reserve(database_info_list_read_t *r,
      size_t capacity, bool compact)
{
   size_t size = compact ? sizeof(*r->names) : sizeof(*r->items);
   void *grown;
   if (capacity > (size_t)-1 / size)
      return false;
   grown = realloc(compact ? (void*)r->names : (void*)r->items, capacity * size);
   if (!grown)
      return false;
   if (compact)
      r->names = (database_info_name_t*)grown;
   else
      r->items = (database_info_t*)grown;
   r->capacity = capacity;
   return true;
}

static database_info_list_read_t *database_info_read_begin(
      const char *rdb_path, const char *query, unsigned fields, bool compact)
{
   database_info_list_read_t *r = (database_info_list_read_t*)calloc(1,
         sizeof(*r));
   if (!r)
      return NULL;
   r->fields     = fields;
   r->names_only = !query;
   /* Initial capacity: no realloc churn for a small database, less
    * for a large one */
   if (     !(r->db    = libretrodb_new())
         || !(r->cur   = libretrodb_cursor_new())
         || database_cursor_open(r->db, r->cur, rdb_path, query) != 0
         || !database_info_read_reserve(r, r->names_only ? 256 : 64, compact))
   {
      database_info_list_read_abort(r);
      return NULL;
   }
   return r;
}

database_info_list_read_t *database_info_list_read_begin(
      const char *rdb_path, const char *query, unsigned fields)
{
   return database_info_read_begin(rdb_path, query, fields, false);
}

database_info_list_read_t *database_info_names_read_begin(const char *path)
{
   return database_info_read_begin(path, NULL, 0, true);
}

/* Room for one more record, growing geometrically */
static bool database_info_list_read_room(database_info_list_read_t *r)
{
   return r->count < r->capacity ||
         (r->capacity <= (size_t)-1 / 2 &&
          database_info_read_reserve(r, r->capacity * 2, r->names != NULL));
}

int database_info_list_read_step(database_info_list_read_t *r,
      bool (*budget_cb)(void *userdata), void *userdata)
{
   bool progressed = false;

   if (!r || r->failed)
      return -1;

   for (;;)
   {
      if (progressed && budget_cb && !budget_cb(userdata))
         return 0;
      progressed = true;

      if (r->names_only)
      {
         /* The name alone: the record's other values are stepped over */
         char *found_name = NULL;
         if (libretrodb_cursor_read_string_field_pool(r->cur, "name",
                  sizeof("name") - 1, &found_name, r->names ? &r->pool : NULL) != 0)
            return 1;
         if (!found_name)
            continue;
         /* Out of memory: the names so far, as the read always gave */
         if (!database_info_list_read_room(r))
         {
            if (!r->names)
               free(found_name);
            return 1;
         }
         if (r->names)
         {
            if (!r->names_unordered && r->count &&
                  strcasecmp(r->names[r->count - 1].name, found_name) > 0)
               r->names_unordered = true;
            r->names[r->count].name  = found_name;
            r->names[r->count].index = r->count;
            r->count++;
            continue;
         }
         memset(&r->items[r->count], 0, sizeof(r->items[r->count]));
         r->items[r->count++].name = found_name;
      }
      else
      {
         database_info_t db_info;
         int ret;
         memset(&db_info, 0, sizeof(db_info));
         /* A sparse query passes over many records a read: it gets the
          * budget too, between them */
         libretrodb_cursor_set_budget(r->cur, budget_cb, userdata);
         ret = database_cursor_iterate_filtered(r->cur, &db_info,
               r->fields);
         libretrodb_cursor_set_budget(r->cur, NULL, NULL);
         if (ret == -1)
            return 1;
         if (ret == 2)
            return 0;
         if (ret != 0)
            continue;
         if (!database_info_list_read_room(r))
         {
            database_info_fields_free(&db_info);
            r->failed = true;
            return -1;
         }
         memcpy(&r->items[r->count++], &db_info, sizeof(db_info));
      }
   }
}

database_info_list_t *database_info_list_read_end(
      database_info_list_read_t *r)
{
   database_info_list_t *list;
   if (!r)
      return NULL;
   if (     r->failed || r->names
         || !(list = (database_info_list_t*)malloc(sizeof(*list))))
   {
      database_info_list_read_abort(r);
      return NULL;
   }
   list->list  = r->items;
   list->count = r->count;
   r->items    = NULL;
   r->count    = 0;
   database_info_list_read_abort(r);
   return list;
}

database_info_names_t *database_info_names_read_end(database_info_list_read_t *r)
{
   database_info_names_t *names = NULL;
   if (r && r->names && !r->failed &&
         (names = (database_info_names_t*)malloc(sizeof(*names))))
   {
      names->pool = r->pool;
      r->pool = NULL;
      names->needs_sort = r->names_unordered;
      names->list  = r->names;
      names->count = r->count;
      r->names = NULL;
      r->count = 0;
   }
   database_info_list_read_abort(r);
   return names;
}

void database_info_names_free(database_info_names_t *names)
{
   if (!names)
      return;
   rmsgpack_string_pool_free(names->pool);
   free(names->list);
   free(names);
}

database_info_list_t *database_info_list_new_filtered(
      const char *rdb_path, const char *query, unsigned fields)
{
   database_info_list_read_t *r = database_info_list_read_begin(rdb_path,
         query, fields);
   if (!r)
      return NULL;
   if (database_info_list_read_step(r, NULL, NULL) < 0)
   {
      database_info_list_read_abort(r);
      return NULL;
   }
   return database_info_list_read_end(r);
}

/* Frees one record's strings, leaving it empty */
static void database_info_fields_free(database_info_t *info)
{

   if (info->name)
      free(info->name);
   if (info->rom_name)
      free(info->rom_name);
   if (info->serial)
      free(info->serial);
   if (info->genre)
      free(info->genre);
   if (info->category)
      free(info->category);
   if (info->language)
      free(info->language);
   if (info->region)
      free(info->region);
   if (info->score)
      free(info->score);
   if (info->media)
      free(info->media);
   if (info->controls)
      free(info->controls);
   if (info->artstyle)
      free(info->artstyle);
   if (info->gameplay)
      free(info->gameplay);
   if (info->narrative)
      free(info->narrative);
   if (info->pacing)
      free(info->pacing);
   if (info->perspective)
      free(info->perspective);
   if (info->setting)
      free(info->setting);
   if (info->visual)
      free(info->visual);
   if (info->vehicular)
      free(info->vehicular);
   if (info->tags)
      free(info->tags);
   if (info->description)
      free(info->description);
   if (info->publisher)
      free(info->publisher);
   if (info->developer)
      free(info->developer);
   if (info->origin)
      free(info->origin);
   if (info->franchise)
      free(info->franchise);
   if (info->edge_magazine_review)
      free(info->edge_magazine_review);

   if (info->cero_rating)
      free(info->cero_rating);
   if (info->pegi_rating)
      free(info->pegi_rating);
   if (info->enhancement_hw)
      free(info->enhancement_hw);
   if (info->elspa_rating)
      free(info->elspa_rating);
   if (info->esrb_rating)
      free(info->esrb_rating);
   if (info->bbfc_rating)
      free(info->bbfc_rating);
   if (info->sha1)
      free(info->sha1);
   if (info->md5)
      free(info->md5);

   info->name                 = NULL;
   info->rom_name             = NULL;
   info->serial               = NULL;
   info->genre                = NULL;
   info->description          = NULL;
   info->publisher            = NULL;
   info->developer            = NULL;
   info->origin               = NULL;
   info->franchise            = NULL;
   info->edge_magazine_review = NULL;
   info->cero_rating          = NULL;
   info->pegi_rating          = NULL;
   info->enhancement_hw       = NULL;
   info->elspa_rating         = NULL;
   info->esrb_rating          = NULL;
   info->bbfc_rating          = NULL;
   info->sha1                 = NULL;
   info->md5                  = NULL;
}

/* Moves between budget checks */
#define DATABASE_INFO_REORDER_BATCH 64
#define DATABASE_INFO_ORDER(order, stride, j) \
   (*(size_t*)((char*)(order) + (j) * (stride)))

bool database_info_list_reorder_step(database_info_list_t *list,
      database_info_reorder_t *r, size_t *order, size_t stride,
      bool (*budget_cb)(void *userdata), void *userdata)
{
   size_t i, moves = 0;
   if (!list || !r || !order)
      return true;
   for (i = r->start; i < list->count; i++)
   {
      size_t j = r->in_cycle ? r->at : i;
      size_t k = DATABASE_INFO_ORDER(order, stride, j);
      if (k == (size_t)-1)
         continue;
      if (!r->in_cycle)
      {
         /* A fixed point consumes its index without moving a record. */
         if (k == i)
         {
            DATABASE_INFO_ORDER(order, stride, i) = (size_t)-1;
            continue;
         }
         r->held     = list->list[i];
         r->in_cycle = true;
      }
      while (k != i)
      {
         if (     budget_cb
               && !(++moves % DATABASE_INFO_REORDER_BATCH)
               && !budget_cb(userdata))
         {
            r->at    = j;
            r->start = i;
            return false;
         }
         /* Position j's record is the held one or a copy of the one
          * moved on from it: overwritten, nothing lost */
         list->list[j]                        = list->list[k];
         DATABASE_INFO_ORDER(order, stride, j) = (size_t)-1;
         j                                    = k;
         k                                    = DATABASE_INFO_ORDER(order, stride, j);
      }
      list->list[j]                        = r->held;
      DATABASE_INFO_ORDER(order, stride, j) = (size_t)-1;
      r->in_cycle                          = false;
   }
   r->start = list->count;
   return true;
}

void database_info_list_reorder_abort(database_info_list_t *list,
      database_info_reorder_t *r)
{
   /* Where the cycle has got to is a copy of the record moved on from
    * there: the held one goes over it */
   if (list && r && r->in_cycle)
      list->list[r->at] = r->held;
   if (r)
      r->in_cycle = false;
}

void database_info_list_free(database_info_list_t *database_info_list)
{
   size_t i;

   if (!database_info_list)
      return;

   for (i = 0; i < database_info_list->count; i++)
      database_info_fields_free(&database_info_list->list[i]);

   free(database_info_list->list);
}
