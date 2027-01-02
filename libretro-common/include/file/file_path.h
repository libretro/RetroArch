/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (file_path.h).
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

#ifndef __LIBRETRO_SDK_FILE_PATH_H
#define __LIBRETRO_SDK_FILE_PATH_H

#include <stdio.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <sys/types.h>

#include <libretro.h>
#include <retro_common_api.h>
#include <retro_inline.h>

#include <boolean.h>

RETRO_BEGIN_DECLS

#define PATH_REQUIRED_VFS_VERSION 3
#define STAT64_REQUIRED_VFS_VERSION 4
#define METADATA_REQUIRED_VFS_VERSION 5

void path_vfs_init(const struct retro_vfs_interface_info* vfs_info);

/* Order in this enum is equivalent to negative sort order in filelist
 *  (i.e. DIRECTORY is on top of PLAIN_FILE) */
enum
{
   RARCH_FILETYPE_UNSET,
   RARCH_PLAIN_FILE,
   RARCH_COMPRESSED_FILE_IN_ARCHIVE,
   RARCH_COMPRESSED_ARCHIVE,
   RARCH_DIRECTORY,
   RARCH_FILE_UNSUPPORTED
};

struct path_linked_list
{
   char *path;
   struct path_linked_list *next;
};

/**
 * Create a new linked list with one item in it
 * The path on this item will be set to NULL
**/
struct path_linked_list* path_linked_list_new(void);

/* Free the entire linked list */
void path_linked_list_free(struct path_linked_list *in_path_linked_list);

/**
 * Add a node to the linked list with this path
 * If the first node's path if it's not yet set,
 * set this instead
**/
void path_linked_list_add_path(struct path_linked_list *in_path_linked_list, char *path);

/**
 * path_is_compressed_file:
 * @path               : path
 *
 * Checks if path is a compressed file.
 *
 * Returns: true (1) if path is a compressed file, otherwise false (0).
 **/
bool path_is_compressed_file(const char *path);

/* path_is_compressed_file() for an extension already found with
 * path_get_extension() */
bool path_extension_is_compressed(const char *ext);

/**
 * path_contains_compressed_file:
 * @path               : path
 *
 * Checks if path contains a compressed file.
 *
 * Currently we only check for hash symbol (#) inside the pathname.
 * If path is ever expanded to a general URI, we should check for that here.
 *
 * Example:  Somewhere in the path there might be a compressed file
 * E.g.: /path/to/file.7z#mygame.img
 *
 * Returns: true (1) if path contains compressed file, otherwise false (0).
 **/
#define path_contains_compressed_file(path) (path_get_archive_delim((path)) != NULL)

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
const char *path_get_archive_delim(const char *path);

/**
 * path_get_extension:
 * @path               : path
 *
 * Gets extension of file. Only '.'s
 * after the last slash are considered.
 *
 * Hidden non-leaf function cost:
 * - calls strrchr
 *
 * @return extension part from the path.
 **/
const char *path_get_extension(const char *path);

/**
 * path_get_extension_mutable:
 * @path               : path
 *
 * Specialized version of path_get_extension(). Return
 * value is mutable.
 *
 * Gets extension of file. Only '.'s
 * after the last slash are considered.
 *
 * @return extension part from the path.
 **/
char *path_get_extension_mutable(const char *path);

/**
 * path_remove_extension:
 * @path               : path
 *
 * Mutates path by removing its extension. Removes all
 * text after and including the last '.'.
 * Only '.'s after the last slash are considered.
 *
 * Hidden non-leaf function cost:
 * - calls strrchr
 *
 * @return
 * 1) If path has an extension, returns path with the
 *    extension removed.
 * 2) If there is no extension, returns NULL.
 * 3) If path is empty or NULL, returns NULL
 */
char *path_remove_extension(char *path);

/**
 * path_basename:
 * @path               : path
 *
 * Get basename from @path.
 *
 * Hidden non-leaf function cost:
 * - Calls path_get_archive_delim()
 *
 * @return basename from path.
 **/
const char *path_basename(const char *path);

