#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <compat/strl.h>
#include <file/config_file.h>
#include <file/file_path.h>
#include <streams/image_texture_file.h>
#ifdef HAVE_RPNG
#include <formats/rpng.h>
#endif
#include <streams/file_stream.h>
#include <lists/string_list.h>
#include <queues/task_queue.h>
#include <string/rstrtod.h>

#include "overlay_editor.h"
#include "overlay_button_preset.h"
#include "common/overlay_contact.h"
#include "overlay_v2_motion.h"
#include "../led/led_defines.h"
#include "overlay_v2_art.h"
#include <compat/posix_string.h>
#include "overlay_v2_builtin.h"
#include "input_driver.h"
#include "overlay_assignment.h"
#include "input_overlay.h"
#include "../configuration.h"
#include "../paths.h"
#include "../retroarch.h"
#ifdef HAVE_MENU
#include "../menu/menu_driver.h"
#include "../runloop.h"
#include "../frontend/clipboard.h"
#endif

/* Main-thread document. During a save the worker borrows it exclusively
 * until its completion callback. No serialization or pixel copy on edits. */
static config_file_t *editor_doc;
#ifdef HAVE_REMOTE_RETROPAD
static bool editor_remote;
static const struct overlay_builtin_pad *editor_automatic;

void overlay_editor_remote(bool remote, const char *automatic)
{
   editor_automatic = overlay_builtin_find(automatic);
   if (remote != editor_remote)
   {
      overlay_editor_close();
      editor_remote = remote;
   }
}
#else
#define editor_remote false
#endif

static const char *editor_selection_path(bool remote)
{
#ifdef HAVE_REMOTE_RETROPAD
   if (remote)
      return config_remote_overlay_path();
#endif
   {
      const char *assigned = input_overlay_assigned();
      return assigned ? assigned : config_overlay_path();
   }
}
static unsigned editor_page, editor_pages;
static unsigned *editor_source_dims;
static unsigned editor_source_pages, editor_return_page;

/* Pixel dimensions belong to page indices, not to the editable CFG.
 * Swap their ownership alongside undo/redo only when pages are reordered. */
struct editor_page_state
{
   unsigned *dims;
   unsigned count, page;
   bool active, page_only;
};
static struct editor_page_state editor_page_alt, editor_page_original;

static void editor_page_forget(struct editor_page_state *state)
{
   free(state->dims);
   memset(state, 0, sizeof(*state));
}

static void editor_page_swap(struct editor_page_state *state)
{
   struct editor_page_state current;

   current.dims      = editor_source_dims;
   current.count     = editor_source_pages;
   current.page      = editor_page;
   current.active    = true;
   current.page_only = false;

   if (state->page_only)
   {
      editor_page = state->page;
      state->page = current.page;
      return;
   }
   editor_source_dims = state->dims;
   editor_source_pages = state->count;
   editor_page = state->page;
   *state = current;
}
static bool editor_saving, editor_reading;
static char *editor_failed_path;
static char editor_origin[PATH_MAX_LENGTH];
static char editor_target[PATH_MAX_LENGTH];
static bool editor_draft;

bool overlay_editor_draft(void)
{
   return editor_draft;
}

bool overlay_editor_target(const char *path, bool draft)
{
   if (overlay_editor_busy() || overlay_editor_loading()
         || (path && strlen(path) >= sizeof(editor_target)))
      return false;
   if (*editor_target || path)
      overlay_editor_close();
   strlcpy(editor_target, path ? path : "", sizeof(editor_target));
   editor_draft = draft;
   return true;
}
struct overlay_editor_write
{
   config_file_t *doc;
   bool copy, written, registered, remote;
   char *selection;
   char library[PATH_MAX_LENGTH];
   char path[PATH_MAX_LENGTH];
};

/* Keep only changed CFG values. The first snapshot of a key serves
 * Discard; the most recent operation's snapshot serves Undo. */
struct overlay_editor_change
{
   struct overlay_editor_change *next;
   char *value;
   char key[1];
};
static struct overlay_editor_change *editor_original, *editor_previous, *editor_redo;
struct editor_clip_control
{
   struct editor_clip_control *next;
   struct overlay_editor_change *fields;
   size_t prefix;
   unsigned dims;
#ifdef HAVE_RQR
   const char *page_header;
#endif
};
static struct editor_clip_control *editor_clipboard;
#ifdef HAVE_MENU
static bool editor_clip_local;
#endif
static bool editor_gesture;
static bool editor_change_failed;

static void editor_clear_changes(struct overlay_editor_change **head, bool restore)
{
   while (*head)
   {
      struct overlay_editor_change *change = *head;
      if (restore)
      {
         if (change->value)
            config_set_string(editor_doc, change->key, change->value);
         else
            config_unset(editor_doc, change->key);
      }
      *head = change->next;
      free(change->value);
      free(change);
   }
}

static void editor_free_clip(struct editor_clip_control *clip)
{
   while (clip)
   {
      struct editor_clip_control *next = clip->next;
      editor_clear_changes(&clip->fields, false);
      free(clip);
      clip = next;
   }
}

static bool editor_remember(struct overlay_editor_change **head, const char *key)
{
   const struct config_entry_list *entry;
   struct overlay_editor_change *change;
   for (change = *head; change; change = change->next)
      if (!strcmp(change->key, key))
         return true;
   entry = config_get_entry(editor_doc, key);
   if (!(change = (struct overlay_editor_change*)malloc(sizeof(*change) + strlen(key))))
      return false;
   strcpy(change->key, key);
   change->value = entry && entry->value ? strdup(entry->value) : NULL;
   if (entry && entry->value && !change->value)
   {
      free(change);
      return false;
   }
   change->next = *head;
   *head = change;
   return true;
}

static void editor_start_change(void)
{
   if (!editor_gesture)
   {
      editor_page_forget(&editor_page_alt);
      editor_clear_changes(&editor_redo, false);
      editor_clear_changes(&editor_previous, false);
   }
   editor_change_failed = false;
}

static bool editor_set(const char *key, const char *value)
{
   const struct config_entry_list *entry;
   if (!editor_change_failed && editor_remember(&editor_previous, key)
         && editor_remember(&editor_original, key))
   {
      if (value)
         config_set_string(editor_doc, key, value);
      else
         config_unset(editor_doc, key);
      entry = config_get_entry(editor_doc, key);
      if (value ? (entry && !strcmp(entry->value, value)) : !entry)
         return true;
   }
   editor_change_failed = true;
   editor_clear_changes(&editor_previous, true);
   return false;
}

unsigned overlay_editor_layout_style(void)
{
   return overlay_preset_style(editor_doc, OVERLAY_BUTTON_STYLE_KEY);
}

unsigned overlay_editor_page_style(void)
{
   return overlay_preset_page_style(editor_doc, editor_page);
}

static bool editor_set_button_style(const char *key, unsigned style)
{
   if (!editor_doc || editor_saving || editor_gesture || style > OVERLAY_BUTTONS_AUTO)
      return false;
   if (style == overlay_preset_style(editor_doc, key))
      return true;
   editor_start_change();
   return editor_set(key, overlay_preset_styles[style]);
}

bool overlay_editor_set_layout_style(unsigned style)
{
   return editor_set_button_style(OVERLAY_BUTTON_STYLE_KEY, style);
}

bool overlay_editor_set_page_style(unsigned style)
{
   char key[64];
   snprintf(key, sizeof(key), OVERLAY_PAGE_STYLE_KEY, editor_page);
   return editor_set_button_style(key, style);
}

void overlay_editor_begin_gesture(void)
{
   editor_start_change();
   editor_gesture = true;
}

void overlay_editor_end_gesture(void)
{
   editor_gesture = false;
}

/* A replay can remove or restore pages. */
static void editor_sync_pages(void)
{
   unsigned pages;
   if (config_get_uint(editor_doc, "overlays", &pages) && pages)
   {
      if (pages > editor_pages)
         editor_page = pages - 1;
      else if (editor_page >= pages)
         editor_page = MIN(editor_return_page, pages - 1);
      editor_pages = pages;
   }
}

static bool editor_replay(struct overlay_editor_change **from,
      struct overlay_editor_change **to)
{
   struct overlay_editor_change *change;
   if (editor_saving || !*from || editor_gesture)
      return false;
   for (change = *from; change; change = change->next)
      if (!editor_remember(to, change->key))
      {
         editor_clear_changes(to, false);
         return false;
      }
   editor_clear_changes(from, true);
   if (editor_page_alt.active)
   {
      editor_page_swap(&editor_page_alt);
      config_get_uint(editor_doc, "overlays", &editor_pages);
   }
   else
      editor_sync_pages();
   return true;
}

bool overlay_editor_undo(void)
{
   return editor_replay(&editor_previous, &editor_redo);
}

bool overlay_editor_can_undo(void)
{
   return editor_previous && !editor_saving && !editor_gesture;
}

bool overlay_editor_can_discard(void)
{
   return editor_original && !editor_saving && !editor_gesture;
}

bool overlay_editor_can_redo(void)
{
   return editor_redo && !editor_saving && !editor_gesture;
}

bool overlay_editor_redo(void)
{
   return editor_replay(&editor_redo, &editor_previous);
}

bool overlay_editor_discard(void)
{
   if (editor_saving || !editor_doc)
      return false;
   editor_clear_changes(&editor_previous, false);
   editor_clear_changes(&editor_redo, false);
   editor_clear_changes(&editor_original, true);
   editor_sync_pages();
   if (editor_page_original.active)
   {
      editor_page_swap(&editor_page_original);
      editor_page = MIN(editor_page, editor_pages - 1);
      editor_page_forget(&editor_page_original);
   }
   editor_page_forget(&editor_page_alt);
   return true;
}

/* Authored normalized dimensions fit in these seven decimal places.
 * Format the fractional digits as integers, independent of LC_NUMERIC. */
static bool editor_set_number(const char *key, float value)
{
   char text[48];
   unsigned scaled;
   bool negative = value < 0;
   if (!(value >= -400.0f && value <= 400.0f))
      return false;
   scaled = (unsigned)((double)(negative ? -value : value) * 10000000.0 + 0.5);
   snprintf(text, sizeof(text), "%s%u.%07u", negative ? "-" : "", scaled / 10000000, scaled % 10000000);
   return editor_set(key, text);
}

static const char *editor_field(const char *key)
{
   const struct config_entry_list *entry = config_get_entry(editor_doc, key);
   return entry && entry->value ? entry->value : "";
}

static void editor_key(char *buf, size_t size, unsigned index, const char *suffix)
{
   snprintf(buf, size, "overlay%u_desc%u%s", editor_page, index, suffix);
}

unsigned overlay_editor_control_style(unsigned index)
{
   char key[64];
   editor_key(key, sizeof(key), index, OVERLAY_CONTROL_STYLE_SUFFIX);
   return overlay_preset_style(editor_doc, key);
}

bool overlay_editor_set_control_style(unsigned index, unsigned style)
{
   char key[64];
   if (index >= overlay_editor_count())
      return false;
   editor_key(key, sizeof(key), index, OVERLAY_CONTROL_STYLE_SUFFIX);
   return editor_set_button_style(key, style);
}

static const char *editor_desc(unsigned index, const char *suffix)
{
   char key[64];
   editor_key(key, sizeof(key), index, suffix);
   return editor_field(key);
}

#ifdef HAVE_RPNG
/* Retain originals across canvas rebuilds, page changes and Undo.
 * Only artwork still referenced at save time reaches the filesystem. */
struct editor_asset
{
   struct editor_asset *next;
   struct texture_image image;
   char name[64];
};
static struct editor_asset *editor_assets;
static size_t editor_pixels;

static void editor_release_assets(struct editor_asset *stop)
{
   while (editor_assets != stop)
   {
      struct editor_asset *a = editor_assets;
      editor_assets = a->next;
      editor_pixels -= a->image.width * a->image.height;
      image_texture_free(&a->image);
      free(a);
   }
}

bool overlay_editor_preview(const char *art, struct texture_image *image)
{
   struct editor_asset *a;
   for (a = editor_assets; a; a = a->next)
      if (!strcmp(a->name, art))
      {
         unsigned i, count = a->image.width * a->image.height;
         image->pixels = (uint32_t*)malloc(count * sizeof(uint32_t));
         if (!image->pixels)
            return false;
         image->width  = a->image.width;
         image->height = a->image.height;
         if (!image->supports_rgba)
            memcpy(image->pixels, a->image.pixels, count * sizeof(uint32_t));
         else
            for (i = 0; i < count; i++)
            {
               uint32_t c = a->image.pixels[i];
               image->pixels[i] = (c & 0xff00ff00) | ((c & 255) << 16)
                     | ((c >> 16) & 255);
            }
         return true;
      }
   return false;
}
#endif

void overlay_editor_close(void)
{
   if (editor_saving)
      return;
   if (editor_doc)
   {
      input_overlay_t *ol = input_driver_editor_overlay(editor_origin);
      overlay_editor_discard();
      if (!*editor_target && ol && ol->path && !overlay_builtin_find(editor_origin)
            && !strcmp(editor_origin, ol->path) && !ol->editable_conf)
         ol->editable_conf = editor_doc;
      else
         config_file_free(editor_doc);
   }
#ifdef HAVE_RPNG
   editor_release_assets(NULL);
#endif
   free(editor_failed_path);
   editor_failed_path = NULL;
   editor_free_clip(editor_clipboard);
   editor_clipboard = NULL;
   free(editor_source_dims);
   editor_source_dims = NULL;
   editor_source_pages = 0;
   editor_gesture = false;
   editor_doc = NULL;
   editor_origin[0] = 0;
   editor_page = editor_pages = 0;
}

bool overlay_editor_busy(void)
{
   return editor_saving;
}

bool overlay_editor_loading(void)
{
   return editor_reading;
}

const char *overlay_editor_source(void)
{
   return editor_failed_path ? editor_failed_path : editor_origin;
}

/* Loose presets can be edited before a game or an overlay is active. The
 * worker parses the selected document once and hands it to the menu. Pixel
 * coordinates require the dimensions of their page's base image; normalized
 * pages never open image files here. */
struct overlay_editor_read
{
   char *path;
   config_file_t *doc;
   unsigned *dims;
   unsigned pages;
};

static bool editor_read_page(struct overlay_editor_read *read, unsigned page)
{
   char key[64];
   unsigned d, n;
   bool normalized = false;
   snprintf(key, sizeof(key), "overlay%u_normalized", page);
   config_get_bool(read->doc, key, &normalized);
   snprintf(key, sizeof(key), "overlay%u_descs", page);
   if (!config_get_uint(read->doc, key, &n))
      return false;
   for (d = 0; d < n; d++)
   {
      bool units = normalized;
      snprintf(key, sizeof(key), "overlay%u_desc%u", page, d);
      if (!config_get_entry(read->doc, key))
         return false;
      snprintf(key, sizeof(key), "overlay%u_desc%u_normalized", page, d);
      config_get_bool(read->doc, key, &units);
      if (!units)
      {
         const struct config_entry_list *entry;
         struct texture_image image;
         bool ok = false;
         if (!read->dims && !(read->dims = (unsigned*)calloc(read->pages, sizeof(unsigned))))
            return false;
         snprintf(key, sizeof(key), "overlay%u_overlay", page);
         entry = config_get_entry(read->doc, key);
         if (!entry || !entry->value)
            return false;
         memset(&image, 0, sizeof(image));
         if (!strncmp(entry->value, "@shape/", 7))
            ok = input_overlay_v2_render_art(&image, entry->value + 7);
         else
         {
            char *path = (char*)malloc(PATH_MAX_LENGTH);
            if (path)
            {
               image_texture_request_t req;
               memset(&req, 0, sizeof(req));
               if (entry->value[0] == '~' || entry->value[0] == ':')
                  config_get_path(read->doc, key, path, PATH_MAX_LENGTH);
               else
                  fill_pathname_resolve_relative(path, read->path, entry->value, PATH_MAX_LENGTH);
               ok = image_texture_load_request(&image, path, &req, NULL, NULL);
               free(path);
            }
         }
         if (ok)
            read->dims[page] = VIDEO_SCALE_PACK(image.width, image.height);
         image_texture_free(&image);
         return ok;
      }
   }
   return true;
}

