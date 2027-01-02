/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (file_path.c).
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

#include <retro_posix_source.h>

#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <string.h>
#include <time.h>
#include <locale.h>
#include <ctype.h>

#include <sys/stat.h>

#include <boolean.h>
#include <retro_atomic.h>
#include <file/file_path.h>
#include <retro_miscellaneous.h>
#include <time/rtime.h>

/* TODO: There are probably some unnecessary things on this huge include list now but I'm too afraid to touch it */
#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#endif
#ifdef __HAIKU__
#include <kernel/image.h>
#endif
#ifndef __MACH__
#include <compat/strl.h>
#include <compat/posix_string.h>
#endif
#include <encodings/utf.h>

#ifdef _WIN32
#include <direct.h>
#include <wchar.h>
#if !defined(_XBOX) && !defined(__WINRT__)
#include <windows.h>
#endif
#else
#include <unistd.h> /* stat() is defined here */
#endif

#if !defined(RARCH_CONSOLE) && defined(RARCH_INTERNAL)
#ifdef __WINRT__
#include <uwp/uwp_func.h>
#endif
#endif

/* Time format strings with AM-PM designation require special
 * handling due to platform dependence */
size_t strftime_am_pm(char *s, size_t len, const char* format,
      const void *ptr)
{
   /* The host's LC_TIME is taken once: setting it on every call cost a
    * locale reload each time and raced every other thread's strftime */
   static retro_atomic_int_t strftime_locale_set =
         RETRO_ATOMIC_INT_INITIALIZER(0);
   const struct tm *timeptr = (const struct tm*)ptr;
   size_t _len;
#if defined(_WIN32) && !defined(_XBOX) && !defined(UNICODE)
   size_t i;
#endif

   if (!retro_atomic_load_acquire_int(&strftime_locale_set))
   {
      setlocale(LC_TIME, "");
      retro_atomic_store_release_int(&strftime_locale_set, 1);
   }

   /* A buffer too short leaves strftime()'s output unspecified */
   if (!(_len = strftime(s, len, format, timeptr)))
   {
      if (len)
         *s = '\0';
      return 0;
   }

#if defined(_WIN32) && !defined(_XBOX) && !defined(UNICODE)
   /* Only Windows writes the local codepage; an ASCII result is
    * already UTF-8, any other converts in place */
   for (i = 0; i < _len; i++)
      if ((unsigned char)s[i] >= 0x80)
         break;
   if (i < _len && local_to_utf8_string(s, s, len))
      _len = strlen(s);
#endif
   return _len;
}

/**
 * Create a new linked list with one node in it
 * The path on this node will be set to NULL
**/
struct path_linked_list* path_linked_list_new(void)
{
   struct path_linked_list* paths_list =
      (struct path_linked_list*)malloc(sizeof(*paths_list));
   if (!paths_list)
      return NULL;
   paths_list->next = NULL;
   paths_list->path = NULL;
   return paths_list;
}

/**
 * path_linked_list_free:
 *
 * Free the entire linked list
 **/
void path_linked_list_free(struct path_linked_list *in_path_llist)
{
   struct path_linked_list *node_tmp = in_path_llist;
   while (node_tmp)
   {
      struct path_linked_list *hold = node_tmp;
      node_tmp = node_tmp->next;
      free(hold->path); /* free(NULL) is safe per C89 */
      free(hold);
   }
}

/**
 * path_linked_list_add_path:
 *
 * Add a node to the linked list with this path
 * If the first node's path if it's not yet set the path
 * on this node instead
**/
void path_linked_list_add_path(struct path_linked_list *in_path_llist,
      char *path)
{
   /* If the first item does not have a path this is
      a list which has just been created, so we just fill
      the path for the first item
   */
   if (!in_path_llist->path)
      in_path_llist->path = strdup(path);
   else
   {
      struct path_linked_list *node =
         (struct path_linked_list*)malloc(sizeof(*node));

      if (node)
      {
         struct path_linked_list *tail = in_path_llist;

         node->next = NULL;
         node->path = strdup(path);

         while (tail->next)
            tail = tail->next;
         tail->next = node;
      }
   }
}

/**
 * path_get_archive_delim:
 * @path               : path
 *
 * Find delimiter of an archive file. Only the first '#'
 * after a compression extension is considered.
 *
 * @return pointer to the delimiter in the path if it contains
 * a path inside a compressed file, otherwise NULL.
 **/
const char *path_get_archive_delim(const char *path)
{
   /* Find delimiter position
    * > Since filenames may contain '#' characters,
    *   must loop until we find the first '#' that
    *   is directly *after* a compression extension */
   const char *delim = strchr(path, '#');

   while (delim)
   {
      long d = (long)(delim - path);
      /* Check whether this is a known archive type */
      if (d > 3)
      {
         char c3 = delim[-3] | 0x20;
         char c2 = delim[-2] | 0x20;
         char c1 = delim[-1] | 0x20;

         /* Check ".7z" */
         if (delim[-3] == '.' && delim[-2] == '7' && c1 == 'z')
            return delim;

         if (d > 4)
         {
            char c4 = delim[-4];

            if (c4 == '.')
            {
               /* Check ".zip" or ".zst" */
               if (c3 == 'z')
               {
                  if (c2 == 'i' && c1 == 'p')
                     return delim;
                  if (c2 == 's' && c1 == 't')
                     return delim;
               }
               /* Check ".apk" */
               else if (c3 == 'a' && c2 == 'p' && c1 == 'k')
                  return delim;
               /* Check ".rar" */
               else if (c3 == 'r' && c2 == 'a' && c1 == 'r')
                  return delim;
               /* Check ".bz2" */
               else if (c3 == 'b' && c2 == 'z' && delim[-1] == '2')
                  return delim;
            }
         }
      }

      delim++;
      delim = strchr(delim, '#');
   }

   return NULL;
}

/**
 * path_get_extension_mutable:
 * @path               : path
 *
 * Returns the last dot in the basename, including a trailing dot,
 * or NULL if there is none. Only write through the returned pointer
 * when the original path is writable.
 **/
char *path_get_extension_mutable(const char *path)
{
   char *dot;
   const char *p;
   if (!path || !(dot = (char*)strrchr(path, '.')))
      return NULL;

   /* The last dot belongs to the basename unless a separator follows
    * it. Leave archive delimiters and literal hashes to path_basename. */
   for (p = dot + 1; *p; p++)
      if (PATH_CHAR_IS_SLASH(*p) || *p == '#')
         return dot < path_basename(path) ? NULL : dot;
   return dot;
}

/**
 * path_get_extension:
 * @path               : path
 *
 * Gets extension of file. Only '.'s
 * after the last slash are considered.
 *
 * @return extension part from the path.
 **/
const char *path_get_extension(const char *path)
{
   const char *dot = path_get_extension_mutable(path);
   return dot && dot[1] ? dot + 1 : "";
}

/**
 * path_remove_extension:
 * @s                  : path
 *
 * Mutates path by removing its extension. Removes all
 * text after and including the last '.'.
 * Only '.'s after the last slash are considered.
 *
 * @return
 * 1) If path has an extension, returns path with the
 *    extension removed.
 * 2) If there is no extension, returns NULL.
 * 3) If path is empty or NULL, returns NULL
 **/
char *path_remove_extension(char *s)
{
   char *last = path_get_extension_mutable(s);
   if (!last)
      return NULL;
   *last = '\0';
   return s;
}

/**
 * path_is_compressed_file:
 * @path               : path
 *
 * Checks if path is a compressed file.
 *
 * @return true if path is a compressed file, otherwise false.
 **/
bool path_is_compressed_file(const char *path)
{
   return path_extension_is_compressed(path_get_extension(path));
}

