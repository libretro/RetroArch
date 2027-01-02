/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2011-2017 - Daniel De Matteis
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

#include <float.h>
#include <array/array_storage.h>
#include <stdlib.h>

#include <compat/strl.h>
#include <compat/posix_string.h>
#include <retro_miscellaneous.h>
#include <file/file_path.h>
#include <file/config_file.h>
#ifdef HAVE_COMPRESSION
#include <file/archive_file.h>
#endif
#include <formats/data_transfer.h>
#include <formats/image.h>
#include <streams/image_texture_file.h>
#include <features/features_cpu.h>
#include <queues/task_queue.h>
#include <streams/file_stream.h>
#include <string/stdstring.h>
#include <lrc_hash.h>

#include "tasks_internal.h"
#include "../input/overlay_v2_builtin.h"

#include "../gfx/video_driver.h"
#include "../gfx/gfx_surface.h"
#include "../input/input_driver.h"
#include "../input/input_overlay.h"
#include "../input/overlay_button_style.h"
#include "../input/overlay_v2_art.h"
#include "../input/input_remapping.h"
#include "../led/led_defines.h"
#include "../share_cancel.h"
#include "../verbosity.h"
#include <string/rstrtod.h>

typedef struct
{
   struct texture_image img;
   overlay_anim_src_t anim;
   bool ok;
   bool taken;
   bool archive_member;
} overlay_predecoded_t;

typedef struct overlay_loader overlay_loader_t;

/* Most image references borrow their spelling from the parsed config.
 * Only expanded or truncated paths need storage owned by the loader. */
struct overlay_path_copy
{
   struct overlay_path_copy *next; /* path follows */
};

struct overlay_path_entry
{
   const char *path;
};

struct overlay_paths
{
   struct retro_array_size size;
   struct overlay_path_entry *entries;
   struct overlay_path_copy *copies;
};

static size_t task_overlay_path_find(const struct overlay_paths *paths,
      const char *path)
{
   size_t i;
   for (i = 0; i < paths->size.count; i++)
   {
      const char *a = paths->entries[i].path;
      const char *b = path;
      for (;; a++, b++)
      {
         unsigned x = (unsigned char)*a, y = (unsigned char)*b;
         if (x != y && ((x ^ y) != 32 || (x | 32) < 'a' || (x | 32) > 'z'))
            break;
         if (!x)
            return i;
      }
   }
   return SIZE_MAX;
}

static bool task_overlay_path_add(struct overlay_paths *paths,
      const char *path, bool copy)
{
   size_t count = paths->size.count;
   if (count >= SIZE_MAX / sizeof(*paths->entries) ||
         !RETRO_ARRAY_RESERVE(struct overlay_path_entry, paths->entries, paths->size, count + 1))
      return false;
   if (copy)
   {
      /* Only scratch-buffer results take this path; their source length
       * is bounded by the overlay path buffer. */
      size_t len = strlen(path) + 1;
      struct overlay_path_copy *node = (struct overlay_path_copy*)malloc(sizeof(*node) + len);
      if (!node)
         return false;
      node->next = paths->copies;
      paths->copies = node;
      path = (const char*)memcpy(node + 1, path, len);
   }
   paths->entries[paths->size.count++].path = path;
   return true;
}

static void task_overlay_paths_free(struct overlay_paths *paths)
{
   while (paths->copies)
   {
      struct overlay_path_copy *node = paths->copies;
      paths->copies = node->next;
      free(node);
   }
   RETRO_ARRAY_FREE(paths->entries, paths->size);
}

struct overlay_loader
{
   config_file_t *conf;
   /* Set when the config came out of an archive: the io that serves
    * the config's '#include' chain from the same archive, and the
    * archive path it reads (also the io's ud).  Both must outlive
    * conf, so they live here and are released after it. */
   config_file_io_t conf_io;
   char *conf_archive;
   char *overlay_path;
   char *missing_path;   /* what overlay_path stands in for */
   struct overlay *overlays;
   struct overlay *active;
   struct overlay_loaded_image *image_list;
   struct retro_array_size images_size;
   struct overlay_paths image_paths;
   /* One result per relative path, indexed in the same order. */
   struct overlay_paths predecoded;
   overlay_predecoded_t *results;
   unsigned remaining;
   unsigned format_version;
   unsigned extra_slots;

   unsigned size;
   unsigned pos;

   enum overlay_status state;
   enum overlay_image_transfer_status loading_status;

   /* What the pack's images are decoded as: made on the main thread
    * from the driver's answers when the load is pushed, since the
    * decode runs where the driver cannot be asked */
   image_texture_request_t req;

   uint16_t overlay_types;

   uint8_t button_style;
   uint8_t flags;
};

#ifdef HAVE_COMPRESSION
/* Normalize an archive member name in place: collapse repeated
 * separators and resolve '.' and '..' segments lexically.
 *
 * Paths handed to the file system are normalized for us - the disk
 * path in overlay_resolve_path() below ends in path_resolve_realpath(),
 * and open() would collapse the separators anyway.  An archive member
 * is matched as a literal name, so "dir/../img/a.png" and "img//a.png"
 * are simply not members even when the file they mean is, and the
 * reference is dropped without an error.  Real overlay packs contain
 * both forms.
 *
 * Only the member portion may be touched, never the archive path
 * before the '#', so the caller passes the offset past the delimiter -
 * a host separator there is part of a real file name and must survive.
 *
 * Either host separator is accepted and '/' is always written, because
 * a member name uses '/' whatever the host does: on Windows a config
 * may spell its image paths with '\\' and the member it means still
 * has '/'.  PATH_CHAR_IS_SLASH reduces to '/' alone elsewhere, so a
 * member legitimately containing a backslash stays intact there.
 * A '..' with nothing left to pop is kept verbatim: it cannot be
 * resolved inside an archive, and preserving it keeps the lookup
 * failing as it did rather than silently aliasing some other member.
 */
static void overlay_normalize_member(char *s)
{
   char       *w = s;
   const char *r = s;
   /* Poppable segments written so far.  A '..' that had nothing to pop
    * is kept but never counted, so a later '..' cannot consume it. */
   size_t depth  = 0;

   while (*r)
   {
      const char *seg;
      size_t seg_len;

      while (PATH_CHAR_IS_SLASH(*r))
         r++;
      if (!*r)
         break;
      seg = r;
      while (*r && !PATH_CHAR_IS_SLASH(*r))
         r++;
      seg_len = (size_t)(r - seg);

      if (seg_len == 1 && seg[0] == '.')
         continue;

      if (     seg_len == 2
            && seg[0] == '.'
            && seg[1] == '.'
            && depth > 0)
      {
         /* Pop the separator and the segment before it.  Every '..'
          * kept verbatim precedes all poppable segments, so while
          * depth is nonzero the last segment written is poppable. */
         while (w > s && w[-1] != '/')
            w--;
         if (w > s)
            w--;
         depth--;
         continue;
      }

      /* The separator goes before the segment, never after: writing a
       * trailing one would land on the terminator's byte whenever
       * nothing has been dropped yet, taking the write - and then the
       * read cursor chasing it - past the end of the buffer. */
      if (w > s)
         *w++ = '/';
      if (w != seg)
         memmove(w, seg, seg_len);
      w     += seg_len;
      /* A '..' kept for want of anything to pop stays uncounted, so a
       * later '..' cannot consume it and escape the archive root. */
      if (!(seg_len == 2 && seg[0] == '.' && seg[1] == '.'))
         depth++;
   }

   *w = '\0';
}
#endif

/* Resolve a relative image path against the overlay config path.
 * When the config is inside an archive (e.g. overlays.zip#dir/cfg),
 * the image path is resolved within the same archive. */
static bool overlay_resolve_path(char *s,
      const char *overlay_path,
      const char *rel_path, size_t len)
{
#ifdef HAVE_COMPRESSION
   const char *delim = path_get_archive_delim(overlay_path);
   if (delim)
   {
      size_t archive_len = (size_t)(delim + 1 - overlay_path);
      const char *inner  = delim + 1;
      const char *slash  = find_last_slash(inner);

      size_t prefix_len = slash ? (size_t)(slash + 1 - overlay_path)
                                : archive_len;
      size_t rel_len = strlen(rel_path);
      if (prefix_len >= len || rel_len >= len - prefix_len)
         return false;
      memcpy(s, overlay_path, prefix_len);
      memcpy(s + prefix_len, rel_path, rel_len + 1);
      overlay_normalize_member(s + archive_len);
      return true;
   }
#endif
   fill_pathname_resolve_relative(s, overlay_path, rel_path, len);
   return true;
}

#ifdef HAVE_COMPRESSION
/* config_file io serving an archived overlay config's '#include'
 * chain from the archive itself; ud is the path of the archive.
 *
 * The parser resolves an include against its parent config's path, so
 * for a member with an inner directory ("pack.zip#dir/root.cfg") the
 * request arrives with the delim intact ("pack.zip#dir/inc.cfg"),
 * while for a member at the archive root the '#' falls to the basedir
 * cut and the request lands beside the archive on disk
 * ("<dir of pack.zip>/inc.cfg") - that form is remapped onto the
 * archive here.  A name that is not a member is then tried on the
 * file system, so an include that genuinely lives beside the archive
 * as a file keeps resolving the way it always has. */
static char *task_overlay_conf_read_file(const char *path,
      int64_t *len, void *ud)
{
   char member_path[PATH_MAX_LENGTH];
   const char *archive_path = (const char*)ud;
   const char *delim        = path_get_archive_delim(path);
   const char *try_path     = NULL;
   void   *buf              = NULL;
   int64_t buf_len          = 0;

   if (delim)
   {
      if (strlcpy(member_path, path, sizeof(member_path)) >= sizeof(member_path))
         return NULL;
      overlay_normalize_member(member_path + (delim - path) + 1);
      try_path = member_path;
   }
   else
   {
      char basedir[PATH_MAX_LENGTH];
      size_t dir_len = fill_pathname_basedir(basedir, archive_path,
            sizeof(basedir));
      if (dir_len && !strncmp(path, basedir, dir_len))
      {
         size_t a_len = strlcpy(member_path, archive_path,
               sizeof(member_path));
         if (a_len + 1 < sizeof(member_path))
         {
            size_t room = sizeof(member_path) - a_len - 1;
            member_path[a_len] = '#';
            if (strlcpy(member_path + a_len + 1, path + dir_len, room) < room)
            {
               overlay_normalize_member(member_path + a_len + 1);
               try_path = member_path;
            }
         }
      }
   }

   if (try_path)
   {
      if (file_archive_compressed_read(try_path, &buf, NULL,
               &buf_len) == 1)
      {
         /* NUL-terminate past *len - the parser's buffer contract. */
         char *str = (char*)realloc(buf, (size_t)(buf_len + 1));
         if (!str)
         {
            free(buf);
            return NULL;
         }
         str[buf_len] = '\0';
         if (len)
            *len      = buf_len;
         return str;
      }
      if (buf)
         free(buf);
      buf = NULL;
   }

   /* Not a member (or not mappable onto the archive): a delim path
    * cannot be a plain file, anything else may be. */
   if (delim)
      return NULL;
   if (!filestream_read_file(path, &buf, &buf_len))
      return NULL;
   if (len)
      *len = buf_len;
   return (char*)buf;
}

static void task_overlay_conf_free_file(char *buf, void *ud)
{
   free(buf);
}
#endif

/* Per-frame I/O window, consulted between work items.
 *
 * The loader used to chunk by a fixed count derived from the
 * workload itself - half the descriptors, a quarter of the overlays
 * - which is not pacing at all: a bigger overlay simply means a
 * bigger chunk, so the work always landed in the same two or four
 * handler invocations no matter how long each one took.  With
 * Threaded Tasks off those invocations run on the thread driving
 * the frame loop, and every item in them is a PNG decode off disk.
 *
 * Consulting the shared window instead is what the budgeted
 * directory walks, playlist parse and scanner do: small overlays
 * still finish in one invocation, large ones spread over as many as
 * they need, and neither case is decided by the size of the job. */