static void editor_read_file(retro_task_t *task)
{
   struct overlay_editor_read *read = (struct overlay_editor_read*)task->state;
   unsigned version = 0, page;
   read->doc = config_file_new_from_path_to_string(read->path);
   if (read->doc && config_get_uint(read->doc, "overlay_format_version", &version)
         && version == 2 && config_get_uint(read->doc, "overlays", &read->pages))
   {
      for (page = 0; page < read->pages; page++)
         if (!editor_read_page(read, page))
            break;
      if (page != read->pages)
         read->pages = 0;
   }
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

static void editor_read_done(retro_task_t *task, void *data, void *userdata, const char *error)
{
   struct overlay_editor_read *read = (struct overlay_editor_read*)task->state;
   editor_reading = false;
   if (!error && !(task_get_flags(task) & RETRO_TASK_FLG_CANCELLED) && read->pages)
   {
      editor_doc = read->doc;
      editor_source_dims = read->dims;
      editor_source_pages = read->pages;
      editor_pages = read->pages;
      strlcpy(editor_origin, read->path, sizeof(editor_origin));
      free(read->path);
   }
   else
   {
      config_file_free(read->doc);
      free(read->dims);
      editor_failed_path = read->path;
   }
#ifdef HAVE_MENU
   menu_driver_request_entries_refresh();
#endif
   free(read);
}

static void editor_queue_open(const char *path)
{
   struct overlay_editor_read *read;
   retro_task_t *task;
   if (!(read = (struct overlay_editor_read*)calloc(1, sizeof(*read))))
      return;
   if (!(read->path = strdup(path)) || !(task = task_init()))
   {
      free(read->path);
      free(read);
      return;
   }
   editor_reading = true;
   task->state = read;
   task->handler = editor_read_file;
   task->callback = editor_read_done;
   task_queue_push(task);
}

bool overlay_editor_open(void)
{
   input_overlay_t *ol = editor_remote || *editor_target ? NULL : input_driver_editor_overlay(NULL);
   const char *path;
   if (ol && (ol->flags & INPUT_OVERLAY_IS_OSK))
      ol = NULL;
   path = *editor_target ? editor_target : ol && ol->path ? ol->path : editor_selection_path(editor_remote);
#ifdef HAVE_REMOTE_RETROPAD
   if (editor_remote && editor_automatic && (!path || !*path))
      path = editor_automatic->path;
#endif
   if (!path || !*path)
      path = OVERLAY_V2_BUILTIN_PATH;
   if (editor_saving || editor_reading || (editor_failed_path && !strcmp(editor_failed_path, path)))
      return false;
   if (editor_doc && !strcmp(editor_origin, path))
      return true;
   overlay_editor_close();
   if (ol && ol->editable_conf)
   {
      size_t i;
      for (i = 0; i < ol->size && ol->overlays; i++)
         if (ol->overlays[i].source_dims)
         {
            editor_source_pages = ol->size;
            if (!(editor_source_dims = (unsigned*)calloc(ol->size, sizeof(unsigned))))
               return false;
            for (; i < ol->size; i++)
               editor_source_dims[i] = ol->overlays[i].source_dims;
            break;
         }
      editor_doc = ol->editable_conf;
      ol->editable_conf = NULL;
      editor_page = (unsigned)ol->index;
   }
   else if (!strcmp(path, "builtin:blank"))
   {
      if (!(editor_doc = config_file_new_alloc()))
         return false;
      config_set_uint(editor_doc, "overlay_format_version", 2);
      config_set_uint(editor_doc, "overlays", 1);
      config_set_string(editor_doc, "overlay0_name", "landscape");
      config_set_string(editor_doc, "overlay0_normalized", "true");
      config_set_uint(editor_doc, "overlay0_descs", 0);
      config_set_float(editor_doc, "overlay0_aspect_ratio", 16.0f / 9.0f);
   }
   else if (!overlay_builtin_find(path))
   {
      editor_queue_open(path);
      return false;
   }
   else
   {
      editor_doc = overlay_builtin_load(path);
      if (ol && ol->path && !strcmp(path, ol->path))
         editor_page = (unsigned)ol->index;
   }
   if (!editor_doc)
      return false;
   strlcpy(editor_origin, path, sizeof(editor_origin));
   return config_get_uint(editor_doc, "overlays", &editor_pages) && editor_pages;
}

void overlay_editor_page(int delta)
{
   if (editor_pages && !editor_saving)
      editor_page = (editor_page + (delta < 0 ? editor_pages - 1 : 1)) % editor_pages;
}

unsigned overlay_editor_page_count(void)
{
   return editor_pages;
}

unsigned overlay_editor_page_index(void)
{
   return editor_page;
}

bool overlay_editor_select_page(unsigned page)
{
   if (!editor_doc || editor_saving || editor_gesture || page >= editor_pages)
      return false;
   editor_page = page;
   return true;
}

const char *overlay_editor_page_label(unsigned page)
{
   char key[48];
   snprintf(key, sizeof(key), "overlay%u_name", page);
   return editor_doc && !editor_saving && page < editor_pages ? editor_field(key) : "";
}

const char *overlay_editor_page_name(void)
{
   return overlay_editor_page_label(editor_page);
}

float overlay_editor_aspect(void)
{
   char key[48];
   float aspect;
   if (!editor_doc || editor_saving)
      return 0;
   snprintf(key, sizeof(key), "overlay%u_aspect_ratio", editor_page);
   if (config_get_float(editor_doc, key, &aspect) && aspect > 0)
      return aspect;
   return strstr(overlay_editor_page_name(), "portrait") ? 0.5625f : 1.7777778f;
}

unsigned overlay_editor_count(void)
{
   unsigned count = 0;
   char key[48];
   snprintf(key, sizeof(key), "overlay%u_descs", editor_page);
   if (editor_doc && !editor_saving)
      config_get_uint(editor_doc, key, &count);
   return count;
}

const char *overlay_editor_art(unsigned index)
{
   return index < overlay_editor_count() ? editor_desc(index, "_overlay") : "";
}

bool overlay_editor_image_path(unsigned index, char *path, size_t size)
{
   char key[64];
   const char *art = overlay_editor_art(index);
   if (!*art || !strncmp(art, "@shape/", 7))
      return false;
   editor_key(key, sizeof(key), index, "_overlay");
   if (art[0] == '~' || art[0] == ':')
      return config_get_path(editor_doc, key, path, size);
   fill_pathname_resolve_relative(path, editor_origin, art, size);
   return *path != 0;
}

static unsigned editor_led(unsigned index)
{
   char key[64];
   unsigned led = 0;
   editor_key(key, sizeof(key), index, "_led");
   return editor_doc && config_get_uint(editor_doc, key, &led)
         && led <= MAX_LEDS ? led : 0;
}

const char *overlay_editor_control_label(unsigned index)
{
   return index < overlay_editor_count() ? editor_desc(index, "_layer_name") : "";
}

const char *overlay_editor_name(unsigned index)
{
   static char name[96];
   const char *art = overlay_editor_art(index);
   const char *desc;
   size_t n;
   const char *label = overlay_editor_control_label(index);
   unsigned led = editor_led(index);
   if (*label)
      return label;
   if (led)
   {
      snprintf(name, sizeof(name), "LED %u", led);
      return name;
   }
   if (!strncmp(art, "@shape/", 7))
   {
      const char *kind = art + 7;
      const char *binding = editor_desc(index, "");
      snprintf(name, sizeof(name), "%.*s (%.*s)", (int)strcspn(binding, ","),
            binding, (int)strcspn(kind, "/"), kind);
      return name;
   }
   if (*art)
      return path_basename(art);
   if (index >= overlay_editor_count())
      return "";
   desc = editor_desc(index, "");
   if (!strncmp(desc, "dpad_area,", 10) && *editor_desc(index, "_group"))
      return "D-pad (group)";
   n = strcspn(desc, ",");
   if (n >= sizeof(name))
      n = sizeof(name) - 1;
   memcpy(name, desc, n);
   name[n] = 0;
   return name;
}

/* Return a borrowed span of a descriptor; preserve unrelated fields when
 * replacing the centre, including bindings and custom input geometry. */
static const char *editor_component(const char *s, unsigned column)
{
   while (column--)
   {
      s = strchr(s, ',');
      if (!s)
         return NULL;
      s++;
   }
   return s;
}

static float editor_scale(unsigned index, const char *suffix)
{
   const char *s = editor_desc(index, suffix);
   return *s ? (float)rstrtod(s, NULL) : 1.0f;
}

static unsigned editor_control_dims(unsigned index)
{
   char key[64];
   bool normalized = false;
   if (!editor_source_dims || editor_page >= editor_source_pages || !editor_source_dims[editor_page])
      return 0;
   snprintf(key, sizeof(key), "overlay%u_normalized", editor_page);
   config_get_bool(editor_doc, key, &normalized);
   editor_key(key, sizeof(key), index, "_normalized");
   config_get_bool(editor_doc, key, &normalized);
   return normalized ? 0 : editor_source_dims[editor_page];
}

bool overlay_editor_bounds(unsigned index, bool visual, float *cx, float *cy,
      float *half_w, float *half_h)
{
   const char *s, *x, *y, *w, *h;
   if (index >= overlay_editor_count())
      return false;
   s = editor_desc(index, "");
   x = editor_component(s, 1);
   y = editor_component(s, 2);
   w = editor_component(s, 4);
   h = editor_component(s, 5);
   if (!x || !y || !w || !h)
      return false;
   *cx = (float)rstrtod(x, NULL);
   *cy = (float)rstrtod(y, NULL);
   *half_w = (float)rstrtod(w, NULL) * editor_scale(index, "_layout_scale_x");
   *half_h = (float)rstrtod(h, NULL) * editor_scale(index, "_layout_scale_y");
   {
      unsigned dims = editor_control_dims(index);
      if (dims)
      {
         *cx /= VIDEO_SCALE_W(dims);
         *cy /= VIDEO_SCALE_H(dims);
         *half_w /= VIDEO_SCALE_W(dims);
         *half_h /= VIDEO_SCALE_H(dims);
      }
   }
   x = editor_desc(index, "_center_x");
   y = editor_desc(index, "_center_y");
   if (*x)
      *cx = (float)rstrtod(x, NULL);
   if (*y)
      *cy = (float)rstrtod(y, NULL);
   if (visual)
   {
      *half_w *= editor_scale(index, "_visual_scale_x");
      *half_h *= editor_scale(index, "_visual_scale_y");
   }
   return true;
}

/* Only the cap moves. Keep placement and touch geometry centered on the rail. */
float overlay_editor_switch_offset(unsigned index)
{
   float x, y, w, h;
   if (strcmp(editor_desc(index, "_toggle"), "switch") ||
         !overlay_editor_bounds(index, false, &x, &y, &w, &h))
      return 0.0f;
   return -0.5f * w;
}

static float editor_reach(unsigned index, const char *suffix, float fallback)
{
   const char *s = editor_desc(index, suffix);
   return *s ? (float)rstrtod(s, NULL) : fallback;
}

unsigned overlay_editor_lab_mask(const char *desc)
{
   static const char *const names[] = {
      "b", "y", "select", "start", "up", "down", "left", "right",
      "a", "x", "l", "r", "l2", "r2", "l3", "r3"
   };
   unsigned mask = 0;
   for (;;)
   {
      unsigned i;
      size_t len = strcspn(desc, "|,");
      for (i = 0; i < ARRAY_SIZE(names); i++)
         if (strlen(names[i]) == len && !strncmp(desc, names[i], len))
            break;
      if (i == ARRAY_SIZE(names))
         return 0;
      mask |= 1u << i;
      if (desc[len] != '|')
         return mask;
      desc += len + 1;
   }
}

void overlay_editor_lab_binding(unsigned index, struct overlay_lab_binding *binding)
{
   const char *desc = editor_desc(index, "");
   bool abxy = !strncmp(desc, "abxy_area,", 10);
   memset(binding, 0, sizeof(*binding));
   if (abxy || !strncmp(desc, "dpad_area,", 10))
   {
      static const char *const keys[] = { "_up", "_down", "_left", "_right" };
      static const char *const face[] = { "x", "b", "y", "a" };
      unsigned sensitivity;
      float *b = binding->bounds;
      unsigned i;
      if (!overlay_editor_bounds(index, false, b, b+1, b+2, b+3) || b[2] <= 0 || b[3] <= 0)
         return;
      binding->area = true;
      binding->method = config_overlay_area_method(abxy, &sensitivity);
      input_overlay_get_eightway_slope_limits(sensitivity,
            &binding->low, &binding->high);
      for (i = 0; i < 4; i++)
      {
         const char *value = editor_desc(index, keys[i]);
         binding->directions[i] = overlay_editor_lab_mask(*value ? value : abxy ? face[i] : keys[i]+1);
      }
   }
   else
      binding->mask = overlay_editor_lab_mask(desc);
}

bool overlay_editor_lab_box(unsigned index, float box[4], bool *radial)
{
   return overlay_editor_lab_binding_box(index, NULL, box, radial);
}

bool overlay_editor_lab_binding_box(unsigned index, const char *binding,
      float box[4], bool *radial)
{
   const char *desc = editor_desc(index, "");
   const char *shape = editor_component(desc, 3);
   if (!shape || !strncmp(shape, "none,", 5) || editor_led(index) ||
         (binding ? !strcmp(binding, "nul") : !strncmp(desc, "nul,", 4)))
      return false;
   *radial = !strncmp(shape, "radial,", 7);
   return overlay_editor_hitbox(index, box, box+1, box+2, box+3);
}

bool overlay_editor_hitbox(unsigned index, float *cx, float *cy, float *w, float *h)
{
   float rx, ry, left, right, up, down;
   if (!overlay_editor_bounds(index, false, cx, cy, w, h))
      return false;
   rx = editor_reach(index, "_reach_x", 1.0f);
   ry = editor_reach(index, "_reach_y", 1.0f);
   left = editor_reach(index, "_reach_left", rx);
   right = editor_reach(index, "_reach_right", rx);
   up = editor_reach(index, "_reach_up", ry);
   down = editor_reach(index, "_reach_down", ry);
   *cx += *w * (right - left) * 0.5f;
   *cy += *h * (down - up) * 0.5f;
   *w *= (right + left) * 0.5f;
   *h *= (down + up) * 0.5f;
   return *w > 0 && *h > 0;
}

static bool editor_move_one(unsigned index, float dx, float dy)
{
   char key[64];
   float cx, cy, w, h;
   if (!overlay_editor_bounds(index, false, &cx, &cy, &w, &h))
      return false;
   editor_key(key, sizeof(key), index, "_center_x");
   if (!editor_set_number(key, cx + dx))
      return false;
   editor_key(key, sizeof(key), index, "_center_y");
   return editor_set_number(key, cy + dy);
}

bool overlay_editor_grouped(unsigned index)
{
   return *editor_desc(index, "_group") != 0;
}

bool overlay_editor_rename_layer(unsigned index, const char *name)
{
   char key[64];
   if (!editor_doc || editor_saving || editor_gesture || index >= overlay_editor_count() ||
         !name || strlen(name) >= 96 || strpbrk(name, "\r\n\t\"") ||
         !strcmp(name, editor_desc(index, "_layer_name")))
      return false;
   editor_key(key, sizeof(key), index, "_layer_name");
   editor_start_change();
   return editor_set(key, *name ? name : NULL);
}

const char *overlay_editor_layer_group_name(unsigned index)
{
   return index < overlay_editor_count() && *editor_desc(index, "_group")
         ? editor_desc(index, "_layer_group_name") : "";
}

/* A display name must never replace the mechanical group identifier.
 * Keep it on each member so removing the first control preserves it. */
bool overlay_editor_name_layer_group(unsigned index, const char *name)
{
   unsigned i, n = overlay_editor_count();
   const char *group;
   char key[64];
   if (!editor_doc || editor_saving || editor_gesture || index >= n ||
         !name || strlen(name) >= 96 || strpbrk(name, "\r\n\t\"") ||
         !strcmp(name, overlay_editor_layer_group_name(index)))
      return false;
   group = editor_desc(index, "_group");
   if (!*group)
      return false;
   editor_start_change();
   for (i = 0; i < n; i++)
      if (!strcmp(group, editor_desc(i, "_group")))
      {
         editor_key(key, sizeof(key), i, "_layer_group_name");
         if (!editor_set(key, *name ? name : NULL))
            return false;
      }
   return true;
}

/* Apply exactly the checked rows in one undo record. Expanded groups
 * allow individual members to be edited independently. */
bool overlay_editor_set_layers(const bool *marked, unsigned count, bool visibility, bool on)
{
   unsigned i;
   bool changed = false;
   char key[64];
   if (!editor_doc || editor_saving || editor_gesture || !marked ||
         count != overlay_editor_count())
      return false;
   for (i = 0; i < count; i++)
      if (marked[i] && (visibility ? overlay_editor_hidden(i) : overlay_editor_locked(i)) != on)
      {
         if (!changed)
            editor_start_change();
         changed = true;
         editor_key(key, sizeof(key), i, visibility ? "_hidden" : "_locked");
         if (!editor_set(key, on ? "true" : NULL))
            return false;
      }
   return changed;
}

bool overlay_editor_hidden(unsigned index)
{
   return index < overlay_editor_count() && !strcmp(editor_desc(index, "_hidden"), "true");
}

bool overlay_editor_toggle_layer(unsigned index, bool visibility)
{
   char key[64];
   bool on;
   if (!editor_doc || editor_saving || editor_gesture || index >= overlay_editor_count())
      return false;
   on = visibility ? overlay_editor_hidden(index) : overlay_editor_locked(index);
   editor_key(key, sizeof(key), index, visibility ? "_hidden" : "_locked");
   editor_start_change();
   return editor_set(key, on ? NULL : "true");
}

bool overlay_editor_locked(unsigned index)
{
   return !strcmp(editor_desc(index, "_locked"), "true");
}

bool overlay_editor_place(unsigned index, float cx, float cy)
{
   unsigned i, n = overlay_editor_count();
   float x, y, w, h;
   const char *group;
   if (overlay_editor_locked(index) || !(cx >= 0 && cx <= 1 && cy >= 0 && cy <= 1)
         || !overlay_editor_bounds(index, false, &x, &y, &w, &h))
      return false;
   editor_start_change();
   group = editor_desc(index, "_group");
   for (i = 0; i < n; i++)
      if (i == index || (*group && !strcmp(group, editor_desc(i, "_group"))))
      {
         if (overlay_editor_locked(i) || !editor_move_one(i, cx - x, cy - y))
         {
            editor_clear_changes(&editor_previous, true);
            return false;
         }
      }
   return true;
}

static bool editor_selection_includes(const bool *selected, unsigned count,
      unsigned index)
{
   const char *group;
   unsigned i;
   if (selected[index])
      return true;
   group = editor_desc(index, "_group");
   if (*group)
      for (i = 0; i < count; i++)
         if (selected[i] && !strcmp(group, editor_desc(i, "_group")))
            return true;
   return false;
}

bool overlay_editor_move_selection(const bool *selected, unsigned count,
      float dx, float dy)
{
   unsigned i;
   bool any = false;
   if (!selected || !editor_doc || editor_saving || count != overlay_editor_count()
         || dx != dx || dy != dy)
      return false;
   /* Clamp the translation against every moving centre before editing any
    * descriptor. A group can include several explicitly selected members. */
   for (i = 0; i < count; i++)
   {
      float x, y, w, h;
      if (!editor_selection_includes(selected, count, i))
         continue;
      if (overlay_editor_locked(i) || !overlay_editor_bounds(i, false, &x, &y, &w, &h))
         return false;
      if (dx > 0) dx = MIN(dx, MAX(0.0f, 1.0f - x));
      if (dx < 0) dx = MAX(dx, MIN(0.0f, -x));
      if (dy > 0) dy = MIN(dy, MAX(0.0f, 1.0f - y));
      if (dy < 0) dy = MAX(dy, MIN(0.0f, -y));
      any = true;
   }
   if (!any || (dx == 0 && dy == 0))
      return any;
   editor_start_change();
   for (i = 0; i < count; i++)
      if (editor_selection_includes(selected, count, i)
            && !editor_move_one(i, dx, dy))
      {
         editor_clear_changes(&editor_previous, true);
         return false;
      }
   return true;
}

unsigned overlay_editor_group_parent(unsigned index)
{
   unsigned i, n = overlay_editor_count();
   const char *group;
   if (index >= n || !*(group = editor_desc(index, "_group")))
      return index;
   for (i = 0; i < n; i++)
      if (!strcmp(group, editor_desc(i, "_group")))
         return i;
   return index;
}

static bool editor_scale_group(unsigned parent, float sx, float sy)
{
   unsigned i, n = overlay_editor_count();
   const char *group = editor_desc(parent, "_group");
   float cx, cy, w, h;
   if (!overlay_editor_bounds(parent, false, &cx, &cy, &w, &h))
      return false;
   for (i = 0; i < n; i++)
   {
      char key[64];
      float x, y;
      if (strcmp(group, editor_desc(i, "_group")))
         continue;
      if (overlay_editor_locked(i) || !overlay_editor_bounds(i, false, &x, &y, &w, &h)
            || !editor_move_one(i, (x - cx) * (sx - 1), (y - cy) * (sy - 1)))
         return false;
      editor_key(key, sizeof(key), i, "_layout_scale_x");
      if (!editor_set_number(key, sx * editor_scale(i, "_layout_scale_x")))
         return false;
      editor_key(key, sizeof(key), i, "_layout_scale_y");
      if (!editor_set_number(key, sy * editor_scale(i, "_layout_scale_y")))
         return false;
   }
   return true;
}

bool overlay_editor_resize(unsigned index, float w, float h)
{
   char key[64];
   float cx, cy, rw, rh;
   if (overlay_editor_locked(index) || !overlay_editor_bounds(index, false, &cx, &cy, &rw, &rh)
         || !(rw > 0 && rh > 0 && w > 0 && h > 0 && w <= 1 && h <= 1))
      return false;
   editor_start_change();
   if (*editor_desc(index, "_group") && overlay_editor_group_parent(index) == index
         && !strncmp(editor_desc(index, ""), "dpad_area,", 10))
   {
      if (editor_scale_group(index, w / rw, h / rh))
         return true;
      editor_clear_changes(&editor_previous, true);
      return false;
   }
   editor_key(key, sizeof(key), index, "_visual_scale_x");
   if (!editor_set_number(key, w / rw))
      return false;
   editor_key(key, sizeof(key), index, "_visual_scale_y");
   if (editor_set_number(key, h / rh))
      return true;
   editor_clear_changes(&editor_previous, true);
   return false;
}

static bool editor_style(unsigned index, struct overlay_v2_style *style)
{
   const char *art = overlay_editor_art(index);
   return !strncmp(art, "@shape/", 7) && input_overlay_v2_style_parse(art, style);
}

static bool editor_enabled(unsigned index, const char *suffix)
{
   char key[64];
   bool enabled = false;
   editor_key(key, sizeof(key), index, suffix);
   return config_get_bool(editor_doc, key, &enabled) && enabled;
}

bool overlay_editor_track_light(unsigned index)
{
   return index && index < overlay_editor_count() &&
         editor_enabled(index, "_track_light") && editor_enabled(index, "_fader") &&
         !strncmp(editor_desc(index - 1, ""), "nul,", 4) &&
         *editor_desc(index, "_group") &&
         !strcmp(editor_desc(index, "_group"), editor_desc(index - 1, "_group"));
}

bool overlay_editor_holds_position(unsigned index)
{
   return overlay_editor_can_adjust(index, OVERLAY_EDIT_HOLD_POSITION) &&
         editor_enabled(index, "_hold_position");
}

/* Full-travel displacement in page coordinates. Match the runtime's
 * full-range fader or quarter-range pedal motion before visual scaling. */
void overlay_editor_pedal_offset(unsigned index, float *dx, float *dy)
{
   char key[64];
   const char *axis;
   float x, y, w, h;
   bool movable, fader = false;
   float travel;
   *dx = *dy = 0.0f;
   if (!overlay_editor_can_adjust(index, OVERLAY_EDIT_DIGITAL_THRESHOLD))
      return;
   editor_key(key, sizeof(key), index, "_movable");
   if (!config_get_bool(editor_doc, key, &movable) || !movable ||
         !overlay_editor_bounds(index, false, &x, &y, &w, &h))
      return;
   editor_key(key, sizeof(key), index, "_fader");
   config_get_bool(editor_doc, key, &fader);
   travel = fader ? 1.0f : 0.25f;
   axis = editor_desc(index, "_axis");
   if (!strcmp(axis, "horizontal") || !strcmp(axis, "horizontal_invert"))
      *dx = w * (!strcmp(axis, "horizontal") ? travel : -travel);
   else
      *dy = h * (!strcmp(axis, "vertical_invert") ? -travel : travel);
}

void overlay_editor_feel(unsigned index, unsigned *depth, unsigned *threshold,
      unsigned *digital)
{
   unsigned amount = 0, point = 0, click = 0;
   if (index < overlay_editor_count())
   {
      amount = (unsigned)strtoul(editor_desc(index, "_press_depth"), NULL, 10);
      point = (unsigned)strtoul(editor_desc(index, "_travel_threshold"), NULL, 10);
      if (overlay_editor_can_adjust(index, OVERLAY_EDIT_DIGITAL_THRESHOLD))
         click = (unsigned)strtoul(editor_desc(index, "_digital_threshold"), NULL, 10);
   }
   *depth = amount <= 30 ? amount : 0;
   *threshold = point >= 20 && point <= 90 ? point : 0;
   *digital = click >= 20 && click <= 100 ? click : 0;
}

void overlay_editor_animation(unsigned index, unsigned *trigger, unsigned *ms,
      float *scale, float *opacity)
{
   const char *mode = "", *duration = "";
   *scale = 1.0f;
   *opacity = 1.0f;
   if (index < overlay_editor_count())
   {
      float depth = editor_reach(index, "_press_depth", 0.0f);
      if (depth > 0 && depth <= 30)
      {
         *trigger = 1;
         *ms = 40;
         *scale = 1.0f - depth * 0.01f;
         return;
      }
      mode = editor_desc(index, "_anim_trigger");
      if (!strcmp(mode, "rainbow") || !strcmp(mode, "pulse"))
      {
         bool rainbow = !strcmp(mode, "rainbow");
         *trigger = rainbow ? 3 : 2;
         *ms = overlay_v2_effect_ms(rainbow,
               overlay_v2_effect_speed(editor_desc(index, "_effect_speed")));
         *opacity = rainbow ? 1.0f : 0.45f;
         return;
      }
      duration = editor_desc(index, "_anim_ms");
      *scale = editor_reach(index, "_anim_scale", 1.0f);
      *opacity = editor_reach(index, "_anim_opacity", 1.0f);
   }
   *trigger = !strcmp(mode, "press") ? 1 : !strcmp(mode, "loop") ? 2 : 0;
   *ms = *duration ? (unsigned)strtoul(duration, NULL, 10) : 120;
   if (!*ms || *ms > 60000)
      *ms = 120;
}

static const char *const editor_triggers[] = {"off", "press", "loop", "rainbow"};

static bool editor_adjust_animation(unsigned index,
      enum overlay_editor_property prop, int delta)
{
   unsigned mode, ms;
   float scale, opacity;
   char key[64], text[24];
   overlay_editor_animation(index, &mode, &ms, &scale, &opacity);
   editor_start_change();
   switch (prop)
   {
      case OVERLAY_EDIT_ANIM_TRIGGER:
         editor_key(key, sizeof(key), index, "_anim_trigger");
         mode = (mode + (delta < 0 ? 2 : 1)) % 3;
         if (!editor_set(key, editor_triggers[mode]))
            return false;
         if (!mode)
            return true;
         /* Supply visible endpoints the first time animation is enabled. */
         if (!*editor_desc(index, "_anim_scale"))
         {
            editor_key(key, sizeof(key), index, "_anim_scale");
            if (!editor_set_number(key, 0.9f))
               return false;
         }
         if (!*editor_desc(index, "_anim_ms"))
         {
            editor_key(key, sizeof(key), index, "_anim_ms");
            return editor_set(key, "150");
         }
         return true;
      case OVERLAY_EDIT_ANIM_MS:
         if ((delta < 0 && ms <= 25) || (delta > 0 && ms >= 10000))
            return false;
         ms = delta < 0 ? (ms > 49 ? ms - 25 : 25) : (ms < 9975 ? ms + 25 : 10000);
         snprintf(text, sizeof(text), "%u", ms);
         editor_key(key, sizeof(key), index, "_anim_ms");
         return editor_set(key, text);
      case OVERLAY_EDIT_ANIM_SCALE:
         scale += delta < 0 ? -0.05f : 0.05f;
         editor_key(key, sizeof(key), index, "_anim_scale");
         return scale >= 0.05f && scale <= 4.0f && editor_set_number(key, scale);
      default:
         opacity += delta < 0 ? -0.05f : 0.05f;
         if (opacity < 0)
            opacity = 0;
         if (opacity > 1)
            opacity = 1;
         editor_key(key, sizeof(key), index, "_anim_opacity");
         return editor_set_number(key, opacity);
   }
}

/* Replace all directional overrides in one undo step. Layout scale
 * already applies to both artwork and input, so only copy visual scale. */
bool overlay_editor_match_touch(unsigned index)
{
   static const char *const sides[] = {
      "_reach_left", "_reach_right", "_reach_up", "_reach_down"
   };
   float x, y, w, h, sx, sy;
   unsigned i;
   char key[64];
   if (!editor_doc || editor_saving || editor_gesture ||
         !overlay_editor_can_bind(index) || overlay_editor_locked(index) ||
         !overlay_editor_hitbox(index, &x, &y, &w, &h))
      return false;
   sx = editor_scale(index, "_visual_scale_x");
   sy = editor_scale(index, "_visual_scale_y");
   if (!(sx > 0 && sx <= 400 && sy > 0 && sy <= 400))
      return false;
   editor_start_change();
   for (i = 0; i < ARRAY_SIZE(sides); i++)
   {
      editor_key(key, sizeof(key), index, sides[i]);
      if (!editor_set_number(key, i < 2 ? sx : sy))
         return false;
   }
   return true;
}

static bool editor_adjust_hit(unsigned i, bool horizontal, int delta)
{
   const char *low = horizontal ? "_reach_left" : "_reach_up";
   const char *high = horizontal ? "_reach_right" : "_reach_down";
   float fallback = editor_reach(i, horizontal ? "_reach_x" : "_reach_y", 1.0f);
   float a = editor_reach(i, low, fallback), b = editor_reach(i, high, fallback);
   float x, y, w, h, step;
   char key[64];
   if (!overlay_editor_bounds(i, false, &x, &y, &w, &h) || !(w > 0 && h > 0))
      return false;
   step = 0.0025f / (horizontal ? w : h) * (delta < 0 ? -1 : 1);
   /* Do not disable the button when stepping down past minimum size. */
   if (overlay_editor_locked(i) || !(a + step > 0 || b + step > 0)
         || a + step > 400 || b + step > 400)
      return false;
   editor_start_change();
   editor_key(key, sizeof(key), i, low);
   if (!editor_set_number(key, a + step > 0 ? a + step : 0))
      return false;
   editor_key(key, sizeof(key), i, high);
   return editor_set_number(key, b + step > 0 ? b + step : 0);
}

static const char *const editor_bindings[] = {
   "a", "b", "x", "y", "a|b", "x|y", "y|b", "x|a",
   "up", "down", "left", "right",
   "up|left", "up|right", "down|left", "down|right", "start", "select",
   "l", "r", "l2", "r2", "l3", "r3", "menu_toggle", "pause_toggle",
   "hold_enable", "turbo_enable", "toggle_fast_forward", "save_state", "load_state",
   "osk_toggle", "retrok_enter", "retrok_space", "retrok_escape",
   "analog_l2", "analog_r2", "analog_left", "analog_right", "nul"
};

static unsigned editor_binding_index(const char *desc, size_t len)
{
   unsigned i;
   for (i = 0; i < ARRAY_SIZE(editor_bindings); i++)
      if (strlen(editor_bindings[i]) == len && !memcmp(desc, editor_bindings[i], len))
         break;
   return i;
}

static bool editor_switches_page(const char *desc)
{
   const char *p = desc;
   while (*p)
   {
      size_t n = strcspn(p, "|,");
      if (n == sizeof("overlay_next") - 1 && !memcmp(p, "overlay_next", n))
         return true;
      if (p[n] != '|')
         break;
      p += n + 1;
   }
   return false;
}

#include "overlay_editor_pages.inc"

static bool editor_write_binding(unsigned index, const char *desc)
{
   char key[64];
   editor_key(key, sizeof(key), index, "");
   if (!editor_set(key, desc))
      return false;
   if (!editor_switches_page(desc) && *editor_desc(index, "_next_target"))
   {
      editor_key(key, sizeof(key), index, "_next_target");
      return editor_set(key, NULL);
   }
   return true;
}

static bool editor_set_binding(unsigned index, const char *binding)
{
   const char *desc = editor_desc(index, "");
   const char *tail = strchr(desc, ',');
   char *s;
   bool ok;
   size_t n;
   if (!tail)
      return false;
   n = strlen(binding) + strlen(tail) + 3;
   if (!(s = (char*)malloc(n)))
      return false;
   snprintf(s, n, "%s%s", binding, tail);
   if (!strcmp(binding, "analog_left") || !strcmp(binding, "analog_right"))
   {
      char *box = strstr(s, ",rect,");
      if (box)
      {
         memmove(box + 7, box + 5, strlen(box + 5) + 1);
         memcpy(box + 1, "radial", 6);
      }
   }
   ok = editor_write_binding(index, s);
   free(s);
   return ok;
}

unsigned overlay_editor_binding_count(void)
{
   return ARRAY_SIZE(editor_bindings);
}

const char *overlay_editor_binding_label(unsigned option)
{
   return option < ARRAY_SIZE(editor_bindings) ? editor_bindings[option] : "";
}

bool overlay_editor_is_toggle(unsigned index)
{
   const char *mode = editor_desc(index, "_toggle");
   const char *desc = editor_desc(index, "");
   /* The digital RetroPad choices end at R3. */
   return (!strcmp(mode, "switch") || !strcmp(mode, "button")) &&
         editor_binding_index(desc, strcspn(desc, ",")) <= editor_binding_index("r3", 2);
}

bool overlay_editor_can_bind(unsigned index)
{
   return index < overlay_editor_count() && !editor_led(index) &&
         strncmp(editor_desc(index, ""), "dpad_area,", 10) &&
         strncmp(editor_desc(index, ""), "abxy_area,", 10);
}

bool overlay_editor_bind(unsigned index, unsigned option)
{
   if (editor_gesture || !overlay_editor_can_bind(index) || option >= ARRAY_SIZE(editor_bindings))
      return false;
   editor_start_change();
   return editor_set_binding(index, editor_bindings[option]);
}

bool overlay_editor_can_link(unsigned index)
{
   const char *desc;
   if (!editor_doc || editor_saving || editor_pages < 2 ||
         index >= overlay_editor_count() || editor_led(index))
      return false;
   desc = editor_desc(index, "");
   return strchr(desc, ',') && strncmp(desc, "analog_", 7) &&
         strncmp(desc, "dpad_area,", 10) && strncmp(desc, "abxy_area,", 10);
}

unsigned overlay_editor_page_target(unsigned index)
{
   const char *name;
   unsigned page;
   if (!overlay_editor_can_link(index) || !editor_switches_page(editor_desc(index, "")))
      return editor_pages;
   name = editor_desc(index, "_next_target");
   if (!*name)
      return (editor_page + 1) % editor_pages;
   for (page = 0; page < editor_pages; page++)
      if (!strcmp(name, overlay_editor_page_label(page)))
         return page;
   return editor_pages;
}

bool overlay_editor_link_page(unsigned index, unsigned page)
{
   char key[64], generated[64];
   const char *name;
   unsigned i;
   bool switching;
   if (editor_gesture || !overlay_editor_can_link(index) ||
         page >= editor_pages || page == editor_page)
      return false;
   name = overlay_editor_page_label(page);
   if (strlen(name) >= 64)
      return false;
   if (*name)
   {
      /* The loader resolves a name to its first occurrence. */
      for (i = 0; i < page; i++)
         if (!strcmp(name, overlay_editor_page_label(i)))
            return false;
   }
   else
   {
      unsigned serial = page + 1;
      do
         snprintf(generated, sizeof(generated), "page-%u", serial++);
      while (editor_has_page(generated));
      name = generated;
   }

   switching = editor_switches_page(editor_desc(index, ""));
   if (switching && !strcmp(name, editor_desc(index, "_next_target")))
      return true;
   editor_start_change();
   if (!switching && !editor_set_binding(index, "overlay_next"))
      return false;
   if (name == generated && !editor_page_set(page, "_name", name))
      return false;
   editor_key(key, sizeof(key), index, "_next_target");
   return editor_set(key, name);
}

bool overlay_editor_unlink_page(unsigned index)
{
   const char *desc, *token;
   char *result, *out;
   bool ok;
   if (editor_gesture || !overlay_editor_can_link(index))
      return false;
   desc = editor_desc(index, "");
   if (!editor_switches_page(desc) || !(result = (char*)malloc(strlen(desc) + 1)))
      return false;

   /* Keep the geometry and all other actions in a combined binding. */
   out = result;
   token = desc;
   for (;;)
   {
      size_t n = strcspn(token, "|,");
      if (n != sizeof("overlay_next") - 1 || memcmp(token, "overlay_next", n))
      {
         if (out != result)
            *out++ = '|';
         memcpy(out, token, n);
         out += n;
      }
      token += n;
      if (*token != '|')
         break;
      token++;
   }
   if (out == result)
   {
      memcpy(out, "nul", 3);
      out += 3;
   }
   memcpy(out, token, strlen(token) + 1);
   editor_start_change();
   ok = editor_write_binding(index, result);
   free(result);
   return ok;
}

static const char *const editor_shapes[] = {
   OVERLAY_EDITOR_SHAPES, "ring", "thumb"
};

static uint32_t editor_step_color(uint32_t color, int delta)
{
   static const uint32_t palette[] = {OVERLAY_EDITOR_PALETTE};
   int i, count = (int)ARRAY_SIZE(palette);
   for (i = 0; i < count && palette[i] != color; i++) {}
   return palette[(i + (delta < 0 ? -1 : 1) + count) % count];
}

/* Compute once from the active control. At a limit, other selected
 * controls can still be brought to the same value. */
static unsigned editor_style_target(const struct overlay_v2_style *style,
      enum overlay_editor_property prop, int delta)
{
   if (prop == OVERLAY_EDIT_GLOSS || prop == OVERLAY_EDIT_ILLUMINATION)
   {
      int v = prop == OVERLAY_EDIT_GLOSS ? style->gloss : style->illumination;
      return MAX(0, MIN(100, v + delta * 10));
   }
   if (prop == OVERLAY_EDIT_GRADIENT_STRENGTH)
   {
      int strength = style->strength + delta * 10;
      return MAX(10, MIN(100, strength));
   }
   if (prop == OVERLAY_EDIT_RADIUS)
   {
      unsigned old = style->radius, radius;
      if (delta > 0 ? old == 100 : !old)
         return old;
      radius = delta > 0 ? (old / 5 + 1) * 5 : (old - 1) / 5 * 5;
      /* Keep the original contour reachable from either direction. */
      if ((old < OVERLAY_V2_DEFAULT_RADIUS && radius > OVERLAY_V2_DEFAULT_RADIUS) ||
          (old > OVERLAY_V2_DEFAULT_RADIUS && radius < OVERLAY_V2_DEFAULT_RADIUS))
         return OVERLAY_V2_DEFAULT_RADIUS;
      return radius;
   }
   if (prop == OVERLAY_EDIT_STROKE_WIDTH)
   {
      int width = (int)style->width + delta;
      return width < 0 || (delta > 0 && width > 50) ? style->width : (unsigned)width;
   }
   {
      int level = (int)(((style->fill & 255) * 10 + 127) / 255) + delta;
      return (MAX(1, MIN(10, level)) * 255 + 5) / 10;
   }
}

static bool editor_apply_style_target(struct overlay_v2_style *style,
      enum overlay_editor_property prop, unsigned target)
{
   if (prop == OVERLAY_EDIT_GLOSS || prop == OVERLAY_EDIT_ILLUMINATION)
   {
      uint8_t *v = prop == OVERLAY_EDIT_GLOSS ? &style->gloss : &style->illumination;
      if (*v == target)
         return false;
      *v = target;
   }
   else if (prop == OVERLAY_EDIT_GRADIENT_STRENGTH)
   {
      if (style->strength == target)
         return false;
      style->strength = target;
   }
   else if (prop == OVERLAY_EDIT_RADIUS || prop == OVERLAY_EDIT_STROKE_WIDTH)
   {
      unsigned *field = prop == OVERLAY_EDIT_RADIUS ? &style->radius : &style->width;
      if (*field == target)
         return false;
      *field = target;
   }
   else
   {
      if ((style->fill & 255) == target && (style->stroke & 255) == target)
         return false;
      style->fill = (style->fill & 0xffffff00u) | target;
      style->stroke = (style->stroke & 0xffffff00u) | target;
   }
   return true;
}

/* A square capsule is indistinguishable from a circle. Match the gallery
 * on square artwork, preserving deliberate portrait or landscape sizing. */
static float editor_capsule_height_scale(unsigned index, const char *kind)
{
   float x, y, w, h, aspect;
   if (strcmp(kind, "capsule") || overlay_editor_locked(index) ||
         !overlay_editor_bounds(index, true, &x, &y, &w, &h) || h <= 0)
      return 0;
   aspect = w * overlay_editor_aspect() / h;
   return (aspect >= 0.9f && aspect <= 1.1f)
         ? editor_scale(index, "_visual_scale_y") * aspect * 0.5f : 0;
}

static bool editor_set_art(unsigned index, const char *ref, float height_scale)
{
   char key[64];
   editor_key(key, sizeof(key), index, "_overlay");
   if (!editor_set(key, ref))
      return false;
   if (!height_scale)
      return true;
   editor_key(key, sizeof(key), index, "_visual_scale_y");
   return editor_set_number(key, height_scale);
}

static unsigned editor_step_shape(const char *kind, int delta)
{
   unsigned i, count = ARRAY_SIZE(editor_shapes);
   for (i = 0; i < count; i++)
      if (!strcmp(kind, editor_shapes[i]))
         return (i + count + (delta < 0 ? -1 : 1)) % count;
   return 0;
}

/* A zero delta commits a picked RGBA value or shape index. */
bool overlay_editor_selection_style(unsigned index, const bool *marked, unsigned count,
      enum overlay_editor_property prop, uint32_t picked, int delta, bool *modified)
{
   struct overlay_v2_style style;
   unsigned i, target = 0;
   bool numeric = prop == OVERLAY_EDIT_GLOSS || prop == OVERLAY_EDIT_ILLUMINATION ||
         prop == OVERLAY_EDIT_GRADIENT_STRENGTH ||
         prop == OVERLAY_EDIT_RADIUS || prop == OVERLAY_EDIT_STROKE_WIDTH ||
         prop == OVERLAY_EDIT_OPACITY;
   unsigned mode;
   bool finish = prop == OVERLAY_EDIT_FINISH;
   unsigned modes = finish ? (unsigned)OVERLAY_FINISH_COUNT : (unsigned)OVERLAY_GRADIENT_COUNT;
   bool changed = false;
   if (!editor_doc || editor_saving || editor_gesture ||
         count != overlay_editor_count() || index >= count ||
         (marked ? !marked[index] : (!finish && prop != OVERLAY_EDIT_GRADIENT)) ||
         (!numeric && !finish && prop != OVERLAY_EDIT_FILL && prop != OVERLAY_EDIT_STROKE &&
          prop != OVERLAY_EDIT_GRADIENT && prop != OVERLAY_EDIT_SHAPE) || !editor_style(index, &style))
      return false;
   mode = delta ? ((finish ? style.finish : style.gradient) + modes +
         (delta < 0 ? -1 : 1)) % modes : picked;
   if ((finish || prop == OVERLAY_EDIT_GRADIENT) && mode >= modes)
      return false;
   if (prop == OVERLAY_EDIT_SHAPE)
   {
      target = delta ? editor_step_shape(style.kind, delta) : picked;
      if (target >= ARRAY_SIZE(editor_shapes))
         return false;
   }
   else if (numeric)
   {
      for (i = 0; i < count; i++)
         if (marked[i] && !overlay_editor_can_adjust(i, prop))
            return false;
      target = editor_style_target(&style, prop, delta < 0 ? -1 : 1);
   }
   else if (delta && !finish && prop != OVERLAY_EDIT_GRADIENT)
      picked = editor_step_color(prop == OVERLAY_EDIT_FILL ? style.fill : style.stroke, delta);

   for (i = 0; i < count; i++)
   {
      char ref[96];
      float height_scale = 0;
      if (marked ? !marked[i] : i != index)
         continue;
      if (modified)
         modified[i] = false;
      if (!editor_style(i, &style))
         goto rollback;
      if (prop == OVERLAY_EDIT_SHAPE)
      {
         height_scale = editor_capsule_height_scale(i, editor_shapes[target]);
         if (!height_scale && !strcmp(style.kind, editor_shapes[target]))
            continue;
         strlcpy(style.kind, editor_shapes[target], sizeof(style.kind));
      }
      else if (numeric)
      {
         if (!editor_apply_style_target(&style, prop, target))
            continue;
      }
      else if (finish || prop == OVERLAY_EDIT_GRADIENT)
      {
         uint8_t *field = finish ? &style.finish : &style.gradient;
         if (*field == mode)
            continue;
         *field = mode;
      }
      else
      {
         uint32_t *field = prop == OVERLAY_EDIT_FILL ? &style.fill : &style.stroke;
         if (*field == picked)
            continue;
         *field = picked;
      }
      if (!input_overlay_v2_style_format(&style, ref, sizeof(ref)))
         goto rollback;
      if (!changed)
         editor_start_change();
      changed = true;
      if (!editor_set_art(i, ref, height_scale))
         return false;
      if (modified)
         modified[i] = true;
   }
   return true;

rollback:
   if (changed)
      editor_clear_changes(&editor_previous, true);
   return false;
}

/* Persist just the visual reference. No descriptor bindings or asset paths. */
static bool editor_data_path(char *path, size_t size, const char *name)
{
   const char *dir = config_overlay_directory();
   if (dir && *dir)
   {
      if (strlen(dir) + strlen(name) + 2 > size)
         return false;
      fill_pathname_join_special(path, dir, name, size);
   }
   else
   {
      const char *config = path_get(RARCH_PATH_CONFIG);
      if (!config || !*config || strlen(config) + strlen(name) + 2 > size)
         return false;
      fill_pathname_resolve_relative(path, config, name, size);
   }
   return true;
}

static bool editor_style_path(char *path, size_t size, unsigned slot)
{
   char name[] = "RetroArch-Style-1.rastyle";
   if (slot >= 3)
      return false;
   name[sizeof("RetroArch-Style-") - 1] += slot;
   return editor_data_path(path, size, name);
}

#define EDITOR_LIBRARY "RetroArch-Layouts.list"

/* A browser selection and a library entry may differ only by Windows
 * separators. Keep case and the spelling of archive members significant. */
bool overlay_editor_path_equal(const char *a, const char *b)
{
   if (!a || !b)
      return false;
#ifdef _WIN32
   {
      const char *member = path_get_archive_delim(a);
      while (*a && *b && a != member)
      {
         if (*a != *b && !(PATH_CHAR_IS_SLASH(*a) && PATH_CHAR_IS_SLASH(*b)))
            return false;
         a++;
         b++;
      }
   }
#endif
   return !strcmp(a, b);
}

static struct string_list *editor_read_library(const char *path)
{
   struct string_list *list = string_list_new();
   RFILE *file;
   if (list && (file = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ,
               RETRO_VFS_FILE_ACCESS_HINT_NONE)))
   {
      union string_list_elem_attr attr = {0};
      char *line;
      bool ok = true;
      while (ok && (line = filestream_getline(file)))
      {
         line[strcspn(line, "\r\n")] = '\0';
         if (strlen(line) < PATH_MAX_LENGTH && !strcasecmp(path_get_extension(line), "cfg")
               && path_is_valid(line))
            ok = string_list_append(list, line, attr);
         free(line);
      }
      /* Never replace a library with a partially read list. */
      if (!ok || filestream_error(file) || !filestream_eof(file))
      {
         string_list_free(list);
         list = NULL;
      }
      filestream_close(file);
   }
   else if (list && path_presence(path) != 0)
   {
      string_list_free(list);
      list = NULL;
   }
   return list;
}

