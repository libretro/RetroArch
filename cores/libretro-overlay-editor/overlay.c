#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "overlay.h"

#include <ctype.h>
#include <errno.h>
#include <float.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

#include <formats/image.h>
#include <formats/rpng.h>

#define OVERLAY_EDITOR_PATH_LIMIT 4096
#define OVERLAY_EDITOR_LINE_LIMIT 8192
#define OVERLAY_EDITOR_MAX_LAYOUTS 256
#define OVERLAY_EDITOR_MAX_DESCS 4096

struct overlay_editor_entry
{
   char *key, *value;
   struct overlay_editor_entry *next;
};

static void overlay_editor_set_error(char *error, size_t size, const char *fmt, ...)
{
   va_list args;
   va_start(args, fmt);
   vsnprintf(error, size, fmt, args);
   va_end(args);
}

static char *overlay_editor_copy_string(const char *s)
{
   size_t n = strlen(s) + 1;
   char *copy = (char*)malloc(n);
   if (copy)
      memcpy(copy, s, n);
   return copy;
}

static char *overlay_editor_trim(char *s)
{
   char *end;
   while (isspace((unsigned char)*s))
      s++;
   end = s + strlen(s);
   while (end > s && isspace((unsigned char)end[-1]))
      *--end = '\0';
   return s;
}

static bool overlay_editor_resolve_path(char *out, size_t size, const char *base, const char *path)
{
   const char *slash = strrchr(base, '/');
   const char *backslash = strrchr(base, '\\');
   int n;
   if (!slash || (backslash && backslash > slash))
      slash = backslash;
   if (path[0] == '/' || path[0] == '\\' ||
         (isalpha((unsigned char)path[0]) && path[1] == ':'))
      n = snprintf(out, size, "%s", path);
   else
      n = snprintf(out, size, "%.*s%s", slash ? (int)(slash - base + 1) : 0,
            base, path);
   return n >= 0 && (size_t)n < size;
}

static void overlay_editor_free_entries(struct overlay_editor_entry *entries)
{
   while (entries)
   {
      struct overlay_editor_entry *next = entries->next;
      free(entries->key);
      free(entries->value);
      free(entries);
      entries = next;
   }
}

static const char *overlay_editor_get_value(const struct overlay_editor_entry *entries, const char *key)
{
   for (; entries; entries = entries->next)
      if (!strcmp(entries->key, key))
         return entries->value;
   return NULL;
}

static bool overlay_editor_read_config(struct overlay_editor_entry **entries, const char *path, unsigned depth,
      char *error, size_t error_size)
{
   FILE *fp;
   char *line;
   char *include_path;
   unsigned lineno = 0;
   bool ok = false;
   if (depth > 16)
   {
      overlay_editor_set_error(error, error_size, "Too many nested config includes: %s", path);
      return false;
   }
   line = (char*)malloc(OVERLAY_EDITOR_LINE_LIMIT + OVERLAY_EDITOR_PATH_LIMIT);
   if (!line)
   {
      overlay_editor_set_error(error, error_size, "Out of memory reading %s", path);
      return false;
   }
   include_path = line + OVERLAY_EDITOR_LINE_LIMIT;
   fp = fopen(path, "rb");
   if (!fp)
   {
      overlay_editor_set_error(error, error_size, "Cannot open config %s: %s", path, strerror(errno));
      free(line);
      return false;
   }
   while (fgets(line, OVERLAY_EDITOR_LINE_LIMIT, fp))
   {
      char *key, *value, *eq, *end;
      struct overlay_editor_entry *entry;
      lineno++;
      if (!strchr(line, '\n') && !feof(fp))
      {
         overlay_editor_set_error(error, error_size, "%s:%u: line too long", path, lineno);
         goto done;
      }
      key = overlay_editor_trim(line);
      if (!*key || *key == ';')
         continue;
      if (*key == '#')
      {
         if (!strncmp(key, "#include", 8) && isspace((unsigned char)key[8]))
         {
            value = overlay_editor_trim(key + 8);
            if (*value != '"' || !(end = strchr(value + 1, '"')))
            {
               overlay_editor_set_error(error, error_size, "%s:%u: invalid include", path, lineno);
               goto done;
            }
            *end = '\0';
            if (!overlay_editor_resolve_path(include_path, OVERLAY_EDITOR_PATH_LIMIT, path, value + 1))
            {
               overlay_editor_set_error(error, error_size, "%s:%u: include path too long", path, lineno);
               goto done;
            }
            if (!overlay_editor_read_config(entries, include_path, depth + 1, error, error_size))
            {
               goto done;
            }
         }
         continue;
      }
      eq = strchr(key, '=');
      if (!eq)
      {
         overlay_editor_set_error(error, error_size, "%s:%u: expected key = value", path, lineno);
         goto done;
      }
      *eq = '\0';
      key = overlay_editor_trim(key);
      value = overlay_editor_trim(eq + 1);
      if (*value == '"')
      {
         value++;
         end = strchr(value, '"');
         if (!end)
         {
            overlay_editor_set_error(error, error_size, "%s:%u: unterminated value", path, lineno);
            goto done;
         }
         *end = '\0';
      }
      else
      {
         end = strchr(value, '#');
         if (end)
            *end = '\0';
         value = overlay_editor_trim(value);
      }
      entry = (struct overlay_editor_entry*)calloc(1, sizeof(*entry));
      if (!entry || !(entry->key = overlay_editor_copy_string(key)) ||
            !(entry->value = overlay_editor_copy_string(value)))
      {
         if (entry)
         {
            free(entry->key);
            free(entry->value);
            free(entry);
         }
         overlay_editor_set_error(error, error_size, "Out of memory reading %s", path);
         goto done;
      }
      entry->next = *entries;
      *entries = entry;
   }
   if (ferror(fp))
   {
      overlay_editor_set_error(error, error_size, "Error reading config %s", path);
      goto done;
   }
   ok = true;
done:
   fclose(fp);
   free(line);
   return ok;
}