static bool task_overlay_within_budget(void *ud)
{
   return task_nbio_slice_within_budget(ud, 0, 0);
}

/* One image file decoded. With @anim, a PNG is read whole and decoded
 * from those bytes, and an animated one hands them to @anim (the pack
 * frees them) instead of freeing them: its frames are composed from
 * the same bytes later, so the file is read once. */
static bool task_overlay_decode(struct texture_image *img,
      const char *path, const image_texture_request_t *req,
      int *png_probe, overlay_anim_src_t *anim)
{
#ifdef HAVE_RPNG
   if (anim && image_texture_get_type(path) == IMAGE_TYPE_PNG)
   {
      void *buf   = NULL;
      int64_t len = 0;
      if (filestream_read_file(path, &buf, &len) && buf && len > 0)
      {
         bool ok = image_texture_load_buffer_probe(NULL, NULL, img,
               IMAGE_TYPE_PNG, buf, (size_t)len, req, NULL, NULL,
               png_probe);
         if (ok && *png_probe == 1)
         {
            anim->data = buf;
            anim->len  = (size_t)len;
            buf        = NULL;
         }
         free(buf);
         return ok;
      }
      free(buf);
   }
#else
   (void)anim;
#endif
   return image_texture_load_request_ex(img, path, req, NULL, NULL,
         png_probe);
}

static void task_overlay_predecode_one(unsigned i, void *ud)
{
   const overlay_loader_t *loader = (const overlay_loader_t*)ud;
   const char *path = loader->predecoded.entries[i].path;
   overlay_predecoded_t *item = &loader->results[i];
   int png_probe = -1;
   char full_path[PATH_MAX_LENGTH];

   if (!overlay_resolve_path(full_path, loader->overlay_path,
            path, sizeof(full_path)))
      return;
#ifdef HAVE_COMPRESSION
   /* A loose config can name an archived image. Leave extraction to
    * the archive reader on the loader thread. */
   if (path_get_archive_delim(full_path))
   {
      item->archive_member = true;
      return;
   }
#endif
   item->ok = task_overlay_decode(&item->img, full_path, &loader->req,
         &png_probe, (loader->flags & OVERLAY_LOADER_NO_ANIM)
               ? NULL : &item->anim);
}

/* Every image file the pack names, decoded at once across the cores
 * before the first overlay is parsed; each item then takes its image
 * from here instead of decoding it. Only where the task queue has a
 * thread of its own - without one the decodes are paced item by item
 * on the main thread - and not for a pack in an archive, whose members
 * come out of it one at a time. */
/* Borrow config values when neither expansion nor truncation is needed.
 * A v2 shape is a config value even if longer than a file path. */
static const char *task_overlay_image_ref(overlay_loader_t *loader,
      const char *key, char *path, size_t size)
{
   const struct config_entry_list *entry = config_get_entry(loader->conf, key);
   if (!entry || !entry->value)
      return NULL;
   if ((loader->format_version == 2 && !strncmp(entry->value, "@shape/", 7))
         || (entry->value[0] != '~' && entry->value[0] != ':'
            && (entry->value_len ? entry->value_len : strlen(entry->value)) < size))
      return entry->value;
   return config_get_path(loader->conf, key, path, size) ? path : NULL;
}

static void task_overlay_collect_image_ref(overlay_loader_t *loader, const char *key)
{
   char path[PATH_MAX_LENGTH];
   const char *ref = task_overlay_image_ref(loader, key, path, sizeof(path));
   if (ref && *ref && !(ref != path && loader->format_version == 2 && !strncmp(ref, "@shape/", 7))
         && task_overlay_path_find(&loader->predecoded, ref) == SIZE_MAX)
      task_overlay_path_add(&loader->predecoded, ref, ref == path);
}

static void task_overlay_predecode(overlay_loader_t *loader)
{
   struct overlay_paths *rel = &loader->predecoded;
   char key[64];
   unsigned o, d, n;

   loader->flags |= OVERLAY_LOADER_PREDECODED;
   if (     !task_queue_is_threaded()
         || cpu_features_get_core_amount() < 2
#ifdef HAVE_COMPRESSION
         || path_get_archive_delim(loader->overlay_path)
#endif
         )
      return;

   for (o = 0; o < loader->size; o++)
   {
      unsigned descs = 0;
      snprintf(key, sizeof(key), "overlay%u_overlay", o);
      task_overlay_collect_image_ref(loader, key);
      snprintf(key, sizeof(key), "overlay%u_descs", o);
      if (!config_get_uint(loader->conf, key, &descs))
         continue;
      for (d = 0; d < descs; d++)
      {
         snprintf(key, sizeof(key), "overlay%u_desc%u_overlay", o, d);
         task_overlay_collect_image_ref(loader, key);
      }
   }

   n = (unsigned)rel->size.count;
   if (n < 2 || !(loader->results = (overlay_predecoded_t*)calloc(n,
               sizeof(*loader->results))))
   {
      task_overlay_paths_free(rel);
      return;
   }

   /* The batch joins before the loader consumes or frees any entries.
    * Each worker writes only its own result. */
   loader->remaining  = n;
   image_texture_set_run_ex(n, task_overlay_predecode_one, loader,
         data_transfer_pool_flush);
}

static void task_overlay_predecoded_free(overlay_loader_t *loader)
{
   size_t i;
   if (!loader->results)
      return;
   for (i = 0; loader->remaining && i < loader->predecoded.size.count; i++)
   {
      overlay_predecoded_t *item = &loader->results[i];
      if (!item->taken)
      {
         image_texture_free(&item->img);
         free(item->anim.data);
      }
   }
   free(loader->results);
   task_overlay_paths_free(&loader->predecoded);
   loader->results    = NULL;
}

/* The image predecoded for @rel_path, taken: false when there is none,
 * which leaves the item to decode it itself */
static bool task_overlay_take_predecoded(overlay_loader_t *loader,
      const char *rel_path, struct texture_image *image,
      overlay_anim_src_t *anim)
{
   overlay_predecoded_t *item;
   bool handled;
   size_t idx = task_overlay_path_find(&loader->predecoded, rel_path);
   if (idx == SIZE_MAX)
      return false;
   item = &loader->results[idx];
   if (item->taken)
      return false;
   item->taken = true;
   handled = !item->archive_member;
   if (item->ok)
   {
      *image     = item->img;
      *anim      = item->anim;
   }
   else
      free(item->anim.data);
   /* Release the batch as soon as the last result changes hands. */
   if (--loader->remaining == 0)
      task_overlay_predecoded_free(loader);
   return handled;
}

static void task_overlay_image_done(struct overlay *overlay)
{
   overlay->pos           = 0;
}

/* Only replace standard gamepad marks. Custom art and chord bindings
 * have no unambiguous single controller legend. Keep the style suffix
 * and use the rendered reference as the texture cache key. */
static bool task_overlay_button_ref(const struct overlay_desc *desc,
      unsigned style, const char *ref, char *out, size_t size)
{
   static const struct
   {
      unsigned id;
      const char *kind[OVERLAY_BUTTONS_AUTO];
   } marks[] = {
      { RETRO_DEVICE_ID_JOYPAD_A, {"button_a", "button_b", "button_circle", "button_a"} },
      { RETRO_DEVICE_ID_JOYPAD_B, {"button_b", "button_a", "button_cross", "button_b"} },
      { RETRO_DEVICE_ID_JOYPAD_X, {"button_x", "button_y", "button_triangle", "button_x"} },
      { RETRO_DEVICE_ID_JOYPAD_Y, {"button_y", "button_x", "button_square", "button_y"} },
      { RETRO_DEVICE_ID_JOYPAD_L, {"button_l", "label_PAD_LB", "button_l1", "button_l"} },
      { RETRO_DEVICE_ID_JOYPAD_R, {"button_r", "label_PAD_RB", "button_r1", "button_r"} },
      { RETRO_DEVICE_ID_JOYPAD_L2, {"button_l2", "label_LT", "button_l2", "label_ZL"} },
      { RETRO_DEVICE_ID_JOYPAD_R2, {"button_r2", "label_RT", "button_r2", "label_ZR"} },
      { RETRO_DEVICE_ID_JOYPAD_START, {"button_start", "label_MENU", "button_start", "label_ADD"} },
      { RETRO_DEVICE_ID_JOYPAD_SELECT, {"button_select", "label_VIEW", "button_select", "label_SUB"} }
   };
   static const char *const standard[] = {
      "button_a", "button_b", "button_x", "button_y", "button_circle",
      "button_cross", "button_triangle", "button_square", "button_l",
      "button_r", "button_l1", "button_r1", "button_l2", "button_r2",
      "button_select", "button_start", "round_L1", "round_R1", "round_L2",
      "round_R2", "label_START", "label_SELECT", "label_L2", "label_R2"
   };
   unsigned i;
   size_t n;
   if (!style || style > OVERLAY_BUTTONS_AUTO || desc->type != OVERLAY_TYPE_BUTTONS
         || strncmp(ref, "@shape/", 7))
      return false;
   ref += 7;
   n = strcspn(ref, "/");
   for (i = 0; i < ARRAY_SIZE(standard); i++)
      if (strlen(standard[i]) == n && !strncmp(standard[i], ref, n))
         break;
   if (i == ARRAY_SIZE(standard))
      return false;
   for (i = 0; i < ARRAY_SIZE(marks); i++)
      if (BIT256_GET(desc->button_mask, marks[i].id))
      {
         int len;
         input_bits_t single;
         BIT256_CLEAR_ALL(single);
         BIT256_SET(single, marks[i].id);
         if (memcmp(single.data, desc->button_mask.data, sizeof(single.data)))
            return false;
         len = snprintf(out, size, "@shape/%s%s", marks[i].kind[style - 1], ref + n);
         return len > 0 && (size_t)len < size;
      }
   return false;
}

static bool task_overlay_load_image_texture(
      overlay_loader_t *loader,
      struct overlay *overlay,
      struct texture_image *image,
      const char *rel_path, bool copy_path,
      unsigned *pack_idx, const struct overlay_desc *desc,
      enum overlay_art_layer layer)
{
   char capsule_key[128];
   char styled_ref[256];
   const char *cache_key = rel_path;
   unsigned w = 0, h = 0;
   size_t img_idx;
   if (loader->button_style && desc && loader->format_version == 2
         && layer == OVERLAY_ART_WHOLE
         && task_overlay_button_ref(desc, loader->button_style, rel_path,
               styled_ref, sizeof(styled_ref)))
   {
      cache_key = rel_path = styled_ref;
      copy_path = true;
   }
   if (desc && loader->format_version == 2 && !strncmp(rel_path, "@shape/capsule", 14)
         && (!rel_path[14] || rel_path[14] == '/'))
   {
      double x = (double)desc->visual_range_x * overlay->w * overlay->aspect_ratio;
      double y = (double)desc->visual_range_y * overlay->h;
      int len;
      w = h = 256;
      if (x > y && y > 0)
         h = 1 + (unsigned)(255 * y / x);
      else if (y > x && x > 0)
         w = 1 + (unsigned)(255 * x / y);
      len = snprintf(capsule_key, sizeof(capsule_key), "@shape/#%ux%u/%s", w, h, rel_path + 7);
      if (len < 0 || (size_t)len >= sizeof(capsule_key))
         return false;
      cache_key = capsule_key;
      copy_path = true;
   }
   if (layer != OVERLAY_ART_WHOLE)
   {
      int len = snprintf(capsule_key, sizeof(capsule_key), "@shape/#%s/%s",
            layer == OVERLAY_ART_KEY_PAIR ? "pair" :
            layer == OVERLAY_ART_CAP ? "cap" : "rim", rel_path + 7);
      if (len < 0 || (size_t)len >= sizeof(capsule_key))
         return false;
      cache_key = capsule_key;
      copy_path = true;
   }
   img_idx = task_overlay_path_find(&loader->image_paths, cache_key);