struct string_list *overlay_editor_layouts(void)
{
   char path[PATH_MAX_LENGTH];
   return editor_data_path(path, sizeof(path), EDITOR_LIBRARY)
      ? editor_read_library(path) : NULL;
}

/* Index successful saves on the writer thread. Never move a preset away
 * from the artwork it references. */
static bool editor_record_layout(const char *library, const char *path)
{
   struct string_list *list;
   RFILE *out;
   bool committed = false;
   if (!*library || (path && strpbrk(path, "\r\n")) || !(list = editor_read_library(library)))
      return false;
   if ((out = filestream_open_atomic(library)))
   {
      size_t i;
      bool ok = !path || filestream_printf(out, "%s\n", path) > 0;
      for (i = 0; ok && i < list->size; i++)
         if (!path || !overlay_editor_path_equal(path, list->elems[i].data))
            ok = filestream_printf(out, "%s\n", list->elems[i].data) > 0;
      committed = filestream_commit_atomic(out, library, ok) == 0;
   }
   string_list_free(list);
   return committed;
}

bool overlay_editor_store_style(unsigned index, unsigned slot)
{
   struct overlay_v2_style style;
   char path[PATH_MAX_LENGTH], ref[96];
   return editor_doc && index < overlay_editor_count() &&
         editor_style(index, &style) &&
         input_overlay_v2_style_format(&style, ref, sizeof(ref)) &&
         editor_style_path(path, sizeof(path), slot) &&
         filestream_write_file_atomic(path, ref, strlen(ref));
}

bool overlay_editor_load_style(unsigned slot, struct overlay_v2_style *style)
{
   char path[PATH_MAX_LENGTH], ref[96];
   int64_t n;
   RFILE *file;
   if (!editor_style_path(path, sizeof(path), slot) ||
         !(file = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ,
            RETRO_VFS_FILE_ACCESS_HINT_NONE)))
      return false;
   n = filestream_get_size(file);
   if (n <= 7 || n >= (int64_t)sizeof(ref) || filestream_read(file, ref, n) != n)
      n = 0;
   filestream_close(file);
   ref[n] = 0;
   return n && !memcmp(ref, "@shape/", 7) && !memchr(ref, 0, n) &&
         input_overlay_v2_style_parse(ref, style);
}

bool overlay_editor_paste_style(unsigned index, const bool *marked, unsigned count,
      const struct overlay_v2_style *source, bool *applied, bool *modified)
{
   unsigned i;
   bool changed = false;
   *applied = false;
   if (!editor_doc || editor_saving || editor_gesture || !source ||
         count != overlay_editor_count() || index >= count || (marked && !marked[index]))
      return false;
   for (i = marked ? 0 : index; i < (marked ? count : index + 1); i++)
   {
      struct overlay_v2_style style;
      char ref[96], key[64];
      if (marked && !marked[i])
         continue;
      if (modified)
         modified[i] = false;
      if (!editor_style(i, &style))
         goto rollback;
      if (!input_overlay_v2_style_apply(&style, source,
               overlay_editor_can_adjust(i, OVERLAY_EDIT_STROKE_WIDTH)))
         continue;
      if (!input_overlay_v2_style_format(&style, ref, sizeof(ref)))
         goto rollback;
      if (!changed)
         editor_start_change();
      changed = true;
      editor_key(key, sizeof(key), i, "_overlay");
      if (!editor_set(key, ref))
         return false;
      if (modified)
         modified[i] = true;
   }
   *applied = changed;
   return true;

rollback:
   if (changed)
      editor_clear_changes(&editor_previous, true);
   return false;
}

bool overlay_editor_choose_color(unsigned index, enum overlay_editor_property prop, uint32_t color)
{
   struct overlay_v2_style style;
   char ref[96], key[64];
   uint32_t *field;
   if (!editor_doc || editor_saving || editor_gesture || index >= overlay_editor_count()
         || (prop != OVERLAY_EDIT_FILL && prop != OVERLAY_EDIT_STROKE)
         || !editor_style(index, &style))
      return false;
   field = prop == OVERLAY_EDIT_FILL ? &style.fill : &style.stroke;
   if (*field == color)
      return true;
   *field = color;
   if (!input_overlay_v2_style_format(&style, ref, sizeof(ref)))
      return false;
   editor_key(key, sizeof(key), index, "_overlay");
   editor_start_change();
   return editor_set(key, ref);
}

bool overlay_editor_choose_shape(unsigned index, const char *name)
{
   struct overlay_v2_style style;
   char ref[96];
   unsigned i;
   if (!editor_doc || editor_saving || editor_gesture || !name ||
         index >= overlay_editor_count() || !editor_style(index, &style))
      return false;
   for (i = 0; i < ARRAY_SIZE(editor_shapes); i++)
      if (!strcmp(name, editor_shapes[i]))
      {
         float height_scale = editor_capsule_height_scale(index, name);
         if (!height_scale && !strcmp(style.kind, name))
            return true;
         strlcpy(style.kind, name, sizeof(style.kind));
         if (!input_overlay_v2_style_format(&style, ref, sizeof(ref)))
            return false;
         editor_start_change();
         return editor_set_art(index, ref, height_scale);
      }
   return false;
}

static const struct
{
   const char *key;
   int min, max, initial;
} editor_stick_fields[] = {
   { "_stick_deadzone", 0, 50, 0 },
   { "_stick_sensitivity", 25, 200, 100 },
   { "_stick_travel", 25, 100, 100 },
   { "_stick_floating", 0, 1, 0 },
   { "_stick_gate", 0, OVERLAY_GATE_EIGHT, OVERLAY_GATE_SQUARE },
   { "_stick_spring", 0, 100, 0 },
   { "_stick_damping", 0, 100, 65 },
   { "_stick_reactive", 0, 1, 0 },
   { "_stick_haptics", 0, 1, 0 },
   { "_grip_button", 0, OVERLAY_GRIP_OFF, OVERLAY_GRIP_TRIGGER }
};

static int editor_stick_value(unsigned index, unsigned field)
{
   unsigned long n;
   if (editor_stick_fields[field].max == 1)
      return editor_enabled(index, editor_stick_fields[field].key);
   if (!*editor_desc(index, editor_stick_fields[field].key))
      return editor_stick_fields[field].initial;
   n = strtoul(editor_desc(index, editor_stick_fields[field].key), NULL, 10);
   return n >= (unsigned)editor_stick_fields[field].min &&
          n <= (unsigned)editor_stick_fields[field].max
      ? (int)n : editor_stick_fields[field].initial;
}

bool overlay_editor_stick_right(unsigned index)
{
   return index < overlay_editor_count() &&
         !strncmp(editor_desc(index, ""), "analog_right,", 13);
}

void overlay_editor_stick(unsigned index, struct overlay_stick_settings *s, float *saturation)
{
   float value = (float)rstrtod(editor_desc(index, "_saturate_pct"), NULL);
   *saturation = value > 0 ? value : 1.0f;
   s->deadzone = editor_stick_value(index, 0);
   s->sensitivity = editor_stick_value(index, 1);
   s->travel = editor_stick_value(index, 2);
   s->floating = editor_stick_value(index, 3);
   s->gate = editor_stick_value(index, 4);
   s->spring = editor_stick_value(index, 5);
   s->damping = editor_stick_value(index, 6);
   s->reactive = editor_stick_value(index, 7);
   s->haptics = editor_stick_value(index, 8);
   s->grip_button = editor_stick_value(index, 9);
}

unsigned overlay_editor_detents(unsigned index)
{
   unsigned long n;
   if (index >= overlay_editor_count())
      return 0;
   n = strtoul(editor_desc(index, "_detents"), NULL, 10);
   return n <= 24 && !(n & 1) ? (unsigned)n : 0;
}

static const char *editor_track_scale(unsigned index)
{
   return !strncmp(editor_desc(index, "_axis"), "horizontal", 10)
         ? "_visual_scale_y" : "_visual_scale_x";
}