/**
 * path_basename_nocompression:
 * @path               : path
 *
 * Specialized version of path_basename().
 * Get basename from @path.
 *
 * @return basename from path.
 **/
const char *path_basename_nocompression(const char *path);

/**
 * path_basedir:
 * @path               : path
 *
 * Extracts base directory by mutating path.
 * Keeps trailing '/'.
 **/
size_t path_basedir(char *path);

/**
 * path_parent_dir:
 * @s                  : path
 * @len                : size of buffer
 *
 * Extracts parent directory by mutating path.
 * Assumes that path is a directory. Keeps trailing '/'.
 * If the path was already at the root directory, returns empty string
 **/
size_t path_parent_dir(char *s, size_t len);

/**
 * path_resolve_realpath:
 * @s                  : input and output buffer for path
 * @size               : size of buffer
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
 * Note: A URL (smb://server/share/...) stays one: "." and ".." are
 *       resolved below its server, on every platform
 **/
char *path_resolve_realpath(char *s, size_t len, bool resolve_symlinks);

/**
 * path_resolve_realpath_weak:
 * @s                  : input and output buffer for path
 * @len                : size of buffer
 *
 * Resolves @s as std::filesystem::weakly_canonical does: the longest
 * leading part that exists with its symlinks resolved, the rest (which
 * need not exist) appended and ".", ".." and repeated separators
 * resolved by their text.  A relative path is rebased on the current
 * working dir.  Built in cores as well as RetroArch; it is in
 * file_path_io.c, on retro_vfs_resolve_path_impl().
 *
 * @return @s if successful, NULL otherwise (and on consoles, UWP and Xbox).
 **/
char *path_resolve_realpath_weak(char *s, size_t len);

#if !defined(RARCH_CONSOLE) && !defined(_WIN32)
/**
 * path_resolve_lexical:
 * @s                  : input and output buffer for path
 * @len                : size of buffer
 *
 * Resolves ".", ".." and repeated slashes in @s by its text alone,
 * rebasing a relative path on the current working directory; no
 * component needs to exist.
 *
 * @return @s, or NULL when the result would not fit or a ".." would
 * climb above the root.
 **/
char *path_resolve_lexical(char *s, size_t len);

/* Output must be a separate PATH_MAX_LENGTH buffer, valid on success. */
bool path_resolve_lexical_into(const char *s, char *out);
#endif

/**
 * path_relative_to:
 * @s                  : buffer to write the relative path to
 * @path               : path to be expressed relatively
 * @base               : relative to this
 * @len                : size of output buffer
 *
 * Turns @path into a path relative to @base and writes it to @s.
 *
 * @base is assumed to be a base directory, i.e. a path ending with '/' or '\'.
 * Both @path and @base are assumed to be absolute paths without "." or "..".
 *
 * E.g. path /a/b/e/f.cgp with base /a/b/c/d/ turns into ../../e/f.cgp
 *
 * @return Length of the string copied into @s
 **/
size_t path_relative_to(char *s, const char *path, const char *base,
      size_t len);

/**
 * path_is_absolute:
 * @path               : path
 *
 * Checks if @path is an absolute path or a relative path.
 *
 * @return true if path is absolute, false if path is relative.
 **/
bool path_is_absolute(const char *path);

/**
 * fill_pathname:
 * @s                  : output path
 * @in_path            : input  path
 * @replace            : what to replace
 * @len                : buffer size of output path
 *
 * FIXME: Verify
 *
 * Replaces filename extension with 'replace' and outputs result to s.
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
 * An empty replacement removes the extension without a second copy.
 *
 * @return Length of the stored stem plus the full replacement length.
 */
size_t fill_pathname(char *s, const char *in_path,
      const char *replace, size_t len);

/**
 * fill_pathname_aside:
 * @s                  : output path
 * @in_path            : input path
 * @n                  : which aside name, 1 to 99
 * @len                : size of output path
 *
 * Writes aside name @n of @in_path into @s: "<in_path>.prev", then
 * "<in_path>.2.prev" ... "<in_path>.99.prev". A file is moved aside to
 * the first that does not exist: one already there may be all that is
 * left of an interrupted write. strlen(@in_path) +
 * PATH_ASIDE_SUFFIX_SIZE bytes always hold the name.
 *
 * @return Length of the name, or 0 when @n is out of range or the name
 * does not fit.
 **/
