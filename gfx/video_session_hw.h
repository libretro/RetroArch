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

#ifndef __VIDEO_SESSION_HW_H
#define __VIDEO_SESSION_HW_H

#include <boolean.h>
#include <retro_common_api.h>
#include <libretro.h>

RETRO_BEGIN_DECLS

/* The consoles of a session whose core draws with the GPU.
 *
 * All of them draw in the context that console 0 asked for. With OpenGL,
 * each has a target of its own, of the session's cell size; with Vulkan
 * and Metal, a render interface of its own (video_session_vulkan.h,
 * video_session_metal.h). The present
 * copies every console's picture into its cell of one that the driver is
 * handed, as any core's frame: the video drivers know nothing of the
 * consoles.
 *
 * Main thread, the core's context current. */

/* A context that a session's consoles can share. */
bool video_session_hw_supported(enum retro_hw_context_type type);

/* Console 0's SET_HW_RENDER was granted: the session draws this way. */
void video_session_hw_begin(void);
bool video_session_hw_active(void);
/* The session is over; its consoles are gone. */
void video_session_hw_end(void);

/* The SET_HW_RENDER of @console, 1 and up: false unless it asks for what
 * console 0 has. */
bool video_session_hw_request(unsigned console,
      struct retro_hw_render_callback *cb);
/* Its SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE, asked before each
 * context_reset: false where it could not be given console 0's device. */
bool video_session_hw_negotiation(unsigned console,
      const struct retro_hw_render_context_negotiation_interface *iface);
/* Its game has loaded, with the driver up: its target, and its
 * context_reset. False where there can be none. */
bool video_session_hw_console_up(unsigned console);
/* Before its game unloads: its context_destroy. */
void video_session_hw_console_down(unsigned console);

/* What @console draws into; 0 while it has no target. */
uintptr_t video_session_hw_framebuffer(unsigned console);

/* The driver's context is about to go, and is back; @kept says that it was
 * there all along (cache_context), so that no core is told. */
void video_session_hw_context_destroy(void);
void video_session_hw_context_reset(bool kept);

/* What @console gets for GET_HW_RENDER_INTERFACE where the driver has
 * @driver to give; NULL for none. */
const struct retro_hw_render_interface *video_session_hw_interface(
      unsigned console, const struct retro_hw_render_interface *driver);

/* @console handed over a frame, to be composed. */
void video_session_hw_staged(unsigned console);

/* Each console's frame into its cell, for the driver to show: those in
 * @fresh have a new one, and with @all none is where it was. False when
 * there is nothing new to show. */
bool video_session_hw_compose(unsigned fresh, bool all);

RETRO_END_DECLS

#endif
