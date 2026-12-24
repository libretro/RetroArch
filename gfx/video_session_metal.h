/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2026 - The RetroArch team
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

#ifndef __VIDEO_SESSION_METAL_H
#define __VIDEO_SESSION_METAL_H

#include <boolean.h>
#include <retro_common_api.h>
#include <libretro.h>

RETRO_BEGIN_DECLS

/* The consoles of a session whose core draws with Metal, for
 * video_session_hw.c.
 *
 * Each console is handed a render interface of its own, on the driver's
 * device and queue. The present copies the textures the consoles handed
 * over into one, on that queue and so after what they drew, and hands the
 * driver that one, as any core would. */

/* @console's interface over the driver's own, @driver; NULL when that is
 * not a Metal one. The same pointer every time. */
const struct retro_hw_render_interface *video_session_metal_interface(
      unsigned console, const struct retro_hw_render_interface *driver);

/* The driver's interface after a restart that kept the context. True when
 * @console has to be reset after all, as it came back on another GPU; what
 * @console was handed is good until it asks again. */
bool video_session_metal_refresh(unsigned console,
      const struct retro_hw_render_interface *driver);

/* The pictures of the consoles in @fresh, or all of them, over a cleared
 * frame, with @all. False when there is nothing to show. */
bool video_session_metal_compose(unsigned fresh, bool all);

/* @console handed over a frame. */
void video_session_metal_staged(unsigned console);

/* What @console set is not to be read again. */
void video_session_metal_drop(unsigned console);

/* The consoles are done with the device. */
void video_session_metal_free(void);

RETRO_END_DECLS

#endif