static bool overlay_editor_read_bytes(const char *path, char **data, size_t *size,
      char *error, size_t error_size)
{
   FILE *fp = fopen(path, "rb");
   long length;
   char *buffer;
   if (!fp)
   {
      overlay_editor_set_error(error, error_size, "Cannot open %s: %s", path, strerror(errno));
      return false;
   }
   if (fseek(fp, 0, SEEK_END) || (length = ftell(fp)) < 0 ||
         fseek(fp, 0, SEEK_SET) || (unsigned long)length >= SIZE_MAX ||
         !(buffer = (char*)malloc((size_t)length + 1)))
   {
      overlay_editor_set_error(error, error_size, "Cannot read %s", path);
      fclose(fp);
      return false;
   }
   {
      bool failed = fread(buffer, 1, (size_t)length, fp) != (size_t)length;
      if (fclose(fp))
         failed = true;
      if (failed)
      {
         free(buffer);
         overlay_editor_set_error(error, error_size, "Cannot read %s", path);
         return false;
      }
   }
   buffer[length] = '\0';
   *data = buffer;
   *size = (size_t)length;
   return true;
}

static bool overlay_editor_parse_uint(const char *s, unsigned limit, unsigned *out)
{
   char *end;
   unsigned long n;
   if (!s || !isdigit((unsigned char)*s))
      return false;
   errno = 0;
   n = strtoul(s, &end, 10);
   if (errno || *end || n > limit)
      return false;
   *out = (unsigned)n;
   return true;
}

static bool overlay_editor_parse_double(const char *s, double *out)
{
   char *end;
   if (!s || !*s)
      return false;
   errno = 0;
   *out = strtod(s, &end);
   while (isspace((unsigned char)*end))
      end++;
   return !errno && end != s && !*end && isfinite(*out);
}

static bool overlay_editor_parse_bool(const char *s, bool *out)
{
   if (!strcmp(s, "true") || !strcmp(s, "1"))
      *out = true;
   else if (!strcmp(s, "false") || !strcmp(s, "0"))
      *out = false;
   else
      return false;
   return true;
}

