/* RetroRSX: in-game saves of RetroArch PSX-Place Community Edition
 * (https://github.com/crystalct/RetroArch_PSX_CE)
 * SPDX-License-Identifier: GPL-3.0-or-later */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <compat/strl.h>
#include <file/config_file.h>
#include <file/file_path.h>
#include <lists/dir_list.h>
#include <lists/string_list.h>
#include <retro_miscellaneous.h>
#include <streams/file_stream.h>
#include <string/stdstring.h>

#include "import_saves.h"
#include "../file_path_special.h"
#include "../verbosity.h"

/* The released packages install as RETROARCH, the project's makefiles
 * build SSNE10000 */
static const char *const import_roots[] = {
   "/dev_hdd0/game/RETROARCH/USRDIR",
   "/dev_hdd0/game/SSNE10000/USRDIR"
};

/* Files that cores write themselves, beside the .srm RetroArch writes.
 * dir: below the save folder, "%g" for the game's name, "%d" for the
 * name of the folder the game is in. any: every file with the extension,
 * not only the game's */
static const struct
{
   const char *core;
   const char *dir;
   const char *ext;
   bool any;
} import_core_files[] = {
   { "Genesis Plus GX", "",                    "brm",   true  }, /* Sega CD */
   { "Nestopia",        "",                    "sav",   false }, /* disk system */
   { "Beetle NeoPop",   "",                    "flash", false },
   { "FB Alpha 2012",   "",                    "fs",    false },
   { "MAME 2003-Plus",  "mame2003-plus/hi",    "hi",    false },
   { "MAME 2003-Plus",  "mame2003-plus/nvram", "nv",    false },
   { "NXEngine",        "",                    "dat",   true  },
   { "PrBoom",          "%g",                  "dsg",   true  },
   { "TyrQuake",        "%d",                  "sav",   true  }
};

/* The clock of a Game Boy cartridge: each core has a format of its own,
 * told apart by its size */
static const struct
{
   const char *core;
   int64_t size;
} import_clocks[] = {
   { "Gearboy",  48 },
   { "Gambatte",  8 }
};

#define IMPORT_ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

/* VBA Next's save: 128 KiB of SRAM or flash, then 8 KiB of EEPROM */
#define VBA_NEXT_FLASH 0x20000
#define VBA_NEXT_SIZE  0x22000

static bool import_is_blank(const uint8_t *s, size_t len)
{
   while (len--)
      if (*s++ != 0xff)
         return false;
   return true;
}

/* size: the only length accepted, 0 for any. gba: for a core that keeps
 * an EEPROM at the start of its save, where VBA Next has it at the end */
static void import_file(const char *src, const char *dst, int64_t size,
      bool gba)
{
   char dir[DIR_MAX_LENGTH];
   void *buf    = NULL;
   uint8_t *s   = NULL;
   int64_t len  = 0;

   if (   path_is_valid(dst) || !path_is_valid(src)
       || !filestream_read_file(src, &buf, &len))
      return;
   s = (uint8_t*)buf;
   if (len > 0 && (!size || len == size))
   {
      if (   gba && len == VBA_NEXT_SIZE
          && import_is_blank(s, VBA_NEXT_FLASH)
          && !import_is_blank(s + VBA_NEXT_FLASH, VBA_NEXT_SIZE - VBA_NEXT_FLASH))
      {
         s   += VBA_NEXT_FLASH;
         len -= VBA_NEXT_FLASH;
      }
      fill_pathname_basedir(dir, dst, sizeof(dir));
      if (path_mkdir(dir) && filestream_write_file_atomic(dst, s, len))
         RARCH_LOG("[Import] \"%s\" copied to \"%s\".\n", src, dst);
      else
         RARCH_WARN("[Import] \"%s\" could not be copied to \"%s\".\n",
               src, dst);
   }
   free(buf);
}

/* Every file with the extension in src */
static void import_files(const char *src, const char *dst, const char *ext)
{
   char path[PATH_MAX_LENGTH];
   size_t i;
   struct string_list *list;

   if (   !path_is_directory(src)
       || !(list = dir_list_new(src, ext, false, true, false, false)))
      return;
   for (i = 0; i < list->size; i++)
   {
      fill_pathname_join(path, dst, path_basename(list->elems[i].data),
            sizeof(path));
      import_file(list->elems[i].data, path, 0, false);
   }
   string_list_free(list);
}