#define PATH_ASIDE_SUFFIX_SIZE sizeof(".99.prev")
size_t fill_pathname_aside(char *s, const char *in_path, unsigned n,
      size_t len);

/**
 * fill_dated_filename:
 * @s                  : output filename
 * @ext                : extension of output filename
 * @len                : buffer size of output filename
 *
 * Creates a 'dated' filename prefixed by 'RetroArch', and
 * concatenates extension (@ext) to it.
 *
 * E.g.:
 * s = "RetroArch-{month}{day}-{Hours}{Minutes}.{@ext}"
 *
 * Hidden non-leaf function cost:
 * - Calls rtime_localtime()
 * - Calls strftime
 * - Calls strlcpy
 *
 **/
#ifndef RETRO_DISABLE_HOST_CLOCK
size_t fill_dated_filename(char *s, const char *ext, size_t len);
#endif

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
 * Hidden non-leaf function cost:
 * - Calls time
 * - Calls rtime_localtime()
 * - Calls strlcpy (at least once)
 * - Calls strftime
 *
 * @return Length of the string copied into @s
 **/
#ifndef RETRO_DISABLE_HOST_CLOCK
size_t fill_str_dated_filename(char *s, const char *in_str, const char *ext, size_t len);
#endif

/**
 * find_last_slash:
 * @str                : path
 *
 * Find last slash in path. Tries to find
 * a backslash on Windows too which takes precedence
 * over regular slash.
 *
 * Leaf function.
 *
 * @return pointer to last slash/backslash found in @str.
 **/
char *find_last_slash(const char *str);

/**
 * fill_pathname_dir:
 * @s                  : input directory path
 * @in_basename        : input basename to be appended to @s
 * @replace            : replacement to be appended to @in_basename
 * @len                : size of buffer
 *
 * Appends basename of 'in_basename', to 's', along with 'replace'.
 * Basename of in_basename is the string after the last '/' or '\\',
 * i.e the filename without directories.
 *
 * If in_basename has no '/' or '\\', the whole 'in_basename' will be used.
 * 'len' is buffer size of 's'.
 *
 * E.g..: s = "/tmp/some_dir", in_basename = "/some_content/foo.c",
 * replace = ".asm" => s = "/tmp/some_dir/foo.c.asm"
 *
 * Hidden non-leaf function cost:
 * - Calls fill_pathname_slash()
 * - Calls path_basename()
 * - Calls strlcpy 2x
 **/
size_t fill_pathname_dir(char *s, const char *in_basename,
      const char *replace, size_t len);

/**
 * fill_pathname_base:
 * @s                  : output path
 * @in_path            : input path
 * @len                : size of output path
 *
 * Copies basename of @in_path into @s.
 *
 * Hidden non-leaf function cost:
 * - Calls path_basename()
 * - Calls strlcpy
 *
 * @return length of the string copied into @s
 **/
size_t fill_pathname_base(char *s, const char *in_path, size_t len);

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
 * Hidden non-leaf function cost:
 * - Calls strlcpy
 * - Calls path_basedir()
 **/
size_t fill_pathname_basedir(char *s, const char *in_path, size_t len);

/**
 * fill_pathname_parent_dir_name:
 * @s                  : output string
 * @in_dir             : input directory
 * @len                : size of @s
 *
 * Copies only the parent directory name of @in_dir into @s.
 * The two buffers must not overlap. Removes trailing '/'.
 *
 * Hidden non-leaf function cost:
 * - Can call strlcpy
 *
 * @return Length of the string copied into @s
 **/
size_t fill_pathname_parent_dir_name(char *s,
      const char *in_dir, size_t len);

/**
 * fill_pathname_parent_dir:
 * @s                  : output directory
 * @in_dir             : input directory
 * @len                : size of output directory
 *
 * Copies parent directory of @in_dir into @s.
 * Assumes @in_dir is a directory. Keeps trailing '/'.
 * If the path was already at the root directory, @s will be an empty string.
 *
 * Hidden non-leaf function cost:
 * - Can call strlcpy if (@s!= @in_dir)
 * - Calls strlen if (@s == @in_dir)
 * - Calls path_parent_dir()
 *
 * @return Length of the string copied into @s
 **/