static bool overlay_editor_load_image(struct overlay_editor_image *image, const char *cfg,
      const char *name, char *error, size_t error_size)
{
   char *path = (char*)malloc(OVERLAY_EDITOR_PATH_LIMIT);
   FILE *fp = NULL;
   uint8_t *buffer = NULL;
   rpng_t *png = NULL;
   long length;
   int result;
   bool ok = false;
   if (!path)
   {
      overlay_editor_set_error(error, error_size, "Out of memory loading image");
      return false;
   }
   if (!overlay_editor_resolve_path(path, OVERLAY_EDITOR_PATH_LIMIT, cfg, name))
   {
      overlay_editor_set_error(error, error_size, "Image path is too long: %s", name);
      free(path);
      return false;
   }
   fp = fopen(path, "rb");
   if (!fp || fseek(fp, 0, SEEK_END) || (length = ftell(fp)) <= 0 ||
         fseek(fp, 0, SEEK_SET) || !(buffer = (uint8_t*)malloc((size_t)length)) ||
         fread(buffer, 1, (size_t)length, fp) != (size_t)length ||
         !(png = rpng_alloc()) || !rpng_set_buf_ptr(png, buffer, (size_t)length) ||
         !rpng_start(png))
      goto done;
   while (rpng_iterate_image(png)) {}
   if (!rpng_is_valid(png))
      goto done;
   do
      result = rpng_process_image(png, (void**)&image->pixels,
            (size_t)length, &image->width, &image->height, false);
   while (result == IMAGE_PROCESS_NEXT);
   ok = result == IMAGE_PROCESS_END && image->pixels && image->width && image->height;
done:
   if (!ok)
   {
      free(image->pixels);
      memset(image, 0, sizeof(*image));
      overlay_editor_set_error(error, error_size, "Cannot load PNG image: %s", path);
   }
   if (png)
      rpng_free(png);
   free(buffer);
   if (fp)
      fclose(fp);
   free(path);
   return ok;
}

static bool overlay_editor_parse_numbers(const char *value, double *numbers, unsigned count)
{
   unsigned i;
   const char *p = value;
   if (!p)
      return false;
   for (i = 0; i < count; i++)
   {
      char *end;
      while (*p == ',' || isspace((unsigned char)*p))
         p++;
      errno = 0;
      numbers[i] = strtod(p, &end);
      if (end == p || errno || !isfinite(numbers[i]))
         return false;
      p = end;
   }
   while (isspace((unsigned char)*p))
      p++;
   return !*p;
}

static bool overlay_editor_original_unchanged(const struct overlay_editor_file *file,
      char *error, size_t error_size);

void overlay_editor_file_free(struct overlay_editor_file *file)
{
   unsigned i, j;
   for (i = 0; i < file->count; i++)
   {
      struct overlay_editor_layout *layout = &file->layouts[i];
      free(layout->name);
      free(layout->background.pixels);
      for (j = 0; j < layout->count; j++)
      {
         free(layout->buttons[j].binding);
         free(layout->buttons[j].descriptor);
         free(layout->buttons[j].image.pixels);
      }
      free(layout->buttons);
   }
   free(file->layouts);
   free(file->path);
   free(file->original);
   memset(file, 0, sizeof(*file));
}