bool overlay_editor_can_adjust(unsigned index, enum overlay_editor_property prop)
{
   struct overlay_v2_style style;
   unsigned i;
   if (prop == OVERLAY_EDIT_DETENTS)
      return overlay_editor_can_adjust(index, OVERLAY_EDIT_TURN_LIMIT) ||
            overlay_editor_can_adjust(index, OVERLAY_EDIT_HOLD_POSITION);
   if (prop == OVERLAY_EDIT_TRACK_WIDTH || prop == OVERLAY_EDIT_TRACK_LIGHT)
   {
      unsigned rail;
      if (!editor_enabled(index, "_fader") || !overlay_editor_can_adjust(index, OVERLAY_EDIT_HOLD_POSITION))
         return false;
      rail = overlay_editor_group_parent(index);
      return rail != index && (prop != OVERLAY_EDIT_TRACK_LIGHT || rail + 1 == index) &&
            !strncmp(editor_desc(rail, ""), "nul,", 4) &&
            !overlay_editor_locked(rail);
   }
   if (prop >= OVERLAY_EDIT_STICK_DEADZONE && prop <= OVERLAY_EDIT_GRIP_BUTTON)
      return index < overlay_editor_count() &&
            (prop != OVERLAY_EDIT_GRIP_BUTTON ||
             !strncmp(overlay_editor_art(index), "@shape/stick-handle", 19)) && !*editor_desc(index, "_axis") &&
            editor_enabled(index, "_movable") &&
            (!strncmp(editor_desc(index, ""), "analog_left,", 12) ||
             !strncmp(editor_desc(index, ""), "analog_right,", 13));
   if (prop == OVERLAY_EDIT_ANALOG_OUTPUT || prop == OVERLAY_EDIT_TURN_LIMIT ||
         prop == OVERLAY_EDIT_HOLD_POSITION)
   {
      const char *desc;
      if (index >= overlay_editor_count())
         return false;
      desc = editor_desc(index, "");
      if (!strncmp(desc, "analog_l2,", 10) || !strncmp(desc, "analog_r2,", 10))
         return prop == OVERLAY_EDIT_ANALOG_OUTPUT ||
               (prop == OVERLAY_EDIT_HOLD_POSITION && editor_enabled(index, "_fader"));
      if (strncmp(desc, "analog_left,", 12) && strncmp(desc, "analog_right,", 13))
         return false;
      if (!*editor_desc(index, "_axis"))
         return prop == OVERLAY_EDIT_ANALOG_OUTPUT && editor_enabled(index, "_movable");
      return !strncmp(editor_desc(index, "_axis"), "horizontal", 10) &&
            *editor_desc(index, "_rotation_range");
   }
   if (prop == OVERLAY_EDIT_DEPTH || prop == OVERLAY_EDIT_SLIDE ||
         prop == OVERLAY_EDIT_DETENT || prop == OVERLAY_EDIT_DIGITAL_THRESHOLD)
   {
      const char *desc;
      bool pedal;
      if (!overlay_editor_can_bind(index) || *editor_desc(index, "_toggle"))
         return false;
      desc = editor_desc(index, "");
      pedal = !strncmp(desc, "analog_l2,", 10) || !strncmp(desc, "analog_r2,", 10);
      if (!pedal && (!strncmp(desc, "analog_", 7) || !strncmp(desc, "retrok_", 7)
            || !strncmp(desc, "nul,", 4) || editor_switches_page(desc)))
         return false;
      return prop == OVERLAY_EDIT_DEPTH || (pedal ?
            (prop == OVERLAY_EDIT_DETENT || prop == OVERLAY_EDIT_DIGITAL_THRESHOLD)
            : prop == OVERLAY_EDIT_SLIDE);
   }
   if (prop == OVERLAY_EDIT_LED)
      return editor_led(index) != 0;
   if (prop == OVERLAY_EDIT_PULSE || prop == OVERLAY_EDIT_EFFECT_SPEED)
   {
      const char *mode;
      if (index >= overlay_editor_count())
         return false;
      mode = editor_desc(index, "_anim_trigger");
      return (!*mode || !strcmp(mode, "off") || !strcmp(mode, "pulse") || !strcmp(mode, "rainbow"))
            && !editor_reach(index, "_press_depth", 0.0f);
   }
   if (prop == OVERLAY_EDIT_GLOSS || prop == OVERLAY_EDIT_ILLUMINATION ||
         prop == OVERLAY_EDIT_FINISH || prop == OVERLAY_EDIT_OPACITY || prop == OVERLAY_EDIT_GRADIENT ||
         prop == OVERLAY_EDIT_GRADIENT_STRENGTH)
      return editor_style(index, &style);

   if (prop == OVERLAY_EDIT_RADIUS)
      return editor_style(index, &style) && !strcmp(style.kind, "rounded-rect");
   if (prop == OVERLAY_EDIT_LED_COLOR || prop == OVERLAY_EDIT_LED_OPACITY)
      return editor_led(index) && editor_style(index, &style);
   if (prop != OVERLAY_EDIT_FILL && prop != OVERLAY_EDIT_STROKE
         && prop != OVERLAY_EDIT_STROKE_WIDTH)
      return true;
   if (!editor_style(index, &style))
      return false;
   if (prop != OVERLAY_EDIT_STROKE_WIDTH)
      return true;
   for (i = 0; i < sizeof(editor_shapes) / sizeof(*editor_shapes); i++)
      if (!strcmp(style.kind, editor_shapes[i]))
         return true;
   return false;
}

static bool editor_adjust_style(unsigned index, enum overlay_editor_property prop,
      int delta, bool *at_limit)
{
   struct overlay_v2_style style;
   char ref[96], key[64];
   unsigned i;
   int count;
   bool generic = editor_style(index, &style);
   if (!overlay_editor_can_adjust(index, prop))
      return false;
   if (!generic && !input_overlay_v2_style_parse("circle", &style))
      return false;
   if (prop == OVERLAY_EDIT_LED_COLOR)
   {
      static const uint32_t colors[] = {
         0x00ff00, 0xff4040, 0xffbf00, 0x4090ff, 0xffffff
      };
      count = (int)(sizeof(colors) / sizeof(*colors));
      for (i = 0; i < (unsigned)count && colors[i] != (style.fill >> 8); i++) {}
      style.fill = style.stroke = (colors[((int)i + delta + count) % count] << 8)
            | (style.fill & 255);
   }
   else if (prop == OVERLAY_EDIT_GLOSS || prop == OVERLAY_EDIT_ILLUMINATION ||
         prop == OVERLAY_EDIT_GRADIENT_STRENGTH ||
         prop == OVERLAY_EDIT_LED_OPACITY || prop == OVERLAY_EDIT_OPACITY ||
         prop == OVERLAY_EDIT_RADIUS || prop == OVERLAY_EDIT_STROKE_WIDTH)
   {
      unsigned target = editor_style_target(&style, prop, delta);
      if (!editor_apply_style_target(&style, prop, target))
      {
         *at_limit = true;
         return false;
      }
   }
   else if (prop == OVERLAY_EDIT_SHAPE)
   {
      if (generic)
         return overlay_editor_choose_shape(index, editor_shapes[editor_step_shape(style.kind, delta)]);
      strlcpy(style.kind, editor_shapes[0], sizeof(style.kind));
   }
   else if (prop == OVERLAY_EDIT_FINISH)
      style.finish = (style.finish + OVERLAY_FINISH_COUNT + delta) % OVERLAY_FINISH_COUNT;
   else if (prop == OVERLAY_EDIT_GRADIENT)
      style.gradient = (style.gradient + OVERLAY_GRADIENT_COUNT + delta) % OVERLAY_GRADIENT_COUNT;
   else
   {
      uint32_t *color = prop == OVERLAY_EDIT_FILL ? &style.fill : &style.stroke;
      *color = editor_step_color(*color, delta);
   }
   editor_key(key, sizeof(key), index, "_overlay");
   editor_start_change();
   return input_overlay_v2_style_format(&style, ref, sizeof(ref)) && editor_set(key, ref);
}

#define EDITOR_CLIP_TAG "RetroArch Overlay Control v2 "
/* The first tab separates a descriptor suffix from its value; the empty
 * suffix denotes the descriptor itself. No CFG directives are evaluated. */
#define EDITOR_GROUP_TAG "RetroArch Overlay Selection v2\n"

static char *editor_format_clip(struct editor_clip_control *clip)
{
   struct editor_clip_control *c;
   struct overlay_editor_change *f;
   size_t size = sizeof(EDITOR_GROUP_TAG);
   char *text, *out;
   for (c = clip; c; c = c->next)
   {
      size += sizeof(EDITOR_CLIP_TAG) + 32;
      for (f = c->fields; f; f = f->next)
      {
         size_t n = strlen(f->key + c->prefix) + strlen(f->value) + 2;
         if (n > 65536 || size > 65536 - n || strpbrk(f->value, "\r\n\""))
            return NULL;
         size += n;
      }
   }
   if (!(text = (char*)malloc(size)))
      return NULL;
   out = text;
   if (clip->next)
   {
      memcpy(out, EDITOR_GROUP_TAG, sizeof(EDITOR_GROUP_TAG)-1);
      out += sizeof(EDITOR_GROUP_TAG)-1;
   }
   for (c = clip; c; c = c->next)
   {
      out += snprintf(out, size - (out - text), EDITOR_CLIP_TAG "%u\n", c->dims);
      for (f = c->fields; f; f = f->next)
      {
         size_t len = strlen(f->key + c->prefix);
         memcpy(out, f->key + c->prefix, len);
         out += len;
         *out++ = '\t';
         len = strlen(f->value);
         memcpy(out, f->value, len);
         out += len;
         *out++ = '\n';
      }
   }
   *out = 0;
   return text;
}

static bool editor_parse_control(char *text, struct editor_clip_control *control)
{
   struct overlay_editor_change *fields = NULL;
   char *p, *end;
   unsigned long dims;
   bool has_desc = false;
   if (strncmp(text, EDITOR_CLIP_TAG, sizeof(EDITOR_CLIP_TAG)-1) || strlen(text) > 65536)
      return false;
   p = text + sizeof(EDITOR_CLIP_TAG)-1;
   dims = strtoul(p, &end, 10);
   if (end == p || dims > 0xffffffffUL || (*end != '\n' && *end != '\r')
         || (dims && (!VIDEO_SCALE_W(dims) || !VIDEO_SCALE_H(dims))))
      return false;
   p = end + strspn(end, "\r\n");
   while (*p)
   {
      struct overlay_editor_change *f;
      char *tab = strchr(p, '\t');
      size_t len = strcspn(p, "\r\n");
      if (!tab || tab >= p + len || (tab != p && *p != '_'))
         goto fail;
      end = p + len;
      len = tab - p;
      if (len != strspn(p, "_abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789"))
         goto fail;
      if (!(f = (struct overlay_editor_change*)malloc(sizeof(*f) + len)))
         goto fail;
      memcpy(f->key, p, len);
      f->key[len] = 0;
      p = end + strspn(end, "\r\n");
      *end = 0;
      f->value = strdup(tab+1);
      f->next = fields;
      fields = f;
      if (!f->value || strchr(f->value, '"'))
         goto fail;
      if (!len)
      {
         if (has_desc || !editor_component(f->value, 5))
            goto fail;
         has_desc = true;
      }
   }
   if (!has_desc)
      goto fail;
   control->fields = fields;
   control->dims = (unsigned)dims;
   return true;
fail:
   editor_clear_changes(&fields, false);
   return false;
}

static struct editor_clip_control *editor_parse_clip(char *text)
{
   struct editor_clip_control *head = NULL, **tail = &head;
   size_t tag = sizeof(EDITOR_GROUP_TAG)-2;
   bool group = !strncmp(text, EDITOR_GROUP_TAG, tag)
         && (text[tag] == '\r' || text[tag] == '\n');
   if (strlen(text) > 65536)
      return NULL;
   if (group)
      text += tag + strspn(text + tag, "\r\n");
   do
   {
      char *next = group ? strstr(text, "\n" EDITOR_CLIP_TAG) : NULL;
      if (next)
         *next++ = 0;
      *tail = (struct editor_clip_control*)calloc(1, sizeof(**tail));
      if (!*tail || !editor_parse_control(text, *tail))
      {
         editor_free_clip(head);
         return NULL;
      }
      tail = &(*tail)->next;
      text = next;
   } while (text);
   return head;
}

static bool editor_copy_control(unsigned index, struct editor_clip_control *control)
{
   struct overlay_editor_change *snapshot = NULL;
   const struct config_entry_list *entry;
   char prefix[64];
   size_t len;
   if (!editor_doc || editor_saving || index >= overlay_editor_count())
      return false;
   editor_key(prefix, sizeof(prefix), index, "");
   len = strlen(prefix);
   for (entry = editor_doc->entries; entry; entry = entry->next)
      if (entry->key && entry->value && !strncmp(entry->key, prefix, len)
            && (!entry->key[len] || entry->key[len] == '_')
            && !editor_remember(&snapshot, entry->key))
      {
         editor_clear_changes(&snapshot, false);
         return false;
      }
   if (!snapshot)
      return false;
   control->dims = editor_control_dims(index);
   control->fields = snapshot;
   control->prefix = len;
   return true;
}

static struct editor_clip_control *editor_snapshot_controls(const bool *selected, unsigned count, unsigned first)
{
   struct editor_clip_control *head = NULL, **tail = &head;
   unsigned i;
   for (i = first; i < count; i++)
   {
      if (selected && !selected[i])
         continue;
      *tail = (struct editor_clip_control*)calloc(1, sizeof(**tail));
      if (!*tail || !editor_copy_control(i, *tail))
      {
         editor_free_clip(head);
         return NULL;
      }
      tail = &(*tail)->next;
   }
   return head;
}

static bool editor_copy_controls(const bool *selected, unsigned count, unsigned first)
{
   struct editor_clip_control *head = editor_snapshot_controls(selected, count, first);
   if (!head)
      return false;
   editor_free_clip(editor_clipboard);
   editor_clipboard = head;
#ifdef HAVE_MENU
   {
      char *text = editor_format_clip(head);
      editor_clip_local = !text || !frontend_clipboard_take_text(text);
      if (editor_clip_local)
         free(text);
   }
#endif
   return true;
}

bool overlay_editor_copy(unsigned index)
{
   return index < overlay_editor_count() && editor_copy_controls(NULL, index + 1, index);
}

bool overlay_editor_copy_selection(const bool *selected, unsigned count)
{
   return selected && count == overlay_editor_count() && editor_copy_controls(selected, count, 0);
}

static const char *editor_clip_field(const struct editor_clip_control *c, const char *suffix)
{
   const struct overlay_editor_change *field;
   for (field = c->fields; field; field = field->next)
      if (!strcmp(field->key + c->prefix, suffix))
         return field->value;
   return "";
}

static bool editor_clip_center(const struct editor_clip_control *c, float *x, float *y)
{
   const char *desc = editor_clip_field(c, "");
   const char *sx = editor_component(desc, 1), *sy = editor_component(desc, 2);
   const char *cx = editor_clip_field(c, "_center_x"), *cy = editor_clip_field(c, "_center_y");
   if (!sx || !sy)
      return false;
   *x = *cx ? (float)rstrtod(cx, NULL) : (float)rstrtod(sx, NULL) / (c->dims ? VIDEO_SCALE_W(c->dims) : 1);
   *y = *cy ? (float)rstrtod(cy, NULL) : (float)rstrtod(sy, NULL) / (c->dims ? VIDEO_SCALE_H(c->dims) : 1);
   return *x >= -400 && *x <= 400 && *y >= -400 && *y <= 400;
}

static bool editor_finish_control(unsigned n, unsigned dims,
      float x, float y, const char *group, bool reposition)
{
   char key[64];
   editor_key(key, sizeof(key), n, "_normalized");
   if (!editor_set(key, "true"))
      return false;
   /* The saved descriptor keeps its binding and raw ranges. Convert its
    * layout multipliers once when the source used pixel coordinates. */
   if (dims)
   {
      editor_key(key, sizeof(key), n, "_layout_scale_x");
      if (!editor_set_number(key, editor_scale(n, "_layout_scale_x") / VIDEO_SCALE_W(dims)))
         return false;
      editor_key(key, sizeof(key), n, "_layout_scale_y");
      if (!editor_set_number(key, editor_scale(n, "_layout_scale_y") / VIDEO_SCALE_H(dims)))
         return false;
   }
   if (dims || reposition)
   {
      editor_key(key, sizeof(key), n, "_center_x");
      if (!editor_set_number(key, x))
         return false;
      editor_key(key, sizeof(key), n, "_center_y");
      if (!editor_set_number(key, y))
         return false;
   }
   if (group && *group)
   {
      editor_key(key, sizeof(key), n, "_group");
      return editor_set(key, group);
   }
   return true;
}

static bool editor_append_control(const struct editor_clip_control *c, unsigned n,
      float x, float y, const char *group)
{
   struct overlay_editor_change *field;
   char prefix[64], key[64];
   size_t prefix_len;
   editor_key(prefix, sizeof(prefix), n, "");
   prefix_len = strlen(prefix);
   for (field = c->fields; field; field = field->next)
   {
      const char *suffix = field->key + c->prefix;
      size_t cap = prefix_len + strlen(suffix) + 1;
      char *name;
      /* A single pasted control moves independently of its source group. */
      if (!strcmp(suffix, "_group"))
         continue;
      name = cap <= sizeof(key) ? key : (char*)malloc(cap);
      if (!name)
         return false;
      memcpy(name, prefix, prefix_len);
      memcpy(name + prefix_len, suffix, cap - prefix_len);
      editor_set(name, field->value);
      if (name != key)
         free(name);
      if (editor_change_failed)
         return false;
   }
   return editor_finish_control(n, c->dims, x, y, group, true);
}

static float editor_clip_extent(const struct editor_clip_control *c,
      const char *range, const char *layout, const char *visual, unsigned units)
{
   const char *scale = editor_clip_field(c, layout);
   float extent = (float)rstrtod(range, NULL);
   if (*scale)
      extent *= (float)rstrtod(scale, NULL);
   extent /= units;
   scale = editor_clip_field(c, visual);
   if (*scale)
      extent *= (float)rstrtod(scale, NULL);
   return extent > 0 ? extent : 0;
}

/* Keep the original pointer anchor. If the artwork cannot fit on this
 * axis, keep the centres reachable without squeezing the selection. */
static float editor_clip_offset(float target, float low, float high,
      float start, float end)
{
   float offset = target - (low + high) * 0.5f;
   if (end - start > 1)
      return MAX(-low, MIN(1 - high, offset));
   return MAX(-start, MIN(1 - end, offset));
}

static bool editor_append_copies(const struct editor_clip_control *clip,
      unsigned first, const struct overlay_repeat_offset *offsets, unsigned copies)
{
   unsigned n = first, serial = 0, k;
   char key[64], value[32];
   editor_start_change();
   for (k = 0; k < copies; k++)
   {
      unsigned base = n;
      float cx, cy;
      const struct editor_clip_control *c;
      for (c = clip; c; c = c->next, n++)
      {
         char group[64] = {0};
         const char *source = editor_clip_field(c, "_group");
         if (clip->next && *source)
         {
            const struct editor_clip_control *prior;
            unsigned j = base;
            for (prior = clip; prior != c; prior = prior->next, j++)
               if (!strcmp(editor_clip_field(prior, "_group"), source))
                  break;
            if (prior != c)
               strlcpy(group, editor_desc(j, "_group"), sizeof(group));
            else
            {
               do {
                  snprintf(group, sizeof(group), "paste-%u-%u", first, serial++);
                  for (j = 0; j < first; j++)
                     if (!strcmp(group, editor_desc(j, "_group")))
                        break;
               } while (j < first);
            }
         }
         if (!editor_clip_center(c, &cx, &cy) ||
               !editor_append_control(c, n, cx+offsets[k].x, cy+offsets[k].y, group))
         {
            editor_clear_changes(&editor_previous, true);
            return false;
         }
      }
   }
   snprintf(key, sizeof(key), "overlay%u_descs", editor_page);
   snprintf(value, sizeof(value), "%u", n);
   if (!editor_set(key, value))
   {
      editor_clear_changes(&editor_previous, true);
      return false;
   }
   return true;
}

#define SEQUENCE_BINDING(binding, caption, shape) binding,
static const char *const editor_sequence_buttons[] = { OVERLAY_SEQUENCE_BUTTONS(SEQUENCE_BINDING) };
#undef SEQUENCE_BINDING
#define SEQUENCE_SHAPE(binding, caption, shape) shape,
static const char *const editor_sequence_shapes[] = { OVERLAY_SEQUENCE_BUTTONS(SEQUENCE_SHAPE) };
#undef SEQUENCE_SHAPE

static unsigned editor_sequence_id(const char *binding)
{
   unsigned i;
   for (i = 0; i < ARRAY_SIZE(editor_sequence_buttons); i++)
      if (binding && !strcmp(binding, editor_sequence_buttons[i]))
         return i;
   return ARRAY_SIZE(editor_sequence_buttons);
}

static bool editor_sequence_path(char *path, size_t size, unsigned slot)
{
   char name[48];
   if (slot >= OVERLAY_SEQUENCE_SLOTS)
      return false;
   snprintf(name, sizeof(name), "RetroArch-Sequence-%u.raseq", slot+1);
   return editor_data_path(path, size, name);
}

bool overlay_editor_sequence_exists(unsigned slot)
{
   char path[PATH_MAX_LENGTH];
   return editor_sequence_path(path, sizeof(path), slot) && path_is_valid(path);
}

static bool editor_sequence_valid(const struct overlay_sequence_preset *p)
{
   return p && p->sequence.count >= 2 && p->sequence.count <= ARRAY_SIZE(p->sequence.buttons)
         && p->mode < 3 && p->columns && p->columns <= p->sequence.count &&
         p->direction < 4 && p->gap <= 100;
}

/* Versioned bytes, independent of host integer size and byte order.
 * Keep the button IDs in OVERLAY_SEQUENCE_BUTTONS append-only. */
bool overlay_editor_store_sequence(unsigned slot, const struct overlay_sequence_preset *p)
{
   char path[PATH_MAX_LENGTH];
   uint8_t data[8 + OVERLAY_REPEAT_MAX + 1] = { 'R', 'A', 'S', 1 };
   unsigned i;
   if (!editor_sequence_valid(p) || !editor_sequence_path(path, sizeof(path), slot))
      return false;
   data[4] = p->mode;
   data[5] = p->columns;
   data[6] = p->direction;
   data[7] = p->gap;
   for (i = 0; i < p->sequence.count; i++)
   {
      unsigned id = editor_sequence_id(p->sequence.buttons[i]);
      if (id >= ARRAY_SIZE(editor_sequence_buttons))
         return false;
      data[8+i] = id;
   }
   return filestream_write_file_atomic(path, data, 8+p->sequence.count);
}

bool overlay_editor_load_sequence(unsigned slot, struct overlay_sequence_preset *p)
{
   char path[PATH_MAX_LENGTH];
   uint8_t data[8 + OVERLAY_REPEAT_MAX + 1];
   struct overlay_sequence_preset tmp = {0};
   unsigned i;
   RFILE *file;
   int64_t n;
   if (!p || !editor_sequence_path(path, sizeof(path), slot) ||
         !(file = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ,
            RETRO_VFS_FILE_ACCESS_HINT_NONE)))
      return false;
   n = filestream_get_size(file);
   if (n < 10 || n > (int64_t)sizeof(data) || filestream_read(file, data, n) != n)
      n = 0;
   filestream_close(file);
   if (!n || memcmp(data, "RAS", 3) || data[3] != 1)
      return false;
   tmp.mode = data[4];
   tmp.columns = data[5];
   tmp.direction = data[6];
   tmp.gap = data[7];
   tmp.sequence.count = (unsigned)n-8;
   if (!editor_sequence_valid(&tmp))
      return false;
   for (i = 0; i < tmp.sequence.count; i++)
   {
      if (data[8+i] >= ARRAY_SIZE(editor_sequence_buttons))
         return false;
      tmp.sequence.buttons[i] = editor_sequence_buttons[data[8+i]];
   }
   *p = tmp;
   return true;
}

bool overlay_editor_can_sequence(unsigned index)
{
   const char *desc;
   char binding[64];
   if (!overlay_editor_can_bind(index) || overlay_editor_grouped(index) ||
         *editor_desc(index, "_toggle"))
      return false;
   desc = editor_desc(index, "");
   if (editor_sequence_id(overlay_editor_value(index, OVERLAY_EDIT_BINDING,
            binding, sizeof(binding))) < ARRAY_SIZE(editor_sequence_buttons))
      return true;
   return !strncmp(desc, "nul,", 4) ||
         editor_binding_index(desc, strcspn(desc, ",")) <= editor_binding_index("r3", 2);
}

/* Retain colors and effects on procedural button caps. Leave custom
 * images and generic shapes untouched. */
static bool editor_sequence_button(unsigned index, const char *binding)
{
   const char *art, *suffix;
   char key[64], *ref;
   size_t len;
   bool ok;
   if (!editor_set_binding(index, binding))
      return false;
   art = editor_desc(index, "_overlay");
   if (strncmp(art, "@shape/", 7))
      return true;
   {
      unsigned i, id = editor_sequence_id(binding);
      suffix = art + 7;
      len = strcspn(suffix, "/");
      for (i = 0; i < ARRAY_SIZE(editor_sequence_shapes); i++)
         if (strlen(editor_sequence_shapes[i]) == len &&
               !memcmp(suffix, editor_sequence_shapes[i], len))
            break;
      if (i == ARRAY_SIZE(editor_sequence_shapes))
         return true;
      suffix += len;
      len = sizeof("@shape/") + strlen(editor_sequence_shapes[id]) + strlen(suffix);
      if (!(ref = (char*)malloc(len)))
         return false;
      snprintf(ref, len, "@shape/%s%s", editor_sequence_shapes[id], suffix);
   }
   editor_key(key, sizeof(key), index, "_overlay");
   ok = editor_set(key, ref);
   free(ref);
   return ok;
}