size_t fill_pathname_parent_dir(char *s,
      const char *in_dir, size_t len);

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
void fill_pathname_resolve_relative(char *s, const char *in_refpath,
      const char *in_path, size_t len);

/**
 * fill_pathname_join:
 * @s                  : output path
 * @dir                : directory
 * @path               : path
 * @len                : size of output path
 *
 * Joins a directory (@dir) and path (@path) together.
 * Makes sure not to get two consecutive slashes
 * between directory and path.
 *
 * Hidden non-leaf function cost:
 * - calls strlcpy at least once
 * - calls fill_pathname_slash()
 *
 * Deprecated. Use fill_pathname_join_special() instead
 * if you can ensure @dir != @s
 *
 * @return Length of the string copied into @s
 **/
size_t fill_pathname_join(char *s, const char *dir,
      const char *path, size_t len);

/**
 * fill_pathname_join_special:
 * @s                  : output path
 * @dir                : directory
 * @path               : path
 * @len                : size of output path
 *
 * Macro alias of fill_pathname_join(); the two are identical.
 * Kept for source compatibility with existing callers in
 * RetroArch and downstream cores. Each argument expands exactly
 * once, so arguments with side effects are safe. The distinct
 * identifier fill_pathname_join_special_ext() is unaffected.
 *
 * @dir and @s may be identical (the join is then performed in
 * place); buffers that overlap without being identical are
 * undefined.
 *
 * Joins a directory (@dir) and path (@path) together.
 * Makes sure not to get two consecutive slashes
 * between directory and path.
 *
 * Hidden non-leaf function cost:
 * - calls strlcpy 2x
 *
 * @return Length of the string copied into @s
 **/
#define fill_pathname_join_special(s, dir, path, len) \
   fill_pathname_join((s), (dir), (path), (len))

size_t fill_pathname_join_special_ext(char *s,
      const char *dir,  const char *path,
      const char *last, const char *ext,
      size_t len);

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
 *
 * Hidden non-leaf function cost:
 * - can call strlen
 * - can call strlcpy
 * - can call strlcat
 **/
size_t fill_pathname_join_delim(char *s, const char *dir,
      const char *path, const char delim, size_t len);

size_t fill_pathname_expand_special(char *s,
      const char *in_path, size_t len);

/* Includes the abbreviation prefix in the returned length.
 * A result >= len indicates truncation. */
size_t fill_pathname_abbreviate_special(char *s,
      const char *in_path, size_t len);

/**
 * fill_pathname_abbreviated_or_relative:
 *
 * Fills the supplied path with either the abbreviated path or
 * the relative path, which ever one has less depth / number of slashes
 *
 * If lengths of abbreviated and relative paths are the same,
 * the relative path will be used
 * @in_path can be an absolute, relative or abbreviated path
 *
 * @return Length of the string copied into @s
 **/
size_t fill_pathname_abbreviated_or_relative(char *s,
		const char *in_refpath, const char *in_path, size_t len);

/* Copy dir and append a sanitized filename when part is nonempty.
 * The output buffer must not overlap either input. */
void fill_pathname_join_sanitized(char *s, const char *dir,
      const char *part, size_t len);

/**
 * pathname_conform_slashes_to_os:
 *
 * @path               : path
 *
 * Leaf function.
 *
 * Changes the slashes to the correct kind for the os
 * So forward slash on linux and backslash on Windows
 **/
void pathname_conform_slashes_to_os(char *s);

/**
 * pathname_make_slashes_portable:
 * @path               : path
 *
 * Leaf function.
 *
 * Change all slashes to forward so they are more
 * portable between Windows and Linux
 **/
void pathname_make_slashes_portable(char *s);

/**
 * path_basedir:
 * @path               : path
 *
 * Extracts base directory by mutating path.
 * Keeps trailing '/'.
 **/
void path_basedir_wrapper(char *s);

