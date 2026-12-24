/* RetroArch - A frontend for libretro.
 * Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 * Copyright (C) 2011-2017 - Daniel De Matteis
 *
 * RetroArch is free software: you can redistribute it and/or modify it under the terms
 * of the GNU General Public License as published by the Free Software Found-
 * ation, either version 3 of the License, or (at your option) any later version.
 *
 * RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 * without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 * PURPOSE. See the GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with RetroArch.
 * If not, see <http://www.gnu.org/licenses/>.
 */

#include <stdint.h>
#include <boolean.h>
#include <stddef.h>
#include <string.h>

#include <file/config_file.h>
#include <file/file_path.h>
#include <lists/dir_list.h>
#include <retro_miscellaneous.h>
#include <string/stdstring.h>
#include <compat/strl.h>

#ifdef HAVE_CONFIG_H
#include "../config.h"
#endif

#include "frontend_driver.h"
#include "../defaults.h"
#include "../verbosity.h"
#include "../file_path_special.h"
#include "../retrorsx/external.h"

struct defaults g_defaults;

/*We need to set libretro to the first entry in the cores
 * directory so that it will be saved to the config file
 */
static void find_first_libretro_core(char *first_file,
   size_t size_of_first_file, const char *dir,
   const char * ext, const char *skip)
{
   size_t i;
   bool                 ret = false;
   struct string_list *list = dir_list_new(dir, ext, false, true, false, false);

   if (!list)
   {
      RARCH_ERR("Couldn't read directory."
            " Cannot infer default libretro core.\n");
      return;
   }

   RARCH_LOG("Searching for valid libretro implementation in: \"%s\".\n",
         dir);

   for (i = 0; i < list->size && !ret; i++)
   {
      char salamander_name[NAME_MAX_LENGTH] = {0};
      char fname[NAME_MAX_LENGTH]           = {0};
      const char *libretro_elem             = (const char*)list->elems[i].data;

      RARCH_LOG("Checking library: \"%s\".\n", libretro_elem);

      if (!libretro_elem)
         continue;

      fill_pathname_base(fname, libretro_elem, sizeof(fname));

      if (skip && string_is_equal(fname, skip))
         continue;
      if (retrorsx_core_is_external(fname))
         continue;

      if (!frontend_driver_get_salamander_basename(
               salamander_name, sizeof(salamander_name)))
         break;

      if (!strncmp(fname, salamander_name, sizeof(fname)))
      {
         /* Not when a core was passed over: launching salamander
          * itself would only come back here. */
         if (!skip && list->size == (i + 1))
         {
            RARCH_WARN("Entry is RetroArch Salamander itself, "
                  "but is last entry. No choice but to set it.\n");
            strlcpy(first_file, fname, size_of_first_file);
         }

         continue;
      }

      strlcpy(first_file, fname, size_of_first_file);
      RARCH_LOG("First found libretro core is: \"%s\".\n", first_file);
      ret = true;
   }

   dir_list_free(list);
}

/* Last fallback - we'll need to start the first executable file
 * we can find in the RetroArch cores directory.
 */
static void find_and_set_first_file(char *s, size_t len,
      const char *ext, const char *skip)
{

   char first_file[PATH_MAX_LENGTH] = {0};
   find_first_libretro_core(first_file, sizeof(first_file),
         g_defaults.dirs[DEFAULT_DIR_CORE], ext, skip);

   if (!*first_file)
   {
      RARCH_ERR("Failed last fallback - RetroArch Salamander will exit.\n");
      return;
   }

   fill_pathname_join(s, g_defaults.dirs[DEFAULT_DIR_CORE], first_file, len);
   RARCH_LOG("libretro_path now set to: \"%s\".\n", s);
}

