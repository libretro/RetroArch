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

#ifndef __VIDEO_SESSION_VULKAN_H
#define __VIDEO_SESSION_VULKAN_H

#include <boolean.h>
#include <retro_common_api.h>
#include <libretro.h>

RETRO_BEGIN_DECLS

/* The consoles of a session whose core draws with Vulkan, for
 * video_session_hw.c.
 *
 * Each console is handed a render interface of its own. What it hands
 * over there goes to the GPU as it presents. The present copies the
 * consoles' images into one, in a submission of its own, and hands the
 * driver that one, as any core would. */

/* @console's interface over the driver's own, @driver; NULL when that is
 * not a Vulkan one. The same pointer every time. */
const struct retro_hw_render_interface *video_session_vulkan_interface(
      unsigned console, const struct retro_hw_render_interface *driver);

/* Whether a core's negotiation can be answered with a device that is
 * there; and that, over the driver's own interface: the core sets itself
 * up as if it had made it. */
bool video_session_vulkan_adoptable(
      const struct retro_hw_render_context_negotiation_interface *iface);
bool video_session_vulkan_adopt(
      const struct retro_hw_render_context_negotiation_interface *iface,
      const struct retro_hw_render_interface *driver);

/* The driver's interface after a restart that kept the device. */
void video_session_vulkan_refresh(
      const struct retro_hw_render_interface *driver);

/* The images of the consoles in @fresh, or all of them, over a cleared
 * frame, with @all. False when there is nothing to show. */
bool video_session_vulkan_compose(unsigned fresh, bool all);

/* @console handed over a frame. */
void video_session_vulkan_staged(unsigned console);

/* What @console set is not to be read again. */
void video_session_vulkan_drop(unsigned console);

/* Before the device goes, its consoles done with it. */
void video_session_vulkan_free(void);

RETRO_END_DECLS

#endif