/* Allow picker entries and chords of distinct digital RetroPad buttons.
 * Do not interpret arbitrary descriptor fields as binding strings. */
static bool editor_binding_valid(unsigned index, const char *binding)
{
   unsigned id;
   if (!binding || !*binding || editor_gesture || !overlay_editor_can_bind(index))
      return false;
   id = editor_sequence_id(binding);
   if (id == ARRAY_SIZE(editor_sequence_buttons))
   {
      const char *part = binding;
      unsigned used = 0;
      do
      {
         char token[8];
         size_t len = strcspn(part, "|");
         unsigned bit;
         if (!len || len >= sizeof(token) || memchr(part, ',', len))
            return false;
         memcpy(token, part, len);
         token[len] = 0;
         bit = overlay_editor_lab_mask(token);
         if (!bit || (used & bit))
            return false;
         used |= bit;
         part = part[len] ? part+len+1 : NULL;
      } while (part);
   }
   return true;
}

static bool editor_binding_write(unsigned index, const char *binding)
{
   return editor_sequence_id(binding) < ARRAY_SIZE(editor_sequence_buttons) ?
         editor_sequence_button(index, binding) : editor_set_binding(index, binding);
}

bool overlay_editor_bind_named(unsigned index, const char *binding)
{
   bool ok;
   if (!editor_binding_valid(index, binding))
      return false;
   editor_start_change();
   ok = editor_binding_write(index, binding);
   if (!ok)
      editor_clear_changes(&editor_previous, true);
   return ok;
}

/* Validate all staged assignments before replacing the previous undo
 * record. Empty entries represent controls skipped during the pass. */
bool overlay_editor_bind_batch(const struct overlay_binding_edit *edits, unsigned count)
{
   unsigned i;
   bool any = false;
   if (editor_gesture || !edits || !count || count > overlay_editor_count())
      return false;
   for (i = 0; i < count; i++)
   {
      const struct overlay_binding_edit *e = &edits[i];
      if (!*e->binding)
         continue;
      if (!memchr(e->binding, 0, sizeof(e->binding)) ||
            !overlay_editor_can_sequence(e->index) ||
            (strcmp(e->binding, "nul") && !editor_binding_valid(e->index, e->binding)) ||
            overlay_editor_hidden(e->index) || overlay_editor_locked(e->index))
         return false;
      any = true;
   }
   if (!any)
      return false;
   editor_start_change();
   for (i = 0; i < count; i++)
      if (*edits[i].binding && !editor_binding_write(edits[i].index, edits[i].binding))
      {
         editor_clear_changes(&editor_previous, true);
         return false;
      }
   return true;
}

bool overlay_editor_repeat(const bool *selected, unsigned count,
      const struct overlay_repeat_offset *offsets, unsigned copies,
      const struct overlay_repeat_sequence *sequence)
{
   struct editor_clip_control *clip;
   unsigned i, k, size = 0, source = 0;
   bool ok;
   if (!editor_doc || editor_saving || editor_gesture || !selected || !offsets ||
         !copies || copies > OVERLAY_REPEAT_MAX || count != overlay_editor_count() ||
         count >= 65535)
      return false;
   for (i = 0; i < count; i++)
      if (selected[i])
      {
         float x, y, w, h;
         source = i;
         if (++size > (65535-count)/copies ||
               !overlay_editor_bounds(i, true, &x, &y, &w, &h))
            return false;
         for (k = 0; k < copies; k++)
         {
            float cx = x + offsets[k].x, cy = y + offsets[k].y;
            if (!(cx >= w-0.00001f && cx <= 1-w+0.00001f &&
                  cy >= h-0.00001f && cy <= 1-h+0.00001f))
               return false;
         }
      }
   if (sequence)
   {
      if (size != 1 || !overlay_editor_can_sequence(source) ||
            sequence->count != copies+1 || sequence->count > ARRAY_SIZE(sequence->buttons))
         return false;
      for (k = 0; k < sequence->count; k++)
      {
         const char *button = sequence->buttons[k];
         if (editor_sequence_id(button) >= ARRAY_SIZE(editor_sequence_buttons))
            return false;
      }
   }
   if (!size || !(clip = editor_snapshot_controls(selected, count, 0)))
      return false;
   ok = editor_append_copies(clip, count, offsets, copies);
   editor_free_clip(clip);
   /* The source is cell zero. Keep its change in the append undo record. */
   if (ok && sequence)
      for (k = 0; k < sequence->count; k++)
         if (!editor_sequence_button(k ? count+k-1 : source, sequence->buttons[k]))
         {
            editor_clear_changes(&editor_previous, true);
            return false;
         }
   return ok;
}

static bool editor_insert_clip(struct editor_clip_control *clip,
      float x, float y, unsigned *new_index)
{
   struct editor_clip_control *c;
   unsigned first = overlay_editor_count(), n = first;
   float left = 400, right = -400, top = 400, bottom = -400, cx, cy;
   float x0 = 400, x1 = -400, y0 = 400, y1 = -400;
   struct overlay_repeat_offset offset;
   if (!editor_doc || editor_saving || !clip || !(x >= 0 && x <= 1 && y >= 0 && y <= 1))
      return false;
   for (c = clip; c; c = c->next)
   {
      const char *desc, *rw, *rh;
      float w = 0, h = 0;
      if (n++ >= 65535 || !editor_clip_center(c, &cx, &cy))
         return false;
      if (*editor_clip_field(c, "_overlay"))
      {
         desc = editor_clip_field(c, "");
         rw = editor_component(desc, 4);
         rh = editor_component(desc, 5);
         if (rw && rh)
         {
            w = editor_clip_extent(c, rw, "_layout_scale_x", "_visual_scale_x",
                  c->dims ? VIDEO_SCALE_W(c->dims) : 1);
            h = editor_clip_extent(c, rh, "_layout_scale_y", "_visual_scale_y",
                  c->dims ? VIDEO_SCALE_H(c->dims) : 1);
         }
      }
      x0 = MIN(x0, cx - w);
      x1 = MAX(x1, cx + w);
      y0 = MIN(y0, cy - h);
      y1 = MAX(y1, cy + h);
      left = MIN(left, cx);
      right = MAX(right, cx);
      top = MIN(top, cy);
      bottom = MAX(bottom, cy);
   }
   if (right-left > 1 || bottom-top > 1)
      return false;
   x = editor_clip_offset(x, left, right, x0, x1);
   y = editor_clip_offset(y, top, bottom, y0, y1);
   offset.x = x;
   offset.y = y;
   if (!editor_append_copies(clip, first, &offset, 1))
      return false;
   if (new_index)
      *new_index = first;
   return true;
}

static bool editor_group_path(char *path, size_t size, unsigned slot)
{
   char name[] = "RetroArch-Group-1.ragroup";
   if (slot >= OVERLAY_EDITOR_GROUP_SLOTS)
      return false;
   name[sizeof("RetroArch-Group-") - 1] += slot;
   return editor_data_path(path, size, name);
}

bool overlay_editor_group_exists(unsigned slot)
{
   char path[PATH_MAX_LENGTH];
   return editor_group_path(path, sizeof(path), slot) && path_is_valid(path);
}

/* Use the clipboard wire format without touching either clipboard. */
bool overlay_editor_store_group(unsigned slot, unsigned index,
      const bool *marked, unsigned count, bool replace)
{
   char path[PATH_MAX_LENGTH], *text;
   struct editor_clip_control *clip;
   bool ok;
   if (!editor_group_path(path, sizeof(path), slot) ||
         (!replace && path_is_valid(path)) || count != overlay_editor_count() ||
         (!marked && index >= count))
      return false;
   /* Selecting one part of a composite control saves the whole unit.
    * An explicit marquee selection always wins. */
   if (!marked && *editor_desc(index, "_group"))
   {
      unsigned i;
      const char *group = editor_desc(index, "_group");
      bool *members = (bool*)calloc(count, sizeof(*members));
      if (!members)
         return false;
      for (i = 0; i < count; i++)
         members[i] = !strcmp(group, editor_desc(i, "_group"));
      clip = editor_snapshot_controls(members, count, 0);
      free(members);
   }
   else
      clip = editor_snapshot_controls(marked, marked ? count : index + 1, marked ? 0 : index);
   if (!clip)
      return false;
   text = editor_format_clip(clip);
   editor_free_clip(clip);
   ok = text && filestream_write_file_atomic(path, text, strlen(text));
   free(text);
   return ok;
}

static struct editor_clip_control *editor_read_group(unsigned slot)
{
   char path[PATH_MAX_LENGTH], *text = NULL;
   struct editor_clip_control *clip = NULL;
   int64_t n;
   RFILE *file;
   if (!editor_group_path(path, sizeof(path), slot) ||
         !(file = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ,
            RETRO_VFS_FILE_ACCESS_HINT_NONE)))
      return NULL;
   n = filestream_get_size(file);
   if (n > 0 && n <= 65536 && (text = (char*)malloc((size_t)n + 1)) &&
         filestream_read(file, text, n) == n && !memchr(text, 0, (size_t)n))
   {
      text[n] = 0;
      clip = editor_parse_clip(text);
   }
   filestream_close(file);
   free(text);
   return clip;
}

static bool editor_group_name_path(char *path, size_t size, unsigned slot)
{
   return editor_group_path(path, size, slot) &&
         strlcat(path, ".name", size) < size;
}

/* Keep the exact saved bytes, including fields a newer editor may have
 * added. Read both slots before changing either one. */
struct editor_group_files
{
   char *data;
   size_t size;
   char name[64];
};

static bool editor_group_read_files(unsigned slot, struct editor_group_files *files)
{
   char path[PATH_MAX_LENGTH];
   unsigned i;
   for (i = 0; i < 2; i++)
   {
      RFILE *file;
      int64_t n;
      char *out;
      bool ok;
      if (!(i ? editor_group_name_path(path, sizeof(path), slot)
              : editor_group_path(path, sizeof(path), slot)))
         return false;
      if (!path_is_valid(path))
         continue;
      if (!(file = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ,
               RETRO_VFS_FILE_ACCESS_HINT_NONE)))
         return false;
      n = filestream_get_size(file);
      if (n <= 0 || n > (i ? 63 : 65536))
      {
         filestream_close(file);
         return false;
      }
      out = i ? files->name : (files->data = (char*)malloc((size_t)n));
      ok = out && filestream_read(file, out, n) == n && !memchr(out, 0, (size_t)n);
      filestream_close(file);
      if (!ok)
         return false;
      if (!i)
         files->size = (size_t)n;
   }
   return true;
}

static bool editor_group_write_files(unsigned slot, const struct editor_group_files *files)
{
   char path[PATH_MAX_LENGTH];
   if (!editor_group_name_path(path, sizeof(path), slot))
      return false;
   if (*files->name)
   {
      if (!filestream_write_file_atomic(path, files->name, strlen(files->name)))
         return false;
   }
   else if (path_is_valid(path) && filestream_delete(path) != 0)
      return false;
   if (!editor_group_path(path, sizeof(path), slot))
      return false;
   return files->data ? filestream_write_file_atomic(path, files->data, files->size)
         : !path_is_valid(path) || filestream_delete(path) == 0;
}

bool overlay_editor_transfer_group(unsigned src, unsigned dst, bool duplicate)
{
   struct editor_group_files a = {0}, b = {0};
   bool ok = false;
   if (src == dst || !editor_group_read_files(src, &a) || !a.data ||
         !editor_group_read_files(dst, &b) || (duplicate && b.data))
      goto done;
   if (!editor_group_write_files(dst, &a))
      editor_group_write_files(dst, &b);
   else if (!duplicate && !editor_group_write_files(src, &b))
   {
      /* Restore the source first. Leave its copy intact if that fails. */
      if (editor_group_write_files(src, &a))
         editor_group_write_files(dst, &b);
   }
   else
      ok = true;
done:
   free(a.data);
   free(b.data);
   return ok;
}

bool overlay_editor_delete_group(unsigned slot)
{
   struct editor_group_files old = {0}, empty = {0};
   bool ok = false;
   if (editor_group_read_files(slot, &old) && old.data)
   {
      ok = editor_group_write_files(slot, &empty);
      if (!ok)
         editor_group_write_files(slot, &old);
   }
   free(old.data);
   return ok;
}

bool overlay_editor_rename_group(unsigned slot, const char *name)
{
   char path[PATH_MAX_LENGTH];
   return name && *name && strlen(name) < sizeof(((struct overlay_group_preview*)0)->name)
         && !strpbrk(name, "\r\n\t") && overlay_editor_group_exists(slot)
         && editor_group_name_path(path, sizeof(path), slot)
         && filestream_write_file_atomic(path, name, strlen(name));
}

/* Read only when opening the library. Normalize the bounding box of the
 * visible controls so even a small cluster fills its preview. */
bool overlay_editor_group_preview(unsigned slot, struct overlay_group_preview *preview)
{
   struct editor_clip_control *head, *c;
   char path[PATH_MAX_LENGTH];
   RFILE *file;
   float left = 401, right = -401, top = 401, bottom = -401;
   unsigned i;
   memset(preview, 0, sizeof(*preview));
   if (!overlay_editor_group_exists(slot))
      return false;
   if (editor_group_name_path(path, sizeof(path), slot) &&
         (file = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE)))
   {
      int64_t n = filestream_get_size(file);
      if (n > 0 && n < (int64_t)sizeof(preview->name) &&
            filestream_read(file, preview->name, n) != n)
         preview->name[0] = 0;
      filestream_close(file);
   }
   head = editor_read_group(slot);
   for (c = head; c && preview->count < ARRAY_SIZE(preview->bounds); c = c->next)
   {
      const char *desc = editor_clip_field(c, "");
      const char *rw = editor_component(desc, 4), *rh = editor_component(desc, 5);
      float *b = preview->bounds[preview->count];
      if (!rw || !rh || !editor_clip_center(c, b, b+1))
         continue;
      b[2] = editor_clip_extent(c, rw, "_layout_scale_x", "_visual_scale_x",
            c->dims ? VIDEO_SCALE_W(c->dims) : 1);
      b[3] = editor_clip_extent(c, rh, "_layout_scale_y", "_visual_scale_y",
            c->dims ? VIDEO_SCALE_H(c->dims) : 1);
      if (!(b[2] > 0 && b[2] <= 1 && b[3] > 0 && b[3] <= 1))
         continue;
      left = MIN(left, b[0] - b[2]);
      right = MAX(right, b[0] + b[2]);
      top = MIN(top, b[1] - b[3]);
      bottom = MAX(bottom, b[1] + b[3]);
      {
         const char *art = editor_clip_field(c, "_overlay");
         if (!strncmp(art, "@shape/", 7) && strlen(art) < sizeof(preview->art[0]))
            strlcpy(preview->art[preview->count], art, sizeof(preview->art[0]));
      }
      preview->count++;
   }
   editor_free_clip(head);
   for (i = 0; i < preview->count; i++)
   {
      float *b = preview->bounds[i];
      float span = MAX(0.0001f, MAX(right - left, bottom - top));
      b[0] = 0.5f + (b[0] - (left + right) * 0.5f) / span;
      b[1] = 0.5f + (b[1] - (top + bottom) * 0.5f) / span;
      b[2] /= span;
      b[3] /= span;
   }
   return true;
}

bool overlay_editor_insert_group(unsigned slot, float x, float y, unsigned *new_index)
{
   struct editor_clip_control *clip = editor_read_group(slot);
   bool ok;
   if (!clip)
      return false;
   ok = editor_insert_clip(clip, x, y, new_index);
   editor_free_clip(clip);
   return ok;
}

bool overlay_editor_paste(float x, float y, unsigned *new_index)
{
#ifdef HAVE_MENU
   if (!editor_clip_local || !editor_clipboard)
   {
      char *text = frontend_clipboard_get_text();
      struct editor_clip_control *clip = text ? editor_parse_clip(text) : NULL;
      free(text);
      if (!clip)
         return false;
      editor_free_clip(editor_clipboard);
      editor_clipboard = clip;
   }
#endif
   return editor_insert_clip(editor_clipboard, x, y, new_index);
}

#ifdef HAVE_RQR
#include "overlay_editor_qr.inc"
#endif

#ifdef HAVE_RPNG
static const char *editor_stage_image(struct texture_image *img)
{
   struct editor_asset *a, *other;
   size_t pixels;
   unsigned i;
   uint32_t hash = 2166136261u;
   if (!img->pixels || !img->width || !img->height
         || img->width > (16u * 1024 * 1024) / img->height)
      return NULL;
   pixels = img->width * img->height;
   for (a = editor_assets; a; a = a->next)
      if (a->image.width == img->width && a->image.height == img->height
            && !memcmp(a->image.pixels, img->pixels, pixels * sizeof(uint32_t)))
         return a->name;
   if (editor_pixels + pixels > 32u * 1024 * 1024)
      return NULL;
   for (i = 0; i < pixels; i++)
   {
      /* Mix alpha into the low bits too. With a constant RGB value,
       * hashing whole ARGB words left just 256 distinct filenames. */
      uint32_t pixel = img->pixels[i];
      hash = (hash ^ ((pixel << 8) | (pixel >> 24))) * 16777619u;
   }
   if (!(a = (struct editor_asset*)calloc(1, sizeof(*a))))
      return NULL;
   snprintf(a->name, sizeof(a->name), "overlay-%ux%u-%08x.png",
         img->width, img->height, (unsigned)hash);
   for (other = editor_assets; other; other = other->next)
      if (!strcmp(a->name, other->name))
      {
         free(a);
         return NULL;
      }
   a->next = editor_assets;
   editor_assets = a;
   a->image = *img;
   memset(img, 0, sizeof(*img));
   editor_pixels += pixels;
   return a->name;
}

/* On return the caller frees any images that were not moved into the
 * document. A multi-file drop is one edit, even if a later image fails. */
bool overlay_editor_import(struct texture_image *images, unsigned count,
      float x, float y, unsigned width, unsigned height, bool replace,
      unsigned *selection)
{
   struct editor_asset *before = editor_assets;
   unsigned i, n = overlay_editor_count();
   char key[64], desc[128];
   if (!editor_doc || editor_saving || !width || !height || !count
         || count > OVERLAY_IMPORT_MAX || n > 65535 - count
         || (replace && (count != 1 || *selection >= n)))
      return false;
   editor_start_change();
   for (i = 0; i < count; i++)
   {
      unsigned index = replace ? *selection : n + i;
      unsigned w = images[i].width, h = images[i].height;
      const char *name = editor_stage_image(&images[i]);
      if (!name)
         goto fail;
      if (!replace)
      {
         float fit = MIN(1.0f, MIN(width * 0.75f / w, height * 0.75f / h));
         float hw = w * fit / (2 * width), hh = h * fit / (2 * height);
         float cx = MAX(hw, MIN(1 - hw, x + i * 0.025f));
         float cy = MAX(hh, MIN(1 - hh, y + i * 0.025f));
         snprintf(desc, sizeof(desc), "nul,0.%07u,0.%07u,rect,0.%07u,0.%07u",
               (unsigned)(cx * 10000000), (unsigned)(cy * 10000000),
               MAX(1u, (unsigned)(hw * 10000000)), MAX(1u, (unsigned)(hh * 10000000)));
         editor_key(key, sizeof(key), index, "");
         if (!editor_set(key, desc))
            goto fail;
         editor_key(key, sizeof(key), index, "_normalized");
         if (!editor_set(key, "true"))
            goto fail;
      }
      editor_key(key, sizeof(key), index, "_overlay");
      if (!editor_set(key, name))
         goto fail;
   }
   if (!replace)
   {
      snprintf(key, sizeof(key), "overlay%u_descs", editor_page);
      snprintf(desc, sizeof(desc), "%u", n + count);
      if (!editor_set(key, desc))
         goto fail;
      *selection = n;
   }
   return true;
fail:
   editor_clear_changes(&editor_previous, true);
   editor_release_assets(before);
   return false;
}

/* Borrow staged pixels or decode the saved image only for this command.
 * Keep disk artwork out of the import budget and the save queue. */
static const struct texture_image *editor_image_source(unsigned index,
      struct texture_image *loaded)
{
   const char *name = overlay_editor_art(index);
   struct editor_asset *a;
   char path[PATH_MAX_LENGTH];
   for (a = editor_assets; a; a = a->next)
      if (!strcmp(a->name, name))
         return &a->image;
   if (!overlay_editor_image_path(index, path, sizeof(path))
         || image_texture_get_type(path) != IMAGE_TYPE_PNG
         || !image_texture_load(loaded, path) || !loaded->pixels
         || !loaded->width || !loaded->height
         || loaded->width > (16u * 1024 * 1024) / loaded->height)
   {
      image_texture_free(loaded);
      return NULL;
   }
   return loaded;
}

/* Rotate the original pixels, never the scaled canvas preview. Keep the
 * input region intact when the artwork turns. */
bool overlay_editor_rotate(unsigned index)
{
   struct texture_image loaded = {0}, rotated = {0};
   const struct texture_image *source;
   unsigned x, y;
   float cx, cy, w, h, aspect = overlay_editor_aspect();
   bool ok;
   if (!overlay_editor_bounds(index, true, &cx, &cy, &w, &h)
         || !(aspect > 0) || w * aspect > 1 || h / aspect > 1)
      return false;
   if (!(source = editor_image_source(index, &loaded)))
      return false;
   rotated.width  = source->height;
   rotated.height = source->width;
   rotated.pixels = (uint32_t*)malloc(rotated.width * rotated.height * sizeof(uint32_t));
   if (!rotated.pixels)
   {
      image_texture_free(&loaded);
      return false;
   }
   for (y = 0; y < rotated.width; y++)
      for (x = 0; x < rotated.height; x++)
         rotated.pixels[(x + 1) * rotated.width - 1 - y] =
               source->pixels[y * rotated.height + x];
   image_texture_free(&loaded);
   overlay_editor_begin_gesture();
   ok = overlay_editor_import(&rotated, 1, cx, cy, 1, 1, true, &index)
         && overlay_editor_resize(index, h / aspect, w * aspect);
   if (!ok)
      editor_clear_changes(&editor_previous, true);
   overlay_editor_end_gesture();
   image_texture_free(&rotated);
   return ok;
}

/* Validate the rim separately: a thin border contributes too little to
 * the total error to distinguish a key from a plain rounded rectangle. */
static bool editor_fit_keycap(const struct texture_image *img,
      struct overlay_v2_style *style)
{
   unsigned x, y, misses = 0;
   unsigned w = img->width, h = img->height;
   uint32_t face, rim;
   if (w < 128 || h < 128)
      return false;
   face = img->pixels[(h / 2) * w + w / 2];
   rim  = img->pixels[(h / 2) * w + w / 16];
   if (face == rim || (face >> 24) != 255 || (rim >> 24) != 255)
      return false;
   for (y = 0; y < 256; y += 2)
   {
      const uint32_t *row = img->pixels + (y * h / 256) * w;
      for (x = 0; x < 256; x += 2)
      {
         int dx = abs((int)x - 128) - 96;
         int dy = abs((int)y - 128) - 96;
         int d = (dx > 0 ? dx * dx : 0) + (dy > 0 ? dy * dy : 0);
         uint32_t pixel = row[x * w / 256];
         bool match = d > 17 * 17 ? !(pixel >> 24)
               : d > 15 * 15 ? pixel == rim : pixel == face
               || (y == 18 && (pixel >> 24) == 255);
         /* Allow antialiasing only around the curved corners. */
         if (!match && (dx < 0 || dy < 0 || ++misses > 96))
            return false;
      }
   }
   style->finish = OVERLAY_FINISH_FLAT;
   style->gloss = 50;
   style->illumination = 0;
   style->gradient = false;
   style->strength = 100;
   strlcpy(style->kind, "keycap", sizeof(style->kind));
   style->fill = (face << 8) | 255;
   style->stroke = (rim << 8) | 255;
   style->width = 0;
   return true;
}

/* March the alpha silhouette in half-pixel units. Each cell records
 * crossings at top, right, bottom and left. A fifth bit resolves diagonal
 * contacts by keeping the two foreground islands separate. */
struct editor_vertex { int x, y; };