static void salamander_init(char *s, size_t len)
{
   /* Normal executable loading path */
   config_file_t *config         = NULL;
   const char *rarch_config_path = g_defaults.path_config;
   bool config_valid             = false;
   char config_path[PATH_MAX_LENGTH];
   char config_dir[DIR_MAX_LENGTH];
   char failed[NAME_MAX_LENGTH];

   config_dir[0]  = '\0';
   failed[0]      = '\0';

   /* Get salamander config file path */
   if (rarch_config_path && *rarch_config_path)
      fill_pathname_resolve_relative(config_path,
            rarch_config_path,
            FILE_PATH_SALAMANDER_CONFIG,
            sizeof(config_path));
   else
      strlcpy(config_path, FILE_PATH_SALAMANDER_CONFIG, sizeof(config_path));

   /* Ensure that config directory exists */
   fill_pathname_parent_dir(config_dir, config_path, sizeof(config_dir));
   if (*config_dir && !path_is_directory(config_dir))
      path_mkdir(config_dir);

   /* Attempt to open config file */
   if ((config = config_file_new_from_path_to_string(config_path)))
   {
      char libretro_path[PATH_MAX_LENGTH];
      char pending[PATH_MAX_LENGTH];

      libretro_path[0] = '\0';
      pending[0]       = '\0';

      if (config_get_path(config, "libretro_path",
            libretro_path, sizeof(libretro_path))
          && *libretro_path
          && !string_is_equal(libretro_path, "builtin"))
      {
         /* Launched last time and never started: launching it again
          * would end the same way on every boot. */
         if (   config_get_path(config, SALAMANDER_CONFIG_PENDING_KEY,
                  pending, sizeof(pending))
             && string_is_equal(pending, libretro_path))
         {
            fill_pathname_base(failed, libretro_path, sizeof(failed));
            RARCH_WARN("\"%s\" did not start when last launched; "
                  "looking for another core.\n", libretro_path);
         }
         /* Gone since it was saved (removed, or an update shipped
          * other cores): launching it would fail before any core
          * could correct the config. */
         else if (!path_is_valid(libretro_path))
            RARCH_WARN("\"%s\" is missing; looking for another core.\n",
                  libretro_path);
         else
         {
            strlcpy(s, libretro_path, len);
            config_valid = true;
         }
      }
   }

   if (!config_valid)
   {
      char core_ext[16];
      /* No usable entry - search filesystem for
       * first available core */
      frontend_driver_get_core_extension(
            core_ext, sizeof(core_ext));
      find_and_set_first_file(s, len, core_ext,
            *failed ? failed : NULL);
   }
   else
      RARCH_LOG("Start \"%s\" found in \"%s\".\n", s,
            FILE_PATH_SALAMANDER_CONFIG);

   if (!config)
      config = config_file_new_alloc();

   if (config)
   {
      /* The core to start, marked until its frontend comes up. With
       * none left, both entries go, so the next boot looks again. */
      if (*s)
      {
         config_set_path(config, "libretro_path", s);
         config_set_path(config, SALAMANDER_CONFIG_PENDING_KEY, s);
      }
      else
      {
         config_unset(config, "libretro_path");
         config_unset(config, SALAMANDER_CONFIG_PENDING_KEY);
      }
      if (!config_file_write(config, config_path, false))
         RARCH_ERR("Failed to write salamander config file to \"%s\".\n",
               config_path);
      config_file_free(config);
   }
}

#ifdef HAVE_MAIN
int salamander_main(int argc, char *argv[])
#else
int main(int argc, char *argv[])
#endif
{
   char libretro_path[PATH_MAX_LENGTH] = {0};
   void *args                          = NULL;
   struct rarch_main_wrap *wrap_args   = NULL;
   frontend_ctx_driver_t *frontend_ctx = NULL;

   /* File access for the config parser (see config_file.h). */
   config_file_set_io_default(config_file_io_filestream());

   if (!(frontend_ctx = (frontend_ctx_driver_t*)frontend_ctx_init_first()))
      return 0;

   if (frontend_ctx && frontend_ctx->init)
      frontend_ctx->init(args);

   if (frontend_ctx && frontend_ctx->environment_get)
      frontend_ctx->environment_get(&argc, argv, args, wrap_args);

   salamander_init(libretro_path, sizeof(libretro_path));

   if (frontend_ctx && frontend_ctx->deinit)
      frontend_ctx->deinit(args);

   if (frontend_ctx && frontend_ctx->exitspawn)
      frontend_ctx->exitspawn(libretro_path, sizeof(libretro_path), NULL);

   return 1;
}