   /* Load image if unique. Copy existing texture_image if not */
   if (img_idx == SIZE_MAX)
   {
      size_t count = loader->images_size.count;
      overlay_anim_src_t anim;
      char full_path[PATH_MAX_LENGTH];
      int png_probe = -1;

      anim.data = NULL;
      anim.len  = 0;

      image->supports_rgba = loader->req.rgba;
      /* An ask, answered by the decode: a 16-bit PNG comes back at
       * ten bits a channel where the driver can sample it, anything
       * else comes back eight. */
      image->pix10         = loader->req.want_10bit;

      if (loader->format_version == 2 && strncmp(rel_path, "@shape/", 7) == 0)
      {
         if ((loader->flags & OVERLAY_LOADER_THEME_MASK)
               && !strncmp(rel_path, "@shape/keyboard/", 16)
               && overlay_builtin_keyboard_find(loader->overlay_path))
         {
            unsigned theme = (loader->flags & OVERLAY_LOADER_THEME_MASK)
                  >> OVERLAY_LOADER_THEME_SHIFT;
            if (!input_overlay_v2_render_keyboard(image, rel_path + 16,
                     layer == OVERLAY_ART_KEY_PAIR, theme))
               return false;
         }
         else if (!input_overlay_v2_render_layer(image, rel_path + 7, w, h, layer))
            return false;
      }
      else if (task_overlay_take_predecoded(loader, rel_path, image, &anim))
      {
         if (!image->pixels && !image->compressed)
            return false;
      }
      else if (!overlay_resolve_path(full_path, loader->overlay_path,
                  rel_path, sizeof(full_path)))
         return false;
#ifdef HAVE_COMPRESSION
      else if (path_get_archive_delim(full_path))
      {
         void *buf       = NULL;
         int64_t buf_len = 0;
         enum image_type_enum img_type;
         RARCH_LOG("[Overlay] Loading image from archive: \"%s\"\n",
               full_path);
         if (file_archive_compressed_read(
                  full_path, &buf, NULL, &buf_len) != 1)
         {
            RARCH_ERR("[Overlay] Failed to read image from archive.\n");
            return false;
         }
         RARCH_DBG("[Overlay] Read %lld bytes of image data.\n",
               (long long)buf_len);
         img_type = image_texture_get_type(full_path);
         {
            /* A compressed texture takes the member's bytes as they
             * are, through a transfer over them; a PNG is read here */
            image_texture_request_t areq = loader->req;
            data_transfer_t *keep        = img_type == IMAGE_TYPE_PNG
               ? NULL : data_transfer_from_owned_buffer((uint8_t*)buf,
                     (size_t)buf_len);
            bool kept                    = false;
            bool ok                      = image_texture_load_buffer_probe(
                  keep, &kept, image, img_type, buf, (size_t)buf_len,
                  &areq, NULL, NULL, &png_probe);
            if (keep)
            {
               if (!kept)
                  data_transfer_free(keep);
               buf = NULL;
            }
            if (!ok)
            {
               RARCH_ERR("[Overlay] Failed to decode image buffer.\n");
               free(buf);
               return false;
            }
         }
         RARCH_DBG("[Overlay] Image decoded: %ux%u\n",
               image->width, image->height);
         /* an animated member keeps the bytes it came out as */
         if (png_probe == 1 && !(loader->flags & OVERLAY_LOADER_NO_ANIM))
         {
            anim.data = buf;
            anim.len  = (size_t)buf_len;
            buf       = NULL;
         }
         free(buf);
      }
#endif
      else if (!task_overlay_decode(image, full_path, &loader->req, &png_probe,
               (loader->flags & OVERLAY_LOADER_NO_ANIM) ? NULL : &anim))
         return false;

      if (count >= UINT_MAX ||
            !RETRO_ARRAY_RESERVE(struct overlay_loaded_image, loader->image_list,
                  loader->images_size, count + 1) ||
            !task_overlay_path_add(&loader->image_paths, cache_key, copy_path))
      {
         image_texture_free(image);
         free(anim.data);
         return false;
      }
      loader->image_list[count].image = image;
      loader->image_list[count].anim  = anim;
      loader->images_size.count++;
      if (pack_idx)
         *pack_idx = (unsigned)count;
   }
   else
   {
      *image = *loader->image_list[img_idx].image;
      if (pack_idx)
         *pack_idx = (unsigned)img_idx;
   }

   overlay->load_images_size++;

   return true;
}

static bool task_overlay_has_shift_legend(unsigned key)
{
   if ((key >= RETROK_a && key <= RETROK_z)
         || (key >= RETROK_0 && key <= RETROK_9))
      return true;
   switch (key)
   {
      case RETROK_BACKQUOTE:
      case RETROK_MINUS:
      case RETROK_EQUALS:
      case RETROK_LEFTBRACKET:
      case RETROK_RIGHTBRACKET:
      case RETROK_BACKSLASH:
      case RETROK_SEMICOLON:
      case RETROK_QUOTE:
      case RETROK_COMMA:
      case RETROK_PERIOD:
      case RETROK_SLASH:
         return true;
   }
   return false;
}

static void task_overlay_load_desc_image(
      overlay_loader_t *loader,
      struct overlay_desc *desc,
      struct overlay *overlay,
      unsigned ol_idx, unsigned desc_idx)
{
   char overlay_desc_image_key[64];
   bool hidden = false;
   char image_path[PATH_MAX_LENGTH];
   const char *ref;

   /* Hidden artwork keeps the descriptor and its input region active. */
   snprintf(overlay_desc_image_key, sizeof(overlay_desc_image_key),
         "overlay%u_desc%u_hidden", ol_idx, desc_idx);
   config_get_bool(loader->conf, overlay_desc_image_key, &hidden);
   image_path[0] = '\0';
   snprintf(overlay_desc_image_key, sizeof(overlay_desc_image_key),
         "overlay%u_desc%u_overlay", ol_idx, desc_idx);

   ref = hidden ? NULL : task_overlay_image_ref(loader, overlay_desc_image_key,
         image_path, sizeof(image_path));
   if (ref)
   {
      /* The page array is allocated once, so the unique image list can
       * safely reference this slot for the lifetime of the pack. */
      struct texture_image *image = &overlay->load_images[overlay->load_images_size];
      struct overlay_v2_motion *m = overlay->motions ? &overlay->motions[desc_idx] : NULL;
      bool split = m && m->fixed_rim;
      bool pair = (loader->flags & OVERLAY_LOADER_KEY_LEGENDS)
            && m && m->keycap && task_overlay_has_shift_legend(desc->retro_key_idx);
      if (desc->shaft)
      {
         if (!task_overlay_load_image_texture(loader, overlay, image,
                  "@shape/stick-shaft", false, NULL, desc, OVERLAY_ART_WHOLE))
         {
            loader->loading_status = OVERLAY_IMAGE_TRANSFER_ERROR;
            return;
         }
         image++;
      }
      if (split)
      {
         if (!task_overlay_load_image_texture(loader, overlay, image,
                  ref, true, NULL, desc, OVERLAY_ART_RIM))
         {
            loader->loading_status = OVERLAY_IMAGE_TRANSFER_ERROR;
            return;
         }
         image++;
      }
      if (task_overlay_load_image_texture(loader, overlay, image,
               ref, ref == image_path, &desc->pack_image_index, desc,
               pair ? OVERLAY_ART_KEY_PAIR : split ? OVERLAY_ART_CAP : OVERLAY_ART_WHOLE))
      {
         desc->image_index = overlay->load_images_size - 1;
         if (pair)
            m->paired_legend = true;
         /* The grip light follows the handle, leaving the shaft at index - 1. */
         if (desc->grip && desc->stick.grip_button != OVERLAY_GRIP_OFF &&
               !task_overlay_load_image_texture(loader, overlay, image + 1,
                  "@shape/circle/fff9eaff/fff9eaff/0", false, NULL, desc, OVERLAY_ART_WHOLE))
         {
            loader->loading_status = OVERLAY_IMAGE_TRANSFER_ERROR;
            return;
         }
         if (loader->format_version == 2 && !strncmp(ref, "@shape/", 7))
            overlay->flags |= OVERLAY_HAS_SHAPES;
         if (OVERLAY_HAS_IMAGE(image))
            desc->flags |= OVERLAY_DESC_HAS_IMAGE;
      }
      else if (pair || split || desc->shaft)
      {
         loader->loading_status = OVERLAY_IMAGE_TRANSFER_ERROR;
         return;
      }
      else
         memset(image, 0, sizeof(*image));
   }

   overlay->pos ++;
}

static void task_overlay_redefine_eightway_direction(
      config_file_t *conf, const char *key, input_bits_t *data)
{
   struct config_entry_list *entry = config_get_entry(conf, key);
   char *cur;
   if (!entry || !entry->value)
      return;

   /* The loader owns this writable config. Restore each separator
    * immediately after the synchronous bind lookup. */
   BIT256_CLEAR_ALL(*data);
   cur = entry->value;
   while (*cur)
   {
      unsigned bit;
      char *next = strchr(cur, '|');
      if (next)
         *next = '\0';
      bit = input_config_translate_str_to_bind_id(cur);
      if (next)
         *next = '|';
      if (bit < RARCH_CUSTOM_BIND_LIST_END)
         BIT256_SET(*data, bit);
      if (!next)
         break;
      cur = next + 1;
   }
}

static void task_overlay_desc_populate_eightway_config(
      overlay_loader_t *loader,
      struct overlay_desc *desc,
      unsigned ol_idx, unsigned desc_idx)
{
   size_t _len;
   overlay_eightway_config_t *eightway;
   char conf_key[64];

   desc->eightway_config = (overlay_eightway_config_t *)
         calloc(1, sizeof(overlay_eightway_config_t));
   eightway              = desc->eightway_config;

   /* NULL-check: the switch body below writes eightway->up etc.
    * via BIT256_SET which would NULL-deref on OOM.  void-returning
    * function, so we can't signal failure to the caller.  Leaving
    * eightway_config = NULL on failure makes input_driver.c's
    * OVERLAY_TYPE_DPAD_AREA / ABXY_AREA dispatch path take its
    * 'if (desc->eightway_config)' gate and skip the area's input
    * handling - strictly better than a crash.  The user-visible
    * consequence is that this one eightway area is dead until
    * the overlay is reloaded. */
   if (!eightway)
      return;

   /* Populate default vals for the eightway type.
    */
   switch (desc->type)
   {
      case OVERLAY_TYPE_DPAD_AREA:
         BIT256_SET(eightway->up,    RETRO_DEVICE_ID_JOYPAD_UP);
         BIT256_SET(eightway->down,  RETRO_DEVICE_ID_JOYPAD_DOWN);
         BIT256_SET(eightway->left,  RETRO_DEVICE_ID_JOYPAD_LEFT);
         BIT256_SET(eightway->right, RETRO_DEVICE_ID_JOYPAD_RIGHT);

         eightway->slope_low  = &input_driver_overlay_eightway_slopes(false)[0];
         eightway->slope_high = &input_driver_overlay_eightway_slopes(false)[1];
         break;

      case OVERLAY_TYPE_ABXY_AREA:
         BIT256_SET(eightway->up,    RETRO_DEVICE_ID_JOYPAD_X);
         BIT256_SET(eightway->down,  RETRO_DEVICE_ID_JOYPAD_B);
         BIT256_SET(eightway->left,  RETRO_DEVICE_ID_JOYPAD_Y);
         BIT256_SET(eightway->right, RETRO_DEVICE_ID_JOYPAD_A);

         eightway->slope_low  = &input_driver_overlay_eightway_slopes(true)[0];
         eightway->slope_high = &input_driver_overlay_eightway_slopes(true)[1];
         break;

      default:
         free(eightway);
         desc->eightway_config = NULL;
         return;
   }

   _len = snprintf(conf_key, sizeof(conf_key), "overlay%u_desc%u", ol_idx, desc_idx);

   strlcpy_lit(conf_key + _len, "_up", sizeof(conf_key) - _len);
   task_overlay_redefine_eightway_direction(loader->conf, conf_key, &eightway->up);
   strlcpy_lit(conf_key + _len, "_down", sizeof(conf_key) - _len);
   task_overlay_redefine_eightway_direction(loader->conf, conf_key, &eightway->down);
   strlcpy_lit(conf_key + _len, "_left", sizeof(conf_key) - _len);
   task_overlay_redefine_eightway_direction(loader->conf, conf_key, &eightway->left);
   strlcpy_lit(conf_key + _len, "_right", sizeof(conf_key) - _len);
   task_overlay_redefine_eightway_direction(loader->conf, conf_key, &eightway->right);

   /* Prepopulate diagonals.
    */
   bits_or_bits(eightway->up_right.data, eightway->up.data,
         CUSTOM_BINDS_U32_COUNT);
   bits_or_bits(eightway->up_right.data, eightway->right.data,
         CUSTOM_BINDS_U32_COUNT);

   bits_or_bits(eightway->up_left.data, eightway->up.data,
         CUSTOM_BINDS_U32_COUNT);
   bits_or_bits(eightway->up_left.data, eightway->left.data,
         CUSTOM_BINDS_U32_COUNT);

   bits_or_bits(eightway->down_right.data, eightway->down.data,
         CUSTOM_BINDS_U32_COUNT);
   bits_or_bits(eightway->down_right.data, eightway->right.data,
         CUSTOM_BINDS_U32_COUNT);

   bits_or_bits(eightway->down_left.data, eightway->down.data,
         CUSTOM_BINDS_U32_COUNT);
   bits_or_bits(eightway->down_left.data, eightway->left.data,
         CUSTOM_BINDS_U32_COUNT);
}

