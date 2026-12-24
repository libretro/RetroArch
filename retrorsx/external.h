/* RetroRSX: external emulators, PS3 applications of their own
 * SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef RETRORSX_EXTERNAL_H
#define RETRORSX_EXTERNAL_H

#include <string.h>

#include <boolean.h>
#include <retro_inline.h>

/* Whether a file in the cores folder only starts another application. Such a
 * file has no menu of its own, so RetroRSX must never start with it: neither
 * salamander's first core nor the core it remembers may be one. */
static INLINE bool retrorsx_core_is_external(const char *path)
{
   const char *name = path ? strrchr(path, '/') : NULL;
   name             = name ? name + 1 : path;
   return name && !strncmp(name, "external_", sizeof("external_") - 1);
}

#endif
