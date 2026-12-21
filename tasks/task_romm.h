/* RetroArch - A frontend for libretro. GPL-3.0-or-later */
#ifndef TASK_ROMM_H
#define TASK_ROMM_H

#ifdef HAVE_CONFIG_H
#include "../config.h"
#endif

#if defined(HAVE_CLOUDSYNC) && defined(HAVE_SSL) && defined(HAVE_THREADS) && defined(HAVE_MENU) && !defined(EMSCRIPTEN)
#define HAVE_ROMM
#include <boolean.h>
#include <string/stdstring.h>

RETRO_BEGIN_DECLS

#define ROMM_PREFIX "romm://roms/"

static INLINE bool romm_path(const char *path)
{
   return path && string_starts_with(path, ROMM_PREFIX);
}

const char *romm_source_label(const char *path);
bool task_push_romm_refresh(bool startup);
bool task_push_romm_clear(void);
bool task_push_romm_load(const char *path, const char *core, const char *label);
void romm_shutdown(void);

RETRO_END_DECLS
#endif
#endif