static bool editor_straight(const struct editor_vertex *v, unsigned end)
{
   int dx = v[end].x - v[0].x;
   int dy = v[end].y - v[0].y;
   int length = dx * dx + dy * dy;
   unsigned i;
   if (!length)
      return false;
   for (i = 1; i < end; i++)
   {
      int x = v[i].x - v[0].x;
      int y = v[i].y - v[0].y;
      int dot = x * dx + y * dy;
      int cross = x * dy - y * dx;
      /* Keep the simplified line within half a sample of every point. */
      if (dot < 0 || dot > length || (int64_t)cross * cross > length)
         return false;
   }
   return true;
}

static void editor_emit_vertex(char *out, const struct editor_vertex *v,
      unsigned w, unsigned h)
{
   static const char digits[] = OVERLAY_PATH_DIGITS;
   unsigned x = (v->x * 4095 + w) / (2 * w);
   unsigned y = (v->y * 4095 + h) / (2 * h);
   out[0] = digits[x >> 6];
   out[1] = digits[x & 63];
   out[2] = digits[y >> 6];
   out[3] = digits[y & 63];
}

static bool editor_trace_paths(uint8_t *cells, unsigned w, unsigned h, char *out,
      unsigned limit)
{
   static const int dx[] = {0, 1, 0, -1};
   static const int dy[] = {-1, 0, 1, 0};
   unsigned stride = w + 1, start, used = 0;
   for (start = 0; start < stride * (h + 1); start++)
      while (cells[start] & 15)
      {
         struct editor_vertex line[128];
         unsigned pos = start, entry = 0, n = 0, first, initial;
         if (used == limit)
            return false;
         if (used)
            out[used++] = '.';
         first = used;
         while (!(cells[start] & (1u << entry)))
            entry++;
         initial = entry;
         for (;;)
         {
            unsigned side = 0;
            unsigned edges = cells[pos] & 15;
            struct editor_vertex pt;
            pt.x = 2 * (int)(pos % stride) + dx[entry];
            pt.y = 2 * (int)(pos / stride) + dy[entry];
            line[n++] = pt;
            if (n == 128 || (n > 2 && !editor_straight(line, n - 1)))
            {
               if (used + 4 > limit)
                  return false;
               editor_emit_vertex(out + used, line, w, h);
               used += 4;
               line[0] = line[n - 2];
               line[1] = pt;
               n = 2;
            }
            /* Include the closing edge in the simplification test. */
            if (pos == start && entry == initial && !((1u << entry) & edges))
               break;
            if (edges == 15)
               side = entry ^ ((cells[pos] & 16) ? 3 : 1);
            else
            {
               edges &= ~(1u << entry);
               if (!edges)
                  return false;
               while (!(edges & (1u << side)))
                  side++;
            }
            cells[pos] &= ~((1u << entry) | (1u << side));
            pos += dx[side] + dy[side] * (int)stride;
            entry = side ^ 2;
         }
         if (used + 4 > limit || used - first < 8)
            return false;
         editor_emit_vertex(out + used, line, w, h);
         used += 4;
      }
   out[used] = 0;
   return used != 0;
}

static unsigned editor_palette_index(uint32_t pixel,
      const uint32_t *colors, unsigned count)
{
   unsigned i;
   for (i = 0; i < count; i++)
      if ((pixel & 0xffffff) == (colors[i] >> 8))
         break;
   return i;
}

/* Only collapse shades that interpolate between two nearby solid inks.
 * Measure the mix on the channel with the greatest contrast, then check
 * the other channels and opacity before splitting the sample coverage. */
static unsigned editor_edge_alpha(const struct texture_image *img,
      unsigned x, unsigned y, const uint32_t *colors, unsigned count, unsigned layer)
{
   uint32_t pixel = img->pixels[y * img->width + x];
   unsigned i, j, nearby = 0;
   for (j = y > 2 ? y - 2 : 0; j <= y + 2 && j < img->height; j++)
      for (i = x > 2 ? x - 2 : 0; i <= x + 2 && i < img->width; i++)
      {
         uint32_t p = img->pixels[j * img->width + i];
         if (p >> 24)
            nearby |= 1u << editor_palette_index(p, colors, count);
      }
   for (i = 0; i < count; i++)
   {
      if (!(nearby & (1u << i)))
         continue;
      for (j = i + 1; j < count; j++)
      {
         unsigned shift;
         int contrast = 0, offset = 0, mix, a, b;
         uint32_t first = colors[i] >> 8, second = colors[j] >> 8;
         if (!(nearby & (1u << j)))
            continue;
         for (shift = 0; shift < 24; shift += 8)
         {
            int base = (first >> shift) & 255;
            int delta = (int)((second >> shift) & 255) - base;
            if (abs(delta) > abs(contrast))
            {
               contrast = delta;
               offset = (int)((pixel >> shift) & 255) - base;
            }
         }
         if (abs(contrast) < 8)
            continue;
         mix = offset * 256 / contrast;
         if (mix < 0 || mix > 256)
            continue;
         for (shift = 0; shift < 24; shift += 8)
         {
            int value = ((first >> shift) & 255) * (256 - mix)
                  + ((second >> shift) & 255) * mix;
            if (abs((int)((pixel >> shift) & 255) - ((value + 128) >> 8)) > 3)
               break;
         }
         if (shift != 24)
            continue;
         a = (256 - mix) * (pixel >> 24) / (colors[i] & 255);
         b = mix * (pixel >> 24) / (colors[j] & 255);
         if (abs(a + b - 256) <= 8)
         {
            unsigned weight = layer == i ? a : layer == j ? b : 0;
            if (!layer)
               return colors[0] & 255;
            return (weight * (colors[layer] & 255) + (a + b) / 2) / (a + b);
         }
      }
   }
   return 0;
}

/* Trace the union first so adjacent colours cannot leave a clear seam.
 * Scale each colour to the base opacity for the union comparison only. */
static unsigned editor_layer_alpha(const struct texture_image *img,
      unsigned x, unsigned y, const uint32_t *colors,
      unsigned count, unsigned layer, bool simplify)
{
   uint32_t pixel = img->pixels[y * img->width + x];
   unsigned i, peak, alpha = pixel >> 24;
   if (!alpha)
      return 0;
   i = editor_palette_index(pixel, colors, count);
   if (i == count)
      return simplify ? editor_edge_alpha(img, x, y, colors, count, layer) : 0;
   if (layer)
      return i == layer ? alpha : 0;
   if (!i)
      return alpha;
   peak = colors[i] & 255;
   return (alpha * (colors[0] & 255) + peak / 2) / peak;
}

static bool editor_trace_layer(const struct texture_image *img,
      unsigned w, unsigned h, uint8_t *cells, char *path, unsigned limit,
      const uint32_t *colors, unsigned count, unsigned layer, bool simplify, uint8_t *mask,
      uint32_t *tile)
{
   unsigned x, y, i, stride = w + 1, diff = 0;
   uint32_t color = colors[layer];
   unsigned threshold = ((color & 255) + 1) / 2;
   unsigned total = 0, error;
   for (i = 0; i < 32 * 32; i++)
   {
      unsigned j, sum = 0;
      for (j = 0; j < 16; j++)
      {
         y = ((i / 32 * 4 + j / 4) * 2 + 1) * img->height / 256;
         x = ((i % 32 * 4 + j % 4) * 2 + 1) * img->width / 256;
         sum += editor_layer_alpha(img, x, y, colors, count, layer, simplify);
      }
      mask[i] = (sum + 8) / 16;
      total += mask[i];
   }
   if (!total)
      return false;
   error = total / 8 + 1;
   snprintf(path, 15, "path/%08lx/", (unsigned long)color);
   for (y = 0; y < h; y++)
   {
      unsigned sy = (unsigned)(((uint64_t)y * 2 + 1) * img->height / (2 * h));
      for (x = 0; x < w; x++)
      {
         unsigned sx = (unsigned)(((uint64_t)x * 2 + 1) * img->width / (2 * w));
         uint8_t *p = cells + y * stride + x;
         if (editor_layer_alpha(img, sx, sy, colors, count, layer, simplify)
               < threshold)
            continue;
         p[0] ^= 6;
         p[1] ^= 12;
         p[stride] ^= 3;
         p[stride + 1] ^= 9 | 16;
      }
   }
   if (!editor_trace_paths(cells, w, h, path + 14, limit)
         || !input_overlay_v2_render_tile(tile, path))
      return false;
   for (i = 0; i < 32 * 32 && diff < error; i++)
      diff += abs((int)(tile[i] >> 24) - mask[i]);
   return diff < error;
}

static char *editor_trace_custom(const struct texture_image *img,
      uint8_t *mask, uint32_t *tile)
{
   unsigned w = MIN(img->width, 256u), h = MIN(img->height, 256u);
   unsigned size = (w + 1) * (h + 1), i, count = 0, used = 0;
   uint32_t colors[OVERLAY_PATH_COLORS];
   unsigned area[OVERLAY_PATH_COLORS] = {0};
   uint8_t *cells;
   char *ref, *result = NULL;
   bool simplify = false;

   /* Try exact colours first. On overflow, derive the palette from flat
    * interiors without allocating a quantized copy of the source. */
   for (;;)
   {
      unsigned w_src = img->width, pixels = w_src * img->height;
      for (i = 0; i < pixels; i++)
      {
         uint32_t pixel = img->pixels[i];
         unsigned j, alpha = pixel >> 24;
         if (!alpha)
            continue;
         if (simplify && (i < w_src || i + w_src >= pixels
               || !(i % w_src) || i % w_src == w_src - 1
               || pixel != img->pixels[i - 1] || pixel != img->pixels[i + 1]
               || pixel != img->pixels[i - w_src] || pixel != img->pixels[i + w_src]))
            continue;
         j = editor_palette_index(pixel, colors, count);
         if (j == count)
         {
            if (count == OVERLAY_PATH_COLORS)
               break;
            colors[count++] = pixel << 8;
         }
         colors[j] = (pixel << 8) | MAX(alpha, colors[j] & 255);
         area[j]++;
      }
      if (i == pixels)
         break;
      if (simplify)
         return NULL;
      simplify = true;
      count = 0;
      memset(area, 0, sizeof(area));
   }
   if (!count || (simplify && count < 2))
      return NULL;
   /* Keep smaller details as separately checked foreground contours. */
   for (i = 1; i < count; i++)
      if (area[i] > area[0])
      {
         uint32_t tmp = colors[0];
         colors[0] = colors[i];
         colors[i] = tmp;
         area[0] = area[i];
      }
   if (simplify)
   {
      unsigned visible = 0, mixed = 0, j;
      for (i = 0; i < img->width * img->height; i++)
      {
         uint32_t pixel = img->pixels[i];
         if (!(pixel >> 24))
            continue;
         visible++;
         j = editor_palette_index(pixel, colors, count);
         if (j == count)
         {
            if (++mixed > img->width * img->height / 5
                  || !editor_edge_alpha(img, i % img->width, i / img->width,
                     colors, count, 0))
               return NULL;
         }
         else if ((pixel >> 24) > (colors[j] & 255))
            return NULL;
      }
      if (mixed > visible / 5)
         return NULL;
   }
   cells = (uint8_t*)malloc(size + 22 + OVERLAY_PATH_LIMIT);
   if (!cells)
      return NULL;
   ref = (char*)cells + size;
   memcpy(ref, "@shape/", 7);
   for (i = 0; i < count; i++)
   {
      if (i)
      {
         if (used + 15 >= OVERLAY_PATH_LIMIT)
            goto done;
         ref[21 + used] = '/';
         used += 15;
      }
      memset(cells, 0, size);
      if (!editor_trace_layer(img, w, h, cells, ref + 7 + used,
               OVERLAY_PATH_LIMIT - used, colors, count, i, simplify, mask, tile))
         goto done;
      used += (unsigned)strlen(ref + 21 + used);
   }
   result = strdup(ref);
done:
   free(cells);
   return result;
}

/* Compare the alpha mask against the actual procedural renderer on a
 * bounded grid. */
static char *editor_fit_shape(const struct texture_image *img)
{
   static const char *const kinds[] = {
      "circle", "square", "rounded-rect", "star-circle", "archive", "back", "add", "information"
   };
   const unsigned filled = sizeof(kinds) / sizeof(kinds[0]);
   struct overlay_v2_style style;
   char best[64], ref[64];
   unsigned i, j, total = 0, error, peak = 0;
   uint32_t ink = 0;
   uint8_t mask[32 * 32];
   uint32_t *tile;
   char *result = NULL;
   /* Compare coverage with the antialiased renderer. A single centre
    * sample can miss most of a thin stroke in a large source image. */
   unsigned samples = img->width > 32 || img->height > 32 ? 4 : 1;
   unsigned grid = 64 * samples;
   if (!(tile = (uint32_t*)malloc(32 * 32 * sizeof(*tile))))
      return NULL;
   for (i = 0; i < sizeof(mask); i++)
   {
      unsigned sx, sy, sum = 0;
      for (sy = 0; sy < samples; sy++)
      {
         unsigned y = ((i / 32 * samples + sy) * 2 + 1) * img->height / grid;
         const uint32_t *row = img->pixels + y * img->width;
         for (sx = 0; sx < samples; sx++)
         {
            unsigned x = ((i % 32 * samples + sx) * 2 + 1) * img->width / grid;
            uint32_t pixel = row[x];
            unsigned alpha = pixel >> 24;
            if (!alpha)
               continue;
            if (peak && (pixel & 0xffffff) != ink)
            {
               if (editor_fit_keycap(img, &style)
                     && input_overlay_v2_style_format(&style, best, sizeof(best)))
                  goto apply_shape;
               result = editor_trace_custom(img, mask, tile);
               goto end;
            }
            ink = pixel & 0xffffff;
            peak = MAX(peak, alpha);
            sum += alpha;
         }
      }
      mask[i] = (sum + samples * samples / 2) / (samples * samples);
      total += mask[i];
   }
   if (!total)
      goto end;
   error = total / 8 + 1;
   best[0] = 0;
   style.stroke = (ink << 8) | peak;
   for (j = 0; j < filled + 22; j++)
   {
      unsigned diff = 0;
      strlcpy(style.kind, j < filled ? kinds[j] : "ring", sizeof(style.kind));
      style.fill = j < filled ? style.stroke : 0;
      style.finish = OVERLAY_FINISH_FLAT;
      style.gloss = 50;
      style.illumination = 0;
      style.gradient = false;
      style.strength = 100;
      style.radius = OVERLAY_V2_DEFAULT_RADIUS;
      style.width = j < filled ? 0 : (j - filled + 1) * 2;
      if (!input_overlay_v2_style_format(&style, ref, sizeof(ref))
            || !input_overlay_v2_render_tile(tile, ref))
         goto end;
      for (i = 0; i < sizeof(mask) && diff < error; i++)
         diff += abs((int)(tile[i] >> 24) - mask[i]);
      if (diff < error)
      {
         error = diff;
         strlcpy(best, ref, sizeof(best));
         if (!error)
            break;
      }
   }
   if (!*best)
   {
      result = editor_trace_custom(img, mask, tile);
      goto end;
   }
apply_shape:
   result = strdup(best);
end:
   free(tile);
   return result;
}

char *overlay_editor_trace_candidate(unsigned index)
{
   struct texture_image loaded = {0};
   const struct texture_image *source = editor_image_source(index, &loaded);
   char *result = source ? editor_fit_shape(source) : NULL;
   image_texture_free(&loaded);
   return result;
}

bool overlay_editor_apply_trace(unsigned index, const char *candidate)
{
   char key[64];
   if (!candidate || strncmp(candidate, "@shape/", 7)
         || index >= overlay_editor_count() || overlay_editor_busy())
      return false;
   editor_start_change();
   editor_key(key, sizeof(key), index, "_overlay");
   return editor_set(key, candidate);
}

static bool editor_write_assets(config_file_t *doc, const char *dir)
{
   struct editor_asset *a;
   for (a = editor_assets; a; a = a->next)
   {
      const struct config_entry_list *entry;
      char dst[PATH_MAX_LENGTH], temp[PATH_MAX_LENGTH];
      struct texture_image *img = &a->image;
      bool ok;
      int there;
      for (entry = doc->entries; entry; entry = entry->next)
         if (entry->value && !strcmp(entry->value, a->name))
            break;
      if (!entry)
         continue;
      if (strlen(dir) + strlen(a->name) + 2 > sizeof(dst))
         return false;
      fill_pathname_join_special(dst, dir, a->name, sizeof(dst));
      if ((there = path_presence(dst)) < 0)
         return false;
      if (there)
      {
         struct texture_image existing = {0};
         ok = image_texture_load(&existing, dst) && existing.pixels
               && existing.width == img->width && existing.height == img->height
               && !memcmp(existing.pixels, img->pixels,
                     img->width * img->height * sizeof(uint32_t));
         image_texture_free(&existing);
         if (!ok)
            return false;
         continue;
      }
      if (!filestream_atomic_temp_name(temp, sizeof(temp), dst))
         return false;
      ok = rpng_save_image_argb(temp, img->pixels, img->width, img->height,
            img->width * sizeof(uint32_t));
      if (filestream_finish_atomic_temp(dst, temp, ok) != 0)
         return false;
   }
   return true;
}
#endif

static bool editor_add_field(unsigned index, const char *suffix, const char *value)
{
   char key[64];
   editor_key(key, sizeof(key), index, suffix);
   return editor_set(key, value);
}

static bool editor_add_stick_fields(unsigned cap)
{
   if (!editor_add_field(cap, "_movable", "true") ||
         !editor_add_field(cap, "_reach_x", "1.75") ||
         !editor_add_field(cap, "_reach_y", "1.75") ||
         !editor_add_field(cap, "_saturate_pct", "1.75") ||
         !editor_add_field(cap, "_range_mod", "4") ||
         !editor_add_field(cap, "_range_mod_exclusive", "true"))
      return false;
   return true;
}

struct editor_group_part
{
   const char *binding, *art;
   float dx, dy, radius;
};

static const struct editor_group_part editor_twins[] = {
   { "nul", "@shape/stick-socket", -0.29f, 0, 0.14f },
   { "analog_left", "@shape/stick-handle/141922ff/ee392bff/4", -0.29f, 0, 0.08f },
   { "nul", "@shape/stick-socket", 0.29f, 0, 0.14f },
   { "analog_right", "@shape/stick-handle/141922ff/ee392bff/4", 0.29f, 0, 0.08f },
   { "l2", "@shape/rounded-rect/dc302aff/ff7866ff/3/s5", -0.36f, -0.23f, 0.06f },
   { "l", "@shape/circle/242a31ff/8492acff/3/s1", -0.22f, -0.23f, 0.06f },
   { "r", "@shape/circle/242a31ff/8492acff/3/s1", 0.22f, -0.23f, 0.06f },
   { "r2", "@shape/rounded-rect/dc302aff/ff7866ff/3/s5", 0.36f, -0.23f, 0.06f },
   { "a", "@shape/circle/dc302aff/ff7866ff/3/s1", 0, 0, 0.06f }
};

static const struct
{
   const char *binding, *base, *face;
   float w, h;
} editor_controls[] = {
   { "analog_left", "@shape/dial-135-12", "@shape/knob/23252aff/ffffffff/3/s6", 0.115f, 0.115f },
   { "analog_l2", "@shape/rounded-rect", "@shape/fader-h/23252aff/ffffffff/3/s5", 0.20f, 0.075f },
   { "analog_r2", "@shape/rounded-rect", "@shape/fader-v/23252aff/ffffffff/3/s5", 0.075f, 0.20f },
   { "analog_left", "@shape/dial-135-4", "@shape/knob/252b34ff/ffb34aff/3/s5", 0.115f, 0.115f },
   { "a", "@shape/capsule/202734ff/8293a5ff/3", "@shape/circle/18c590ff/89ffdaff/3/s4", 0.13f, 0.065f },
   { "a", NULL, "@shape/circle/da344aff/ff818aff/4/s1", 0.075f, 0.075f },
   { "analog_left", "@shape/ring", "@shape/thumb", 0.08f, 0.08f },
   { "analog_right", "@shape/ring", "@shape/thumb", 0.08f, 0.08f },
   { "dpad_area", NULL, "@shape/pad-classic", 0.16f, 0.16f },
   { "analog_left", "@shape/stick-socket", "@shape/stick-ball/d41424ff/ffffffff/4", 0.08f, 0.08f }
};

/* Positions and radii use fractions of the shorter page dimension. */
static unsigned editor_group_parts(enum overlay_editor_control kind,
      struct editor_group_part *parts)
{
   static const char *const bindings[][8] = {
      { "x", "y", "a", "b" },
      { "l2", "r2", "l", "r" },
      { "b", "a", "y", "x" },
      { "y", "x", "l", "b", "a", "r" },
      { "y", "x", "l", "r", "b", "a", "l2", "r2" }
   };
   static const char *const colors[] = {
      "@shape/circle/1670d6ff/8ac4ffff/4/s1",
      "@shape/circle/159e67ff/83f7baff/4/s1",
      "@shape/circle/dc302aff/ff7866ff/4/s1",
      "@shape/circle/e5a020ff/ffeb89ff/4/s1"
   };
   static const float diamond[4][2] = {{0,-1},{-1,0},{1,0},{0,1}};
   unsigned i, count, cols;
   if (kind == OVERLAY_EDITOR_TWINS)
   {
      memcpy(parts, editor_twins, sizeof(editor_twins));
      return ARRAY_SIZE(editor_twins);
   }
   if (kind < OVERLAY_EDITOR_FACE_DIAMOND || kind > OVERLAY_EDITOR_ARCADE_EIGHT)
      return 0;
   count = kind == OVERLAY_EDITOR_ARCADE_EIGHT ? 8 :
         kind == OVERLAY_EDITOR_ARCADE_SIX ? 6 : 4;
   cols = kind == OVERLAY_EDITOR_ARCADE_FOUR ? 4 : count / 2;
   for (i = 0; i < count; i++)
   {
      struct editor_group_part *part = &parts[i];
      part->binding = bindings[kind - OVERLAY_EDITOR_FACE_DIAMOND][i];
      part->radius = 0.065f;
      part->art = colors[i % 4];
      part->dx = ((float)(i % cols) - (cols - 1) * 0.5f) * 0.15f;
      part->dy = cols == count ? 0 : i < cols ? -0.075f : 0.075f;
      if (kind == OVERLAY_EDITOR_FACE_DIAMOND)
      {
         part->dx = diamond[i][0] * 0.115f;
         part->dy = diamond[i][1] * 0.115f;
      }
      else if (kind == OVERLAY_EDITOR_SHOULDERS)
         part->art = i < 2 ? "@shape/rounded-rect/334154ff/b8d6ffff/3/s5"
               : "@shape/rounded-rect/1670d6ff/8ac4ffff/3/s5";
   }
   return count;
}

bool overlay_editor_builtin_preview(enum overlay_editor_control kind,
      struct overlay_group_preview *preview)
{
   struct editor_group_part parts[ARRAY_SIZE(editor_twins)];
   float left = 1, right = -1, top = 1, bottom = -1, span;
   unsigned i;
   memset(preview, 0, sizeof(*preview));
   if (kind >= OVERLAY_EDITOR_STICK_LEFT && kind <= OVERLAY_EDITOR_ARCADE_STICK)
   {
      bool pad = kind == OVERLAY_EDITOR_DPAD;
      preview->count = pad ? 1 : 2;
      for (i = 0; i < preview->count; i++)
      {
         parts[i].dx = parts[i].dy = 0;
         parts[i].radius = editor_controls[kind].w * (!i && !pad ? 1.75f : 1);
         parts[i].art = !i && !pad ? editor_controls[kind].base : editor_controls[kind].face;
      }
   }
   else
      preview->count = editor_group_parts(kind, parts);
   if (!preview->count)
      return false;
   for (i = 0; i < preview->count; i++)
   {
      left = MIN(left, parts[i].dx - parts[i].radius);
      right = MAX(right, parts[i].dx + parts[i].radius);
      top = MIN(top, parts[i].dy - parts[i].radius);
      bottom = MAX(bottom, parts[i].dy + parts[i].radius);
   }
   span = MAX(right-left, bottom-top);
   for (i = 0; i < preview->count; i++)
   {
      float *b = preview->bounds[i];
      b[0] = 0.5f + (parts[i].dx - (left+right)*0.5f) / span;
      b[1] = 0.5f + (parts[i].dy - (top+bottom)*0.5f) / span;
      b[2] = b[3] = parts[i].radius / span;
      strlcpy(preview->art[i], parts[i].art, sizeof(preview->art[i]));
   }
   return true;
}