bool overlay_editor_load(struct overlay_editor_file *file, const char *path,
      char *error, size_t error_size)
{
   struct overlay_editor_entry *entries = NULL;
   struct overlay_editor_file loaded = {0};
   const char *value;
   char key[128];
   char *desc = NULL;
   unsigned i, j;
   bool ok = false;
   if (!(desc = (char*)malloc(OVERLAY_EDITOR_LINE_LIMIT)))
   {
      overlay_editor_set_error(error, error_size, "Out of memory loading overlay");
      return false;
   }
   if (!(loaded.path = overlay_editor_copy_string(path)) ||
         !overlay_editor_read_bytes(path, &loaded.original, &loaded.original_size, error, error_size))
   {
      if (!loaded.path)
         overlay_editor_set_error(error, error_size, "Out of memory loading config path");
      goto done;
   }
   if (!overlay_editor_read_config(&entries, path, 0, error, error_size))
      goto done;
   {
      struct overlay_editor_entry *reversed = NULL;
      while (entries)
      {
         struct overlay_editor_entry *next = entries->next;
         entries->next = reversed;
         reversed = entries;
         entries = next;
      }
      entries = reversed;
   }
   if (!overlay_editor_parse_uint(overlay_editor_get_value(entries, "overlays"), OVERLAY_EDITOR_MAX_LAYOUTS, &loaded.count) ||
         !loaded.count || !(loaded.layouts = (struct overlay_editor_layout*)calloc(
            loaded.count, sizeof(*loaded.layouts))))
   {
      loaded.count = 0;
      overlay_editor_set_error(error, error_size, "Invalid overlay count or out of memory");
      goto done;
   }
   for (i = 0; i < loaded.count; i++)
   {
      struct overlay_editor_layout *layout = &loaded.layouts[i];
      bool normalized = false;
      double rect[4];
      snprintf(key, sizeof(key), "overlay%u_name", i);
      value = overlay_editor_get_value(entries, key);
      layout->name = overlay_editor_copy_string(value ? value : key);
      if (!layout->name)
      {
         overlay_editor_set_error(error, error_size, "Out of memory loading %s", key);
         goto done;
      }
      layout->aspect = strstr(layout->name, "portrait") ? 9.0 / 16.0 : 16.0 / 9.0;
      snprintf(key, sizeof(key), "overlay%u_aspect_ratio", i);
      value = overlay_editor_get_value(entries, key);
      if (value && (!overlay_editor_parse_double(value, &layout->aspect) ||
               layout->aspect < FLT_MIN || layout->aspect > FLT_MAX))
      {
         overlay_editor_set_error(error, error_size, "Invalid %s", key);
         goto done;
      }
      layout->width = layout->height = 1;
      snprintf(key, sizeof(key), "overlay%u_rect", i);
      value = overlay_editor_get_value(entries, key);
      if (value)
      {
         if (!overlay_editor_parse_numbers(value, rect, 4) || rect[2] <= 0 || rect[3] <= 0)
         {
            overlay_editor_set_error(error, error_size, "Invalid %s", key);
            goto done;
         }
         layout->x = rect[0]; layout->y = rect[1];
         layout->width = rect[2]; layout->height = rect[3];
      }
      snprintf(key, sizeof(key), "overlay%u_normalized", i);
      value = overlay_editor_get_value(entries, key);
      if (value && !overlay_editor_parse_bool(value, &normalized))
      {
         overlay_editor_set_error(error, error_size, "Invalid %s", key);
         goto done;
      }
      snprintf(key, sizeof(key), "overlay%u_overlay", i);
      value = overlay_editor_get_value(entries, key);
      if (value && *value && !overlay_editor_load_image(&layout->background, path, value, error, error_size))
         goto done;
      snprintf(key, sizeof(key), "overlay%u_descs", i);
      if (!overlay_editor_parse_uint(overlay_editor_get_value(entries, key), OVERLAY_EDITOR_MAX_DESCS, &layout->count))
      {
         overlay_editor_set_error(error, error_size, "Invalid or missing %s", key);
         goto done;
      }
      if (layout->count && !(layout->buttons = (struct overlay_editor_button*)calloc(
                  layout->count, sizeof(*layout->buttons))))
      {
         layout->count = 0;
         overlay_editor_set_error(error, error_size, "Out of memory loading %s", key);
         goto done;
      }
      for (j = 0; j < layout->count; j++)
      {
         struct overlay_editor_button *button = &layout->buttons[j];
         bool desc_normalized = normalized;
         char *tokens[6], *p;
         unsigned k;
         double coords[4];
         snprintf(key, sizeof(key), "overlay%u_desc%u", i, j);
         value = overlay_editor_get_value(entries, key);
         if (!value || strlen(value) >= OVERLAY_EDITOR_LINE_LIMIT)
         {
            overlay_editor_set_error(error, error_size, "Invalid or missing %s", key);
            goto done;
         }
         button->descriptor = overlay_editor_copy_string(value);
         if (!button->descriptor)
         {
            overlay_editor_set_error(error, error_size, "Out of memory loading %s", key);
            goto done;
         }
         strcpy(desc, value);
         p = desc;
         for (k = 0; k < 6; k++)
         {
            tokens[k] = p;
            p = strchr(p, ',');
            if (k < 5 && !p)
               break;
            if (p)
               *p++ = '\0';
         }
         if (k != 6 || (strcmp(overlay_editor_trim(tokens[3]), "rect") &&
                  strcmp(overlay_editor_trim(tokens[3]), "radial")) ||
               !overlay_editor_parse_double(overlay_editor_trim(tokens[1]), &coords[0]) ||
               !overlay_editor_parse_double(overlay_editor_trim(tokens[2]), &coords[1]) ||
               !overlay_editor_parse_double(overlay_editor_trim(tokens[4]), &coords[2]) ||
               !overlay_editor_parse_double(overlay_editor_trim(tokens[5]), &coords[3]) ||
               coords[2] < 0 || coords[3] < 0)
         {
            overlay_editor_set_error(error, error_size, "Invalid %s", key);
            goto done;
         }
         button->binding = overlay_editor_copy_string(overlay_editor_trim(tokens[0]));
         if (!button->binding)
         {
            overlay_editor_set_error(error, error_size, "Out of memory loading %s", key);
            goto done;
         }
         snprintf(key, sizeof(key), "overlay%u_desc%u_normalized", i, j);
         value = overlay_editor_get_value(entries, key);
         if (value && !overlay_editor_parse_bool(value, &desc_normalized))
         {
            overlay_editor_set_error(error, error_size, "Invalid %s", key);
            goto done;
         }
         if (!desc_normalized)
         {
            if (!layout->background.width || !layout->background.height)
            {
               overlay_editor_set_error(error, error_size, "Pixel coordinates require a background image: overlay%u_desc%u", i, j);
               goto done;
            }
            coords[0] /= layout->background.width;
            coords[1] /= layout->background.height;
            coords[2] /= layout->background.width;
            coords[3] /= layout->background.height;
         }
         button->normalized = desc_normalized;
         button->x = coords[0]; button->y = coords[1];
         button->rx = coords[2]; button->ry = coords[3];
         button->hitbox = !strcmp(overlay_editor_trim(tokens[3]), "radial")
            ? OVERLAY_EDITOR_HITBOX_RADIAL : OVERLAY_EDITOR_HITBOX_RECT;
         snprintf(key, sizeof(key), "overlay%u_desc%u_overlay", i, j);
         value = overlay_editor_get_value(entries, key);
         if (value && *value && !overlay_editor_load_image(&button->image, path, value, error, error_size))
            goto done;
      }
   }
   if (!overlay_editor_original_unchanged(&loaded, error, error_size))
      goto done;
   *file = loaded;
   memset(&loaded, 0, sizeof(loaded));
   ok = true;
done:
   free(desc);
   overlay_editor_file_free(&loaded);
   overlay_editor_free_entries(entries);
   return ok;
}