bool path_extension_is_compressed(const char *ext)
{
   if (!ext)
      return false;
   switch (tolower((unsigned char)ext[0]))
   {
      case '7':
         return tolower((unsigned char)ext[1]) == 'z' && ext[2] == '\0';
      case 'b':
         return tolower((unsigned char)ext[1]) == 'z'
             && ext[2] == '2'
             && ext[3] == '\0';
      case 'a':
         return tolower((unsigned char)ext[1]) == 'p'
             && tolower((unsigned char)ext[2]) == 'k'
             && ext[3] == '\0';
      case 'r':
         return tolower((unsigned char)ext[1]) == 'a'
             && tolower((unsigned char)ext[2]) == 'r'
             && ext[3] == '\0';
      case 'z':
         switch (tolower((unsigned char)ext[1]))
         {
            case 'i':
               return tolower((unsigned char)ext[2]) == 'p'
                   && ext[3] == '\0';
            case 's':
               return tolower((unsigned char)ext[2]) == 't'
                   && ext[3] == '\0';
         }
         break;
   }
   return false;
}

/**
 * fill_pathname:
 * @s                  : output path
 * @in_path            : input  path
 * @replace            : what to replace
 * @len                : buffer size of output path
 *
 * FIXME: Verify
 *
 * Replaces filename extension with 'replace' and outputs result to @s.
 * The extension here is considered to be the string from the last '.'
 * to the end.
 *
 * Only '.'s after the last slash are considered as extensions.
 * If no '.' is present, in_path and replace will simply be concatenated.
 * 'len' is buffer size of 's'.
 * E.g.: in_path = "/foo/bar/baz/boo.c", replace = ".asm" =>
 * s = "/foo/bar/baz/boo.asm"
 * E.g.: in_path = "/foo/bar/baz/boo.c", replace = ""     =>
 * s = "/foo/bar/baz/boo"
 *
 * @return Length of the string copied into @out
 */
size_t fill_pathname(char *s, const char *in_path,
      const char *replace, size_t len)
{
   char *tok   = NULL;
   size_t _len = strlcpy(s, in_path, len);
   if (_len >= len)
      _len = (len > 0) ? len - 1 : 0;
   if (len && (tok = path_get_extension_mutable(s)))
   {
      *tok = '\0'; _len = tok - s;
   }
   /* Removing an extension already left the result terminated. */
   if (*replace)
      _len += strlcpy(s + _len, replace, len - _len);
   return _len;
}

/* Not ".old": retro_vfs_file_rename_impl() uses that as its own aside
 * on several platforms. */
size_t fill_pathname_aside(char *s, const char *in_path, unsigned n,
      size_t len)
{
   char   suffix[PATH_ASIDE_SUFFIX_SIZE];
   size_t suffix_len = 0;
   size_t _len;

   if (!s || !in_path || n < 1 || n > 99)
      return 0;
   if (n > 1)
   {
      suffix[suffix_len++] = '.';
      if (n > 9)
         suffix[suffix_len++] = (char)('0' + n / 10);
      suffix[suffix_len++] = (char)('0' + n % 10);
   }
   memcpy(suffix + suffix_len, ".prev", sizeof(".prev"));
   suffix_len += sizeof(".prev") - 1;
   _len        = strlen(in_path);
   if (_len + suffix_len >= len)
      return 0;
   memcpy(s, in_path, _len);
   memcpy(s + _len, suffix, suffix_len + 1);
   return _len + suffix_len;
}


/**
 * find_last_slash:
 * @str                : path
 * @size               : size of path
 *
 * Find last slash in path. Tries to find
 * a backslash as used for Windows paths,
 * otherwise checks for a regular slash.

 * @return pointer to last slash/backslash found in @str.
 **/
char *find_last_slash(const char *str)
{
#ifdef _WIN32
   char *s1 = (char*)strrchr(str, '/');
   char *s2 = (char*)strrchr(str, '\\');
   if (!s1)
      return s2;
   if (!s2)
      return s1;
   return (s2 > s1) ? s2 : s1;
#else
   return (char*)strrchr(str, '/');
#endif
}

/* The join already knows the stored length. On Windows only the
 * last separator determines which style to append. */
static size_t fill_pathname_slash_len(char *s, size_t len, size_t used)
{
   char slash = PATH_DEFAULT_SLASH_C();
   if (used + 2 > len)
      return used;
#ifdef _WIN32
   {
      size_t i = used;
      while (i && s[i - 1] != '/' && s[i - 1] != '\\')
         i--;
      if (i)
         slash = s[i - 1];
   }
#endif
   if (!used || s[used - 1] != slash)
   {
      s[used++] = slash;
      s[used]   = '\0';
   }
   return used;
}

/**
 * fill_pathname_slash:
 * @s                  : path
 * @len                : size of @s
 *
 * Assumes path is a directory. Appends a slash
 * if not already there.
 **/
size_t fill_pathname_slash(char *s, size_t len)
{
   return fill_pathname_slash_len(s, len, strlen(s));
}

/**
 * fill_pathname_dir:
 * @s                  : input directory path
 * @in_basename        : input basename to be appended to @s
 * @replace            : replacement to be appended to @in_basename
 * @size               : size of buffer
 *
 * Appends basename of 'in_basename', to 's', along with 'replace'.
 * Basename of in_basename is the string after the last '/' or '\\',
 * i.e the filename without directories.
 *
 * If in_basename has no '/' or '\\', the whole 'in_basename' will be used.
 * 'size' is buffer size of 's'.
 *
 * E.g..: s = "/tmp/some_dir", in_basename = "/some_content/foo.c",
 * replace = ".asm" => s = "/tmp/some_dir/foo.c.asm"
 **/
/* Appends @in to the @_len bytes already in @s and returns the new
 * length, never more than @len - 1.
 *
 * strlcpy() reports the length of its *source*, so an accumulator that
 * adds the return value passes @len as soon as one part does not fit.
 * The 'len - _len' handed to the next call then underflows to a huge
 * size_t, and that call writes at 's + _len' -- already past the end --
 * with no effective bound.  Clamping on the way in keeps the size
 * argument sane, and on the way out keeps the accumulator inside the
 * buffer for whatever the caller does next. */
static size_t path_strlcat(char *s, size_t _len, const char *in, size_t len)
{
   if (!len)
      return 0;
   if (_len > len - 1)
      _len   = len - 1;
   _len      += strlcpy(s + _len, in, len - _len);
   if (_len > len - 1)
      _len    = len - 1;
   return _len;
}

size_t fill_pathname_dir(char *s, const char *in_basename,
      const char *replace, size_t len)
{
   size_t _len  = fill_pathname_slash(s, len);
   _len         = path_strlcat(s, _len, path_basename(in_basename), len);
   _len         = path_strlcat(s, _len, replace, len);
   return _len;
}

/**
 * fill_pathname_base:
 * @s                  : output path
 * @in_path            : input path
 * @len                : size of output path
 *
 * Copies basename of @in_path into @s.
 *
 * @return Length of the string copied into @s
 **/
size_t fill_pathname_base(char *s, const char *in_path, size_t len)
{
   const char     *ptr = path_basename(in_path);
   if (ptr)
      return strlcpy(s, ptr, len);
   return strlcpy(s, in_path, len);
}

/**
 * fill_pathname_basedir:
 * @s                  : output directory
 * @in_path            : input path
 * @len                : size of output directory
 *
 * Copies base directory of @in_path into @s.
 * If in_path is a path without any slashes (relative current directory),
 * @s will get path "./".
 *
 * @return Length of the string copied in @s
 **/
size_t fill_pathname_basedir(char *s, const char *in_path, size_t len)
{
   if (s != in_path)
      strlcpy(s, in_path, len);
   return path_basedir(s);
}