/* Split the required fields in place. Return the first field's end
 * for binding lookups, or NULL if the record is incomplete. */
static char *task_overlay_split(char *p, char **fields, unsigned count)
{
   char *first_end = NULL;
   do
   {
      while (*p == ',' || *p == ' ')
         p++;
      if (!*p)
         return NULL;
      *fields++ = p;
      while (*p && *p != ',' && *p != ' ')
         p++;
      if (!first_end)
         first_end = p;
      if (*p)
         *p++ = '\0';
   } while (--count);
   return first_end;
}

/* Page names are loaded before the first descriptor, including names
 * of later pages. Match the first page with the requested name. */
static bool task_overlay_set_target(overlay_loader_t *loader,
      struct overlay_desc *desc, const char *key)
{
   char target[sizeof(loader->overlays[0].name)] = {0};
   unsigned i;
   config_get_array(loader->conf, key, target, sizeof(target));
   if (!*target)
      return true;

   for (i = 0; i < loader->size; i++)
   {
      if (!string_is_equal(loader->overlays[i].name, target))
         continue;
      desc->next_index = i;
      if (strstr(target, "portrait"))
         desc->flags |= OVERLAY_DESC_TARGET_PORTRAIT;
      if (strstr(target, "landscape"))
         desc->flags |= OVERLAY_DESC_TARGET_LANDSCAPE;
      return true;
   }

   RARCH_ERR("[Overlay] Couldn't find overlay called: \"%s\".\n", target);
   return false;
}

static bool task_overlay_key_preview(const struct overlay *page, size_t i)
{
   unsigned key = page->descs[i].retro_key_idx;
   return page->motions && page->motions[i].keycap
         && page->motions[i].duration_ms
         && ((key >= RETROK_a && key <= RETROK_z)
            || (key >= RETROK_0 && key <= RETROK_9)
            || (key >= RETROK_KP0 && key <= RETROK_KP9));
}