static FILE *overlay_editor_open_unique(char *out, size_t size, const char *path,
      bool backup, char *error, size_t error_size)
{
   const char *slash = strrchr(path, '/');
   const char *backslash = strrchr(path, '\\');
   unsigned i;
   if (!slash || (backslash && backslash > slash))
      slash = backslash;
   for (i = 1; i <= 1000000; i++)
   {
      int n;
      FILE *fp;
#if !defined(_WIN32)
      int fd;
#endif
      if (backup)
         n = snprintf(out, size, "%.*sbackup-%s.%u",
               slash ? (int)(slash - path + 1) : 0, path,
               slash ? slash + 1 : path, i);
      else
         n = snprintf(out, size, "%s.tmp-%u", path, i);
      if (n < 0 || (size_t)n >= size)
      {
         overlay_editor_set_error(error, error_size, "Save path is too long");
         return NULL;
      }
#if defined(_WIN32)
      fp = fopen(out, "wbx");
#else
      fd = open(out, O_WRONLY | O_CREAT | O_EXCL, 0600);
      fp = NULL;
      if (fd >= 0)
      {
         fp = fdopen(fd, "wb");
         if (!fp)
         {
            close(fd);
            if (remove(out))
               overlay_editor_set_error(error, error_size, "Cannot remove temporary file %s", out);
            else
               overlay_editor_set_error(error, error_size, "Cannot open created file %s", out);
            return NULL;
         }
      }
#endif
      if (fp)
         return fp;
      if (errno != EEXIST)
      {
         overlay_editor_set_error(error, error_size, "Cannot create %s: %s", out, strerror(errno));
         return NULL;
      }
   }
   overlay_editor_set_error(error, error_size, "No available numbered %s name",
         backup ? "backup" : "temporary file");
   return NULL;
}

static bool overlay_editor_original_unchanged(const struct overlay_editor_file *file,
      char *error, size_t error_size)
{
   char *current = NULL;
   size_t size = 0;
   bool same;
   if (!overlay_editor_read_bytes(file->path, &current, &size, error, error_size))
      return false;
   same = size == file->original_size &&
      !memcmp(current, file->original, size);
   free(current);
   if (!same)
      overlay_editor_set_error(error, error_size, "Config changed on disk; reload before saving");
   return same;
}