/**
 * fill_pathname_parent_dir_name:
 * @s                  : output string
 * @in_dir             : input directory
 * @len                : size of @s
 *
 * Copies only the parent directory name of @in_dir into @s.
 * The two buffers must not overlap. Removes trailing '/'.
 *
 * @return Length of the string copied into @s
 **/
static int path_hex_digit(char c)
{
   if (c >= '0' && c <= '9')
      return c - '0';
   if (c >= 'A' && c <= 'F')
      return c - ('A' - 10);
   if (c >= 'a' && c <= 'f')
      return c - ('a' - 10);
   return -1;
}

/* The next byte of a percent-encoded run, -1 at its end. %00 stays
 * literal, as the SAF VFS decodes a serialized tree. */
static int path_percent_next(const char **in, const char *end)
{
   const char *p = *in;
   int         hi, lo;
   if (p >= end)
      return -1;
   if (     *p == '%'
         && end - p >= 3
         && (hi = path_hex_digit(p[1])) >= 0
         && (lo = path_hex_digit(p[2])) >= 0
         && (hi | lo))
   {
      *in = p + 3;
      return (hi << 4) | lo;
   }
   *in = p + 1;
   return (unsigned char)*p;
}

/* The folder a saf://<tree> segment names: the last component of the
 * tree's document ID ("primary:Games/Roms" -> "Roms"), empty for a
 * volume root or a tree that is not a plain folder grant.
 *
 * The segment is the tree URI with its '%' and '/' escaped, and the
 * document ID inside it is escaped again, so the name is decoded in
 * two layers straight into @s. */
static size_t path_saf_tree_name(char *s, const char *seg,
      const char *seg_end, size_t len)
{
   static const char tree[] = "/tree/";
   const char *p            = seg;
   size_t      n            = 0;
   bool        overflow     = false;

   if (!len)
      return 0;
   s[0] = '\0';

   /* Up to the end of "/tree/" in the once-decoded URI */
   for (;;)
   {
      const char *q = p;
      size_t      i = 0;
      while (tree[i] && path_percent_next(&q, seg_end) == tree[i])
         ++i;
      if (!tree[i])
      {
         p = q;
         break;
      }
      if (path_percent_next(&p, seg_end) < 0)
         return 0;
   }

   /* The document ID, decoded once more; each '/' or ':' starts the
    * name over. A '/' left after the first decode means the tree
    * already points at a document. */
   for (;;)
   {
      int c = path_percent_next(&p, seg_end);
      if (c < 0)
         break;
      if (c == '/')
      {
         s[0] = '\0';
         return 0;
      }
      if (c == '%')
      {
         const char *q = p;
         int         d1 = path_percent_next(&q, seg_end);
         int         d2 = path_percent_next(&q, seg_end);
         int         hi = d1 < 0 ? -1 : path_hex_digit((char)d1);
         int         lo = d2 < 0 ? -1 : path_hex_digit((char)d2);
         if (hi >= 0 && lo >= 0 && (hi | lo))
         {
            c = (hi << 4) | lo;
            p = q;
         }
      }
      if (c == '/' || c == ':')
      {
         n        = 0;
         overflow = false;
         continue;
      }
      if (n + 1 >= len)
         overflow = true;
      else
         s[n++] = (char)c;
   }

   if (overflow)
      n = 0;
   s[n] = '\0';
   return n;
}

size_t fill_pathname_parent_dir_name(char *s,
   const char *in_dir, size_t len)
{
   const char *end, *parent_end;

   if (len)
      s[0] = '\0';

   end = in_dir + strlen(in_dir);

   /* Skip trailing slash */
   if (end > in_dir && (end[-1] == '/' || end[-1] == '\\'))
      --end;

   /* Find slash before the last component  
    * (the filename/deepest dir) */
   parent_end = end;
   while (parent_end > in_dir 
         && parent_end[-1] != '/' && parent_end[-1] != '\\')
      --parent_end;

   /* parent_end now points past the slash that ends the parent dir.
    * Move back over that slash, then find the start of the parent 
    * name. */
   if (parent_end > in_dir)
   {
      const char *parent_start;
      --parent_end; /* skip the slash itself */
      parent_start = parent_end;
      while (parent_start > in_dir 
            && parent_start[-1] != '/' 
            && parent_start[-1] != '\\')
         --parent_start;

      /* Directly under a SAF tree the parent component is the
       * serialized tree URI, not a folder name */
      if (     parent_start == in_dir + (sizeof("saf://") - 1)
            && !strncmp(in_dir, "saf://", (sizeof("saf://") - 1)))
         return path_saf_tree_name(s, parent_start, parent_end, len);

      if (parent_end > parent_start && len)
      {
         size_t n = (size_t)(parent_end - parent_start);
         if (n >= len)
            n = len - 1;
         memcpy(s, parent_start, n);
         s[n] = '\0';
         return n;
      }
   }
   return 0;
}

/**
 * fill_pathname_parent_dir:
 * @s                  : output directory
 * @in_dir             : input directory
 * @len                : size of @s
 *
 * Copies parent directory of @in_dir into @s.
 * Assumes @in_dir is a directory. Keeps trailing '/'.
 * If the path was already at the root directory,
 * @s will be an empty string.
 **/
size_t fill_pathname_parent_dir(char *s,
      const char *in_dir, size_t len)
{
   size_t _len = 0;
   if (s == in_dir)
      _len = strlen(s);
   else
   {
      /* strlcpy() reports the length of @in_dir, so a truncated copy
       * leaves _len past the end of @s; path_parent_dir() would then
       * scan back from outside the buffer. */
      _len = strlcpy(s, in_dir, len);
      if (len && _len > len - 1)
         _len = len - 1;
   }
   return path_parent_dir(s, _len);
}

#ifndef RETRO_DISABLE_HOST_CLOCK
/**
 * fill_dated_filename:
 * @s                  : output filename
 * @ext                : extension of output filename
 * @len                : buffer size of output filename
 *
 * Creates a 'dated' filename prefixed by 'retroarch', and
 * concatenates extension (@ext) to it.
 *
 * E.g.:
 * s = "retroarch-{year}{month}{day}-{Hour}{Minute}{Second}.{@ext}"
 **/
size_t fill_dated_filename(char *s,
      const char *ext, size_t len)
{
   size_t _len;
   struct tm tm_;
   time_t cur_time = time(NULL);
   rtime_localtime(&cur_time, &tm_);
   _len  = strftime(s, len,
         "retroarch-%y%m%d-%H%M%S", &tm_);
   _len += strlcpy(s + _len, ext, len - _len);
   return _len;
}

/**
 * fill_str_dated_filename:
 * @s                  : output filename
 * @in_str             : input string
 * @ext                : extension of output filename
 * @len                : buffer size of output filename
 *
 * Creates a 'dated' filename prefixed by the string @in_str, and
 * concatenates extension (@ext) to it.
 *
 * E.g.:
 * s = "RetroArch-{year}{month}{day}-{Hour}{Minute}{Second}.{@ext}"
 *
 * @return Length of the string copied into @s
 **/
size_t fill_str_dated_filename(char *s,
      const char *in_str, const char *ext, size_t len)
{
   struct tm tm_;
   size_t _len     = 0;
   time_t cur_time = time(NULL);
   rtime_localtime(&cur_time, &tm_);
   _len      = strlcpy(s, in_str, len);
   if (!ext || ext[0] == '\0')
      _len += strftime(s + _len, len - _len, "-%y%m%d-%H%M%S", &tm_);
   else
   {
      _len  += strftime(s + _len, len - _len, "-%y%m%d-%H%M%S.", &tm_);
      _len  += strlcpy(s + _len, ext,    len - _len);
   }
   return _len;
}

#endif /* RETRO_DISABLE_HOST_CLOCK */