/* Publish the descriptor count once so Undo removes the complete assembly. */
static bool editor_add_assembly(enum overlay_editor_control kind, unsigned n,
      float x, float y, unsigned *index)
{
   struct editor_group_part parts[ARRAY_SIZE(editor_twins)];
   unsigned count = editor_group_parts(kind, parts);
   bool twins = kind == OVERLAY_EDITOR_TWINS;
   char key[64], value[96], group[32];
   unsigned i, id = n;
   float aspect = overlay_editor_aspect();
   float sx = 1 / MAX(1.0f, aspect), sy = MIN(1.0f, aspect);
   if (!count || n > 65535 - count)
      return false;
   if (twins)
   {
      x = MAX(0.44f*sx, MIN(x, 1-0.44f*sx));
      y = MAX(0.30f*sy, MIN(y, 1-0.15f*sy));
   }
   for (i = 0; !twins && i < count; i++)
   {
      float r = parts[i].radius + 0.01f;
      x = MAX((r-parts[i].dx)*sx, MIN(x, 1-(r+parts[i].dx)*sx));
      y = MAX((r-parts[i].dy)*sy, MIN(y, 1-(r+parts[i].dy)*sy));
   }
   editor_start_change();
   for (i = 0; i < count; i++)
   {
      unsigned j = n+i;
      if (i == 0 || (twins && i == 2))
      {
         unsigned k;
         do
         {
            snprintf(group, sizeof(group), twins ? "twin_%u" : "buttons_%u", id++);
            for (k = 0; k < n && strcmp(group, editor_desc(k, "_group")); k++) {}
         } while (k < n);
      }
      snprintf(value, sizeof(value), "%s,0.%07u,0.%07u,%s,0.%07u,0.%07u",
            parts[i].binding, (unsigned)((x+parts[i].dx*sx)*10000000 + 0.5),
            (unsigned)((y+parts[i].dy*sy)*10000000 + 0.5),
            kind == OVERLAY_EDITOR_SHOULDERS ? "rect" : "radial",
            (unsigned)(parts[i].radius*sx*10000000 + 0.5),
            (unsigned)(parts[i].radius*sy*10000000 + 0.5));
      if (!editor_add_field(j, "", value) ||
          !editor_add_field(j, "_normalized", "true") ||
          !editor_add_field(j, "_overlay", parts[i].art) ||
          ((!twins || i < 4) && !editor_add_field(j, "_group", group)) ||
          (twins && (i == 1 || i == 3) && !editor_add_stick_fields(j)))
         return false;
   }
   snprintf(key, sizeof(key), "overlay%u_descs", editor_page);
   snprintf(value, sizeof(value), "%u", n + (unsigned)count);
   *index = twins ? n+1 : n;
   return editor_set(key, value);
}

bool overlay_editor_add_control_at(enum overlay_editor_control kind,
      float x, float y, unsigned *new_index)
{
   bool stick = kind == OVERLAY_EDITOR_STICK_LEFT || kind == OVERLAY_EDITOR_STICK_RIGHT
         || kind == OVERLAY_EDITOR_ARCADE_STICK;
   float margin = stick ? 1.75f : 1.0f;
   bool knob = kind == OVERLAY_EDITOR_KNOB || kind == OVERLAY_EDITOR_SELECTOR;
   bool horiz = kind == OVERLAY_EDITOR_FADER_H;
   bool latch = kind == OVERLAY_EDITOR_LATCH;
   bool rocker = kind == OVERLAY_EDITOR_SWITCH;
   unsigned n = overlay_editor_count(), i, cap = n + (!latch && kind != OVERLAY_EDITOR_DPAD);
   char group[32], key[64], value[96];
   float aspect, sx, sy, w, h;
   if (!editor_doc || editor_saving || editor_gesture || !new_index ||
         n >= 65535 || cap >= 65535 ||
         !(x >= 0 && x <= 1 && y >= 0 && y <= 1))
      return false;
   if (kind >= OVERLAY_EDITOR_TWINS)
      return editor_add_assembly(kind, n, x, y, new_index);
   if ((unsigned)kind >= ARRAY_SIZE(editor_controls))
      return false;
   aspect = overlay_editor_aspect();
   sx = 1.0f / MAX(1.0f, aspect);
   sy = MIN(1.0f, aspect);
   w = sx * editor_controls[kind].w;
   h = sy * editor_controls[kind].h;
   {
      unsigned id = n;
      if (knob)
         margin = 1.25f;
      x = MAX(w * margin, MIN(1.0f - w * margin, x));
      y = MAX(h * margin, MIN(1.0f - h * margin, y));
      do
      {
         snprintf(group, sizeof(group), "%s_%u", stick ? "stick" : knob ? "dial" : rocker ? "switch" : "fader", id++);
         for (i = 0; i < n && strcmp(group, editor_desc(i, "_group")); i++) {}
      } while (i < n);
   }
   /* Draw the stationary scale or rail behind the moving control. */
   editor_start_change();
   for (i = n; i <= cap; i++)
   {
      bool rail = i != cap;
      float rw = rail && (knob || stick) ? w * margin : rail && !horiz && !rocker ? sx * 0.008f : w;
      float rh = rail && (knob || stick) ? h * margin : rail && horiz ? sy * 0.008f : h;
      snprintf(value, sizeof(value), "%s,0.%07u,0.%07u,%s,0.%07u,0.%07u",
            rail ? "nul" : editor_controls[kind].binding,
            (unsigned)(x * 10000000.0 + 0.5), (unsigned)(y * 10000000.0 + 0.5),
            knob || latch || stick ? "radial" : "rect", (unsigned)(rw * 10000000.0 + 0.5),
            (unsigned)(rh * 10000000.0 + 0.5));
      if (!editor_add_field(i, "", value) ||
            !editor_add_field(i, "_normalized", "true") ||
            (cap != n && !editor_add_field(i, "_group", group)) ||
            !editor_add_field(i, "_overlay", rail ? editor_controls[kind].base : editor_controls[kind].face))
         return false;
   }
   if (latch)
   {
      if (!editor_add_field(cap, "_toggle", "button") ||
            !editor_add_field(cap, "_press_depth", "16"))
         return false;
   }
   else if (rocker)
   {
      if (!editor_add_field(cap, "_toggle", "switch") ||
            !editor_add_field(cap, "_visual_scale_x", "0.44") ||
            !editor_add_field(cap, "_visual_scale_y", "0.88"))
         return false;
   }
   else if (stick)
   {
      /* Match the built-in thumb's pickup radius and full deflection.
       * The decorative ring never competes for the same touch. */
      if (!editor_add_stick_fields(cap))
         return false;
   }
   else if (kind != OVERLAY_EDITOR_DPAD &&
         (!editor_add_field(cap, "_movable", "true") ||
         (kind == OVERLAY_EDITOR_SELECTOR &&
          (!editor_add_field(cap, "_hold_position", "true") ||
           !editor_add_field(cap, "_detents", "4"))) ||
         !editor_add_field(cap, "_axis", knob || horiz ? "horizontal" : "vertical_invert") ||
         !editor_add_field(cap, "_range_mod", "4") ||
         !editor_add_field(cap, "_range_mod_exclusive", "true") ||
         (knob ? !editor_add_field(cap, "_rotation_range", "135") :
          (!editor_add_field(cap, "_fader", "true") ||
           !editor_add_field(cap, horiz ? "_visual_scale_x" : "_visual_scale_y", "0.18")))))
      return false;
   snprintf(key, sizeof(key), "overlay%u_descs", editor_page);
   snprintf(value, sizeof(value), "%u", cap + 1);
   if (!editor_set(key, value))
      return false;
   *new_index = cap;
   return true;
}

static bool editor_add_at(float x, float y, unsigned *new_index, unsigned led)
{
   unsigned n = overlay_editor_count();
   unsigned cx, cy;
   char key[64], value[64];
   if (!editor_doc || editor_saving || n >= 65535 || !new_index
         || !(x >= 0 && x <= 1 && y >= 0 && y <= 1))
      return false;
   /* Write the centre directly into the descriptor, independent of locale. */
   cx = (unsigned)(x * 10000000.0 + 0.5);
   cy = (unsigned)(y * 10000000.0 + 0.5);
   {
      float aspect = overlay_editor_aspect();
      float radius = led ? 120000.0f : 750000.0f;
      unsigned rw = (unsigned)(radius / MAX(1.0f, aspect) + 0.5f);
      unsigned rh = (unsigned)(radius * MIN(1.0f, aspect) + 0.5f);
      snprintf(value, sizeof(value), "%s,%u.%07u,%u.%07u,radial,0.%07u,0.%07u",
            led ? "nul" : "a", cx / 10000000, cx % 10000000,
            cy / 10000000, cy % 10000000, rw, rh);
   }
   editor_start_change();
   editor_key(key, sizeof(key), n, "");
   if (!editor_set(key, value))
      return false;
   editor_key(key, sizeof(key), n, "_normalized");
   if (!editor_set(key, "true"))
      return false;
   editor_key(key, sizeof(key), n, "_overlay");
   if (!editor_set(key, led ? "@shape/circle/00ff00ff/00ff00ff/0" : "@shape/circle"))
      return false;
   if (led)
   {
      editor_key(key, sizeof(key), n, "_led");
      snprintf(value, sizeof(value), "%u", led);
      if (!editor_set(key, value))
         return false;
   }
   snprintf(key, sizeof(key), "overlay%u_descs", editor_page);
   snprintf(value, sizeof(value), "%u", n + 1);
   if (!editor_set(key, value))
      return false;
   *new_index = n;
   return true;
}

bool overlay_editor_add_at(float x, float y, unsigned *new_index)
{
   return editor_add_at(x, y, new_index, 0);
}

bool overlay_editor_add_led_at(float x, float y, unsigned *new_index)
{
   unsigned i, n = overlay_editor_count();
   uint32_t used = 0;
   for (i = 0; i < n; i++)
   {
      unsigned led = editor_led(i);
      if (led)
         used |= 1u << (led - 1);
   }
   for (i = 0; i < MAX_LEDS; i++)
      if (!(used & (1u << i)))
         return editor_add_at(x, y, new_index, i + 1);
   return false;
}

bool overlay_editor_add(unsigned *new_index)
{
   return overlay_editor_add_at(0.5f, 0.5f, new_index);
}

/* Borrow values directly from the source. Keep keys on the stack for
 * ordinary descriptors since config_unset retires its key immediately. */
static bool editor_transfer_fields(unsigned i, unsigned page, unsigned dest,
      bool copy, bool remove)
{
   struct config_entry_list *entry;
   size_t prefix, dst_len;
   char src[64], dst[64];
   editor_key(src, sizeof(src), i, "");
   prefix = strlen(src);
   snprintf(dst, sizeof(dst), "overlay%u_desc%u", page, dest);
   dst_len = strlen(dst);
   for (entry = editor_doc->entries; entry; entry = entry->next)
   {
      const char *suffix;
      char local[128], *key;
      size_t cap;
      bool ok = true;
      if (!entry->key || strncmp(entry->key, src, prefix))
         continue;
      suffix = entry->key + prefix;
      if ((*suffix && *suffix != '_') ||
            (!remove && (!strcmp(suffix, "_group") || !strcmp(suffix, "_normalized"))))
         continue;
      cap = MAX(prefix, dst_len) + strlen(suffix) + 1;
      key = cap <= sizeof(local) ? local : (char*)malloc(cap);
      if (!key)
      {
         editor_clear_changes(&editor_previous, true);
         return false;
      }
      if (copy)
      {
         snprintf(key, cap, "%s%s", dst, suffix);
         ok = editor_set(key, entry->value);
      }
      if (ok && remove)
      {
         strcpy(key, entry->key);
         ok = editor_set(key, NULL);
      }
      if (key != local)
         free(key);
      if (!ok)
         return false;
   }
   return true;
}

#include "overlay_editor_arrange.inc"

static bool editor_move_descriptor(unsigned i, unsigned dest, bool drop)
{
   return editor_transfer_fields(i, editor_page, dest, !drop, true);
}

#ifdef HAVE_RPNG
/* Move a newly imported decoration behind every control. The artwork is
 * already staged, so the first descriptor only needs a relative name. */
bool overlay_editor_background(unsigned index)
{
   const char *art = overlay_editor_art(index);
   char key[64], name[64];
   unsigned i;
   /* The descriptor move invalidates the borrowed artwork name. */
   if (strncmp(art, "overlay-", 8) || strpbrk(art, "/\\")
         || image_texture_get_type(art) != IMAGE_TYPE_PNG
         || strlcpy(name, art, sizeof(name)) >= sizeof(name)
         || strncmp(editor_desc(index, ""), "nul,", 4)
         || *editor_desc(index, "_group"))
      return false;
   editor_start_change();
   if (!editor_move_descriptor(index, index, true))
      return false;
   for (i = index; i > 0; i--)
      if (!editor_move_descriptor(i - 1, i, false))
         return false;
   editor_key(key, sizeof(key), 0, "");
   if (!editor_set(key, "nul,0.5,0.5,rect,0.5,0.5"))
      return false;
   editor_key(key, sizeof(key), 0, "_normalized");
   if (!editor_set(key, "true"))
      return false;
   editor_key(key, sizeof(key), 0, "_overlay");
   return editor_set(key, name);
}
#endif

/* Compact the descriptors in original draw order. Move all properties,
 * including unknown keys supplied by newer authors. Each new destination
 * key is independent of the source entry that the unset will retire. */
static bool editor_compact_descriptors(const bool *selected, unsigned n, unsigned first)
{
   unsigned i, removed = 0;
   char key[64], value[32];
   for (i = first; i < n; i++)
   {
      bool drop = selected ? selected[i] : i == first;
      if (!editor_move_descriptor(i, i - removed, drop))
         return false;
      if (drop)
         removed++;
   }
   snprintf(key, sizeof(key), "overlay%u_descs", editor_page);
   snprintf(value, sizeof(value), "%u", n - removed);
   return editor_set(key, value);
}

static bool editor_remove_descriptors(const bool *selected, unsigned n, unsigned first)
{
   if (editor_saving || first >= n)
      return false;
   editor_start_change();
   return editor_compact_descriptors(selected, n, first);
}

bool overlay_editor_transfer(unsigned page, bool move, unsigned index,
      const bool *selected, unsigned count, unsigned *added)
{
   unsigned source = editor_page, first, n, i, start = index;
   char key[64], value[32];
   if (!editor_doc || editor_saving || editor_gesture || page >= editor_pages ||
         page == source || count != overlay_editor_count())
      return false;
   if (selected)
      for (start = 0; start < count && !selected[start]; start++) {}
   if (start >= count)
      return false;
   editor_page = page;
   first = n = overlay_editor_count();
   editor_page = source;
   if (first >= 65535)
      return false;
   editor_start_change();
   for (i = start; i < count; i++)
   {
      unsigned dims, parent, j, serial = 0;
      char group[64] = {0};
      float x, y, w, h;
      bool grouped;
      if (selected ? !selected[i] : i != index)
         continue;
      if (n >= 65535 || !overlay_editor_bounds(i, false, &x, &y, &w, &h))
         goto fail;
      dims = editor_control_dims(i);
      grouped = selected && *editor_desc(i, "_group");
      parent = grouped ? overlay_editor_group_parent(i) : i;
      if (!editor_transfer_fields(i, page, n, true, false))
         goto fail;
      editor_page = page;
      /* Reuse a fresh name for each source group without joining a
       * pre-existing group on the destination page. */
      if (grouped)
      {
         do
         {
            snprintf(group, sizeof(group), "transfer-%u-%u-%u", first, parent, serial++);
            for (j = 0; j < first; j++)
               if (!strcmp(group, editor_desc(j, "_group")))
                  break;
         } while (j < first);
      }
      if (!editor_finish_control(n++, dims, x, y, group, false))
         goto fail;
      editor_page = source;
   }
   snprintf(key, sizeof(key), "overlay%u_descs", page);
   snprintf(value, sizeof(value), "%u", n);
   if (!editor_set(key, value) ||
         (move && !editor_compact_descriptors(selected, count, start)))
      goto fail;
   editor_page_alt.active = editor_page_alt.page_only = true;
   editor_page_alt.page = source;
   editor_page = page;
   if (added)
      *added = first;
   return true;

fail:
   editor_page = source;
   editor_clear_changes(&editor_previous, true);
   return false;
}

bool overlay_editor_remove(unsigned index)
{
   return editor_remove_descriptors(NULL, overlay_editor_count(), index);
}

bool overlay_editor_remove_selection(const bool *selected, unsigned count)
{
   unsigned first;
   if (!selected || count != overlay_editor_count())
      return false;
   for (first = 0; first < count; first++)
      if (selected[first])
         break;
   return editor_remove_descriptors(selected, count, first);
}

const char *overlay_editor_value(unsigned index, enum overlay_editor_property prop,
      char *buf, size_t size)
{
   char key[48];
   float x, y, w, h;
   if (!editor_doc || editor_saving)
      return "";
   if (prop == OVERLAY_EDIT_DETENTS)
   {
      unsigned n = overlay_editor_detents(index);
      if (!n)
         return "Off";
      snprintf(buf, size, "%u", n);
      return buf;
   }
   if (prop >= OVERLAY_EDIT_STICK_DEADZONE && prop <= OVERLAY_EDIT_GRIP_BUTTON)
   {
      int n = editor_stick_value(index, prop - OVERLAY_EDIT_STICK_DEADZONE);
      if (prop == OVERLAY_EDIT_GRIP_BUTTON)
      {
         bool right = overlay_editor_stick_right(index);
         if (n == OVERLAY_GRIP_OFF)
            return "Off";
         if (n == OVERLAY_GRIP_SHOULDER)
            return right ? "R" : "L";
         return right ? "R2" : "L2";
      }
      if (prop == OVERLAY_EDIT_STICK_GATE)
      {
         static const char *const gates[] = {
            "Square", "Circle", "Octagon", "4-Way", "8-Way"
         };
         return gates[n];
      }
      if (prop == OVERLAY_EDIT_STICK_SPRING && !n)
         return "Off";
      if (prop == OVERLAY_EDIT_STICK_FLOATING ||
            prop == OVERLAY_EDIT_STICK_REACTIVE || prop == OVERLAY_EDIT_STICK_HAPTICS)
         return n ? "On" : "Off";
      snprintf(buf, size, "%d%%", n);
      return buf;
   }
   if (prop == OVERLAY_EDIT_TRACK_LIGHT)
      return overlay_editor_track_light(index) ? "On" : "Off";
   if (prop == OVERLAY_EDIT_TRACK_WIDTH)
   {
      float scale = editor_scale(overlay_editor_group_parent(index), editor_track_scale(index));
      snprintf(buf, size, "%.0f%%", scale * 100.0f);
      return buf;
   }
   if (prop == OVERLAY_EDIT_ANALOG_OUTPUT)
   {
      const char *desc = editor_desc(index, "");
      if (!strncmp(desc, "analog_l2,", 10)) return "L2";
      if (!strncmp(desc, "analog_r2,", 10)) return "R2";
      if (!*editor_desc(index, "_axis"))
         return !strncmp(desc, "analog_left,", 12) ? "Left X/Y" : "Right X/Y";
      return !strncmp(desc, "analog_left,", 12) ? "Left X" : "Right X";
   }
   if (prop == OVERLAY_EDIT_TURN_LIMIT)
   {
      snprintf(buf, size, "%s deg", editor_desc(index, "_rotation_range"));
      return buf;
   }
   if (prop == OVERLAY_EDIT_HOLD_POSITION)
      return overlay_editor_holds_position(index) ? "On" : "Off";
   if (prop == OVERLAY_EDIT_DEPTH || prop == OVERLAY_EDIT_SLIDE ||
         prop == OVERLAY_EDIT_DETENT || prop == OVERLAY_EDIT_DIGITAL_THRESHOLD)
   {
      const char *value = editor_desc(index, prop == OVERLAY_EDIT_DEPTH ?
            "_press_depth" : prop == OVERLAY_EDIT_DIGITAL_THRESHOLD ?
            "_digital_threshold" : "_travel_threshold");
      if (!*value || !strcmp(value, "0"))
         return "off";
      snprintf(buf, size, "%s%%", value);
      return buf;
   }
   if (prop == OVERLAY_EDIT_EFFECT_SPEED)
   {
      snprintf(buf, size, "%u%%", overlay_v2_effect_speed(editor_desc(index, "_effect_speed")));
      return buf;
   }
   if (prop == OVERLAY_EDIT_PULSE)
   {
      const char *mode = editor_desc(index, "_anim_trigger");
      return !strcmp(mode, "rainbow") ? "Rainbow" : !strcmp(mode, "pulse") ? "Pulse" : "Off";
   }
   if (prop == OVERLAY_EDIT_LED)
      return editor_desc(index, "_led");
   if (prop == OVERLAY_EDIT_LED_COLOR || prop == OVERLAY_EDIT_LED_OPACITY || prop == OVERLAY_EDIT_OPACITY)
   {
      struct overlay_v2_style style;
      if (!editor_style(index, &style))
         return "";
      if (prop == OVERLAY_EDIT_LED_COLOR)
         snprintf(buf, size, "#%06lx", (unsigned long)(style.fill >> 8));
      else
         snprintf(buf, size, "%u%%", (unsigned)(((style.fill & 255) * 100 + 127) / 255));
      return buf;
   }
   if (prop == OVERLAY_EDIT_DISPLAY)
   {
      const char *s;
      snprintf(key, sizeof(key), "overlay%u_display", editor_page);
      s = editor_field(key);
      return *s ? s : "auto";
   }
   if (prop >= OVERLAY_EDIT_ANIM_TRIGGER && prop <= OVERLAY_EDIT_ANIM_OPACITY)
   {
      unsigned mode, ms;
      float scale, opacity;
      overlay_editor_animation(index, &mode, &ms, &scale, &opacity);
      if (prop == OVERLAY_EDIT_ANIM_TRIGGER)
         return mode == 2 && !strcmp(editor_desc(index, "_anim_trigger"), "pulse")
               ? "pulse" : editor_triggers[mode];
      if (prop == OVERLAY_EDIT_ANIM_MS)
         snprintf(buf, size, "%u ms", ms);
      else
         snprintf(buf, size, "%.0f%%", 100.0 *
               (prop == OVERLAY_EDIT_ANIM_SCALE ? scale : opacity));
      return buf;
   }
   if (prop == OVERLAY_EDIT_HIT_WIDTH || prop == OVERLAY_EDIT_HIT_HEIGHT)
   {
      w = h = 0;
      overlay_editor_hitbox(index, &x, &y, &w, &h);
      snprintf(buf, size, "%.1f%%", 200.0 * (prop == OVERLAY_EDIT_HIT_WIDTH ? w : h));
      return buf;
   }
   if (prop == OVERLAY_EDIT_BINDING)
   {
      const char *desc = editor_desc(index, "");
      snprintf(buf, size, "%.*s", (int)strcspn(desc, ","), desc);
      return buf;
   }
   if (prop == OVERLAY_EDIT_SHAPE || prop == OVERLAY_EDIT_FILL
         || prop == OVERLAY_EDIT_GLOSS || prop == OVERLAY_EDIT_ILLUMINATION
         || prop == OVERLAY_EDIT_FINISH || prop == OVERLAY_EDIT_RADIUS || prop == OVERLAY_EDIT_GRADIENT
         || prop == OVERLAY_EDIT_GRADIENT_STRENGTH
         || prop == OVERLAY_EDIT_STROKE || prop == OVERLAY_EDIT_STROKE_WIDTH)
   {
      struct overlay_v2_style style;
      if (!editor_style(index, &style))
         return prop == OVERLAY_EDIT_SHAPE ? overlay_editor_art(index) : "";
      if (prop == OVERLAY_EDIT_SHAPE)
         strlcpy(buf, style.kind, size);
      else if (prop == OVERLAY_EDIT_FINISH)
         return input_overlay_v2_finish_name(style.finish);
      else if (prop == OVERLAY_EDIT_GRADIENT)
      {
         return input_overlay_v2_gradient_name(style.gradient);
      }
      else if (prop == OVERLAY_EDIT_GLOSS || prop == OVERLAY_EDIT_ILLUMINATION)
         snprintf(buf, size, "%u%%", (unsigned)(prop == OVERLAY_EDIT_GLOSS ?
               style.gloss : style.illumination));
      else if (prop == OVERLAY_EDIT_GRADIENT_STRENGTH)
         snprintf(buf, size, "%u%%", (unsigned)style.strength);
      else if (prop == OVERLAY_EDIT_RADIUS)
         snprintf(buf, size, "%u%%", style.radius);
      else if (prop == OVERLAY_EDIT_STROKE_WIDTH)
         snprintf(buf, size, "%u%%", style.width);
      else
         snprintf(buf, size, "#%08lx", (unsigned long)(prop == OVERLAY_EDIT_FILL
                  ? style.fill : style.stroke));
      return buf;
   }
   if (!overlay_editor_bounds(index, true, &x, &y, &w, &h))
      return "";
   snprintf(buf, size, "%.1f%%", 100.0 *
         (prop == OVERLAY_EDIT_X ? x : prop == OVERLAY_EDIT_Y ? y :
          prop == OVERLAY_EDIT_WIDTH ? 2 * w : 2 * h));
   return buf;
}

