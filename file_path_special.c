/*  RetroArch - A frontend for libretro.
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

/* Assume W-functions do not work below Win2K and Xbox platforms */
#if defined(_WIN32_WINNT) && _WIN32_WINNT < 0x0500 || defined(_XBOX)
#ifndef LEGACY_WIN32
#define LEGACY_WIN32
#endif
#endif

#ifdef _WIN32
#include <direct.h>
#if !defined(LEGACY_WIN32) && !defined(__WINRT__)
#include <windows.h>
#endif
#else
#include <unistd.h>
#endif

#if TARGET_OS_OSX
#include <CoreFoundation/CoreFoundation.h>
#endif

#ifdef __QNX__
#include <libgen.h>
#endif

#ifdef __HAIKU__
#include <kernel/image.h>
#endif

#if defined(DINGUX)
#include "os/dingux/dingux_utils.h"
#endif

#include <stdlib.h>
#include <boolean.h>
#include <string.h>
#include <time.h>

#include <file/file_path.h>
#include <retro_dirent.h>
#include <string/stdstring.h>

#include <compat/strl.h>
#include <compat/posix_string.h>
#include <retro_assert.h>
#include <retro_miscellaneous.h>
#include <encodings/utf.h>

#ifdef HAVE_MENU
#include "menu/menu_driver.h"
#endif

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "configuration.h"
#include "file_path_special.h"

#include "msg_hash.h"
#include "paths.h"
#include "verbosity.h"

bool fill_pathname_application_data(char *s, size_t len)
{
#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
#ifdef LEGACY_WIN32
   const char *appdata = getenv("APPDATA");

   if (appdata)
   {
      strlcpy(s, appdata, len);
      return true;
   }
#else
   const wchar_t *appdataW = _wgetenv(L"APPDATA");

   if (appdataW && *appdataW)
   {
      char *appdata = utf16_to_utf8_string_buf_or_alloc(appdataW, s, len);
      if (appdata)
      {
         if (appdata != s)
         {
            strlcpy(s, appdata, len);
            free(appdata);
         }
         return true;
      }
   }
#endif

#elif TARGET_OS_OSX
   CFStringRef parent_path;
   CFURLRef bundle_url, parent_url;
   CFBundleRef bundle = CFBundleGetMainBundle();
#if !HAVE_STEAM
   char portable_buf[PATH_MAX_LENGTH] = {0};
   CFStringRef key;
   const char *appdata;
#endif
   if (!bundle)
      return false;

   /* get the directory containing the app */
   bundle_url  = CFBundleCopyBundleURL(bundle);
   parent_url  = CFURLCreateCopyDeletingLastPathComponent(NULL, bundle_url);
   parent_path = CFURLCopyFileSystemPath(parent_url, kCFURLPOSIXPathStyle);
   CFStringGetCString(parent_path, s, len, kCFStringEncodingUTF8);
   CFRelease(parent_path);
   CFRelease(parent_url);
   CFRelease(bundle_url);

#if HAVE_STEAM
   return true;
#else
   /* if portable.txt exists next to the app then we use that directory */
   fill_pathname_join(portable_buf, s, "portable.txt", sizeof(portable_buf));
   if (path_is_valid(portable_buf))
      return true;

   /* if the app itself says it's portable we obey that as well */
   key = CFStringCreateWithCString(NULL, "RAPortableInstall", kCFStringEncodingUTF8);
   if (key)
   {
      CFBooleanRef val = CFBundleGetValueForInfoDictionaryKey(bundle, key);
      CFRelease(key);
      if (val)
      {
         bool portable = CFBooleanGetValue(val);
         CFRelease(val);
         if (portable)
            return true;
      }
   }

   /* otherwise we use ~/Library/Application Support/RetroArch */
   appdata = getenv("HOME");
   if (appdata)
   {
      fill_pathname_join(s, appdata,
            "Library/Application Support/RetroArch", len);
      return true;
   }
#endif
#elif defined(RARCH_UNIX_CWD_ENV)
   getcwd(s, len);
   return true;
#elif defined(DINGUX)
   dingux_get_base_path(s, len);
   return true;
#elif !defined(RARCH_CONSOLE)
   const char *xdg     = getenv("XDG_CONFIG_HOME");
   const char *appdata = getenv("HOME");

   /* XDG_CONFIG_HOME falls back to $HOME/.config with most Unix systems */
   /* On Haiku, it is set by default to /home/user/config/settings */
   if (xdg)
   {
      fill_pathname_join(s, xdg, "retroarch/", len);
      return true;
   }

   if (appdata)
   {
#ifdef __HAIKU__
      /* in theory never used as Haiku has XDG_CONFIG_HOME set by default */
      fill_pathname_join(s, appdata,
            "config/settings/retroarch/", len);
#else
      fill_pathname_join(s, appdata,
            ".config/retroarch/", len);
#endif
      return true;
   }
#endif

   return false;
}