/**
 * path_basedir:
 * @s                  : path
 *
 * Extracts base directory by mutating path.
 * Keeps trailing '/'.
 *
 * @return The new size of @s
 **/
size_t path_basedir(char *s)
{
   char *last_slash = NULL;
   if (!s || s[0] == '\0' || s[1] == '\0')
      return (s && s[0] != '\0') ? 1 : 0;
   last_slash       = find_last_slash(s);
   if (last_slash)
   {
      last_slash[1] = '\0';
      return last_slash + 1 - s;
   }
   s[0]             = '.';
   s[1]             = PATH_DEFAULT_SLASH_C();
   s[2]             = '\0';
   return 2;
}

/**
 * path_parent_dir:
 * @s                  : path
 * @len                : length of @path
 *
 * Extracts parent directory by mutating path.
 * Assumes that @s is a directory. Keeps trailing '/'.
 * If the path was already at the root directory, returns empty string
 *
 * @return The new size of @s
 **/
size_t path_parent_dir(char *s, size_t len)
{
   if (!s)
      return 0;

   if (len && PATH_CHAR_IS_SLASH(s[len - 1]))
   {
      char *last_slash;
      const char *scheme = strstr(s, "://");
      const char *q;
      bool was_absolute = path_is_absolute(s);

      /* A scheme is only the path's first component: "://" in a
       * folder name of a local path is not one. */
      for (q = s; scheme && q < scheme; q++)
         if (PATH_CHAR_IS_SLASH(*q))
            scheme = NULL;
      if (scheme == s)
         scheme = NULL;

      s[len - 1]        = '\0';
      last_slash        = find_last_slash(s);

      /* The slashes of "scheme://" belong to the root. */
      if (was_absolute && (!last_slash
            || (scheme && last_slash <= scheme + 2)))
      {
         /* We removed the only slash from what used 
          * to be an absolute path.
          *
          * On Linux, this goes from "/" to an empty string 
          * and everything works fine, but on Windows, we went 
          * from C:\ to C:, which is not a valid path and that later
          * gets erroneously treated as a relative one by path_basedir 
          * and returns "./".
          * What we really wanted is an empty string. */
         s[0] = '\0';
         return 0;
      }
   }
   return path_basedir(s);
}

/**
 * path_basename:
 * @path               : path
 *
 * Get basename from @path.
 *
 * @return basename from path.
 **/
const char *path_basename(const char *path)
{
   /* We cut either at the first compression-related hash,
    * or we cut at the last slash */
   const char *ptr       = NULL;
   char *last_slash      = find_last_slash(path);
   return ((ptr = path_get_archive_delim(path)) || (ptr = last_slash))
      ? (ptr + 1) : path;
}

/* Specialized version */
/**
 * path_basename_nocompression:
 * @path               : path
 *
 * Specialized version of path_basename().
 * Get basename from @path.
 *
 * @return basename from path.
 **/
const char *path_basename_nocompression(const char *path)
{
   /* We cut at the last slash */
   char *last_slash = find_last_slash(path);
   return (last_slash) ? (last_slash + 1) : path;
}

/**
 * path_is_absolute:
 * @path               : path
 *
 * Checks if @path is an absolute path or a relative path.
 *
 * @return true if path is absolute, false if path is relative.
 **/
bool path_is_absolute(const char *path)
{
   if (path && *path != '\0')
   {
      if (path[0] == '/')
         return true;
      /* VFS URL schemes (smb://, cdrom://, saf://, ...) are absolute. */
      {
         const char *scheme = strstr(path, "://");
         if (scheme && scheme > path)
            return true;
      }
#if defined(_WIN32)
      if (path[0] == '\\' && path[1] == '\\')
         return true;
      if (path[0] && (path[1] == ':') && (path[2] == '/' || path[2] == '\\'))
         return true;
#elif defined(__wiiu__) || defined(VITA)
      {
         const char *sep = strchr(path, ':');
         if (sep && sep[1] == '/')
            return true;
      }
#endif
   }
   return false;
}

/* What follows "://" in a URL (smb://, nfs://, saf://, cdrom://), else
 * NULL.  One letter before it is a drive. */
static char *path_url_root(const char *s)
{
   const char *root = s ? strstr(s, "://") : NULL;
   if (!root || root - s < 2 || strcspn(s, "/\\") < (size_t)(root - s))
      return NULL;
   return (char*)root + 3;
}

/* A URL is no path of this file system, and its "//" is no repeated
 * slash: only "." and ".." are taken out of it, in place, and never
 * the server.  False when @s is not one. */
static bool path_resolve_url(char *s)
{
   char *in, *out;
   char *root = path_url_root(s);
   if (!root)
      return false;
#ifdef _WIN32
   /* What was joined to it may have brought backslashes */
   for (in = root; *in; in++)
      if (*in == '\\')
         *in = '/';
#endif
   root += strcspn(root, "/");
   in    = out = root;
   while (*in)
   {
      /* A slash, and the name after it */
      size_t n = strcspn(in + 1, "/") + 1;
      if (n == 3 && in[1] == '.' && in[2] == '.')
         while (out > root && *--out != '/');
      else if (n != 2 || in[1] != '.')
      {
         memmove(out, in, n);
         out  += n;
      }
      in      += n;
   }
   *out = '\0';
   return true;
}

/**
 * path_resolve_realpath:
 * @s                  : input and output buffer for path
 * @len                : size of @s
 * @resolve_symlinks   : whether to resolve symlinks or not
 *
 * Resolves use of ".", "..", multiple slashes etc in absolute paths.
 *
 * Relative paths are rebased on the current working dir.
 *
 * @return @s if successful, NULL otherwise.
 * Note: Not implemented on consoles
 * Note: Symlinks are only resolved on Unix-likes
 * Note: The current working dir might not be what you expect,
 *       e.g. on Android it is "/"
 *       Use of fill_pathname_resolve_relative() should be preferred
 **/
#if !defined(RARCH_CONSOLE) && !defined(_WIN32)
/* Resolves ".", ".." and repeated slashes in @s by its text alone,
 * rebasing a relative path on the current working directory; no
 * component needs to exist. The caller supplies a separate
 * buffer. Return 1 on success, -1 if more space is needed, else 0. */
static int path_resolve_lexical_buf(const char *s, char *tmp, size_t cap)
{
   size_t t = 0;
   const char *p;
   const char *next;
   const char *buf_end;
   if (!path_is_absolute(s))
   {
      size_t _len;
      size_t s_len;
      if (!getcwd(tmp, cap - 1))
         return errno == ERANGE ? -1 : 0;
      _len  = strlen(tmp);
      t    += _len;
      if (tmp[_len - 1] != '/')
         tmp[t++] = '/';
      if (!s || *s == '\0')
      {
         tmp[t] = '\0';
         return 1;
      }
      s_len = strlen(s);
      if (s_len >= cap - t)
         return -1;
      buf_end = s + s_len;
      p = s;
   }
   else
   {
      /* Leave one byte for the eventual '\0' terminator. */
      for (p = s; *p == '/' && t < cap - 1; p++)
         tmp[t++] = '/';
      if (*p == '/')           /* leading slashes exceed the buffer */
         return -1;
      buf_end = p + strlen(p);
   }
   do
   {
      if (!(next = strchr(p, '/')))
         next = buf_end;
      if (next - p == 2 && p[0] == '.' && p[1] == '.')
      {
         p = next + 1;
         if (t <= 1 || tmp[t - 2] == '/')
            return 0;
         /* "a/b://c" is absolute too, with no slash to stop at */
         t--;
         while (t && tmp[t - 1] != '/')
            t--;
      }
      else if (next - p == 1 && p[0] == '.')
         p = next + 1;
      else if (next - p == 0)
         p += 1;
      else
      {
         /* Include the separator or the final terminator. */
         size_t bytes = (size_t)(next - p) + 1;
         if (bytes > cap - 1 - t)
            return -1;
         memcpy(tmp + t, p, bytes);
         t += bytes;
         p  = next + 1;
      }
   } while (next < buf_end);
   tmp[t] = '\0';
   return 1;
}