/* game.ext in the folder dir of the save folder root */
static void import_path(char *s, size_t len, const char *root,
      const char *dir, const char *game, const char *ext)
{
   char base[DIR_MAX_LENGTH];
   strlcpy(base, root, sizeof(base));
   if (*dir)
      fill_pathname_join(base, root, dir, sizeof(base));
   fill_pathname_join(s, base, game, len);
   strlcat(s, ".", len);
   strlcat(s, ext, len);
}

/* What one save folder has for the game */
static void import_from(const char *from, const char *savefile,
      const char *content, const char *core)
{
   char to[DIR_MAX_LENGTH];
   char src[PATH_MAX_LENGTH];
   char dst[PATH_MAX_LENGTH];
   char name[NAME_MAX_LENGTH];
   size_t i;
   const char *game = path_basename(content);

   if (!path_is_directory(from))
      return;
   fill_pathname_basedir(to, savefile, sizeof(to));

   import_path(src, sizeof(src), from, "", game, "srm");
   import_file(src, savefile, 0,
         string_is_equal(core, "mGBA") || string_is_equal(core, "gpSP"));

   for (i = 0; i < IMPORT_ARRAY_SIZE(import_clocks); i++)
   {
      if (!string_is_equal(core, import_clocks[i].core))
         continue;
      import_path(src, sizeof(src), from, "", game, "rtc");
      import_path(dst, sizeof(dst), to, "", game, "rtc");
      import_file(src, dst, import_clocks[i].size, false);
   }

   for (i = 0; i < IMPORT_ARRAY_SIZE(import_core_files); i++)
   {
      const char *dir = import_core_files[i].dir;
      const char *ext = import_core_files[i].ext;

      if (!string_is_equal(core, import_core_files[i].core))
         continue;
      if (string_is_equal(dir, "%g"))
         dir = game;
      else if (string_is_equal(dir, "%d"))
      {
         name[0] = '\0';
         fill_pathname_parent_dir_name(name, content, sizeof(name));
         if (!*name)
            continue;
         dir = name;
      }

      if (import_core_files[i].any)
      {
         strlcpy(src, from, sizeof(src));
         strlcpy(dst, to, sizeof(dst));
         if (*dir)
         {
            fill_pathname_join(src, from, dir, sizeof(src));
            fill_pathname_join(dst, to, dir, sizeof(dst));
         }
         import_files(src, dst, ext);
      }
      else
      {
         import_path(src, sizeof(src), from, dir, game, ext);
         import_path(dst, sizeof(dst), to, dir, game, ext);
         import_file(src, dst, 0, false);
      }
   }
}

void retrorsx_import_saves(const char *savefile, const char *content,
      const char *core)
{
   size_t i;

   if (   !savefile || !*savefile || !content || !*content || !core || !*core
       /* A netplay client's saves are the host's */
       || strstr(savefile, "/.netplay/"))
      return;

   for (i = 0; i < IMPORT_ARRAY_SIZE(import_roots); i++)
   {
      char dir[DIR_MAX_LENGTH];
      char sorted[DIR_MAX_LENGTH];
      config_file_t *config;
      bool by_core = false;

      if (!path_is_directory(import_roots[i]))
         continue;
      fill_pathname_join(dir, import_roots[i], "savefiles", sizeof(dir));

      /* The user may have chosen another folder, or one per core */
      fill_pathname_join(sorted, import_roots[i], FILE_PATH_MAIN_CONFIG,
            sizeof(sorted));
      if ((config = config_file_new_from_path_to_string(sorted)))
      {
         const struct config_entry_list *entry =
            config_get_entry(config, "savefile_directory");
         if (entry && entry->value && *entry->value == '/')
            strlcpy(dir, entry->value, sizeof(dir));
         config_get_bool(config, "sort_savefiles_enable", &by_core);
         config_file_free(config);
      }

      /* The setting may have changed: the folder in use goes first */
      fill_pathname_join(sorted, dir, core, sizeof(sorted));
      import_from(by_core ? sorted : dir, savefile, content, core);
      import_from(by_core ? dir : sorted, savefile, content, core);
   }
}