bool overlay_editor_save(struct overlay_editor_file *file, char *error, size_t error_size)
{
   char *tmp, *backup;
   char *new_content = NULL;
   size_t new_size = 0;
   FILE *out = NULL;
   struct stat st;
   unsigned i, j;
   bool ok = false, write_failed = false;
   if (!file || !file->path || !file->original)
   {
      overlay_editor_set_error(error, error_size, "No overlay loaded");
      return false;
   }
   if (!overlay_editor_original_unchanged(file, error, error_size))
      return false;
#if !defined(_WIN32)
   if (lstat(file->path, &st) || !S_ISREG(st.st_mode))
   {
      overlay_editor_set_error(error, error_size, "Save requires a regular CFG file (not a symlink)");
      return false;
   }
#endif
   if (stat(file->path, &st))
   {
      overlay_editor_set_error(error, error_size, "Cannot stat %s: %s", file->path, strerror(errno));
      return false;
   }
   tmp = (char*)calloc(2, OVERLAY_EDITOR_PATH_LIMIT);
   if (!tmp)
   {
      overlay_editor_set_error(error, error_size, "Out of memory saving overlay");
      return false;
   }
   backup = tmp + OVERLAY_EDITOR_PATH_LIMIT;
   out = overlay_editor_open_unique(tmp, OVERLAY_EDITOR_PATH_LIMIT, file->path, false, error, error_size);
   if (!out)
   {
      free(tmp);
      return false;
   }
   for (i = 0; i < file->count && !write_failed; i++)
      for (j = 0; j < file->layouts[i].count; j++)
      {
         const struct overlay_editor_layout *layout = &file->layouts[i];
         const struct overlay_editor_button *button = &layout->buttons[j];
         const char *first, *second, *third;
         double x, y;
         char coords[128];
         int coords_len, line_len;
         if (!button->modified)
            continue;
         first = strchr(button->descriptor, ',');
         second = first ? strchr(first + 1, ',') : NULL;
         third = second ? strchr(second + 1, ',') : NULL;
         if (!first || !second || !third)
         {
            overlay_editor_set_error(error, error_size, "Invalid descriptor while saving overlay%u_desc%u", i, j);
            goto done;
         }
         x = button->x * (button->normalized ? 1 : layout->background.width);
         y = button->y * (button->normalized ? 1 : layout->background.height);
         coords_len = snprintf(coords, sizeof(coords), "%.17g,%.17g", x, y);
         line_len = snprintf(NULL, 0, "overlay%u_desc%u = \"%.*s,%s%s\"\n",
               i, j, (int)(first - button->descriptor), button->descriptor, coords, third);
         if (!isfinite(x) || !isfinite(y) || coords_len < 0 ||
               (size_t)coords_len >= sizeof(coords) || line_len < 0 ||
               line_len >= OVERLAY_EDITOR_LINE_LIMIT - 1)
         {
            overlay_editor_set_error(error, error_size, "Descriptor overlay%u_desc%u cannot be saved", i, j);
            goto done;
         }
         if (fprintf(out, "overlay%u_desc%u = \"%.*s,%s%s\"\n",
                  i, j, (int)(first - button->descriptor), button->descriptor,
                  coords, third) < 0)
         {
            overlay_editor_set_error(error, error_size, "Cannot write descriptor overlay%u_desc%u", i, j);
            goto done;
         }
      }
   if (fwrite(file->original, 1, file->original_size, out) != file->original_size)
      write_failed = true;
   if (fclose(out))
      write_failed = true;
   out = NULL;
   if (write_failed)
   {
      overlay_editor_set_error(error, error_size, "Cannot write temporary config: %s", strerror(errno));
      goto done;
   }
#if !defined(_WIN32)
   if (chmod(tmp, st.st_mode & 0777))
   {
      overlay_editor_set_error(error, error_size, "Cannot preserve config permissions: %s", strerror(errno));
      goto done;
   }
#endif
   if (!overlay_editor_read_bytes(tmp, &new_content, &new_size, error, error_size) ||
         !overlay_editor_original_unchanged(file, error, error_size))
      goto done;
   out = overlay_editor_open_unique(backup, OVERLAY_EDITOR_PATH_LIMIT, file->path, true, error, error_size);
   if (!out)
      goto done;
   write_failed = fwrite(file->original, 1, file->original_size, out) != file->original_size;
   if (fclose(out))
      write_failed = true;
   out = NULL;
   if (write_failed)
   {
      overlay_editor_set_error(error, error_size, "Cannot write backup %s", backup);
      if (remove(backup))
         overlay_editor_set_error(error, error_size, "Cannot write or remove incomplete backup %s", backup);
      goto done;
   }
#if !defined(_WIN32)
   if (chmod(backup, st.st_mode & 0777))
   {
      overlay_editor_set_error(error, error_size, "Cannot preserve backup permissions: %s", strerror(errno));
      if (remove(backup))
         overlay_editor_set_error(error, error_size, "Cannot remove incomplete backup %s", backup);
      goto done;
   }
#endif
   if (!overlay_editor_original_unchanged(file, error, error_size))
      goto done;
#if defined(_WIN32)
   if (!MoveFileExA(tmp, file->path, MOVEFILE_REPLACE_EXISTING))
#else
   if (rename(tmp, file->path))
#endif
   {
      overlay_editor_set_error(error, error_size, "Cannot replace config; backup retained at %s", backup);
      goto done;
   }
   tmp[0] = '\0';
   free(file->original);
   file->original = new_content;
   file->original_size = new_size;
   new_content = NULL;
   for (i = 0; i < file->count; i++)
      for (j = 0; j < file->layouts[i].count; j++)
         file->layouts[i].buttons[j].modified = false;
   ok = true;
done:
   if (out && fclose(out))
      overlay_editor_set_error(error, error_size, "Cannot close temporary save file");
   if (*tmp && remove(tmp))
   {
      overlay_editor_set_error(error, error_size, "Cannot remove temporary file %s", tmp);
      ok = false;
   }
   free(new_content);
   free(tmp);
   return ok;
}