bool path_resolve_lexical_into(const char *s, char *tmp)
{
   return path_resolve_lexical_buf(s, tmp, PATH_MAX_LENGTH) == 1;
}

char *path_resolve_lexical(char *s, size_t len)
{
   char local[256];
   char *tmp = local;
   int resolved = path_resolve_lexical_buf(s, tmp, sizeof(local));
   if (resolved < 0)
   {
      if (!(tmp = (char*)malloc(PATH_MAX_LENGTH)))
         return NULL;
      resolved = path_resolve_lexical_buf(s, tmp, PATH_MAX_LENGTH);
   }
   if (resolved == 1)
      strlcpy(s, tmp, len);
   if (tmp != local)
      free(tmp);
   return resolved == 1 ? s : NULL;
}
#endif

#if defined(_WIN32) && defined(RARCH_INTERNAL) && !defined(RARCH_CONSOLE)
/* Return the full byte length of a nonempty path, or zero on failure. */
static size_t path_copy_wide(char *s, size_t len, const wchar_t *path)
{
   int bytes = WideCharToMultiByte(CP_UTF8, 0, path, -1, NULL, 0, NULL, NULL);
   char local[256];
   char *tmp;
   size_t used;

   if (bytes && (size_t)bytes <= len &&
         WideCharToMultiByte(CP_UTF8, 0, path, -1, s, bytes, NULL, NULL))
      return (size_t)bytes - 1;

   /* Preserve byte-wise truncation and the code page fallback. */
   if (!(tmp = utf16_to_utf8_string_buf_or_alloc(path, local, sizeof(local))))
      return 0;
   used = strlcpy(s, tmp, len);
   if (tmp != local)
      free(tmp);
   return used;
}
#endif

#if !defined(RARCH_CONSOLE) && defined(RARCH_INTERNAL)
static char *path_resolve_local(char *s, size_t len, bool resolve_symlinks)
{
#ifdef _WIN32
   wchar_t rel_buf[MAX_PATH];
   wchar_t abs_path[PATH_MAX_LENGTH];
   wchar_t *rel_path = utf8_to_utf16_string_buf_or_alloc(s, rel_buf, ARRAY_SIZE(rel_buf));
   char *ret = NULL;

   if (!rel_path)
      return NULL;
   if (_wfullpath(abs_path, rel_path, PATH_MAX_LENGTH)
         && path_copy_wide(s, len, abs_path))
      ret = s;
   if (rel_path != rel_buf)
      free(rel_path);
   return ret;
#else
   if (resolve_symlinks)
   {
      /* realpath() reads @s and answers in its own buffer: @s is left
       * as it was when it fails */
      char *real_path = realpath(s, NULL);
      if (!real_path)
         return NULL;
      strlcpy(s, real_path, len);
      free(real_path);
      return s;
   }
   return path_resolve_lexical(s, len);
#endif
}
#endif

char *path_resolve_realpath(char *s, size_t len, bool resolve_symlinks)
{
   if (path_resolve_url(s))
      return s;
#if !defined(RARCH_CONSOLE) && defined(RARCH_INTERNAL)
   return path_resolve_local(s, len, resolve_symlinks);
#else
   return NULL;
#endif
}

/**
 * path_relative_to:
 * @s                  : buffer to write the relative path to
 * @path               : path to be expressed relatively
 * @base               : base directory to start out on
 * @len                : size of @s
 *
 * Turns @path into a path relative to @base and writes it to @s.
 *
 * @base is assumed to be a base directory, i.e. a path ending with '/' or '\'.
 * Both @path and @base are assumed to be absolute paths without "." or "..".
 *
 * E.g. path /a/b/e/f.cg with base /a/b/c/d/ turns into ../../e/f.cg
 *
 * @return Length of the string copied into @s
 **/
/* Splits @path and @base at the end of their common leading
 * directories.  Returns false when no relative form exists (Windows
 * paths on different drives, URLs on different servers); the relative
 * form is then @path. */
static bool path_relative_split(const char *path, const char *base,
      const char **trimmed_path, const char **trimmed_base)
{
   size_t i, j;
   const char *root;
#ifdef _WIN32
   if (
            path[0] != '\0'
         && path[1] != '\0'
         && base[0] != '\0'
         && base[1] != '\0'
         && path[1] == ':'
         && base[1] == ':'
         && path[0] != base[0])
      return false;
#endif
   /* Trim common beginning - recognize both slash types */
   for (i = 0, j = 0; path[i] && base[i] && path[i] == base[i]; i++)
      if (PATH_CHAR_IS_SLASH(path[i]))
         j = i + 1;
   if (     ((root = path_url_root(path))
            && j <= (size_t)(root - path) + strcspn(root, "/"))
         || (!root && path_url_root(base)))
      return false;
   *trimmed_path = path + j;
   *trimmed_base = base + i;
   return true;
}

static size_t path_relative_join(char *s, const char *trimmed_path,
      const char *trimmed_base, size_t len)
{
   size_t i;
   size_t _len;
   /* Each segment of base turns into ".." */
   _len = 0;
   for (i = 0; trimmed_base[i]; i++)
   {
      if (PATH_CHAR_IS_SLASH(trimmed_base[i]))
      {
         if (_len + 3 < len)
         {
            s[_len++] = '.';
            s[_len++] = '.';
            s[_len++] = PATH_DEFAULT_SLASH_C();
         }
      }
   }
   s[_len] = '\0';

   _len += strlcpy(s + _len, trimmed_path, len - _len);
   return _len;
}

size_t path_relative_to(char *s,
      const char *path, const char *base, size_t len)
{
   const char *trimmed_path, *trimmed_base;

   /* For different drives, return absolute path */
   if (!path_relative_split(path, base, &trimmed_path, &trimmed_base))
      return strlcpy(s, path, len);

   return path_relative_join(s, trimmed_path, trimmed_base, len);
}

/**
 * fill_pathname_resolve_relative:
 * @s                  : output path
 * @in_refpath         : input reference path
 * @in_path            : input path
 * @len                : size of @s
 *
 * Joins basedir of @in_refpath together with @in_path.
 * If @in_path is an absolute path, s = in_path.
 * E.g.: in_refpath = "/foo/bar/baz.a", in_path = "foobar.cg",
 * s = "/foo/bar/foobar.cg".
 **/
void fill_pathname_resolve_relative(char *s,
      const char *in_refpath, const char *in_path, size_t len)
{
   size_t _len;
   if (path_is_absolute(in_path))
   {
      strlcpy(s, in_path, len);
      return;
   }

   _len = fill_pathname_basedir(s, in_refpath, len);
   strlcpy(s + _len, in_path, len - _len);
   path_resolve_realpath(s, len, false);
}

/**
 * fill_pathname_join:
 * @s                  : output path
 * @dir                : directory
 * @path               : path
 * @len                : size of output path
 *
 * Joins a directory (@dir) and path (@path) together.
 * Makes sure not to get  two consecutive slashes
 * between directory and path.
 *
 * Deprecated. Use fill_pathname_join_special() instead
 * if you can ensure @dir and @s won't overlap.
 *
 * @return Length of the string copied into @s
 **/