static bool task_overlay_load_desc(
      overlay_loader_t *loader,
      struct overlay_desc *desc,
      struct overlay *input_overlay,
      unsigned ol_idx, unsigned desc_idx,
      unsigned image_dims,
      bool normalized, float alpha_mod, float range_mod)
{
   size_t _len;
   float width_mod, height_mod;
   char conf_key[64];
   char overlay_desc_key[32];
   char overlay_key[64];
   char overlay[256];
   char *key_end;
   char *elems[6];
   float tmp_float             = 0.0f;
   bool tmp_bool               = false;
   bool by_pixel               = false;
   /* Every type but a button acts on a press; a button acts only
    * if it binds something other than "nul". */
   bool takes_input            = true;
   bool pad_only               = true;
   const char *box             = NULL;
   config_file_t *conf         = loader->conf;

   overlay_desc_key[0]         =
      overlay_key[0]           =
      conf_key[0]              =
      overlay[0]               = '\0';

   snprintf(overlay_desc_key, sizeof(overlay_desc_key),
         "overlay%u_desc%u", ol_idx, desc_idx);

   _len = strlcpy(overlay_key, overlay_desc_key, sizeof(overlay_key));
   strlcpy_lit(overlay_key + _len, "_normalized", sizeof(overlay_key) - _len);
   if (config_get_bool(conf, overlay_key, &tmp_bool))
      normalized = tmp_bool;

   by_pixel = !normalized;

   if (by_pixel && (!VIDEO_SCALE_W(image_dims) || !VIDEO_SCALE_H(image_dims)))
   {
      RARCH_ERR("[Overlay] Base overlay is not set and not using normalized coordinates.\n");
      return false;
   }

   if (!config_get_array(conf, overlay_desc_key, overlay, sizeof(overlay)))
   {
      RARCH_ERR("[Overlay] Didn't find key: %s.\n", overlay_desc_key);
      return false;
   }

   key_end = task_overlay_split(overlay, elems, 6);
   if (!key_end)
   {
      RARCH_ERR("[Overlay] Overlay desc is invalid. Requires at least 6 tokens.\n");
      return false;
   }

   /* elems[0] (key) will be mutated by the button-parsing
    * below, so read x/y/box from their own pointers
    * before that happens. They are separate tokens in the
    * buffer and won't be touched. */
   box                 = elems[3];

   desc->next_index    = ol_idx + 1 == loader->size ? 0 : ol_idx + 1;
   desc->retro_key_idx = 0;
   BIT256_CLEAR_ALL(desc->button_mask);

   if (strncmp(elems[0], "analog_left", 11) == 0)
      desc->type          = OVERLAY_TYPE_ANALOG_LEFT;
   else if (strncmp(elems[0], "analog_right", 12) == 0)
      desc->type          = OVERLAY_TYPE_ANALOG_RIGHT;
   else if (!strcmp(elems[0], "analog_l2"))
      desc->type          = OVERLAY_TYPE_ANALOG_L2;
   else if (!strcmp(elems[0], "analog_r2"))
      desc->type          = OVERLAY_TYPE_ANALOG_R2;
   else if (strncmp(elems[0], "dpad_area", 9) == 0)
      desc->type          = OVERLAY_TYPE_DPAD_AREA;
   else if (strncmp(elems[0], "abxy_area", 9) == 0)
      desc->type          = OVERLAY_TYPE_ABXY_AREA;
   else if (strncmp(elems[0], "retrok_", 7) == 0)
   {
      desc->type          = OVERLAY_TYPE_KEYBOARD;
      desc->retro_key_idx = input_config_translate_str_to_rk(
            elems[0] + 7, key_end - (elems[0] + 7));
   }
   else
   {
      char *tmp;
      char *p = elems[0];

      desc->type  = OVERLAY_TYPE_BUTTONS;
      takes_input = false;

      while (p)
      {
         char *delim = strchr(p, '|');
         if (delim)
            *delim = '\0';
         tmp = p;
         p   = delim ? delim + 1 : NULL;

         if (strcmp(tmp, "nul") != 0)
         {
            unsigned bind_id = input_config_translate_str_to_bind_id(tmp);
            if (bind_id == RARCH_BIND_LIST_END)
            {
               char *end = delim ? delim : key_end;
               if (end - tmp > 7 && memcmp(end - 7, "_enable", 7) == 0)
               {
                  /* Keep the legacy 63-byte limit on stripped names. */
                  size_t len = (size_t)(end - tmp) - 7;
                  tmp[len < 63 ? len : 63] = '\0';
                  bind_id = input_config_translate_str_to_bind_id(tmp);
               }
            }
            if (bind_id > RETRO_DEVICE_ID_JOYPAD_R3)
               pad_only = false;
            BIT256_SET(desc->button_mask, bind_id);
            takes_input = true;
         }
      }

      if (BIT256_GET(desc->button_mask, RARCH_OVERLAY_NEXT))
      {
         strlcpy_lit(overlay_key + _len, "_next_target",
               sizeof(overlay_key) - _len);
         if (!task_overlay_set_target(loader, desc, overlay_key))
            return false;
      }
      else if (BIT256_GET(desc->button_mask, RARCH_OSK))
         BIT16_SET(loader->overlay_types, OVERLAY_TYPE_OSK_TOGGLE);
   }

   BIT16_SET(loader->overlay_types, desc->type);
   if (takes_input)
      input_overlay->flags |= OVERLAY_TAKES_INPUT;

   width_mod  = 1.0f;
   height_mod = 1.0f;

   if (by_pixel)
   {
      width_mod  /= VIDEO_SCALE_W(image_dims);
      height_mod /= VIDEO_SCALE_H(image_dims);
   }

   desc->x       = (float)rstrtod(elems[1], NULL) * width_mod;
   desc->y       = (float)rstrtod(elems[2], NULL) * height_mod;
   if (loader->format_version == 2)
   {
      strlcpy_lit(overlay_key + _len, "_center_x", sizeof(overlay_key) - _len);
      config_get_float(conf, overlay_key, &desc->x);
      strlcpy_lit(overlay_key + _len, "_center_y", sizeof(overlay_key) - _len);
      config_get_float(conf, overlay_key, &desc->y);
   }
   desc->x_shift = desc->x;
   desc->y_shift = desc->y;

   if (memcmp(box, "radial", 6) == 0)
      desc->hitbox = OVERLAY_HITBOX_RADIAL;
   else if (memcmp(box, "rect", 4) == 0)
      desc->hitbox = OVERLAY_HITBOX_RECT;
   else
   {
      RARCH_ERR("[Overlay] Hitbox type (%s) is invalid. Use \"radial\" or \"rect\".\n", box);
      return false;
   }

   switch (desc->type)
   {
      case OVERLAY_TYPE_ANALOG_LEFT:
      case OVERLAY_TYPE_ANALOG_RIGHT:
      case OVERLAY_TYPE_ANALOG_L2:
      case OVERLAY_TYPE_ANALOG_R2:
      {
         bool pedal = desc->type == OVERLAY_TYPE_ANALOG_L2 ||
               desc->type == OVERLAY_TYPE_ANALOG_R2;
         const struct config_entry_list *axis;
         strlcpy_lit(overlay_key + _len, "_axis", sizeof(overlay_key) - _len);
         axis = config_get_entry(conf, overlay_key);
         if (axis && axis->value)
         {
            if (!strcmp(axis->value, "horizontal") ||
                  !strcmp(axis->value, "horizontal_invert"))
               desc->flags |= OVERLAY_DESC_HORIZONTAL;
            if (!strcmp(axis->value, "horizontal_invert") ||
                  (pedal && !strcmp(axis->value, "vertical_invert")))
               desc->flags |= OVERLAY_DESC_INVERT;
         }
         if (pedal)
         {
            strlcpy_lit(overlay_key + _len, "_fader", sizeof(overlay_key) - _len);
            config_get_bool(conf, overlay_key, &desc->fader);
            if (desc->fader && desc_idx && loader->format_version == 2)
            {
               bool light = false;
               strlcpy_lit(overlay_key + _len, "_track_light", sizeof(overlay_key) - _len);
               if (config_get_bool(conf, overlay_key, &light) && light)
               {
                  const struct config_entry_list *cap, *rail;
                  strlcpy_lit(overlay_key + _len, "_group", sizeof(overlay_key) - _len);
                  cap = config_get_entry(conf, overlay_key);
                  snprintf(conf_key, sizeof(conf_key), "overlay%u_desc%u_group", ol_idx, desc_idx - 1);
                  rail = config_get_entry(conf, conf_key);
                  if (cap && rail && !string_is_empty(cap->value) && string_is_equal(cap->value, rail->value))
                  {
                     snprintf(conf_key, sizeof(conf_key), "overlay%u_desc%u", ol_idx, desc_idx - 1);
                     rail = config_get_entry(conf, conf_key);
                     desc->track_light = rail && rail->value && !strncmp(rail->value, "nul,", 4);
                  }
               }
            }
         }
         if (!pedal && (desc->flags & OVERLAY_DESC_HORIZONTAL))
         {
            unsigned degrees;
            strlcpy_lit(overlay_key + _len, "_rotation_range", sizeof(overlay_key) - _len);
            if (config_get_uint(conf, overlay_key, &degrees) && degrees <= 360)
               desc->rotation_range = (uint16_t)degrees;
         }
         if (!pedal && !(desc->flags & OVERLAY_DESC_HORIZONTAL) && loader->format_version == 2)
         {
            unsigned pct;
            strlcpy_lit(overlay_key + _len, "_stick_reactive", sizeof(overlay_key) - _len);
            config_get_bool(conf, overlay_key, &desc->stick.reactive);
            strlcpy_lit(overlay_key + _len, "_stick_haptics", sizeof(overlay_key) - _len);
            config_get_bool(conf, overlay_key, &desc->stick.haptics);
            strlcpy_lit(overlay_key + _len, "_grip_button", sizeof(overlay_key) - _len);
            if (config_get_uint(conf, overlay_key, &pct) && pct <= OVERLAY_GRIP_OFF)
               desc->stick.grip_button = (uint8_t)pct;
            strlcpy_lit(overlay_key + _len, "_stick_spring", sizeof(overlay_key) - _len);
            if (!(loader->flags & OVERLAY_LOADER_NO_ANIM) &&
                  config_get_uint(conf, overlay_key, &pct) && pct <= 100)
               desc->stick.spring = (uint8_t)pct;
            strlcpy_lit(overlay_key + _len, "_stick_damping", sizeof(overlay_key) - _len);
            desc->stick.damping = config_get_uint(conf, overlay_key, &pct) && pct <= 100
                  ? (uint8_t)pct : 65;
            strlcpy_lit(overlay_key + _len, "_stick_gate", sizeof(overlay_key) - _len);
            if (config_get_uint(conf, overlay_key, &pct) && pct <= OVERLAY_GATE_EIGHT)
               desc->stick.gate = (uint8_t)pct;
            strlcpy_lit(overlay_key + _len, "_stick_deadzone", sizeof(overlay_key) - _len);
            if (config_get_uint(conf, overlay_key, &pct) && pct <= 50)
               desc->stick.deadzone = (uint8_t)pct;
            strlcpy_lit(overlay_key + _len, "_stick_sensitivity", sizeof(overlay_key) - _len);
            if (config_get_uint(conf, overlay_key, &pct) && pct >= 25 && pct <= 200)
               desc->stick.sensitivity = (uint8_t)pct;
            strlcpy_lit(overlay_key + _len, "_stick_travel", sizeof(overlay_key) - _len);
            if (config_get_uint(conf, overlay_key, &pct) && pct >= 25 && pct <= 100)
               desc->stick.travel = (uint8_t)pct;
            strlcpy_lit(overlay_key + _len, "_stick_floating", sizeof(overlay_key) - _len);
            config_get_bool(conf, overlay_key, &desc->stick.floating);
            if (desc_idx && desc->stick.floating)
            {
               const struct config_entry_list *cap, *ring;
               strlcpy_lit(overlay_key + _len, "_group", sizeof(overlay_key) - _len);
               cap = config_get_entry(conf, overlay_key);
               snprintf(conf_key, sizeof(conf_key), "overlay%u_desc%u_group", ol_idx, desc_idx - 1);
               ring = config_get_entry(conf, conf_key);
               if (cap && ring && !string_is_empty(cap->value) && string_is_equal(cap->value, ring->value))
               {
                  snprintf(conf_key, sizeof(conf_key), "overlay%u_desc%u_overlay", ol_idx, desc_idx - 1);
                  ring = config_get_entry(conf, conf_key);
                  if (ring && ring->value &&
                        ((!strncmp(ring->value, "@shape/ring", 11) &&
                          (!ring->value[11] || ring->value[11] == '/')) ||
                         (!strncmp(ring->value, "@shape/stick-socket", 19) &&
                          (!ring->value[19] || ring->value[19] == '/'))))
                  {
                     desc->floating_ring = true;
                     desc[-1].flags |= OVERLAY_DESC_MOVABLE;
                  }
               }
            }
         }
         if (desc->fader || desc->rotation_range)
         {
            unsigned steps;
            strlcpy_lit(overlay_key + _len, "_detents", sizeof(overlay_key) - _len);
            if (config_get_uint(conf, overlay_key, &steps) && steps <= 24 && !(steps & 1))
               desc->detents = (uint8_t)steps;
         }
         if (!pedal && !(desc->flags & OVERLAY_DESC_HORIZONTAL)
               && desc->hitbox != OVERLAY_HITBOX_RADIAL)
         {
            RARCH_ERR("[Overlay] Analog hitbox type must be \"radial\".\n");
            return false;
         }

         strlcpy_lit(overlay_key + _len, "_saturate_pct",
               sizeof(overlay_key) - _len);
         if (config_get_float(conf, overlay_key,
                  &tmp_float))
            desc->analog_saturate_pct = tmp_float;
         else
            desc->analog_saturate_pct = 1.0f;
         break;
      }
      case OVERLAY_TYPE_DPAD_AREA:
      case OVERLAY_TYPE_ABXY_AREA:
         task_overlay_desc_populate_eightway_config(
               loader, desc, ol_idx, desc_idx);
         break;
      default:
         break;
   }

   desc->range_x = (float)rstrtod(elems[4], NULL) * width_mod;
   desc->range_y = (float)rstrtod(elems[5], NULL) * height_mod;

   _len = strlcpy(conf_key, overlay_desc_key, sizeof(conf_key));

   if (loader->format_version == 2)
   {
      strlcpy_lit(conf_key + _len, "_layout_scale_x", sizeof(conf_key) - _len);
      if (config_get_float(conf, conf_key, &tmp_float) && tmp_float > 0 && tmp_float <= 400)
         desc->range_x *= tmp_float;
      strlcpy_lit(conf_key + _len, "_layout_scale_y", sizeof(conf_key) - _len);
      if (config_get_float(conf, conf_key, &tmp_float) && tmp_float > 0 && tmp_float <= 400)
         desc->range_y *= tmp_float;
   }
   desc->visual_range_x = desc->range_x;
   desc->visual_range_y = desc->range_y;
   if (loader->format_version == 2)
   {
      const struct config_entry_list *entry;
      unsigned depth = 0, threshold = 0, digital = 0;
      bool animate, hold = false;
      unsigned toggle = 0;
      bool pedal = desc->type == OVERLAY_TYPE_ANALOG_L2 ||
            desc->type == OVERLAY_TYPE_ANALOG_R2;
      if (pedal || desc->type == OVERLAY_TYPE_BUTTONS)
      {
         strlcpy_lit(conf_key + _len, "_press_depth", sizeof(conf_key) - _len);
         if (!(loader->flags & OVERLAY_LOADER_NO_ANIM) &&
               config_get_uint(conf, conf_key, &depth) && depth > 30)
            depth = 0;
         strlcpy_lit(conf_key + _len, "_travel_threshold", sizeof(conf_key) - _len);
         if (!config_get_uint(conf, conf_key, &threshold) || threshold < 20 ||
               threshold > 90 || BIT256_GET(desc->button_mask, RARCH_OVERLAY_NEXT))
            threshold = 0;
      }
      if (takes_input && pad_only && desc->type == OVERLAY_TYPE_BUTTONS)
      {
         strlcpy_lit(conf_key + _len, "_toggle", sizeof(conf_key) - _len);
         entry = config_get_entry(conf, conf_key);
         if (entry && entry->value)
         {
            toggle = !strcmp(entry->value, "switch") ? 2 :
                  !strcmp(entry->value, "button") ? 1 : 0;
            if (toggle)
               threshold = 0;
         }
      }
      if (desc->fader || desc->rotation_range)
      {
         strlcpy_lit(conf_key + _len, "_hold_position", sizeof(conf_key) - _len);
         config_get_bool(conf, conf_key, &hold);
      }
      if (pedal)
      {
         strlcpy_lit(conf_key + _len, "_digital_threshold", sizeof(conf_key) - _len);
         if (!config_get_uint(conf, conf_key, &digital) || digital < 20 || digital > 100)
            digital = 0;
      }
      strlcpy_lit(conf_key + _len, "_anim_trigger", sizeof(conf_key) - _len);
      entry = config_get_entry(conf, conf_key);
      animate = entry && entry->value && !(loader->flags & OVERLAY_LOADER_NO_ANIM)
            && (!strcmp(entry->value, "press") || !strcmp(entry->value, "loop") || !strcmp(entry->value, "pulse")
                  || !strcmp(entry->value, "rainbow"));
      if (animate || depth || threshold || digital || hold || toggle || desc->stick.spring)
      {
         struct overlay_v2_motion *m;
         unsigned duration;
         if (!input_overlay->motions && !(input_overlay->motions =
                  (struct overlay_v2_motion*)calloc(input_overlay->size,
                        sizeof(*input_overlay->motions))))
            return false;
         m = &input_overlay->motions[desc_idx];
         m->depth = (uint8_t)depth;
         m->threshold = (uint8_t)threshold;
         m->digital_threshold = (uint8_t)digital;
         m->hold_position = hold;
         m->toggle = (uint8_t)toggle;
         if (threshold || digital || hold || toggle || (pedal && depth))
            input_overlay->flags |= OVERLAY_HAS_TRAVEL;
         m->loop = !depth && animate && strcmp(entry->value, "press");
         strlcpy_lit(conf_key + _len, "_anim_ms", sizeof(conf_key) - _len);
         m->duration_ms = config_get_uint(conf, conf_key, &duration)
               && duration && duration <= 60000 ? duration : 120;
         strlcpy_lit(conf_key + _len, "_anim_scale", sizeof(conf_key) - _len);
         m->scale = config_get_float(conf, conf_key, &tmp_float)
               && tmp_float > 0 && tmp_float <= 16 ? tmp_float : 1.0f;
         strlcpy_lit(conf_key + _len, "_anim_opacity", sizeof(conf_key) - _len);
         m->opacity = config_get_float(conf, conf_key, &tmp_float)
               && tmp_float >= 0 && tmp_float <= 1 ? tmp_float : 1.0f;
         if (depth)
         {
            m->duration_ms = 40;
            m->scale = 1.0f - depth * 0.01f;
            m->opacity = 1.0f;
         }
         else if (!animate)
            m->duration_ms = 0;
         else if (!strcmp(entry->value, "rainbow") || !strcmp(entry->value, "pulse"))
         {
            m->rainbow = !strcmp(entry->value, "rainbow");
            strlcpy_lit(conf_key + _len, "_effect_speed", sizeof(conf_key) - _len);
            entry = config_get_entry(conf, conf_key);
            m->duration_ms = overlay_v2_effect_ms(m->rainbow,
                  overlay_v2_effect_speed(entry ? entry->value : NULL));
            m->scale = 1.0f;
            m->opacity = m->rainbow ? 1.0f : 0.45f;
         }
         m->visual_scale = m->visual_opacity = m->sent_scale = 1.0f;
      }
      strlcpy_lit(conf_key + _len, "_visual_scale_x", sizeof(conf_key) - _len);
      if (config_get_float(conf, conf_key, &tmp_float) && tmp_float > 0.0f
            && tmp_float <= FLT_MAX)
         desc->visual_range_x *= tmp_float;
      strlcpy_lit(conf_key + _len, "_visual_scale_y", sizeof(conf_key) - _len);
      if (config_get_float(conf, conf_key, &tmp_float) && tmp_float > 0.0f
            && tmp_float <= FLT_MAX)
         desc->visual_range_y *= tmp_float;
   }

   strlcpy_lit(conf_key + _len, "_reach_x",   sizeof(conf_key) - _len);
   desc->reach_right = 1.0f;
   desc->reach_left  = 1.0f;
   if (config_get_float(conf, conf_key, &tmp_float))
   {
      desc->reach_right = tmp_float;
      desc->reach_left  = tmp_float;
   }

   strlcpy_lit(conf_key + _len, "_reach_y",   sizeof(conf_key) - _len);
   desc->reach_up   = 1.0f;
   desc->reach_down = 1.0f;
   if (config_get_float(conf, conf_key, &tmp_float))
   {
      desc->reach_up   = tmp_float;
      desc->reach_down = tmp_float;
   }

   strlcpy_lit(conf_key + _len, "_movable",   sizeof(conf_key) - _len);
   desc->flags    &= ~OVERLAY_DESC_MOVABLE;
   if (input_overlay->motions && input_overlay->motions[desc_idx].toggle == 2)
      desc->flags |= OVERLAY_DESC_MOVABLE;
   desc->delta_x   = 0.0f;
   desc->delta_y   = 0.0f;
   if (config_get_bool(conf, conf_key, &tmp_bool)
         && tmp_bool)
      desc->flags |= OVERLAY_DESC_MOVABLE;

   /* The LED this desc's image shows, counted as ledN_map counts. */
   strlcpy_lit(conf_key + _len, "_led", sizeof(conf_key) - _len);
   desc->led = 0;
   {
      unsigned led = 0;
      if (     config_get_uint(conf, conf_key, &led)
            && led >= 1 && led <= MAX_LEDS)
      {
         desc->led      = (uint8_t)led;
         loader->flags |= OVERLAY_LOADER_HAS_LEDS;
      }
   }

   strlcpy_lit(conf_key + _len, "_reach_up", sizeof(conf_key) - _len);
   if (config_get_float(conf, conf_key, &tmp_float))
      desc->reach_up = tmp_float;

   strlcpy_lit(conf_key + _len, "_alpha_mod",   sizeof(conf_key) - _len);
   desc->alpha_mod = alpha_mod;
   if (config_get_float(conf, conf_key, &tmp_float))
         desc->alpha_mod = tmp_float;

   strlcpy_lit(conf_key + _len, "_range_mod",   sizeof(conf_key) - _len);
   desc->range_mod = range_mod;
   if (config_get_float(conf, conf_key, &tmp_float))
      desc->range_mod = tmp_float;

   strlcpy_lit(conf_key + _len, "_exclusive",   sizeof(conf_key) - _len);
   desc->flags &= ~OVERLAY_DESC_EXCLUSIVE;
   if (config_get_bool(conf, conf_key, &tmp_bool)
         && tmp_bool)
      desc->flags |= OVERLAY_DESC_EXCLUSIVE;

   strlcpy_lit(conf_key + _len, "_reach_down",   sizeof(conf_key) - _len);
   if (config_get_float(conf, conf_key, &tmp_float))
      desc->reach_down = tmp_float;

   strlcpy_lit(conf_key + _len, "_reach_left",   sizeof(conf_key) - _len);
   if (config_get_float(conf, conf_key, &tmp_float))
      desc->reach_left = tmp_float;

   strlcpy_lit(conf_key + _len, "_reach_right",   sizeof(conf_key) - _len);
   if (config_get_float(conf, conf_key, &tmp_float))
      desc->reach_right = tmp_float;

   strlcpy_lit(conf_key + _len, "_range_mod_exclusive", sizeof(conf_key) - _len);
   desc->flags &= ~OVERLAY_DESC_RANGE_MOD_EXCLUSIVE;
   if (config_get_bool(conf, conf_key, &tmp_bool)
         && tmp_bool)
      desc->flags |= OVERLAY_DESC_RANGE_MOD_EXCLUSIVE;

   if (     (desc->reach_left == 0.0f && desc->reach_right == 0.0f)
         || (desc->reach_up   == 0.0f && desc->reach_down  == 0.0f))
      desc->hitbox = OVERLAY_HITBOX_NONE;

   desc->mod_x   = desc->x - desc->visual_range_x;
   desc->mod_w   = 2.0f * desc->visual_range_x;
   desc->mod_y   = desc->y - desc->visual_range_y;
   desc->mod_h   = 2.0f * desc->visual_range_y;

   if (loader->format_version == 2 && (desc->flags & OVERLAY_DESC_MOVABLE)
         && (desc->type == OVERLAY_TYPE_ANALOG_LEFT || desc->type == OVERLAY_TYPE_ANALOG_RIGHT)
         && !(desc->flags & OVERLAY_DESC_HORIZONTAL))
   {
      const struct config_entry_list *entry;
      struct overlay_v2_style style;
      snprintf(conf_key, sizeof(conf_key), "%s_overlay", overlay_desc_key);
      entry = config_get_entry(conf, conf_key);
      if (entry && entry->value && !strncmp(entry->value, "@shape/stick-", 13)
            && input_overlay_v2_style_parse(entry->value, &style))
      {
         desc->grip = !strcmp(style.kind, "stick-handle");
         desc->shaft = desc->grip || !strcmp(style.kind, "stick-ball");
         if (desc->shaft)
            loader->extra_slots++;
         if (desc->grip && desc->stick.grip_button != OVERLAY_GRIP_OFF)
            loader->extra_slots++;
      }
   }
   if (input_overlay->motions && input_overlay->motions[desc_idx].depth &&
         desc->type == OVERLAY_TYPE_BUTTONS && takes_input && !desc->led &&
         !(desc->flags & OVERLAY_DESC_MOVABLE))
   {
      const struct config_entry_list *entry;
      snprintf(conf_key, sizeof(conf_key), "%s_overlay", overlay_desc_key);
      entry = config_get_entry(conf, conf_key);
      if (entry && input_overlay_v2_has_rim(entry->value))
      {
         input_overlay->motions[desc_idx].fixed_rim = true;
         loader->extra_slots++;
      }
   }
   if (task_overlay_key_preview(input_overlay, desc_idx))
      loader->extra_slots++;
   input_overlay->pos ++;

   return true;
}