/**
 * path_char_is_slash:
 * @c                  : character
 *
 * Checks if character (@c) is a slash.
 *
 * @return true if character is a slash, otherwise false.
 **/
#ifdef _WIN32
#define PATH_CHAR_IS_SLASH(c) (((c) == '/') || ((c) == '\\'))
#else
#define PATH_CHAR_IS_SLASH(c) ((c) == '/')
#endif

/**
 * path_default_slash and path_default_slash_c:
 *
 * Gets the default slash separator.
 *
 * @return default slash separator.
 **/
#ifdef _WIN32
#define PATH_DEFAULT_SLASH() "\\"
#define PATH_DEFAULT_SLASH_C() '\\'
#else
#define PATH_DEFAULT_SLASH() "/"
#define PATH_DEFAULT_SLASH_C() '/'
#endif

/**
 * fill_pathname_slash:
 * @s                  : path
 * @len                : size of path
 *
 * Assumes path is a directory. Appends a slash
 * if not already there.

 * Hidden non-leaf function cost:
 * - can call strlcat once if it returns false
 * - calls strlen
 **/
size_t fill_pathname_slash(char *s, size_t len);

#if !defined(RARCH_CONSOLE) && defined(RARCH_INTERNAL)
size_t fill_pathname_application_path(char *s, size_t len);
size_t fill_pathname_application_dir(char *s, size_t len);
size_t fill_pathname_home_dir(char *s, size_t len);
#endif

/**
 * path_mkdir:
 * @dir                : directory
 *
 * Create directory on filesystem.
 *
 * Recursive function.
 *
 * Hidden non-leaf function cost:
 * - Calls strdup
 * - Calls path_parent_dir()
 * - Calls strcmp
 * - Calls path_is_directory()
 * - Calls path_mkdir()
 *
 * @return true if directory could be created, otherwise false.
 **/
bool path_mkdir(const char *dir);

/**
 * path_rmdir:
 * @dir                : directory path.
 *
 * Removes the empty directory @dir.
 *
 * @return true if the directory was removed, otherwise false -
 * including a directory that is not empty, and platforms with no
 * directory removal, where an empty directory is simply left.
 **/
bool path_rmdir(const char *dir);

/**
 * path_remove_tree:
 * @path               : file or directory path.
 *
 * Removes @path: a file, or a directory with everything in it,
 * hidden entries included.  A link is removed, not followed, where
 * the platform tells a link from what it points to.
 *
 * @return true if nothing is left at @path, including when there
 * was nothing there to begin with.
 **/
bool path_remove_tree(const char *path);

/**
 * path_copy_tree:
 * @src                : file or directory to copy.
 * @dst                : path of the copy.
 *
 * Copies the file @src to @dst, or the directory @src with
 * everything in it into the directory @dst, which is made as needed.
 * Files already at the destination are replaced; anything else
 * there is left.  Each file is copied with the platform's own copy
 * (a clone where the file system can make one).  @dst must not lie
 * inside @src.
 *
 * @return true if everything was copied.
 **/
bool path_copy_tree(const char *src, const char *dst);

/**
 * path_is_directory:
 * @path               : path
 *
 * Checks if path is a directory.
 *
 * @return true if path is a directory, otherwise false.
 */
bool path_is_directory(const char *path);

/**
 * path_is_empty_directory:
 * @dir                : path
 *
 * @return true if @dir is a directory holding nothing but "." and "..",
 * false if it holds anything else or cannot be opened.
 */
bool path_is_empty_directory(const char *dir);

/**
 * path_get_free_space:
 * @path               : an existing file or directory
 *
 * @return bytes available to the caller on the volume holding @path,
 * or -1 when that cannot be determined (no such path, or a platform
 * without a free-space query).
 */
int64_t path_get_free_space(const char *path);

/* strftime() under the host's LC_TIME, which the first call sets, so
 * %p and the names come out localized; the result is UTF-8. Allocates
 * nothing; any thread.
 * @return Length of the string written to @s, or 0 with @s empty when
 * it does not fit
 */
size_t strftime_am_pm(char *s, size_t len, const char* format,
      const void* timeptr);