size_t fill_pathname_join(char *s, const char *dir,
      const char *path, size_t len)
{
   size_t _len = strlen(dir);

   /* memmove() lands @dir in @s whether or not the two are the
    * same buffer, so the copy needs no aliasing test of its own.
    * Losing that test is what keeps @s written before it is read:
    * a "@s might already be @dir" branch leaves a path on which
    * the separator test below inspects a caller buffer that
    * nothing has written yet, which is what the copy is for.
    * It also covers a partial overlap, which the pointer compare
    * never did.
    *
    * strlcpy() reports the length of its source, so the clamp is
    * what a truncated copy leaves behind rather than what was
    * asked for - @s + @_len stays inside the buffer. */
   if (len)
   {
      if (_len > len - 1)
         _len  = len - 1;
      memmove(s, dir, _len);
      s[_len]  = '\0';
   }
   else
      _len     = 0;

   if (_len)
      _len     = fill_pathname_slash_len(s, len, _len);
   return _len + strlcpy(s + _len, path, len - _len);
}

bool path_append_subdir(char *s, size_t len, const char *subdir)
{
   const char *part = subdir;
   if (!*s || !*subdir || path_is_absolute(subdir))
      return false;
#ifdef _WIN32
   /* A drive, or a stream of a file */
   if (strchr(subdir, ':'))
      return false;
#endif
   while (*part)
   {
      const char *end = part;
      while (*end && !PATH_CHAR_IS_SLASH(*end))
         end++;
      if (end - part == 2 && part[0] == '.' && part[1] == '.')
         return false;
      part = *end ? end + 1 : end;
   }
   if (strlen(s) + strlen(subdir) + 2 > len)
      return false;
   fill_pathname_join(s, s, subdir, len);
   return true;
}

/* fill_pathname_join_special() is a macro alias of
 * fill_pathname_join() - see file_path.h. Historically it was a
 * separate function whose copy could not take an overlapping @s
 * and @dir, which made any aliased call undefined: strlcpy aborts
 * via __chk_fail_overlap under fortified libc on macOS while the
 * portable fallback hides the defect on other platforms.
 * libretro-common is vendored into cores that never see RetroArch's
 * overlap_copy_check CI gate, so the safe semantics have to live in
 * the header rather than in a caller-side contract. */

size_t fill_pathname_join_special_ext(char *s,
      const char *dir,  const char *path,
      const char *last, const char *ext,
      size_t len)
{
   size_t _len = fill_pathname_join(s, dir, path, len);
   if (*s)
      _len     = fill_pathname_slash(s, len);
   _len        = path_strlcat(s, _len, last, len);
   _len        = path_strlcat(s, _len, ext,  len);
   return _len;
}

/**
 * fill_pathname_join_delim:
 * @s                  : output path
 * @dir                : directory
 * @path               : path
 * @delim              : delimiter
 * @len                : size of output path
 *
 * Joins a directory (@dir) and path (@path) together
 * using the given delimiter (@delim).
 **/
size_t fill_pathname_join_delim(char *s, const char *dir,
      const char *path, const char delim, size_t len)
{
   size_t _len;
   /* Behavior of strlcpy is undefined if dst and src overlap */
   if (s == dir)
      _len     = strlen(dir);
   else
      _len     = strlcpy(s, dir, len);
   /* _len is the length of @dir, which strlcpy() reports whether or not
    * it fit, so this has to be a bounds check and not a subtraction that
    * can wrap. */
   if (_len + 2 > len)
      return (len > 0) ? len - 1 : 0;
   s[_len++]   = delim;
   s[_len  ]   = '\0';
   if (path)
      _len     = path_strlcat(s, _len, path, len);
   return _len;
}

size_t fill_pathname_expand_special(char *s, const char *in_path, size_t len)
{
#if !defined(RARCH_CONSOLE) && defined(RARCH_INTERNAL)
   char *start = s;
   if (in_path[0] == '~' || in_path[0] == ':')
   {
      char app_dir[DIR_MAX_LENGTH];

      if (in_path[0] == '~')
         fill_pathname_home_dir(app_dir, sizeof(app_dir));
      else
      {
         app_dir[0] = '\0';
         fill_pathname_application_dir(app_dir, sizeof(app_dir));
      }

      if (*app_dir)
      {
         /* strlcpy() reports the source's length whether or not it
          * fit: a directory longer than @s leaves the result cut
          * there, with nothing appended past the end. */
         size_t _len  = strlcpy(s, app_dir, len);

         if (_len >= len)
            return len ? len - 1 : 0;
         s           += _len;
         len         -= _len;

         if (!PATH_CHAR_IS_SLASH(s[-1]))
         {
            _len      = strlcpy(s, PATH_DEFAULT_SLASH(), len);

            if (_len >= len)
               return (size_t)(s - start) + (len ? len - 1 : 0);
            s        += _len;
            len      -= _len;
         }

         in_path++;
         if (PATH_CHAR_IS_SLASH(*in_path))
            in_path++;
      }
   }
   return (size_t)(s - start) + strlcpy(s, in_path, len);
#else
   return strlcpy(s, in_path, len);
#endif
}

size_t fill_pathname_abbreviate_special(char *s,
      const char *in_path, size_t len)
{
#if !defined(RARCH_CONSOLE) && defined(RARCH_INTERNAL)
   char dir[DIR_MAX_LENGTH];
   size_t dir_len;
   char notation = ':';

   dir[0]  = '\0';
   dir_len = fill_pathname_application_dir(dir, sizeof(dir));
   if (!dir_len || dir_len >= sizeof(dir) || strncmp(in_path, dir, dir_len))
   {
      notation = '~';
      dir_len  = fill_pathname_home_dir(dir, sizeof(dir));
      if (!dir_len || dir_len >= sizeof(dir) || strncmp(in_path, dir, dir_len))
         return strlcpy(s, in_path, len);
   }

   in_path += dir_len;
   if (len < 2)
   {
      if (len)
         *s = '\0';
      return 1;
   }

   s[0] = notation;
   if (PATH_CHAR_IS_SLASH(*in_path))
      return 1 + strlcpy(s + 1, in_path, len - 1);

   /* The matched directory may already include the separator. */
   if (len == 2)
   {
      s[1] = '\0';
      return 2;
   }
   s[1] = PATH_DEFAULT_SLASH_C();
   return 2 + strlcpy(s + 2, in_path, len - 2);
#else
   return strlcpy(s, in_path, len);
#endif
}

static void copy_sanitized_path_part(char *tmp, const char *path_part, size_t len)
{
   size_t i;
   size_t j = 0;
   for (i = 0; j + 1 < len && path_part[i] != '\0'; i++)
   {
      char c = path_part[i];
      /* Skip filesystem-unsafe characters */
      switch (c)
      {
         case '<':
         case '>':
         case ':':
         case '"':
         case '/':
         case '\\':
         case '|':
         case '?':
         case '*':
            break;
         default:
            tmp[j++] = c;
            break;
      }
   }

   tmp[j] = '\0';
}

void fill_pathname_join_sanitized(char *s, const char *dir,
      const char *part, size_t len)
{
   size_t used = strlcpy(s, dir, len);
   if (!part || !*part || used >= len)
      return;
   if (used)
      used = fill_pathname_slash_len(s, len, used);
   copy_sanitized_path_part(s + used, part, len - used);
}

/**
 * pathname_conform_slashes_to_os:
 *
 * @s                  : path
 *
 * Leaf function.
 *
 * Changes the slashes to the correct kind for the OS
 * So forward slash on linux and backslash on Windows
 * (a URL such as smb:// has forward slashes on both)
 **/
void pathname_conform_slashes_to_os(char *s)
{
   /* Conform slashes to OS standard 
    * so we get proper matching */
   char *p;
   char slash = PATH_DEFAULT_SLASH_C();
#ifdef _WIN32
   if (path_url_root(s))
      slash   = '/';
#endif
   for (p = s; *p; p++)
      if (*p == '/' || *p == '\\')
         *p = slash;
}