static void task_overlay_deferred_loading(retro_task_t *task, void *budget)
{
   overlay_loader_t *loader  = (overlay_loader_t*)task->state;
   struct overlay *overlay   = &loader->overlays[loader->pos];
   bool not_done             = loader->pos < loader->size;

   if (!not_done)
   {
      if (loader->size)
         loader->active = loader->overlays;
      loader->state = OVERLAY_STATUS_DEFERRED_DONE;
      return;
   }

   switch (loader->loading_status)
   {
      case OVERLAY_IMAGE_TRANSFER_NONE:
      case OVERLAY_IMAGE_TRANSFER_BUSY:
         loader->loading_status = OVERLAY_IMAGE_TRANSFER_DONE;
	 /* fall-through */
      case OVERLAY_IMAGE_TRANSFER_DONE:
         /* All page names are available here, including forward references.
          * Ignore stale overrides so normal switch-based rotation still works. */
         if (loader->format_version == 2)
         {
            char key[64];
            const struct config_entry_list *entry;
            snprintf(key, sizeof(key), "overlay%u_rotation_target", (unsigned)loader->pos);
            entry = config_get_entry(loader->conf, key);
            if (entry && entry->value && *entry->value)
            {
               enum overlay_orientation from = input_overlay_name_orientation(overlay->name);
               enum overlay_orientation to = input_overlay_name_orientation(entry->value);
               unsigned i;
               if (from && to && from != to)
                  for (i = 0; i < loader->size; i++)
                     if (string_is_equal(loader->overlays[i].name, entry->value))
                     {
                        overlay->rotation_target = i + 1;
                        break;
                     }
            }
         }
         loader->extra_slots = 0;
         task_overlay_image_done(&loader->overlays[loader->pos]);
         /* V2 capsule rasterization needs the final visual extents. */
         loader->loading_status = loader->format_version == 2 ?
               OVERLAY_IMAGE_TRANSFER_DESC_ITERATE : OVERLAY_IMAGE_TRANSFER_DESC_IMAGE_ITERATE;
         loader->overlays[loader->pos].pos = 0;
         break;
      case OVERLAY_IMAGE_TRANSFER_DESC_IMAGE_ITERATE:
         for (;;)
         {
            if (overlay->pos >= overlay->size)
            {
               /* Draw previews last so a lower row can cover the row above.
                * Borrow the pixels and pack texture of the original cap. */
               if (overlay->motions && overlay->size && overlay->motions[0].keycap)
               {
                  size_t j;
                  for (j = 0; j < overlay->size; j++)
                  {
                     const struct overlay_desc *key = &overlay->descs[j];
                     if ((key->flags & OVERLAY_DESC_HAS_IMAGE)
                           && task_overlay_key_preview(overlay, j))
                     {
                        unsigned slot = overlay->load_images_size++;
                        overlay->load_images[slot] = overlay->load_images[key->image_index];
                        overlay->motions[j].preview_index = slot;
                     }
                  }
               }
               overlay->pos           = 0;
               loader->loading_status = loader->format_version == 2 ?
                     OVERLAY_IMAGE_TRANSFER_DESC_DONE : OVERLAY_IMAGE_TRANSFER_DESC_ITERATE;
               break;
            }

            task_overlay_load_desc_image(loader,
                  &overlay->descs[overlay->pos], overlay,
                  loader->pos, (unsigned)overlay->pos);
            if (loader->loading_status == OVERLAY_IMAGE_TRANSFER_ERROR)
               break;

            /* One item is always made, so the loader cannot stall on
             * a window that is already exhausted. */
            if (!task_overlay_within_budget(budget))
               break;
         }
         break;
      case OVERLAY_IMAGE_TRANSFER_DESC_ITERATE:
         for (;;)
         {
            if (overlay->pos < overlay->size)
            {
               if (!task_overlay_load_desc(loader,
                        &overlay->descs[overlay->pos], overlay,
                        loader->pos, (unsigned)overlay->pos,
                        overlay->source_dims,
                        overlay->config.normalized,
                        overlay->config.alpha_mod, overlay->config.range_mod))
               {
                  RARCH_ERR("[Overlay] Failed to load overlay descs for overlay #%u.\n",
                        (unsigned)overlay->pos);
                  task_set_flags(task, RETRO_TASK_FLG_CANCELLED, true);
                  loader->state   = OVERLAY_STATUS_DEFERRED_ERROR;
                  break;
               }
            }
            else
            {
               /* Only a background can already be borrowed by the pack.
                * Resolve the final slot count before publishing any buttons. */
               if (loader->format_version == 2 && (!overlay->load_images || loader->extra_slots))
               {
                  size_t count = overlay->size + overlay->load_images_size;
                  struct texture_image *slots;
                  if (count > UINT_MAX - loader->extra_slots ||
                        !(slots = (struct texture_image*)calloc(count + loader->extra_slots,
                              sizeof(*slots))))
                  {
                     loader->loading_status = OVERLAY_IMAGE_TRANSFER_ERROR;
                     break;
                  }
                  if (overlay->load_images_size)
                  {
                     size_t j;
                     slots[0] = overlay->load_images[0];
                     for (j = 0; j < loader->images_size.count; j++)
                        if (loader->image_list[j].image == overlay->load_images)
                        {
                           loader->image_list[j].image = slots;
                           break;
                        }
                  }
                  free(overlay->load_images);
                  overlay->load_images = slots;
               }
               overlay->pos       = 0;
               loader->loading_status = loader->format_version == 2 ?
                     OVERLAY_IMAGE_TRANSFER_DESC_IMAGE_ITERATE : OVERLAY_IMAGE_TRANSFER_DESC_DONE;
               break;
            }

            /* One item is always made, so the loader cannot stall on
             * a window that is already exhausted. */
            if (!task_overlay_within_budget(budget))
               break;
         }
         break;
      case OVERLAY_IMAGE_TRANSFER_DESC_DONE:
         loader->pos += 1;
         loader->loading_status = OVERLAY_IMAGE_TRANSFER_NONE;
         break;
      case OVERLAY_IMAGE_TRANSFER_ERROR:
         task_set_flags(task, RETRO_TASK_FLG_CANCELLED, true);
         loader->state   = OVERLAY_STATUS_DEFERRED_ERROR;
         break;
   }
}