bool path_is_character_special(const char *path);

int path_stat(const char *path);

bool path_is_valid(const char *path);

/**
 * path_presence:
 * @path               : path
 *
 * As path_is_valid(), for a caller about to take a missing file's
 * place: path_is_valid() is false for a network share that does not
 * answer, too.
 *
 * @return 1 if @path is there, 0 if it is not, -1 if its share did
 * not say.
 */
int path_presence(const char *path);

/**
 * path_is_quiet:
 * @path               : path
 *
 * Whether @path is on a network share whose server has left the last
 * connections unanswered. For the next seconds reads of it fail at
 * once; path_presence() and writes ask it all the same, and wait.
 */
bool path_is_quiet(const char *path);

/**
 * path_is_unanswered:
 * @path               : path
 *
 * Whether the server of the share @path is on let the last two waits
 * for it run out, seconds ago: one alone may have been a connection
 * that broke. For one of many that is not worth a wait of its own: the
 * logs, lists and settings written as a game is left.
 */
bool path_is_unanswered(const char *path);

/* path_presence() for one that only loads, and could not: -1 at once
 * for a server that has just not answered. */
static INLINE int path_presence_soon(const char *path)
{
   return path_is_unanswered(path) ? -1 : path_presence(path);
}

/* A path on a share that RetroArch's own client reaches: a file there
 * that cannot be read may be sound. */
static INLINE bool path_is_share(const char *path)
{
   return path && (   !strncmp(path, "smb://", 6)
                   || !strncmp(path, "nfs://", 6));
}

/**
 * path_set_private:
 * @path               : file
 *
 * Restricts @path to the owning user (0600 on POSIX). Use for files
 * that hold secrets. A no-op that returns true on platforms where
 * the location is already private or has no permission model.
 *
 * @return true if the permissions are restricted (or nothing needed
 * doing), false if the platform supports it and it failed.
 **/
bool path_set_private(const char *path);

/**
 * path_is_readonly:
 * @path               : path
 *
 * Whether the current user cannot write to @path. Reads the
 * RETRO_VFS_STAT_IS_READONLY flag, which frontends older than
 * VFS API v5 never set, so the answer there is always false.
 *
 * @return true if @path exists and is read-only.
 **/
bool path_is_readonly(const char *path);

/**
 * path_set_readonly:
 * @path               : path
 * @readonly           : true to make read-only, false to make writable
 *
 * POSIX: toggles the write bits. Windows: FILE_ATTRIBUTE_READONLY.
 *
 * @return true on success, false if unsupported on this platform,
 * the file system, or the negotiated VFS version (< 5).
 **/
bool path_set_readonly(const char *path, bool readonly);

/**
 * path_get_mtime:
 * @path               : path
 * @mtime              : receives seconds since 1970-01-01T00:00:00Z
 *
 * @return true on success, false if unavailable.
 **/
bool path_get_mtime(const char *path, int64_t *mtime);

/* Where path_sync() has a way to ask */
#if (defined(_WIN32) && !defined(_XBOX)) || defined(__linux__) \
   || defined(__APPLE__) || defined(__FreeBSD__) || defined(__NetBSD__) \
   || defined(__OpenBSD__) || defined(__HAIKU__)
#define PATH_CAN_SYNC
#endif

/**
 * path_sync:
 * @path               : path of a file that is written and closed
 *
 * Waits until what is in the file is on the disk. Before a rename that
 * puts it in the place of another, it keeps a power loss from leaving
 * an empty file there on file systems that write the name first. This
 * can take a good part of a second on flash: for what cannot be lost,
 * and not for each small file.
 *
 * @return false if the disk could not take it. True as well where there
 * is no way to ask, as on a share.
 **/
bool path_sync(const char *path);

/**
 * path_set_mtime:
 * @path               : path
 * @mtime              : seconds since 1970-01-01T00:00:00Z
 *
 * @return true on success, false if unsupported or it failed.
 **/
bool path_set_mtime(const char *path, int64_t mtime);

int64_t path_get_size(const char *path);

bool is_path_accessible_using_standard_io(const char *path);

RETRO_END_DECLS

#endif