/**
 * pathname_make_slashes_portable:
 * @s                  : path
 *
 * Leaf function.
 *
 * Change all slashes to forward so they are more
 * portable between Windows and Linux
 **/
void pathname_make_slashes_portable(char *s)
{
   /* Conform slashes to OS standard 
    * so we get proper matching */
   char *p;
   for (p = s; *p; p++)
      if (*p == '/' || *p == '\\')
         *p = '/';
}

/**
 * get_pathname_num_slashes:
 * @in_path            : input path
 *
 * Leaf function.
 *
 * Get the number of slashes in a path.
 *
 * @return number of slashes found in @in_path.
 **/
static int get_pathname_num_slashes(const char *in_path)
{
   int num_slashes = 0;
   const char *p;
   for (p = in_path; *p != '\0'; p++)
   {
      if (PATH_CHAR_IS_SLASH(*p))
         num_slashes++;
   }
   return num_slashes;
}

/* The destination can overlap either input. */
static size_t path_copy_reference_name(char *s, size_t len,
      const char *name, size_t name_len)
{
   if (name_len < len)
      memmove(s, name, name_len + 1);
   else if (len)
   {
      memmove(s, name, len - 1);
      s[len - 1] = '\0';
   }
   return name_len;
}

static size_t path_choose_reference(char *s, size_t len,
      const char *abs_path, const char *ref_path)
{
   const char *trimmed_path, *trimmed_base;
   int rel_slashes;
   size_t _len;

   /* Depth of the relative form: one '..' per directory left in the
    * base past the common prefix, plus what remains of the path */
   if (path_relative_split(abs_path, ref_path, &trimmed_path, &trimmed_base))
   {
      rel_slashes = get_pathname_num_slashes(trimmed_base)
                  + get_pathname_num_slashes(trimmed_path);
      /* A filename alone always wins, including ties. */
      if (!rel_slashes)
         return strlcpy(s, trimmed_path, len);
   }
   else
   {
      trimmed_path = abs_path;
      trimmed_base = "";
      rel_slashes = get_pathname_num_slashes(abs_path);
   }

   _len = fill_pathname_abbreviate_special(s, abs_path, len);

   /* Use the shortest path, preferring the relative path */
   if (rel_slashes <= get_pathname_num_slashes(s))
      _len = path_relative_join(s, trimmed_path, trimmed_base, len);
   return _len;
}

#ifdef UINTPTR_MAX
/* Include the source terminator. Compare distances without forming
 * pointers beyond either buffer. */
static bool path_reference_disjoint(const char *s, size_t len,
      const char *src, size_t n)
{
   uintptr_t out = (uintptr_t)s;
   uintptr_t in  = (uintptr_t)src;
   return out < in ? in - out >= len : out - in > n;
}
#endif

/**
 * fill_pathname_abbreviated_or_relative:
 *
 * Fills the supplied path with either the abbreviated path or
 * the relative path, which ever one has less 
 * depth / number of slashes
 *
 * If lengths of abbreviated and relative paths are the same,
 * the relative path will be used
 * @in_path can be an absolute, relative or abbreviated path
 *
 * @return Length of the string copied into @s
 **/
size_t fill_pathname_abbreviated_or_relative(char *s,
      const char *in_refpath, const char *in_path, size_t len)
{
   size_t _len;
   const char *relative = NULL;
   const char *trimmed_path, *trimmed_base;
   char local[512];
   char *paths, *abs_path, *ref_path;

   /* Nearby absolute paths need no working buffers. Check
    * both separators since the slow path normalizes them below. */
#ifdef _WIN32
   bool absolute = ((in_path[0] >= 'A' && in_path[0] <= 'Z')
                 || (in_path[0] >= 'a' && in_path[0] <= 'z'))
                && in_path[1] == ':' && PATH_CHAR_IS_SLASH(in_path[2]);
#else
   bool absolute = in_path[0] == '/';
#endif
   if (absolute
         && path_relative_split(in_path, in_refpath, &trimmed_path, &trimmed_base)
         && !strpbrk(trimmed_base, "/\\"))
   {
      size_t name_len = strcspn(trimmed_path, "/\\");
      if (!trimmed_path[name_len]
            && (size_t)(trimmed_path - in_path) + name_len < PATH_MAX_LENGTH)
      {
         return path_copy_reference_name(s, len, trimmed_path, name_len);
      }
      /* A child path also wins ties if the output can hold the
       * first slash of an absolute or abbreviated path, including
       * the drive prefix on Windows. */
      if (PATH_CHAR_IS_SLASH(trimmed_path[name_len]) && len >= 4)
      {
         const char *leaf = trimmed_path + name_len + 1;
         size_t leaf_len = strcspn(leaf, "/\\");
         if (!leaf[leaf_len]
               && (size_t)(leaf - in_path) + leaf_len < PATH_MAX_LENGTH)
         {
            size_t path_len = name_len + 1 + leaf_len;
            path_copy_reference_name(s, len, trimmed_path, path_len);
            if (name_len + 1 < len)
               s[name_len] = PATH_DEFAULT_SLASH_C();
            return path_len;
         }
      }
   }

#if !defined(_WIN32) && !defined(RARCH_CONSOLE) && defined(RARCH_INTERNAL)
   /* A plain name under a normalized absolute directory resolves
    * to itself. Leave special prefixes and ambiguous joins to the resolver. */
   if (!absolute && *in_path != '~' && !strpbrk(in_path, ":\\"))
      relative = in_path;
   if (relative && *in_refpath == '/' && *in_path)
   {
      const char *name = in_path;
      size_t name_len;
      if (name[0] == '.' && name[1] == '/')
         name += 2;
      name_len = strcspn(name, "/");
      /* A single subdirectory also wins ties. Both the absolute
       * path and the :/ or ~/ abbreviation contain at least one
       * slash when the output holds two characters. */
      if (name_len && name[name_len] && len >= 3)
      {
         const char *leaf = name + name_len + 1;
         if (*leaf && *leaf != '.')
            name_len += 1 + strcspn(leaf, "/");
      }
      if (name_len && !name[name_len] && name[0] != '.'
            && name_len < PATH_MAX_LENGTH)
      {
         size_t i, dir_len = 0;
         for (i = 0; i < PATH_MAX_LENGTH && in_refpath[i]; i++)
         {
            if (in_refpath[i] == '\\')
               break;
            if (in_refpath[i] == '/')
            {
               if (in_refpath[i + 1] == '/' || in_refpath[i + 1] == '.')
                  break;
               dir_len = i + 1;
            }
         }
         if (i < PATH_MAX_LENGTH && !in_refpath[i]
               && dir_len + (size_t)(name - in_path) + name_len < PATH_MAX_LENGTH)
            return path_copy_reference_name(s, len, name, name_len);
      }
   }
#endif

   /* Absolute inputs need only their clipped lengths. Relative
    * joins and special path expansion need two full work areas. */
   if (absolute)
   {
      size_t n = strlen(in_path);
      size_t m = strlen(in_refpath);
#ifdef UINTPTR_MAX
#ifdef _WIN32
      const char other = '/';
#else
      const char other = '\\';
#endif
      /* Borrow native paths when neither can be overwritten by the
       * intermediate abbreviation or the final relative path. */
      if (n < PATH_MAX_LENGTH && m < PATH_MAX_LENGTH
            && path_reference_disjoint(s, len, in_path, n)
            && path_reference_disjoint(s, len, in_refpath, m)
            && !strchr(in_path, other) && !strchr(in_refpath, other))
         return path_choose_reference(s, len, in_path, in_refpath);
#endif
      if (n >= PATH_MAX_LENGTH)
         n = PATH_MAX_LENGTH - 1;
      if (m >= PATH_MAX_LENGTH)
         m = PATH_MAX_LENGTH - 1;
      paths = n + m + 2 <= sizeof(local) ? local : (char*)malloc(n + m + 2);
      if (!paths)
         goto error;
      abs_path = paths;
      ref_path = paths + n + 1;
      memcpy(abs_path, in_path, n);
      abs_path[n] = '\0';
      memcpy(ref_path, in_refpath, m);
      ref_path[m] = '\0';
      pathname_conform_slashes_to_os(abs_path);
   }
   else
   {
      paths = (char*)malloc(2 * PATH_MAX_LENGTH);
      if (!paths)
         goto error;
      abs_path = paths;
      ref_path = paths + PATH_MAX_LENGTH;
      /* Plain relative paths can be joined directly from the input. */
      if (!relative)
      {
         fill_pathname_expand_special(abs_path, in_path, PATH_MAX_LENGTH);
         pathname_conform_slashes_to_os(abs_path);
         if (!path_is_absolute(abs_path))
            relative = abs_path;
      }
      strlcpy(ref_path, in_refpath, PATH_MAX_LENGTH);
   }
   pathname_conform_slashes_to_os(ref_path);

   /* Resolve a relative path against the referencing file's directory.
    * The join still carries its '..' segments and can be far longer
    * than the result, so it is built at full path size in ref_path
    * (only its directory is needed for the join) and never in @s. */
   if (relative)
   {
      _len = fill_pathname_basedir(ref_path, ref_path, PATH_MAX_LENGTH);
      strlcpy(ref_path + _len, relative, PATH_MAX_LENGTH - _len);
#if !defined(RARCH_CONSOLE) && defined(RARCH_INTERNAL) && !defined(_WIN32)
      /* The join consumed abs_path. Resolve directly into its space,
       * keeping the original join if resolution fails. */
      if (     path_resolve_url(ref_path)
            || !path_resolve_lexical_into(ref_path, abs_path))
#else
      path_resolve_realpath(ref_path, PATH_MAX_LENGTH, false);
#endif
      {
         abs_path = ref_path;
         ref_path = paths;
      }
      pathname_conform_slashes_to_os(abs_path);
      strlcpy(ref_path, in_refpath, PATH_MAX_LENGTH);
      pathname_conform_slashes_to_os(ref_path);
   }

   _len = path_choose_reference(s, len, abs_path, ref_path);
   if (paths != local)
      free(paths);
   return _len;

error:
   if (len)
      *s = '\0';
   return 0;
}