static void overlay_editor_sample_image(const struct overlay_editor_image *image, double u, double v,
      unsigned rgba[4])
{
   double px = fmax(0, fmin(image->width - 1, u * image->width - 0.5));
   double py = fmax(0, fmin(image->height - 1, v * image->height - 0.5));
   unsigned x0 = (unsigned)px, y0 = (unsigned)py;
   unsigned x1 = x0 + (x0 + 1 < image->width);
   unsigned y1 = y0 + (y0 + 1 < image->height);
   double fx = px - x0, fy = py - y0;
   uint32_t samples[4];
   unsigned channel;
   samples[0] = image->pixels[(size_t)y0 * image->width + x0];
   samples[1] = image->pixels[(size_t)y0 * image->width + x1];
   samples[2] = image->pixels[(size_t)y1 * image->width + x0];
   samples[3] = image->pixels[(size_t)y1 * image->width + x1];
   for (channel = 0; channel < 4; channel++)
   {
      unsigned shift = channel * 8;
      double upper = ((samples[0] >> shift) & 255) * (1 - fx) +
         ((samples[1] >> shift) & 255) * fx;
      double lower = ((samples[2] >> shift) & 255) * (1 - fx) +
         ((samples[3] >> shift) & 255) * fx;
      rgba[channel] = (unsigned)(upper * (1 - fy) + lower * fy + 0.5);
   }
}

static bool overlay_editor_button_contains(const struct overlay_editor_button *button, double x, double y)
{
   double dx, dy;
   if (button->rx <= 0 || button->ry <= 0)
      return false;
   dx = (x - button->x) / button->rx;
   dy = (y - button->y) / button->ry;
   if (dx < -1 || dx >= 1 || dy < -1 || dy >= 1)
      return false;
   return button->hitbox == OVERLAY_EDITOR_HITBOX_RECT || dx * dx + dy * dy <= 1;
}

struct overlay_editor_button *overlay_editor_button_at(struct overlay_editor_layout *layout,
      double x, double y)
{
   unsigned i, pass;
   double local_x = (x - layout->x) / layout->width;
   double local_y = (y - layout->y) / layout->height;
   for (pass = 0; pass < 2; pass++)
   {
      i = layout->count;
      while (i--)
      {
         struct overlay_editor_button *button = &layout->buttons[i];
         double u, v;
         unsigned rgba[4];
         if (pass == 1)
         {
            if (!button->image.pixels && overlay_editor_button_contains(button, local_x, local_y))
               return button;
            continue;
         }
         if (!button->image.pixels || button->rx <= 0 || button->ry <= 0)
            continue;
         u = (local_x - (button->x - button->rx)) / (2 * button->rx);
         v = (local_y - (button->y - button->ry)) / (2 * button->ry);
         if (u < 0 || u >= 1 || v < 0 || v >= 1)
            continue;
         overlay_editor_sample_image(&button->image, u, v, rgba);
         if (rgba[3])
            return button;
      }
   }
   return NULL;
}