bool path_dir_is_away(const char *dir)
{
   char parent[DIR_MAX_LENGTH];
   struct RDIR *entries;
   bool ret = true;
   if (!dir || !*dir || path_is_share(dir) || path_is_directory(dir))
      return false;
   fill_pathname_parent_dir(parent, dir, sizeof(parent));
   if (!*parent)
      return false;
   if (!(entries = retro_opendir_include_hidden(parent, true)))
      return true;
   if (retro_dirent_error(entries))
      ret = false;
   while (ret && retro_readdir(entries))
   {
      const char *name = retro_dirent_get_name(entries);
      if (strcmp(name, ".") && strcmp(name, ".."))
         ret = false;
   }
   retro_closedir(entries);
   return ret;
}

bool fill_pathname_local_note(char *s, size_t len, const char *config,
      const char *dir, const char *path, const char *ext)
{
   int n;
   size_t _len;
   uint32_t a = 2166136261U;
   uint32_t b = 5381;

   for (; *path; path++)
   {
      a = (a ^ (uint8_t)*path) * 16777619U;
      b = b * 33 + (uint8_t)*path;
   }
   if (config && *config && !path_is_share(config))
      fill_pathname_basedir(s, config, len);
   else if (!fill_pathname_application_data(s, len))
      return false;
   _len = fill_pathname_slash(s, len);
   n    = snprintf(s + _len, len - _len, "%s/%08x%08x%s", dir,
         (unsigned)a, (unsigned)b, ext);
   return n > 0 && (size_t)n < len - _len;
}

#ifdef HAVE_XMB
const char* xmb_theme_ident(void);
#endif

#if defined(HAVE_XMB) || defined(HAVE_MATERIALUI)
static size_t menu_font_path(char *s, size_t len,
      const char *assets, const char *theme)
{
   if (theme)
   {
      fill_pathname_join_special(s, assets, "xmb", len);
      fill_pathname_join_special(s, s, theme, len);
   }
   else
      fill_pathname_join_special(s, assets, "glui", len);
   return fill_pathname_join_special(s, s, FILE_PATH_TTF_FONT, len);
}

/* Only these stock faces have identical font tables apart from the
 * timestamp and checksum. Keep installed replacements and the original
 * missing path if no sibling is available. */
size_t fill_pathname_menu_font(char *s, size_t len,
      const char *assets, const char *theme)
{
   const char *other = NULL;
   const char *last  = NULL;
   size_t n = menu_font_path(s, len, assets, theme);

   if (!len || n >= len || !*assets)
      return n;

   if (!theme)
   {
      other = "monochrome";
      last  = "daite";
   }
   else if (string_is_equal(theme, "monochrome"))
      last = "daite";
   else if (string_is_equal(theme, "daite"))
      last = "monochrome";
   else if (string_is_equal(theme, "flatui"))
      other = "flatux";
   else if (string_is_equal(theme, "flatux"))
      other = "flatui";
   else if (string_is_equal(theme, "automatic"))
      other = "systematic";
   else if (string_is_equal(theme, "systematic"))
      other = "automatic";
   else
      return n;

   if (path_is_valid(s))
      return n;
   /* For the two M+ XMB themes, try MaterialUI first. */
   n = menu_font_path(s, len, assets, other);
   if (n < len && path_is_valid(s))
      return n;
   if (last)
   {
      n = menu_font_path(s, len, assets, last);
      if (n < len && path_is_valid(s))
         return n;
   }
   return menu_font_path(s, len, assets, theme);
}
#endif