/**
 * path_basedir:
 * @s                  : path
 *
 * Extracts base directory by mutating path.
 * Keeps trailing '/'.
 **/
void path_basedir_wrapper(char *s)
{
   char *last_slash = NULL;
   if (!s || s[0] == '\0' || s[1] == '\0')
      return;
#ifdef HAVE_COMPRESSION
   /* We want to find the directory with the archive in basedir. */
   if ((last_slash  = (char*)path_get_archive_delim(s)))
      *last_slash   = '\0';
#endif
   last_slash       = find_last_slash(s);
   if (!last_slash)
   {
      s[0]          = '.';
      s[1]          = PATH_DEFAULT_SLASH_C();
      s[2]          = '\0';
   }
   else
      last_slash[1] = '\0';
}

#if !defined(RARCH_CONSOLE) && defined(RARCH_INTERNAL)
size_t fill_pathname_application_path(char *s, size_t len)
{
   if (len)
   {
#if defined(_WIN32)
#if defined(LEGACY_WIN32) || defined(LEGACY_WIN32_RUNTIME)
#ifdef LEGACY_WIN32_RUNTIME
      if (win32_needs_local_encoding())
#endif
      {
         DWORD ret = GetModuleFileNameA(NULL, s, len > MAXDWORD ? MAXDWORD : (DWORD)len);
         size_t used = ret < len ? ret : len - 1;
         s[used] = '\0';
         return used;
      }
#endif
#if !defined(LEGACY_WIN32) || defined(LEGACY_WIN32_RUNTIME)
      {
         wchar_t wstr[PATH_MAX_LENGTH];
         DWORD units = GetModuleFileNameW(NULL, wstr, ARRAY_SIZE(wstr));
         if (units && units < ARRAY_SIZE(wstr))
         {
            size_t used;
            wstr[units] = 0;
            if ((used = path_copy_wide(s, len, wstr)))
               return used < len ? used : len - 1;
         }
         s[0] = '\0';
         return 0;
      }
#endif
#elif defined(__APPLE__)
      CFBundleRef bundle = CFBundleGetMainBundle();
      if (bundle)
      {
         size_t rv               = 0;
         CFURLRef bundle_url     = CFBundleCopyBundleURL(bundle);
         CFStringRef bundle_path = CFURLCopyPath(bundle_url);
         CFStringGetCString(bundle_path, s, len, kCFStringEncodingUTF8);
#ifdef HAVE_COCOATOUCH
         {
            /* This needs to be done so that the path becomes
             * /private/var/... and this
             * is used consistently throughout for the 
             * iOS bundle path */
            char resolved_bundle_dir_buf[DIR_MAX_LENGTH] = {0};
            if (realpath(s, resolved_bundle_dir_buf))
            {
               size_t _len = strlcpy(s, resolved_bundle_dir_buf, len - 1);
               /* strlcpy() returns the path's own length: cap it where
                * the copy stopped, so the '/' lands inside @s */
               if (_len > len - 2)
                  _len = len - 2;
               s[  _len]   = '/';
               s[++_len]   = '\0';
               rv          = _len;
            }
         }
#else
         rv = CFStringGetLength(bundle_path);
#endif

         CFRelease(bundle_path);
         CFRelease(bundle_url);
         return rv;
      }
#elif defined(__HAIKU__)
      image_info info;
      int32_t cookie = 0;
      while (get_next_image_info(0, &cookie, &info) == B_OK)
      {
         if (info.type == B_APP_IMAGE)
            return strlcpy(s, info.name, len);
      }
#elif defined(__QNX__)
      char *buff  = (char*)malloc(len);
      size_t _len = 0;
      /* NULL-check the malloc: _cmdname writes through its
       * buffer argument (populates with the command path),
       * NULL-derefs on OOM.  Leave s as it was set by the
       * caller (empty or previous value) and return 0 -
       * callers treat 0 as 'unable to resolve own path' and
       * fall back to argv[0] or similar. */
      if (!buff)
         return 0;
      if (_cmdname(buff))
         _len = strlcpy(s, buff, len);
      free(buff);
      return _len;
#else
      size_t i;
      static const char *exts[] = { "exe", "file", "path/a.out" };
      char link_path[255];
      pid_t pid   = getpid();
      size_t _len = snprintf(link_path, sizeof(link_path), "/proc/%u/",
            (unsigned)pid);

      *s           = '\0';

      /* Linux, BSD and Solaris paths. Not standardized. */
      for (i = 0; i < ARRAY_SIZE(exts); i++)
      {
         ssize_t ret;
         strlcpy(link_path + _len, exts[i], sizeof(link_path) - _len);

         if ((ret = readlink(link_path, s, len - 1)) >= 0)
         {
            s[ret] = '\0';
            return ret;
         }
      }
#endif
   }
   return 0;
}

size_t fill_pathname_application_dir(char *s, size_t len)
{
#ifdef __WINRT__
   return strlcpy(s, uwp_dir_install, len);
#else
   fill_pathname_application_path(s, len);
   return path_basedir(s);
#endif
}

size_t fill_pathname_home_dir(char *s, size_t len)
{
#ifdef __WINRT__
   const char *home = uwp_dir_data;
#else
   const char *home = getenv("HOME");
#endif
   if (home)
      return strlcpy(s, home, len);
   *s = 0;
   return 0;
}
#endif

bool is_path_accessible_using_standard_io(const char *path)
{
#ifdef __WINRT__
   return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
#else
   return true;
#endif
}
