#ifndef INPUT_OVERLAY_ASSIGNMENT_H
#define INPUT_OVERLAY_ASSIGNMENT_H

#include <file/config_file.h>
#include <file/file_path.h>
#include <streams/file_stream.h>
#include "overlay_editor.h"
#include "../paths.h"
#include "../configuration.h"

/* Store rules separately from the active config and core overrides. */
static INLINE bool overlay_assignment_file(char *path)
{
   const char *config = path_get(RARCH_PATH_CONFIG);
   const char *dir = config_overlay_directory();
   static const char name[] = "RetroArch-Overlay-Assignments.cfg";
   if (config && *config && strlen(config) + sizeof(name) < PATH_MAX_LENGTH)
      fill_pathname_resolve_relative(path, config, name, PATH_MAX_LENGTH);
   else if (dir && *dir && strlen(dir) + sizeof(name) + 1 < PATH_MAX_LENGTH)
      fill_pathname_join_special(path, dir, name, PATH_MAX_LENGTH);
   else
      return false;
   return true;
}

/* Encode the full game path, including any archive member. Two ROMs
 * with the same basename in different directories stay independent. */
static INLINE char *overlay_assignment_key(unsigned scope, const char *id)
{
   static const char hex[] = "0123456789abcdef";
   char *key, *out;
   size_t len;
   if (!id || !*id || scope >= OVERLAY_ASSIGN_COUNT
         || (len = strlen(id)) > (UINT16_MAX - 3) / 2)
      return NULL;
   if (!(key = (char*)malloc(3 + 2 * len)))
      return NULL;
   key[0] = "gcs"[scope];
   key[1] = '_';
   out = key + 2;
   while (*id)
   {
      unsigned char c = (unsigned char)*id++;
#ifdef _WIN32
      if (c == '\\')
         c = '/';
#endif
      *out++ = hex[c >> 4];
      *out++ = hex[c & 15];
   }
   *out = 0;
   return key;
}

static INLINE bool overlay_assignment_commit(config_file_t *conf, const char *file)
{
   size_t len;
   char *data = config_file_dump_string(conf, false, &len);
   bool ok = data && filestream_write_file_atomic(file, data, len);
   free(data);
   return ok;
}

static INLINE bool overlay_assignment_set(unsigned scope, const char *id,
      const char *preset)
{
   char file[PATH_MAX_LENGTH];
   config_file_t *conf;
   char *key;
   bool ok = false;
   if (!overlay_assignment_file(file)
         || (preset && (!*preset || strpbrk(preset, "\"\r\n")))
         || !(key = overlay_assignment_key(scope, id)))
      return false;
   conf = path_presence(file) == 0 ? config_file_new_alloc() : config_file_new(file);
   if (conf)
   {
      if (preset)
         config_set_string(conf, key, preset);
      else
         config_unset(conf, key);
      {
         const struct config_entry_list *entry = config_get_entry(conf, key);
         if (preset ? entry && entry->value && !strcmp(entry->value, preset) : !entry)
            ok = overlay_assignment_commit(conf, file);
      }
      config_file_free(conf);
   }
   free(key);
   return ok;
}

/* A library rename may affect more than the running game. */
static INLINE void overlay_assignment_move(const char *old_path, const char *new_path)
{
   char file[PATH_MAX_LENGTH];
   config_file_t *conf;
   struct config_file_entry entry;
   bool changed = false;
   if (!overlay_assignment_file(file) || !(conf = config_file_new(file)))
      return;
   if (config_get_entry_list_head(conf, &entry))
   {
      do
      {
         if (overlay_editor_path_equal(entry.value, old_path))
         {
            if (new_path)
               config_set_string(conf, entry.key, new_path);
            else
               config_unset(conf, entry.key);
            changed = true;
         }
      } while (config_get_entry_list_next(&entry));
   }
   if (changed)
      overlay_assignment_commit(conf, file);
   config_file_free(conf);
}

#endif
