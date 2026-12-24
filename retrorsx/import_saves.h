/* RetroRSX: in-game saves of RetroArch PSX-Place Community Edition
 * SPDX-License-Identifier: GPL-3.0-or-later */

#ifndef RETRORSX_IMPORT_SAVES_H
#define RETRORSX_IMPORT_SAVES_H

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* Before a core loads a game: copies the saves RetroArch PSX-Place
 * Community Edition has for it to where the core looks for them. Files
 * the user already has stay as they are, and so do that edition's own.
 * savefile: the game's .srm path. content: the game's path, without its
 * extension. core: the core's library_name */
void retrorsx_import_saves(const char *savefile, const char *content,
      const char *core);

RETRO_END_DECLS

#endif