bool overlay_editor_adjust(unsigned index, enum overlay_editor_property prop, int delta)
{
   bool at_limit;
   return overlay_editor_adjust_step(index, prop, delta, &at_limit);
}

bool overlay_editor_adjust_effect(unsigned index, const bool *marked, unsigned count,
      enum overlay_editor_property prop, int delta, bool *at_limit, bool *modified)
{
   const char *suffix, *value;
   char key[64], number[8];
   unsigned i, speed = 0;
   bool changed = false;
   *at_limit = false;
   if (!editor_doc || editor_saving ||
         (prop != OVERLAY_EDIT_EFFECT_SPEED && prop != OVERLAY_EDIT_PULSE) ||
         !overlay_editor_can_adjust(index, prop))
      return false;
   if (marked)
   {
      if (count != overlay_editor_count() || index >= count || !marked[index])
         return false;
      for (i = 0; i < count; i++)
         if (i != index && marked[i] && !overlay_editor_can_adjust(i, prop))
            return false;
   }

   /* Step from the active button and write one common value, even
    * when the original selection contains different presets. */
   if (prop == OVERLAY_EDIT_EFFECT_SPEED)
   {
      suffix = "_effect_speed";
      speed = overlay_v2_effect_speed(editor_desc(index, suffix));
      /* Other selected buttons may still need to reach the limit. */
      if (delta < 0 ? speed > 25 : speed < 200)
         speed = (delta < 0 ? (speed - 1) / 25 : speed / 25 + 1) * 25;
      else if (!marked)
      {
         *at_limit = true;
         return false;
      }
      snprintf(number, sizeof(number), "%u", speed);
      value = speed == 100 ? NULL : number;
   }
   else
   {
      const char *mode;
      suffix = "_anim_trigger";
      mode = editor_desc(index, suffix);
      if (!strcmp(mode, "pulse"))
         value = delta < 0 ? "off" : "rainbow";
      else if (!strcmp(mode, "rainbow"))
         value = delta < 0 ? "pulse" : "off";
      else
         value = delta < 0 ? "rainbow" : "pulse";
   }
   for (i = marked ? 0 : index; i < (marked ? count : index + 1); i++)
   {
      if (marked && !marked[i])
         continue;
      editor_key(key, sizeof(key), i, suffix);
      if (marked)
      {
         const char *current = editor_field(key);
         /* An omitted trigger means Off and an omitted rate means 100%. */
         bool matches = speed ? overlay_v2_effect_speed(current) == speed
               : !strcmp(*current ? current : "off", value);
         if (modified)
            modified[i] = !matches;
         if (matches)
            continue;
      }
      if (!changed)
         editor_start_change();
      if (!editor_set(key, value))
         return false;
      changed = true;
      if (!marked && modified)
         modified[i] = true;
   }
   *at_limit = !changed;
   return changed;
}

static bool editor_update_dial(unsigned index, unsigned sweep, unsigned steps)
{
   unsigned ring = overlay_editor_group_parent(index);
   struct overlay_v2_style style;
   char ref[96];
   if (ring == index || strncmp(editor_desc(ring, ""), "nul,", 4) ||
         !editor_style(ring, &style) || strncmp(style.kind, "dial-", 5))
      return true;
   snprintf(style.kind, sizeof(style.kind), "dial-%u-%u", sweep, steps ? steps : 12);
   if (!input_overlay_v2_style_format(&style, ref, sizeof(ref)))
   {
      editor_clear_changes(&editor_previous, true);
      return false;
   }
   return editor_add_field(ring, "_overlay", ref);
}

bool overlay_editor_adjust_step(unsigned index, enum overlay_editor_property prop,
      int delta, bool *at_limit)
{
   char key[64];
   float x, y, w, h;
   float step = delta < 0 ? -OVERLAY_EDITOR_ADJUST_STEP : OVERLAY_EDITOR_ADJUST_STEP;
   unsigned i;
   *at_limit = false;
   if (!editor_doc || editor_saving)
      return false;
   if (prop == OVERLAY_EDIT_DISPLAY)
   {
      static const char *const displays[] = {"auto", "secondary", "primary"};
      const char *current;
      unsigned d;
      snprintf(key, sizeof(key), "overlay%u_display", editor_page);
      current = editor_field(key);
      d = !strcmp(current, "secondary") ? 1 : !strcmp(current, "primary") ? 2 : 0;
      editor_start_change();
      return editor_set(key, displays[(d + (delta < 0 ? 2 : 1)) % 3]);
   }
   if (!overlay_editor_bounds(index, true, &x, &y, &w, &h))
      return false;
   switch (prop)
   {
      case OVERLAY_EDIT_STICK_DEADZONE:
      case OVERLAY_EDIT_STICK_SENSITIVITY:
      case OVERLAY_EDIT_STICK_TRAVEL:
      case OVERLAY_EDIT_STICK_SPRING:
      case OVERLAY_EDIT_STICK_DAMPING:
      case OVERLAY_EDIT_STICK_REACTIVE:
      case OVERLAY_EDIT_GRIP_BUTTON:
      case OVERLAY_EDIT_STICK_HAPTICS:
      case OVERLAY_EDIT_STICK_GATE:
      case OVERLAY_EDIT_STICK_FLOATING:
      {
         unsigned field = prop - OVERLAY_EDIT_STICK_DEADZONE;
         char value[16];
         int old, next;
         if (!overlay_editor_can_adjust(index, prop))
            return false;
         old = editor_stick_value(index, field);
         if (prop == OVERLAY_EDIT_STICK_GATE || prop == OVERLAY_EDIT_GRIP_BUTTON)
         {
            int max_value = editor_stick_fields[field].max;
            next = (old + (delta < 0 ? max_value : 1)) % (max_value + 1);
         }
         else
            next = editor_stick_fields[field].max == 1 ? !old : old + (delta < 0 ? -5 : 5);
         if (next < editor_stick_fields[field].min || next > editor_stick_fields[field].max)
         {
            *at_limit = true;
            return false;
         }
         snprintf(value, sizeof(value), "%d", next);
         editor_start_change();
         return editor_add_field(index, editor_stick_fields[field].key,
               editor_stick_fields[field].max == 1 ? (next ? "true" : "false") : value);
      }
      case OVERLAY_EDIT_TRACK_LIGHT:
         if (!overlay_editor_can_adjust(index, prop))
            return false;
         editor_start_change();
         return editor_add_field(index, "_track_light",
               overlay_editor_track_light(index) ? "false" : "true");
      case OVERLAY_EDIT_TRACK_WIDTH:
      {
         unsigned rail;
         float scale, next;
         if (!overlay_editor_can_adjust(index, prop))
            return false;
         rail = overlay_editor_group_parent(index);
         scale = editor_scale(rail, editor_track_scale(index));
         next = MAX(0.25f, MIN(4.0f, scale + (delta < 0 ? -0.25f : 0.25f)));
         if (next == scale)
         {
            *at_limit = true;
            return false;
         }
         editor_start_change();
         editor_key(key, sizeof(key), rail, editor_track_scale(index));
         return editor_set_number(key, next);
      }
      case OVERLAY_EDIT_DETENTS:
      {
         unsigned old = overlay_editor_detents(index);
         unsigned next = delta < 0 ? (old ? old - 2 : 0) : MIN(24u, old + 2);
         char value[8];
         if (!overlay_editor_can_adjust(index, prop))
            return false;
         if (old == next)
         {
            *at_limit = true;
            return false;
         }
         snprintf(value, sizeof(value), "%u", next);
         editor_start_change();
         if (!editor_add_field(index, "_detents", value))
            return false;
         return !overlay_editor_can_adjust(index, OVERLAY_EDIT_TURN_LIMIT) ||
               editor_update_dial(index, (unsigned)strtoul(editor_desc(index, "_rotation_range"), NULL, 10), next);
      }
      case OVERLAY_EDIT_ANALOG_OUTPUT:
      case OVERLAY_EDIT_HOLD_POSITION:
      case OVERLAY_EDIT_TURN_LIMIT:
      {
         if (!overlay_editor_can_adjust(index, prop))
            return false;
         if (prop == OVERLAY_EDIT_TURN_LIMIT)
         {
            char value[16];
            int old = (int)MIN(360ul, strtoul(editor_desc(index, "_rotation_range"), NULL, 10));
            int next = MAX(5, MIN(360, old + (delta < 0 ? -5 : 5)));
            if (next == old)
            {
               *at_limit = true;
               return false;
            }
            snprintf(value, sizeof(value), "%d", next);
            editor_start_change();
            return editor_add_field(index, "_rotation_range", value) &&
                  editor_update_dial(index, next, overlay_editor_detents(index));
         }
         editor_start_change();
         if (prop == OVERLAY_EDIT_HOLD_POSITION)
            return editor_add_field(index, "_hold_position",
                  editor_enabled(index, "_hold_position") ? "false" : "true");
         {
            const char *desc = editor_desc(index, "");
            return editor_set_binding(index,
                  !strncmp(desc, "analog_left,", 12) ? "analog_right" :
                  !strncmp(desc, "analog_right,", 13) ? "analog_left" :
                  !strncmp(desc, "analog_l2,", 10) ? "analog_r2" : "analog_l2");
         }
      }
      case OVERLAY_EDIT_DEPTH:
      case OVERLAY_EDIT_SLIDE:
      case OVERLAY_EDIT_DETENT:
      case OVERLAY_EDIT_DIGITAL_THRESHOLD:
      {
         bool depth = prop == OVERLAY_EDIT_DEPTH;
         bool digital = prop == OVERLAY_EDIT_DIGITAL_THRESHOLD;
         int limit = depth ? 30 : digital ? 100 : 90;
         const char *suffix = depth ? "_press_depth" :
               digital ? "_digital_threshold" : "_travel_threshold";
         int v;
         char number[12];
         if (!overlay_editor_can_adjust(index, prop))
            return false;
         editor_key(key, sizeof(key), index, suffix);
         v = atoi(editor_field(key));
         if (depth)
            v = delta < 0 ? (v <= 0 ? 30 : v - 5) : (v >= 30 ? 0 : v + 5);
         else
            v = delta < 0 ? (v <= 0 ? limit : v <= 20 ? 0 : v - 10)
                          : (v <= 0 ? 20 : v >= limit ? 0 : v + 10);
         /* Hand-authored values need not fall on a menu step. */
         if (v > limit || (!depth && v < 20))
            v = 0;
         snprintf(number, sizeof(number), "%d", v);
         editor_start_change();
         return editor_set(key, v > 0 ? number : NULL);
      }
      case OVERLAY_EDIT_ANIM_TRIGGER:
      case OVERLAY_EDIT_ANIM_MS:
      case OVERLAY_EDIT_ANIM_SCALE:
      case OVERLAY_EDIT_ANIM_OPACITY:
         return editor_adjust_animation(index, prop, delta);
      case OVERLAY_EDIT_HIT_WIDTH:
      case OVERLAY_EDIT_HIT_HEIGHT:
         return editor_adjust_hit(index, prop == OVERLAY_EDIT_HIT_WIDTH, delta);
      case OVERLAY_EDIT_X: return overlay_editor_place(index, x + step, y);
      case OVERLAY_EDIT_Y: return overlay_editor_place(index, x, y + step);
      case OVERLAY_EDIT_WIDTH: return overlay_editor_resize(index, w + step * 0.5f, h);
      case OVERLAY_EDIT_HEIGHT: return overlay_editor_resize(index, w, h + step * 0.5f);
      case OVERLAY_EDIT_LED:
      {
         unsigned led = editor_led(index);
         char number[12];
         if (!led)
            return false;
         led = (led - 1 + (delta < 0 ? MAX_LEDS - 1 : 1)) % MAX_LEDS + 1;
         snprintf(number, sizeof(number), "%u", led);
         editor_key(key, sizeof(key), index, "_led");
         editor_start_change();
         return editor_set(key, number);
      }
      case OVERLAY_EDIT_EFFECT_SPEED:
      case OVERLAY_EDIT_PULSE:
         return overlay_editor_adjust_effect(index, NULL, 0, prop, delta, at_limit, NULL);
      case OVERLAY_EDIT_SHAPE:
      case OVERLAY_EDIT_LED_COLOR:
      case OVERLAY_EDIT_LED_OPACITY:
      case OVERLAY_EDIT_OPACITY:
      case OVERLAY_EDIT_FILL:
      case OVERLAY_EDIT_STROKE:
      case OVERLAY_EDIT_FINISH:
      case OVERLAY_EDIT_GLOSS:
      case OVERLAY_EDIT_ILLUMINATION:
      case OVERLAY_EDIT_GRADIENT_STRENGTH:
      case OVERLAY_EDIT_GRADIENT:
      case OVERLAY_EDIT_RADIUS:
      case OVERLAY_EDIT_STROKE_WIDTH:
         return editor_adjust_style(index, prop, delta < 0 ? -1 : 1, at_limit);
      case OVERLAY_EDIT_BINDING:
      {
         const char *desc = editor_desc(index, "");
         size_t len = strcspn(desc, ",");
         unsigned n = ARRAY_SIZE(editor_bindings);
         i = editor_binding_index(desc, len);
         editor_start_change();
         if (i == n)
            i = delta < 0 ? n - 1 : 0;
         else
            i = (i + (delta < 0 ? n - 1 : 1)) % n;
         return editor_set_binding(index, editor_bindings[i]);
      }
      default: return false;
   }
}

static void editor_activate(const char *path, bool remote)
{
#ifdef HAVE_REMOTE_RETROPAD
   if (remote)
   {
      config_set_remote_overlay_path(path);
      return;
   }
#endif
   config_set_overlay_path(path);
   retroarch_override_setting_set(RARCH_OVERRIDE_SETTING_OVERLAY_PRESET, NULL);
   input_overlay_reload_preset();
}

bool overlay_editor_reset(void)
{
   config_file_t *defaults;
   if (editor_saving || editor_reading || !(defaults = overlay_v2_builtin_config()))
      return false;
   overlay_editor_close();
   editor_doc = defaults;
   config_get_uint(editor_doc, "overlays", &editor_pages);
   if (editor_draft)
   {
      strlcpy(editor_origin, editor_target, sizeof(editor_origin));
      return true;
   }
   editor_target[0] = 0;
   strlcpy(editor_origin, OVERLAY_V2_BUILTIN_PATH, sizeof(editor_origin));
   editor_activate(editor_origin, editor_remote);
   return true;
}

/* The save handler owns the document until completion. Existing preset
 * images and include paths stay relative to the same parent as the source. */
static void editor_write(retro_task_t *task)
{
   struct overlay_editor_write *save = (struct overlay_editor_write*)task->state;
   char *dir = (char*)malloc(PATH_MAX_LENGTH);
   bool ok = false;
   if (dir && !(task_get_flags(task) & RETRO_TASK_FLG_CANCELLED))
   {
      fill_pathname_basedir(dir, save->path, PATH_MAX_LENGTH);
      if (path_is_directory(dir) || path_mkdir(dir))
      {
         /* A copy goes to a name that is known to be free */
         int there = save->copy ? path_presence(save->path) : 0;
         if (there > 0)
         {
            unsigned serial;
            size_t base = strlen(save->path) - 4;
            if (base + 14 < sizeof(save->path))
               for (serial = 2; serial < 10000; serial++)
               {
                  snprintf(save->path + base, sizeof(save->path) - base,
                        "-%u.cfg", serial);
                  if ((there = path_presence(save->path)) <= 0)
                     break;
               }
         }
         if (!there)
         {
#ifdef HAVE_RPNG
            if (editor_write_assets(save->doc, dir))
#endif
               ok = config_file_write_synced(save->doc, save->path, false);
         }
      }
   }
   free(dir);
   if (ok)
      save->registered = editor_record_layout(save->library, save->path);
   save->written = ok;
   if (!ok)
      task_set_error(task, strdup("Could not save overlay preset"));
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

static void editor_written(retro_task_t *task, void *data, void *user_data,
      const char *error)
{
   struct overlay_editor_write *save = (struct overlay_editor_write*)task->state;
   editor_saving = false;
   editor_doc = save->doc;
   if (save->written && !error && !(task_get_flags(task) & RETRO_TASK_FLG_CANCELLED))
   {
      editor_clear_changes(&editor_previous, false);
      editor_clear_changes(&editor_original, false);
      editor_page_forget(&editor_page_alt);
      editor_page_forget(&editor_page_original);
      editor_clear_changes(&editor_redo, false);
#ifdef HAVE_RPNG
      editor_release_assets(NULL);
#endif
      strlcpy(editor_origin, save->path, sizeof(editor_origin));
      if (*editor_target)
         strlcpy(editor_target, save->path, sizeof(editor_target));
      editor_draft = false;
#ifdef HAVE_MENU
      {
         char message[PATH_MAX_LENGTH + 128];
         snprintf(message, sizeof(message), msg_hash_to_str(save->registered
               ? MSG_OVERLAY_EDIT_SAVED : MSG_OVERLAY_EDIT_UNLISTED),
               path_basename(save->path));
         runloop_msg_queue_push(message, strlen(message), 1,
               save->registered ? 180 : 300, true, NULL, MESSAGE_QUEUE_ICON_DEFAULT,
               save->registered ? MESSAGE_QUEUE_CATEGORY_INFO : MESSAGE_QUEUE_CATEGORY_WARNING);
      }
#endif
      if (overlay_editor_path_equal(editor_selection_path(save->remote), save->selection))
      {
         /* Editing a scoped layout must not replace the global default. */
         if (!save->remote && input_overlay_assigned())
            input_overlay_reload_preset();
         else
            editor_activate(editor_origin, save->remote);
      }
   }
#ifdef HAVE_MENU
   else if (!(task_get_flags(task) & RETRO_TASK_FLG_CANCELLED))
   {
      char message[PATH_MAX_LENGTH + 128];
      snprintf(message, sizeof(message), "%s: %s", msg_hash_to_str(MSG_FAILED_TO_SAVE),
            path_basename(save->path));
      runloop_msg_queue_push(message, strlen(message), 1, 300, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
   }
   menu_driver_request_entries_refresh();
#endif
   free(save->selection);
   free(save);
}

/* A key taken away comes back with the file it was included from. Then
 * the preset is written whole, without its includes. */
static bool editor_detach_includes(void)
{
   const struct overlay_editor_change *change;
   const struct config_entry_list *entry;
   config_file_t *doc;

   if (!editor_doc->includes)
      return true;
   for (change = editor_original; change; change = change->next)
      if (change->value && !config_get_entry(editor_doc, change->key))
         break;
   if (!change)
      return true;
   if (!(doc = config_file_new_alloc()))
      return false;
   for (entry = editor_doc->entries; entry; entry = entry->next)
   {
      const struct config_entry_list *set;
      /* The first of a key counts */
      if (     !entry->key || !entry->value
            || config_get_entry(editor_doc, entry->key) != entry)
         continue;
      config_set_string(doc, entry->key, entry->value);
      if (     !(set = config_get_entry(doc, entry->key))
            || strcmp(set->value, entry->value))
      {
         config_file_free(doc);
         return false;
      }
   }
   config_file_free(editor_doc);
   editor_doc = doc;
   return true;
}

static bool editor_named_path(char *path, const char *name)
{
   size_t base = fill_pathname_basedir(path, path, PATH_MAX_LENGTH);
   size_t len = strlen(name);
   size_t i;
   if (len >= 4 && !strcasecmp(name + len - 4, ".cfg"))
      len -= 4;
   /* Keep artwork references relative to the original directory.
    * Accept a filename stem only, never a path. */
   for (i = 0; i < len; i++)
      if ((unsigned char)name[i] < 32 || strchr("/\\:*?\"<>|", name[i]))
         break;
   if (!len || i != len || name[0] == '.' || name[0] == ' '
         || name[len - 1] == '.' || name[len - 1] == ' '
         || base + len + 5 > PATH_MAX_LENGTH)
   {
      return false;
   }
   memcpy(path + base, name, len);
   memcpy(path + base + len, ".cfg", 5);
   return true;
}

bool overlay_editor_use(const char *path, bool remote)
{
   if (editor_reading || editor_saving || !path || !path_is_valid(path))
      return false;
   editor_activate(path, remote);
   return true;
}

bool overlay_editor_manage(const char *path, const char *new_name)
{
   char dest[PATH_MAX_LENGTH], library[PATH_MAX_LENGTH];
   struct string_list *layouts;
   size_t i;
   bool found = false;
   const char *assigned;
   bool reload;
   if (editor_reading || editor_saving || !path || strlen(path) >= sizeof(dest)
         || !editor_data_path(library, sizeof(library), EDITOR_LIBRARY)
         || !(layouts = editor_read_library(library)))
      return false;
   for (i = 0; i < layouts->size; i++)
      if (overlay_editor_path_equal(layouts->elems[i].data, path))
         found = true;
   string_list_free(layouts);
   if (!found)
      return false;
   assigned = input_overlay_assigned();
   reload = assigned && overlay_editor_path_equal(assigned, path);
   if (new_name)
   {
      strlcpy(dest, path, sizeof(dest));
      if (!editor_named_path(dest, new_name) || path_presence(dest) != 0
            || filestream_rename(path, dest) != 0)
         return false;
   }
   else if (filestream_delete(path) != 0)
      return false;
   /* Rebuild after removal, before another file can reuse the old name. */
   editor_record_layout(library, new_name ? dest : NULL);
   overlay_assignment_move(path, new_name ? dest : NULL);
   if (overlay_editor_path_equal(editor_origin, path))
      overlay_editor_close();
   if (overlay_editor_path_equal(config_overlay_path(), path))
      editor_activate(new_name ? dest : OVERLAY_V2_BUILTIN_PATH, false);
   else if (reload)
      input_overlay_reload_preset();
#ifdef HAVE_REMOTE_RETROPAD
   if (overlay_editor_path_equal(config_remote_overlay_path(), path))
      editor_activate(new_name ? dest : "", true);
#endif
   return true;
}

static bool editor_queue_save(bool copy, const char *name)
{
   struct overlay_editor_write *save;
   const struct overlay_builtin_pad *pad;
   retro_task_t *task;
   if (!editor_doc || editor_saving
         || !(save = (struct overlay_editor_write*)calloc(1, sizeof(*save))))
      return false;
   /* A remote preset can start from the gameplay file. Never overwrite it. */
   save->remote = editor_remote;
   if (editor_remote && overlay_editor_path_equal(editor_origin, config_overlay_path()))
      copy = true;
   if ((pad = overlay_builtin_find(!strcmp(editor_origin, "builtin:blank")
               ? OVERLAY_V2_BUILTIN_PATH : editor_origin)))
   {
      const char *filename = pad->filename;
      const char *dir = config_overlay_directory();
      if (!*dir)
         fill_pathname_resolve_relative(save->path,
               path_get(RARCH_PATH_CONFIG), filename, sizeof(save->path));
      else
         fill_pathname_join_special(save->path, dir,
               filename, sizeof(save->path));
      copy = true;
   }
   else if (copy)
   {
      size_t len = strlen(editor_origin);
      if (len + 12 < sizeof(save->path))
         snprintf(save->path, sizeof(save->path), "%.*s-copy.cfg",
               (int)(len > 4 ? len - 4 : len), editor_origin);
   }
   else
      strlcpy(save->path, editor_origin, sizeof(save->path));
   if (name && *save->path)
   {
      if (!editor_named_path(save->path, name))
      {
         free(save);
         return false;
      }
   }
   editor_data_path(save->library, sizeof(save->library), EDITOR_LIBRARY);
   save->selection = strdup(editor_selection_path(save->remote));
   if (!save->selection || !*save->path || !editor_detach_includes() || !(task = task_init()))
   {
      free(save->selection);
      free(save);
      return false;
   }
   editor_doc->flags |= CONF_FILE_FLG_MODIFIED;
   save->doc = editor_doc;
   save->copy = copy;
   editor_doc = NULL;
   editor_saving = true;
   task->state = save;
   task->handler = editor_write;
   task->callback = editor_written;
   task_queue_push(task);
   return true;
}

bool overlay_editor_save(void)
{
   return !editor_draft && editor_queue_save(false, NULL);
}

bool overlay_editor_save_copy(void)
{
   return editor_queue_save(true, NULL);
}

bool overlay_editor_save_as(const char *name)
{
   return name && editor_queue_save(true, name);
}
