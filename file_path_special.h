/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2016 - Daniel De Matteis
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

#ifndef _FILE_PATH_SPECIAL_H
#define _FILE_PATH_SPECIAL_H

#include <stdint.h>
#include <stddef.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_environment.h>

RETRO_BEGIN_DECLS

#define FILE_PATH_UNKNOWN          "null"
#define FILE_PATH_CONTENT_BASENAME "content.png"
#define FILE_PATH_BUILTIN          "builtin"
#define FILE_PATH_DETECT           "DETECT"
#define FILE_PATH_BSV_EXTENSION ".replay"
#ifdef DJGPP
#define FILE_PATH_CORE_INFO_EXTENSION ".inf"
#else
#define FILE_PATH_CORE_INFO_EXTENSION ".info"
#endif
#define FILE_PATH_CONFIG_EXTENSION ".cfg"
#define FILE_PATH_REMAP_EXTENSION ".rmp"
#define FILE_PATH_CHT_EXTENSION ".cht"
#define FILE_PATH_SRM_EXTENSION ".srm"
/* A session console's, by console + 1: the stem's suffix on a clash,
 * and its save folder */
#define FILE_PATH_CONSOLE_SAVE_SUFFIX " (P%u)"
#define FILE_PATH_CONSOLE_SAVE_DIR "player%u"
#define FILE_PATH_STATE_EXTENSION ".state"
#define FILE_PATH_LPL_EXTENSION ".lpl"
#define FILE_PATH_THUMBS_EXTENSION ".thumbs"
#define FILE_PATH_PNG_EXTENSION ".png"
#define FILE_PATH_RDB_EXTENSION ".rdb"
#define FILE_PATH_INDEX_URL ".index"
#define FILE_PATH_INDEX_DIRS_URL ".index-dirs"
#define FILE_PATH_LOBBY_LIBRETRO_URL "http://lobby.libretro.com/"
#if defined(HAVE_SSL)
#define FILE_PATH_CORE_THUMBNAILS_URL "https://thumbnails.libretro.com"
#else
#define FILE_PATH_CORE_THUMBNAILS_URL "http://thumbnails.libretro.com"
#endif
#define FILE_PATH_SHADERS_GLSL_ZIP "shaders_glsl.zip"
#define FILE_PATH_SHADERS_SLANG_ZIP "shaders_slang.zip"
#define FILE_PATH_SHADERS_CG_ZIP "shaders_cg.zip"
#define FILE_PATH_DATABASE_RDB_ZIP "database-rdb.zip"
#define FILE_PATH_OVERLAYS_ZIP "overlays.zip"
#define FILE_PATH_CORE_INFO_ZIP "info.zip"
#define FILE_PATH_CHEATS_ZIP "cheats.zip"
#define FILE_PATH_ASSETS_ZIP "assets.zip"
#define FILE_PATH_AUTOCONFIG_ZIP "autoconfig.zip"
#define FILE_PATH_CONTENT_FAVORITES "content_favorites.lpl"
#define FILE_PATH_CONTENT_HISTORY "content_history.lpl"
#define FILE_PATH_CONTENT_IMAGE_HISTORY "content_image_history.lpl"
#define FILE_PATH_CONTENT_MUSIC_HISTORY "content_music_history.lpl"
#define FILE_PATH_CONTENT_VIDEO_HISTORY "content_video_history.lpl"
#define FILE_PATH_CORE_OPTIONS_CONFIG "retroarch-core-options.cfg"
#ifdef DJGPP
#define FILE_PATH_MAIN_CONFIG "retrodos.cfg"
#define FILE_PATH_SALAMANDER_CONFIG "retrosal.cfg"
#else
#define FILE_PATH_MAIN_CONFIG "retroarch.cfg"
#define FILE_PATH_SALAMANDER_CONFIG "retroarch-salamander.cfg"
#endif
/* Salamander config key: the core salamander last launched, until that
 * core's frontend has started. Still set at the next boot, it names a
 * core that never came up. */