static void task_overlay_deferred_load(retro_task_t *task, void *budget)
{
   overlay_loader_t *loader  = (overlay_loader_t*)task->state;
   config_file_t       *conf = loader->conf;

   if (!(loader->flags & OVERLAY_LOADER_PREDECODED))
      task_overlay_predecode(loader);

   for (;; loader->pos++)
   {
      size_t _len;
      char conf_key[32];
      char tmp_str[PATH_MAX_LENGTH > 256 ? PATH_MAX_LENGTH : 256];
      unsigned desc_count;
      bool has_background;
      float tmp_float                   = 0.0;
      bool tmp_bool                     = false;
      const char *background_ref;
      struct texture_image *texture_img = NULL;
      struct overlay_desc *overlay_desc = NULL;
      struct overlay          *overlay  = NULL;
      bool                     to_cont  = loader->pos < loader->size;

      if (!to_cont)
      {
         loader->pos   = 0;
         loader->state = OVERLAY_STATUS_DEFERRED_LOADING;
         break;
      }

      tmp_str[0] = '\0';

      overlay = &loader->overlays[loader->pos];

      _len = snprintf(conf_key, sizeof(conf_key), "overlay%u", loader->pos);

      strlcpy_lit(conf_key + _len, "_descs", sizeof(conf_key) - _len);
      if (!config_get_uint(conf, conf_key, &desc_count))
      {
         RARCH_ERR("[Overlay] Failed to read number of descs from config key: %s.\n",
               conf_key);
         goto error;
      }

      overlay_desc = desc_count ? (struct overlay_desc*)
         calloc(desc_count, sizeof(*overlay->descs)) : NULL;

      if (desc_count && !overlay_desc)
      {
         RARCH_ERR("[Overlay] Failed to allocate descs.\n");
         goto error;
      }

      overlay->descs = overlay_desc;
      overlay->size  = desc_count;

      if (desc_count && overlay_builtin_keyboard_find(loader->overlay_path))
      {
         unsigned k;
         overlay->motions = (struct overlay_v2_motion*)calloc(desc_count,
               sizeof(*overlay->motions));
         if (!overlay->motions)
            goto error;
         for (k = 0; k < desc_count; k++)
         {
            struct overlay_v2_motion *m = &overlay->motions[k];
            m->keycap = true;
            m->duration_ms = (loader->flags & OVERLAY_LOADER_NO_ANIM) ? 0 : 90;
            m->visual_scale = m->visual_opacity = m->sent_scale = 1.0f;
         }
      }

      strlcpy_lit(conf_key + _len, "_alpha_mod", sizeof(conf_key) - _len);
      if (config_get_float(conf, conf_key, &tmp_float))
         overlay->config.alpha_mod = tmp_float;
      else
         overlay->config.alpha_mod = 1.0f;

      strlcpy_lit(conf_key + _len, "_range_mod", sizeof(conf_key) - _len);
      if (config_get_float(conf, conf_key, &tmp_float))
         overlay->config.range_mod = tmp_float;
      else
         overlay->config.range_mod = 1.0f;

      strlcpy_lit(conf_key + _len, "_normalized", sizeof(conf_key) - _len);
      if (config_get_bool(conf, conf_key, &tmp_bool)
            && tmp_bool)
         overlay->config.normalized = tmp_bool;
      else
         overlay->config.normalized = false;

      if (loader->format_version == 2)
      {
         const struct config_entry_list *entry;
         strlcpy_lit(conf_key + _len, "_display", sizeof(conf_key) - _len);
         entry = config_get_entry(conf, conf_key);
         if (entry && entry->value && string_is_equal(entry->value, "secondary"))
            overlay->flags |= OVERLAY_SECONDARY_DISPLAY | OVERLAY_FULL_SCREEN;
         else if (entry && entry->value && string_is_equal(entry->value, "primary"))
            overlay->flags |= OVERLAY_PRIMARY_DISPLAY;
      }
      strlcpy_lit(conf_key + _len, "_full_screen", sizeof(conf_key) - _len);
      if (config_get_bool(conf, conf_key, &tmp_bool)
            && tmp_bool)
         overlay->flags |=  OVERLAY_FULL_SCREEN;
      else if (!(overlay->flags & OVERLAY_SECONDARY_DISPLAY))
         overlay->flags &= ~OVERLAY_FULL_SCREEN;

      strlcpy_lit(conf_key + _len, "_overlay", sizeof(conf_key) - _len);
      background_ref = task_overlay_image_ref(loader, conf_key, tmp_str, PATH_MAX_LENGTH);
      has_background = background_ref && *background_ref;

      /* A V2 page without a background can wait for the exact layer count.
       * Keep an empty page independent of calloc(0) behaviour. */
      if (loader->format_version != 2 || has_background || !overlay->size)
      {
         texture_img = (struct texture_image*)
            calloc(overlay->size + (has_background || !overlay->size),
                  sizeof(struct texture_image));
         if (!texture_img)
         {
            RARCH_ERR("[Overlay] Failed to allocate load_images.\n");
            goto error;
         }
      }

      overlay->load_images = texture_img;

      if (has_background)
      {
         if (!task_overlay_load_image_texture(loader, overlay, texture_img,
                  background_ref, background_ref == tmp_str, NULL, NULL, OVERLAY_ART_WHOLE))
         {
            RARCH_ERR("[Overlay] Failed to load image \"%s\" for \"%s\".\n",
                  background_ref, loader->overlay_path);
            loader->loading_status = OVERLAY_IMAGE_TRANSFER_ERROR;
            goto error;
         }
         if (OVERLAY_HAS_IMAGE(texture_img))
         {
            overlay->flags |= OVERLAY_HAS_BASE_IMAGE;
            overlay->source_dims = VIDEO_SCALE_PACK(texture_img->width, texture_img->height);
         }
      }

      strlcpy_lit(conf_key + _len, "_name", sizeof(conf_key) - _len);
      config_get_array(conf, conf_key, overlay->name, sizeof(overlay->name));

      /* Attempt to determine native aspect ratio */
      strlcpy_lit(conf_key + _len, "_aspect_ratio", sizeof(conf_key) - _len);
      if (config_get_float(conf, conf_key, &tmp_float))
         overlay->aspect_ratio = tmp_float;
      else
         overlay->aspect_ratio = 0.0f;

      if (overlay->aspect_ratio <= 0.0f)
      {
         /* No ratio has been set - assume 16:9
          * (or 16:9 rotated) */

         /* Check whether overlay name indicates a
          * portrait layout */
         if (strstr(overlay->name, "portrait"))
            overlay->aspect_ratio = 0.5625f;    /* 1 / (16/9) */
         else
            overlay->aspect_ratio = 1.7777778f; /* 16/9 */
      }

      /* By default, we stretch the overlay out in full. */
      overlay->x = overlay->y = 0.0f;
      overlay->w = overlay->h = 1.0f;

      strlcpy_lit(conf_key + _len, "_rect", sizeof(conf_key) - _len);
      if (config_get_array(conf, conf_key, tmp_str, 256))
      {
         char *elems[4];
         if (!task_overlay_split(tmp_str, elems, 4))
         {
            RARCH_ERR("[Overlay] Failed to split rect \"%s\" into at least four tokens.\n",
                  config_get_entry(conf, conf_key)->value);
            goto error;
         }

         overlay->x = (float)rstrtod(elems[0], NULL);
         overlay->y = (float)rstrtod(elems[1], NULL);
         overlay->w = (float)rstrtod(elems[2], NULL);
         overlay->h = (float)rstrtod(elems[3], NULL);
      }

      /* Assume for now that scaling center is in the middle.
       * TODO: Make this configurable. */
      overlay->flags      &= ~OVERLAY_BLOCK_SCALE;
      overlay->center_x    = overlay->x + 0.5f * overlay->w;
      overlay->center_y    = overlay->y + 0.5f * overlay->h;

      /* Parse viewport override (optional) */
      strlcpy_lit(conf_key + _len, "_viewport", sizeof(conf_key) - _len);

      if (config_get_array(conf, conf_key, tmp_str, PATH_MAX_LENGTH))
      {
         char *elems[4];
         RARCH_DBG("[Overlay] Found viewport value: %s\n", tmp_str);

         /* Preserve the original 256-byte viewport parsing limit. */
         tmp_str[255] = '\0';
         if (task_overlay_split(tmp_str, elems, 4))
         {
            overlay->viewport.x  = (float)rstrtod(elems[0], NULL);
            overlay->viewport.y  = (float)rstrtod(elems[1], NULL);
            overlay->viewport.w  = (float)rstrtod(elems[2], NULL);
            overlay->viewport.h  = (float)rstrtod(elems[3], NULL);
            overlay->flags      |= OVERLAY_HAS_VIEWPORT;
            RARCH_DBG("[Overlay] Parsed viewport: x=%.3f y=%.3f w=%.3f h=%.3f\n",
                  overlay->viewport.x, overlay->viewport.y,
                  overlay->viewport.w, overlay->viewport.h);
         }
         else
            RARCH_WARN("[Overlay] viewport \"%s\" requires four tokens.\n",
                  config_get_entry(conf, conf_key)->value);
      }

      /* Parse viewport_fill option (optional, default false) */
      strlcpy_lit(conf_key + _len, "_viewport_fill", sizeof(conf_key) - _len);
      if (config_get_bool(conf, conf_key, &tmp_bool) && tmp_bool)
         overlay->flags |= OVERLAY_VIEWPORT_FILL;
      else
         overlay->flags &= ~OVERLAY_VIEWPORT_FILL;

      /* Check whether x/y separation are force disabled
       * for this overlay */
      strlcpy_lit(conf_key + _len, "_block_x_separation", sizeof(conf_key) - _len);
      if (config_get_bool(conf, conf_key, &tmp_bool)
            && tmp_bool)
         overlay->flags |=  OVERLAY_BLOCK_X_SEPARATION;
      else
         overlay->flags &= ~OVERLAY_BLOCK_X_SEPARATION;

      strlcpy_lit(conf_key + _len, "_block_y_separation", sizeof(conf_key) - _len);
      if (config_get_bool(conf, conf_key, &tmp_bool)
            && tmp_bool)
         overlay->flags |=  OVERLAY_BLOCK_Y_SEPARATION;
      else
         overlay->flags &= ~OVERLAY_BLOCK_Y_SEPARATION;

      /* Check whether x/y separation are enabled
       * for this overlay in auto-scale mode */
      strlcpy_lit(conf_key + _len, "_auto_x_separation", sizeof(conf_key) - _len);
      overlay->flags    |=  OVERLAY_AUTO_X_SEPARATION;
      if (config_get_bool(conf, conf_key, &tmp_bool))
      {
         if (!tmp_bool)
            overlay->flags &= ~OVERLAY_AUTO_X_SEPARATION;
      }
      else
      {
         if (overlay->flags & (OVERLAY_BLOCK_X_SEPARATION | OVERLAY_HAS_BASE_IMAGE))
            overlay->flags &= ~OVERLAY_AUTO_X_SEPARATION;
      }

      strlcpy_lit(conf_key + _len, "_auto_y_separation", sizeof(conf_key) - _len);
      if (config_get_bool(conf, conf_key, &tmp_bool)
            && tmp_bool)
         overlay->flags |=  OVERLAY_AUTO_Y_SEPARATION;
      else
         overlay->flags &= ~OVERLAY_AUTO_Y_SEPARATION;

      /* One overlay is always parsed, so the loader cannot stall on
       * a window that is already exhausted. */
      if (!task_overlay_within_budget(budget))
      {
         loader->pos++;
         return;
      }
   }

   return;

error:
   if (task)
      task_set_flags(task, RETRO_TASK_FLG_CANCELLED, true);
   loader->pos     = 0;
   loader->state   = OVERLAY_STATUS_DEFERRED_ERROR;
}