size_t fill_pathname_application_special(char *s,
      size_t len, enum application_special_type type)
{
   size_t _len = 0;
   switch (type)
   {
      case APPLICATION_SPECIAL_DIRECTORY_CONFIG:
         {
            settings_t *settings        = config_get_ptr();
            const char *dir_menu_config = settings->paths.directory_menu_config;

            /* Try config directory setting first,
             * fallback to the location of the current configuration file. */
            if (dir_menu_config && *dir_menu_config)
               _len = strlcpy(s, dir_menu_config, len);
            else if (!path_is_empty(RARCH_PATH_CONFIG))
               _len = fill_pathname_basedir(s, path_get(RARCH_PATH_CONFIG), len);
         }
         break;
      case APPLICATION_SPECIAL_DIRECTORY_ASSETS_XMB_ICONS:
#ifdef HAVE_XMB
         {
            char tmp_path[PATH_MAX_LENGTH];
            char tmp_dir[DIR_MAX_LENGTH];
            settings_t *settings     = config_get_ptr();
            const char *dir_assets   = settings->paths.directory_assets;
            fill_pathname_join_special(tmp_dir, dir_assets, "xmb", sizeof(tmp_dir));
            fill_pathname_join_special(tmp_path, tmp_dir, xmb_theme_ident(), sizeof(tmp_path));
            _len = fill_pathname_join_special(s, tmp_path, "png", len);
         }
#endif
         break;
      case APPLICATION_SPECIAL_DIRECTORY_ASSETS_XMB_BG:
#ifdef HAVE_XMB
         {
            settings_t *settings            = config_get_ptr();
            const char *path_menu_wallpaper = settings->paths.path_menu_wallpaper;

            if (path_menu_wallpaper && *path_menu_wallpaper)
               _len = strlcpy(s, path_menu_wallpaper, len);
            else
            {
               char tmp_dir[DIR_MAX_LENGTH];
               char tmp_dir2[DIR_MAX_LENGTH];
               char tmp_path[PATH_MAX_LENGTH];
               const char *dir_assets   = settings->paths.directory_assets;
               fill_pathname_join_special(tmp_dir, dir_assets, "xmb", sizeof(tmp_dir));
               fill_pathname_join_special(tmp_dir2,  tmp_dir, xmb_theme_ident(), sizeof(tmp_dir2));
               fill_pathname_join_special(tmp_path, tmp_dir2, "png", sizeof(tmp_path));
               _len = fill_pathname_join_special(s, tmp_path, FILE_PATH_BACKGROUND_IMAGE, len);
            }
         }
#endif
         break;
      case APPLICATION_SPECIAL_DIRECTORY_ASSETS_SOUNDS:
         {
#ifdef HAVE_MENU
            settings_t *settings   = config_get_ptr();
#if defined(HAVE_XMB) || defined(HAVE_MATERIALUI) || defined(HAVE_OZONE)
            const char *menu_ident = settings->arrays.menu_driver;
#endif
            const char *dir_assets = settings->paths.directory_assets;

#ifdef HAVE_XMB
            if (memcmp(menu_ident, "xmb", 3) == 0)
            {
               char tmp_dir[DIR_MAX_LENGTH];
               char tmp_path[PATH_MAX_LENGTH];
               fill_pathname_join_special(tmp_dir, dir_assets, menu_ident, sizeof(tmp_dir));
               fill_pathname_join_special(tmp_path, tmp_dir, xmb_theme_ident(), sizeof(tmp_path));
               _len = fill_pathname_join_special(s, tmp_path, "sounds", len);
            }
            else
#endif
#if defined(HAVE_MATERIALUI) || defined(HAVE_OZONE)
            if (     memcmp(menu_ident, "glui", STRLEN_CONST("glui")) == 0
                  || memcmp(menu_ident, "ozone", STRLEN_CONST("ozone")) == 0)
            {
               char tmp_dir[DIR_MAX_LENGTH];
               fill_pathname_join_special(tmp_dir, dir_assets, menu_ident, sizeof(tmp_dir));
               _len = fill_pathname_join_special(s, tmp_dir, "sounds", len);
            }
            else
#endif
            {
               _len = fill_pathname_join_special(
                     s, dir_assets, "sounds", len);
            }
#endif
         }

         break;
      case APPLICATION_SPECIAL_DIRECTORY_ASSETS_SYSICONS:
         {
#ifdef HAVE_MENU
#if defined(HAVE_XMB) || defined(HAVE_MATERIALUI) || defined(HAVE_OZONE)
            settings_t *settings   = config_get_ptr();
            const char *menu_ident = settings->arrays.menu_driver;
#endif

#ifdef HAVE_XMB
            if (memcmp(menu_ident, "xmb", 4) == 0)
            {
               char tmp_dir[DIR_MAX_LENGTH];
               char tmp_path[PATH_MAX_LENGTH];
               const char *dir_assets   = settings->paths.directory_assets;
               fill_pathname_join_special(tmp_dir, dir_assets, menu_ident, sizeof(tmp_dir));
               fill_pathname_join_special(tmp_path, tmp_dir, xmb_theme_ident(), sizeof(tmp_path));
               _len = fill_pathname_join_special(s, tmp_path, "png", len);
            }
            else
#endif
#if defined(HAVE_OZONE) || defined(HAVE_MATERIALUI)
          if (    memcmp(menu_ident, "glui", STRLEN_CONST("glui")) == 0
               || memcmp(menu_ident, "ozone", STRLEN_CONST("ozone")) == 0)
            {
               char tmp_dir[DIR_MAX_LENGTH];
               char tmp_path[PATH_MAX_LENGTH];
               const char *dir_assets   = settings->paths.directory_assets;

#if defined(WIIU) || defined(VITA)
               /* Smaller 46x46 icons look better on low-DPI devices */
               fill_pathname_join_special(tmp_dir, dir_assets, "ozone", sizeof(tmp_dir));
               fill_pathname_join_special(tmp_path, "png", "icons", sizeof(tmp_path));
#else
               /* Otherwise, use large 256x256 icons */
               fill_pathname_join_special(tmp_dir, dir_assets, "xmb", sizeof(tmp_dir));
               fill_pathname_join_special(tmp_path, "monochrome", "png", sizeof(tmp_path));
#endif
               _len = fill_pathname_join_special(s, tmp_dir, tmp_path, len);
            }
            else
#endif
               if (len) s[0] = '\0';
#endif
         }

         break;
      case APPLICATION_SPECIAL_DIRECTORY_ASSETS_OZONE_ICONS:
#if defined(HAVE_OZONE) || defined(HAVE_MATERIALUI)
         {
            char tmp_dir[DIR_MAX_LENGTH];
            char tmp_path[PATH_MAX_LENGTH];
            settings_t *settings     = config_get_ptr();
            const char *dir_assets   = settings->paths.directory_assets;
#if defined(WIIU) || defined(VITA)
            /* Smaller 46x46 icons look better on low-DPI devices */
            fill_pathname_join_special(tmp_dir, dir_assets, "ozone", sizeof(tmp_dir));
            fill_pathname_join_special(tmp_path, "png", "icons", sizeof(tmp_path));
#else
            /* Otherwise, use large 256x256 icons */
            fill_pathname_join_special(tmp_dir, dir_assets, "xmb", sizeof(tmp_dir));
            fill_pathname_join_special(tmp_path, "monochrome", "png", sizeof(tmp_path));
#endif
            _len = fill_pathname_join_special(s, tmp_dir, tmp_path, len);
         }
#endif
         break;

      case APPLICATION_SPECIAL_DIRECTORY_ASSETS_RGUI_FONT:
#if defined(HAVE_RGUI) || (defined(HAVE_PIX16) && defined(HAVE_LANGEXTRA))
         {
            char tmp_dir[DIR_MAX_LENGTH];
            settings_t *settings     = config_get_ptr();
            const char *dir_assets   = settings->paths.directory_assets;
            fill_pathname_join_special(tmp_dir, dir_assets, "rgui", sizeof(tmp_dir));
            _len = fill_pathname_join_special(s, tmp_dir, "font", len);
         }
#endif
         break;

      case APPLICATION_SPECIAL_DIRECTORY_ASSETS_XMB:
#ifdef HAVE_XMB
         {
            char tmp_dir[DIR_MAX_LENGTH];
            settings_t *settings     = config_get_ptr();
            const char *dir_assets   = settings->paths.directory_assets;
            fill_pathname_join_special(tmp_dir, dir_assets, "xmb", sizeof(tmp_dir));
            _len = fill_pathname_join_special(s, tmp_dir, xmb_theme_ident(), len);
         }
#endif
         break;
      case APPLICATION_SPECIAL_DIRECTORY_ASSETS_XMB_FONT:
#ifdef HAVE_XMB
         {
            settings_t           *settings = config_get_ptr();
            const char *path_menu_xmb_font = settings->paths.path_menu_xmb_font;

            if (path_menu_xmb_font && *path_menu_xmb_font)
               _len = strlcpy(s, path_menu_xmb_font, len);
            else
            {
               /* The theme's own font. The language override is not
                * applied here: xmb asks for it separately so it can
                * tell the font driver both paths, which is what lets
                * a language change rebuild the font in place. */
               _len = fill_pathname_menu_font(s, len,
                     settings->paths.directory_assets, xmb_theme_ident());
            }
         }
#endif
         break;
      case APPLICATION_SPECIAL_DIRECTORY_THUMBNAILS_DISCORD_AVATARS:
      {
        char tmp_dir[DIR_MAX_LENGTH];
        settings_t *settings       = config_get_ptr();
        const char *dir_thumbnails = settings->paths.directory_thumbnails;
        fill_pathname_join_special(tmp_dir, dir_thumbnails, "discord", sizeof(tmp_dir));
        _len = fill_pathname_join_special(s, tmp_dir, "avatars", len);
      }
      break;

      case APPLICATION_SPECIAL_DIRECTORY_THUMBNAILS_CHEEVOS_BADGES:
      {
        char tmp_dir[DIR_MAX_LENGTH];
        settings_t *settings       = config_get_ptr();
        const char *dir_thumbnails = settings->paths.directory_thumbnails;
        fill_pathname_join_special(tmp_dir, dir_thumbnails, "cheevos", sizeof(tmp_dir));
        _len = fill_pathname_join_special(s, tmp_dir, "badges", len);
      }
      break;

      case APPLICATION_SPECIAL_NONE:
      default:
         break;
   }
   return _len;
}