static void overlay_editor_draw_image(uint32_t *dst, unsigned width, unsigned height,
      const struct overlay_editor_image *image, double x, double y, double w, double h)
{
   int left, top, right, bottom, ix, iy;
   if (!image->pixels || w <= 0 || h <= 0 ||
         x >= 1 || y >= 1 || x + w <= 0 || y + h <= 0)
      return;
   left = (int)floor(fmax(0, x) * width);
   top = (int)floor(fmax(0, y) * height);
   right = (int)ceil(fmin(1, x + w) * width);
   bottom = (int)ceil(fmin(1, y + h) * height);
   for (iy = top; iy < bottom; iy++)
      for (ix = left; ix < right; ix++)
      {
         double u = ((ix + 0.5) / width - x) / w;
         double v = ((iy + 0.5) / height - y) / h;
         unsigned rgba[4];
         uint32_t old;
         unsigned alpha, r, g, b;
         if (u < 0 || u >= 1 || v < 0 || v >= 1)
            continue;
         overlay_editor_sample_image(image, u, v, rgba);
         alpha = rgba[3];
         old = dst[(size_t)iy * width + ix];
         r = (rgba[2] * alpha + ((old >> 16) & 255) * (255 - alpha) + 127) / 255;
         g = (rgba[1] * alpha + ((old >> 8) & 255) * (255 - alpha) + 127) / 255;
         b = (rgba[0] * alpha + (old & 255) * (255 - alpha) + 127) / 255;
         dst[(size_t)iy * width + ix] = (r << 16) | (g << 8) | b;
      }
}

static void overlay_editor_draw_hitbox(uint32_t *pixels, unsigned width, unsigned height,
      const struct overlay_editor_layout *layout, const struct overlay_editor_button *button)
{
   double x = layout->x + (button->x - button->rx) * layout->width;
   double y = layout->y + (button->y - button->ry) * layout->height;
   double w = 2 * button->rx * layout->width;
   double h = 2 * button->ry * layout->height;
   int left, top, right, bottom, ix, iy;
   if (w <= 0 || h <= 0 || x >= 1 || y >= 1 || x + w <= 0 || y + h <= 0)
      return;
   left = (int)floor(fmax(0, x) * width);
   top = (int)floor(fmax(0, y) * height);
   right = (int)ceil(fmin(1, x + w) * width);
   bottom = (int)ceil(fmin(1, y + h) * height);
   for (iy = top; iy < bottom; iy++)
      for (ix = left; ix < right; ix++)
      {
         double local_x = (((ix + 0.5) / width) - layout->x) / layout->width;
         double local_y = (((iy + 0.5) / height) - layout->y) / layout->height;
         uint32_t old;
         unsigned r, g, b;
         if (!overlay_editor_button_contains(button, local_x, local_y))
            continue;
         old = pixels[(size_t)iy * width + ix];
         r = (((old >> 16) & 255) * 127 + 127) / 255;
         g = (255 * 128 + ((old >> 8) & 255) * 127 + 127) / 255;
         b = ((old & 255) * 127 + 127) / 255;
         pixels[(size_t)iy * width + ix] = (r << 16) | (g << 8) | b;
      }
}

void overlay_editor_render(const struct overlay_editor_layout *layout, uint32_t *pixels,
      unsigned width, unsigned height)
{
   unsigned i;
   memset(pixels, 0, (size_t)width * height * sizeof(*pixels));
   overlay_editor_draw_image(pixels, width, height, &layout->background,
         layout->x, layout->y, layout->width, layout->height);
   for (i = 0; i < layout->count; i++)
   {
      const struct overlay_editor_button *button = &layout->buttons[i];
      overlay_editor_draw_image(pixels, width, height, &button->image,
            layout->x + (button->x - button->rx) * layout->width,
            layout->y + (button->y - button->ry) * layout->height,
            2 * button->rx * layout->width, 2 * button->ry * layout->height);
   }
   for (i = 0; i < layout->count; i++)
      if (!layout->buttons[i].image.pixels)
         overlay_editor_draw_hitbox(pixels, width, height, layout, &layout->buttons[i]);
}