static void task_overlay_free(retro_task_t *task)
{
   unsigned i;
   overlay_loader_t *loader  = (overlay_loader_t*)task->state;

   /* Images no item came to take: a load cut short */
   task_overlay_predecoded_free(loader);

   /* Release what the loader still owns.
    *
    * A successful load hands the overlays, the path and the image
    * list to the consumer and clears them (see the hand-off at the
    * end of task_overlay_handler), so a pointer that is still set
    * here is one nobody else took - because the load was cancelled,
    * or because it finished but the hand-off never happened.
    *
    * Keying this on the pointers rather than on
    * RETRO_TASK_FLG_CANCELLED is what keeps it from releasing what
    * the consumer already released, and it also covers the case the
    * flag missed: a load that completes but cannot allocate its
    * payload used to leak the lot. */
   task_overlay_paths_free(&loader->image_paths);
   for (i = 0; i < loader->images_size.count; i++)
   {
      image_texture_free(loader->image_list[i].image);
      free(loader->image_list[i].anim.data);
   }
   free(loader->image_list);

   if (loader->overlays)
   {
      for (i = 0; i < loader->size; i++)
         input_overlay_free_overlay(&loader->overlays[i]);

      free(loader->overlays);
   }

   free(loader->overlay_path);
   free(loader->missing_path);

   if (loader->conf)
      config_file_free(loader->conf);
}

static config_file_t *task_overlay_read_config(overlay_loader_t *loader,
      const char *overlay_path)
{
   if (     overlay_builtin_keyboard_find(overlay_path)
         || overlay_builtin_find(overlay_path))
      return overlay_builtin_load(overlay_path);
#ifdef HAVE_COMPRESSION
   if (loader->conf_archive)
   {
      void *buf           = NULL;
      int64_t buf_len     = 0;
      config_file_t *conf = NULL;
      RARCH_LOG("[Overlay] Loading config from archive: \"%s\"\n",
            overlay_path);
      if (file_archive_compressed_read(
               overlay_path, &buf, NULL, &buf_len) != 1)
      {
         RARCH_ERR("[Overlay] Failed to read config from archive.\n");
         return NULL;
      }
      RARCH_DBG("[Overlay] Read %lld bytes from archive.\n",
            (long long)buf_len);
      {
         char *str = (char*)realloc(buf, (size_t)(buf_len + 1));
         if (!str)
         {
            free(buf);
            return NULL;
         }
         str[buf_len] = '\0';
         {
            /* Serve the config's '#include' chain from the archive
             * too; without this the includes resolve to paths the
             * file system cannot satisfy and are silently dropped. */
            loader->conf_io.read_file = task_overlay_conf_read_file;
            loader->conf_io.free_file = task_overlay_conf_free_file;
            loader->conf_io.ud        = loader->conf_archive;
         }
         /* Hand the buffer over: the conf adopts it and entries
          * borrow from it - no per-entry copies. */
         conf = config_file_new_take_string_with_io(str, (size_t)buf_len,
               overlay_path, &loader->conf_io);
      }
      if (conf)
         RARCH_DBG("[Overlay] Config parsed successfully from archive.\n");
      else
         RARCH_ERR("[Overlay] Failed to parse config from archive.\n");
      return conf;
   }
#endif
   return config_file_new_from_path_to_string(overlay_path);
}

/* What @conf says of the overlays, whose loading starts with it */
static bool task_overlay_set_config(overlay_loader_t *loader,
      config_file_t *conf)
{
   if (!conf)
      return false;
   loader->conf             = conf;

   /* Error - overlays variable not defined in config. */
   if (!config_get_uint(conf, "overlays", &loader->size))
      return false;

   if (!(loader->overlays   = (struct overlay*)
            calloc(loader->size, sizeof(*loader->overlays))))
      return false;

   config_get_uint(conf, "overlay_format_version", &loader->format_version);
   loader->state            = OVERLAY_STATUS_DEFERRED_LOAD;
   return true;
}

/* The config of one on a share */
static void task_overlay_load_config(retro_task_t *task)
{
   overlay_loader_t *loader = (overlay_loader_t*)task->state;
   config_file_t *conf      = task_overlay_read_config(loader,
         loader->overlay_path);

   if (!conf && !(task_get_flags(task) & RETRO_TASK_FLG_CANCELLED))
   {
      const char *stand_in = overlay_builtin_stand_in(loader->overlay_path,
            (loader->flags & OVERLAY_LOADER_IS_OSK) != 0);
      char *path           = stand_in ? strdup(stand_in) : NULL;

      RARCH_ERR("[Overlay] Failed to load \"%s\".\n", loader->overlay_path);
      if (path)
      {
         /* The main thread may be comparing it */
         loader->missing_path = loader->overlay_path;
         loader->overlay_path = path;
         conf                 = overlay_builtin_load(path);
      }
   }
   if (!task_overlay_set_config(loader, conf))
      loader->state = OVERLAY_STATUS_DEFERRED_ERROR;
}

static bool task_overlay_cancelled(void *data)
{
   return (task_get_flags((retro_task_t*)data)
         & RETRO_TASK_FLG_CANCELLED) != 0;
}

static void task_overlay_handler(retro_task_t *task)
{
   uint8_t flg;
   vfs_cancel_t scope;
   nbio_budget_t budget;
   overlay_loader_t *loader  = (overlay_loader_t*)task->state;

   /* Claim this invocation's share of the shared per-frame I/O
    * window; the loading phases consult it between items. */
   task_nbio_slice_open(&budget);
   share_cancel_begin(&scope, task_overlay_cancelled, task);

   switch (loader->state)
   {
      case OVERLAY_STATUS_DEFERRED_CONFIG:
         task_overlay_load_config(task);
         break;
      case OVERLAY_STATUS_DEFERRED_LOADING:
         task_overlay_deferred_loading(task, &budget);
         break;
      case OVERLAY_STATUS_DEFERRED_LOAD:
         task_overlay_deferred_load(task, &budget);
         break;
      case OVERLAY_STATUS_DEFERRED_ERROR:
         /* The queue retires a task on FINISHED alone. */
         task_set_flags(task,
               RETRO_TASK_FLG_CANCELLED | RETRO_TASK_FLG_FINISHED, true);
         break;
      case OVERLAY_STATUS_DEFERRED_DONE:
      default:
      case OVERLAY_STATUS_NONE:
         task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
         break;
   }

   share_cancel_end();
   task_nbio_slice_close(&budget);

   flg = task_get_flags(task);

   if (       ((flg & RETRO_TASK_FLG_FINISHED)  > 0)
         && (!((flg & RETRO_TASK_FLG_CANCELLED) > 0)))
   {
      overlay_task_data_t *data = (overlay_task_data_t*)
         calloc(1, sizeof(*data));

      /* NULL-check before the seven field writes below NULL-deref.
       * On OOM skip the task_set_data call so the consumer
       * (input/input_driver.c input_overlay_loaded) sees NULL
       * task_data.  That consumer now also NULL-checks its
       * task_data argument (fixed in the same commit) - without
       * that second fix this branch still crashes at the
       * consumer, just one call further down the stack. */
      if (!data)
         return;

      data->overlays                    = loader->overlays;
      data->active                      = loader->active;
      data->size                        = loader->size;
      data->button_style                = loader->button_style;
      data->flags                       = loader->flags;
      data->overlay_types               = loader->overlay_types;
      data->overlay_path                = loader->overlay_path;
      data->image_list                  = loader->image_list;
      data->image_count                 = loader->images_size.count;
#ifdef HAVE_MENU
      /* The editor may adopt the parsed document from a loose v2 preset.
       * Archive configs have an IO context owned by this loader. */
      if (loader->format_version == 2 && !loader->conf_archive
            && !overlay_builtin_find(loader->overlay_path)
            && !overlay_builtin_keyboard_find(loader->overlay_path))
      {
         data->editable_conf = loader->conf;
         loader->conf = NULL;
      }
#endif

      /* Ownership moves with the pointers, so drop the loader's
       * references to them.  task_overlay_free() below releases
       * whatever the loader still holds, and the task queue retires
       * a task by running its callback and then its cleanup - so by
       * the time the cleanup looks, the consumer
       * (input_overlay_loaded in input/input_driver.c) has already
       * taken the overlays and the path and released the image
       * list.  Leaving the references set is a second release of
       * each of them. */
      loader->overlays                  = NULL;
      loader->active                    = NULL;
      loader->overlay_path              = NULL;
      loader->image_list                = NULL;
      loader->images_size.count         = 0;
      loader->images_size.capacity      = 0;

      task_set_data(task, data);
   }
}

struct overlay_load_request
{
   const char *path;
   void *generation;
};

static bool task_overlay_finder(retro_task_t *task, void *user_data)
{
   const struct overlay_load_request *request = (const struct overlay_load_request*)user_data;
   overlay_loader_t *loader = NULL;
   if (!task || (task->handler != task_overlay_handler) || !request
         || task->user_data != request->generation)
      return false;
   if (!(loader = (overlay_loader_t*)task->state))
      return false;
   return string_is_equal(loader->overlay_path, request->path);
}

bool task_push_overlay_load_default(
      retro_task_callback_t cb,
      const char *overlay_path,
      unsigned flags,
      void *user_data)
{
   char resolved_path[PATH_MAX_LENGTH];
   task_finder_data_t find_data;
   struct overlay_load_request request;
   retro_task_t *t                = NULL;
   overlay_loader_t *loader       = NULL;

   if (!overlay_path || !*overlay_path)
      return false;

   /* Expand ~ so archive reads get an absolute path */
   fill_pathname_expand_special(resolved_path,
         overlay_path, sizeof(resolved_path));
   overlay_path = resolved_path;

   /* Prevent overlay from being loaded if it already is being loaded */
   find_data.func           = task_overlay_finder;
   request.path             = overlay_path;
   request.generation       = user_data;
   find_data.userdata       = &request;

   if (task_queue_find(&find_data))
      return false;

   {
      size_t archive_size = 0;
#ifdef HAVE_COMPRESSION
      const char *delim = path_get_archive_delim(overlay_path);
      if (delim)
         archive_size = (size_t)(delim - overlay_path) + 1;
#endif
      if (!(t = task_init_with_state(sizeof(*loader) + archive_size)))
         return false;
      loader = (overlay_loader_t*)t->state;
      memset(loader, 0, sizeof(*loader));
      if (archive_size)
      {
         loader->conf_archive = (char*)(loader + 1);
         memcpy(loader->conf_archive, overlay_path, archive_size - 1);
         loader->conf_archive[archive_size - 1] = '\0';
      }
   }

   loader->button_style = (flags >> OVERLAY_LOADER_BUTTON_SHIFT) & 7;
   loader->flags           |= (uint8_t)(flags
         & (OVERLAY_LOADER_IS_OSK | OVERLAY_LOADER_NO_ANIM
            | OVERLAY_LOADER_KEY_LEGENDS | OVERLAY_LOADER_THEME_MASK));
#ifdef RARCH_INTERNAL
   gfx_surface_image_request(&loader->req, gfx_surface_wants_rgba(),
         GFX_SURFACE_REQ_COMPRESSED);
#else
   loader->req.want_compressed = true;
#endif

   if (!(loader->overlay_path = strdup(overlay_path)))
   {
      free(t);
      return false;
   }

   /* A share may take its time to answer */
   if (path_is_share(overlay_path))
      loader->state         = OVERLAY_STATUS_DEFERRED_CONFIG;
   else if (!task_overlay_set_config(loader,
            task_overlay_read_config(loader, overlay_path)))
   {
      task_overlay_free(t);
      free(t);
      return false;
   }

   t->handler               = task_overlay_handler;
   t->cleanup               = task_overlay_free;
   t->callback              = cb;
   t->user_data             = user_data;

   task_queue_push(t);

   return true;
}