#define SALAMANDER_CONFIG_PENDING_KEY "libretro_path_pending"
#define FILE_PATH_BACKGROUND_IMAGE "bg.png"
#define FILE_PATH_TTF_FONT "font.ttf"
#define FILE_PATH_RUNTIME_EXTENSION ".lrtl"
#ifdef DJGPP
#define FILE_PATH_DEFAULT_EVENT_LOG "retrodos.log"
#else
#define FILE_PATH_DEFAULT_EVENT_LOG "retroarch.log"
#endif
#define FILE_PATH_DISK_CONTROL_INDEX_EXTENSION ".ldci"
#define FILE_PATH_CORE_BACKUP_EXTENSION ".lcbk"
#define FILE_PATH_CORE_BACKUP_EXTENSION_NO_DOT "lcbk"
#define FILE_PATH_LOCK_EXTENSION_NO_DOT "lck"
#define FILE_PATH_STANDALONE_EXEMPT_EXTENSION_NO_DOT "lsae"
#define FILE_PATH_BACKUP_EXTENSION ".bak"
#if defined(RARCH_MOBILE)
#define FILE_PATH_DEFAULT_OVERLAY "gamepads/neo-retropad/neo-retropad.cfg"
#define FILE_PATH_DEFAULT_OSK_OVERLAY "keyboards/US-101/US-101.cfg"
#endif
#define FILE_PATH_CORE_INFO_CACHE "core_info.cache"
#define FILE_PATH_CORE_PROBE_CACHE "core_probe.cache"
#define FILE_PATH_CORE_INFO_CACHE_REFRESH "core_info.refresh"

/* sizes of zip plus decompression space required rounded up to nearest 50MB */
#define ASSETS_ZIP_PLUS_DECOMPRESSION_SIZE 209715200 /* 200MB */
#define DATABASE_RDB_ZIP_PLUS_DECOMPRESSION_SIZE 262144000 /* 250MB */

#ifdef HAVE_LAKKA
 #ifdef HAVE_LAKKA_SERVER
  #define FILE_PATH_LAKKA_URL HAVE_LAKKA_SERVER
 #else
  #error "Building for Lakka, but no update server was defined! Add -DHAVE_LAKKA_SERVER=\\\"http://...\\\""
 #endif
 #ifdef HAVE_LAKKA_PROJECT
  #define LAKKA_PROJECT HAVE_LAKKA_PROJECT
 #else
  #error "Building for Lakka, but no target device name was defined! Add -DHAVE_LAKKA_PROJECT=\\\"DeviceName.arch\\\""
 #endif
#endif

enum application_special_type
{
   APPLICATION_SPECIAL_NONE = 0,
   APPLICATION_SPECIAL_DIRECTORY_CONFIG,
   APPLICATION_SPECIAL_DIRECTORY_ASSETS_XMB,
   APPLICATION_SPECIAL_DIRECTORY_ASSETS_XMB_BG,
   APPLICATION_SPECIAL_DIRECTORY_ASSETS_XMB_ICONS,
   APPLICATION_SPECIAL_DIRECTORY_ASSETS_XMB_FONT,
   APPLICATION_SPECIAL_DIRECTORY_ASSETS_OZONE_ICONS,
   APPLICATION_SPECIAL_DIRECTORY_ASSETS_RGUI_FONT,
   APPLICATION_SPECIAL_DIRECTORY_ASSETS_SOUNDS,
   APPLICATION_SPECIAL_DIRECTORY_ASSETS_SYSICONS,
   APPLICATION_SPECIAL_DIRECTORY_THUMBNAILS_CHEEVOS_BADGES,
   APPLICATION_SPECIAL_DIRECTORY_THUMBNAILS_DISCORD_AVATARS
};

bool fill_pathname_application_data(char *s, size_t len);

/* NULL theme selects MaterialUI. Explicit user paths bypass this resolver. */
size_t fill_pathname_menu_font(char *s, size_t len,
      const char *assets, const char *theme);

size_t fill_pathname_application_special(char *s, size_t len, enum application_special_type type);

/* The directory a screenshot of the content at @name_base goes in, and
 * what else is written beside screenshots: @screenshot_dir, in a folder
 * named for the content's where screenshots are sorted so; the
 * content's own directory where none is set or screenshots are kept
 * with the content. It is not made here. */
void fill_pathname_screenshot_dir(char *s, size_t len,
      const char *screenshot_dir, const char *name_base);

RETRO_END_DECLS

#endif
