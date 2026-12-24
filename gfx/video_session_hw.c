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

#include <string.h>

#ifdef HAVE_CONFIG_H
#include "../config.h"
#endif

#include <retro_miscellaneous.h>

#include "video_session_hw.h"

#ifdef HAVE_VULKAN
#include "video_session_vulkan.h"
#endif
#ifdef HAVE_METAL
#include "video_session_metal.h"
#endif

#include "video_driver.h"
#include "../core_instance.h"
#include "../verbosity.h"

#ifdef CORE_INSTANCE_HAVE_CONSOLES

/* No GL header: the context is desktop GL or GLES, whichever driver made
 * it, and its entry points come from that driver. */
#if defined(_WIN32) && !defined(_XBOX)
#define SESSION_GL_CALL __stdcall
#else
#define SESSION_GL_CALL
#endif

#define SESSION_GL_DEPTH_BUFFER_BIT         0x00000100
#define SESSION_GL_STENCIL_BUFFER_BIT       0x00000400
#define SESSION_GL_COLOR_BUFFER_BIT         0x00004000
#define SESSION_GL_SCISSOR_TEST             0x0C11
#define SESSION_GL_TEXTURE_2D               0x0DE1
#define SESSION_GL_UNSIGNED_BYTE            0x1401
#define SESSION_GL_RGBA                     0x1908
#define SESSION_GL_NEAREST                  0x2600
#define SESSION_GL_LINEAR                   0x2601
#define SESSION_GL_TEXTURE_MAG_FILTER       0x2800
#define SESSION_GL_TEXTURE_MIN_FILTER       0x2801
#define SESSION_GL_RGBA8                    0x8058
#define SESSION_GL_DEPTH_COMPONENT16        0x81A5
#define SESSION_GL_DEPTH24_STENCIL8         0x88F0
#define SESSION_GL_READ_FRAMEBUFFER         0x8CA8
#define SESSION_GL_DRAW_FRAMEBUFFER         0x8CA9
#define SESSION_GL_FRAMEBUFFER_COMPLETE     0x8CD5
#define SESSION_GL_COLOR_ATTACHMENT0        0x8CE0
#define SESSION_GL_DEPTH_ATTACHMENT         0x8D00
#define SESSION_GL_STENCIL_ATTACHMENT       0x8D20
#define SESSION_GL_FRAMEBUFFER              0x8D40
#define SESSION_GL_RENDERBUFFER             0x8D41

typedef struct
{
   void (SESSION_GL_CALL *gen_framebuffers)(int n, unsigned *names);
   void (SESSION_GL_CALL *delete_framebuffers)(int n, const unsigned *names);
   void (SESSION_GL_CALL *bind_framebuffer)(unsigned target, unsigned name);
   void (SESSION_GL_CALL *framebuffer_texture)(unsigned target,
         unsigned attachment, unsigned textarget, unsigned name, int level);
   void (SESSION_GL_CALL *framebuffer_renderbuffer)(unsigned target,
         unsigned attachment, unsigned rbtarget, unsigned name);
   unsigned (SESSION_GL_CALL *check_framebuffer)(unsigned target);
   void (SESSION_GL_CALL *blit_framebuffer)(int sx0, int sy0, int sx1,
         int sy1, int dx0, int dy0, int dx1, int dy1, unsigned mask,
         unsigned filter);
   void (SESSION_GL_CALL *gen_renderbuffers)(int n, unsigned *names);
   void (SESSION_GL_CALL *delete_renderbuffers)(int n, const unsigned *names);
   void (SESSION_GL_CALL *bind_renderbuffer)(unsigned target, unsigned name);
   void (SESSION_GL_CALL *renderbuffer_storage)(unsigned target,
         unsigned format, int width, int height);
   void (SESSION_GL_CALL *gen_textures)(int n, unsigned *names);
   void (SESSION_GL_CALL *delete_textures)(int n, const unsigned *names);
   void (SESSION_GL_CALL *bind_texture)(unsigned target, unsigned name);
   void (SESSION_GL_CALL *tex_image)(unsigned target, int level,
         int internal, int width, int height, int border, unsigned format,
         unsigned type, const void *pixels);
   void (SESSION_GL_CALL *tex_parameter)(unsigned target, unsigned name,
         int value);
   void (SESSION_GL_CALL *disable)(unsigned cap);
   void (SESSION_GL_CALL *color_mask)(unsigned char r, unsigned char g,
         unsigned char b, unsigned char a);
   void (SESSION_GL_CALL *clear_color)(float r, float g, float b, float a);
   void (SESSION_GL_CALL *clear)(unsigned mask);
} session_gl_t;

typedef struct
{
   struct retro_hw_render_callback cb; /* consoles 1 and up */
   const struct retro_hw_render_context_negotiation_interface *negotiation;
   unsigned framebuffer;
   unsigned texture;
   unsigned renderbuffer;
   unsigned dims;                      /* the target's, packed */
   bool requested;
   bool up;                            /* its game is loaded */
   bool told;                          /* context_reset, not destroyed */
} session_hw_console_t;

static session_gl_t session_gl;
static session_hw_console_t session_hw_consoles[VIDEO_SESSION_CONSOLES];
static bool session_hw_is_active;

static bool session_gl_load(void)
{
   static const struct
   {
      const char *name;
      size_t at;
   } entries[] = {
      { "glGenFramebuffers",         offsetof(session_gl_t, gen_framebuffers) },
      { "glDeleteFramebuffers",      offsetof(session_gl_t, delete_framebuffers) },
      { "glBindFramebuffer",         offsetof(session_gl_t, bind_framebuffer) },
      { "glFramebufferTexture2D",    offsetof(session_gl_t, framebuffer_texture) },
      { "glFramebufferRenderbuffer", offsetof(session_gl_t, framebuffer_renderbuffer) },
      { "glCheckFramebufferStatus",  offsetof(session_gl_t, check_framebuffer) },
      { "glBlitFramebuffer",         offsetof(session_gl_t, blit_framebuffer) },
      { "glGenRenderbuffers",        offsetof(session_gl_t, gen_renderbuffers) },
      { "glDeleteRenderbuffers",     offsetof(session_gl_t, delete_renderbuffers) },
      { "glBindRenderbuffer",        offsetof(session_gl_t, bind_renderbuffer) },
      { "glRenderbufferStorage",     offsetof(session_gl_t, renderbuffer_storage) },
      { "glGenTextures",             offsetof(session_gl_t, gen_textures) },
      { "glDeleteTextures",          offsetof(session_gl_t, delete_textures) },
      { "glBindTexture",             offsetof(session_gl_t, bind_texture) },
      { "glTexImage2D",              offsetof(session_gl_t, tex_image) },
      { "glTexParameteri",           offsetof(session_gl_t, tex_parameter) },
      { "glDisable",                 offsetof(session_gl_t, disable) },
      { "glColorMask",               offsetof(session_gl_t, color_mask) },
      { "glClearColor",              offsetof(session_gl_t, clear_color) },
      { "glClear",                   offsetof(session_gl_t, clear) }
   };
   size_t i;

   /* again for each context: WGL's are the context's own */
   for (i = 0; i < ARRAY_SIZE(entries); i++)
   {
      retro_proc_address_t entry =
         video_driver_get_proc_address(entries[i].name);
      if (!entry)
      {
         RARCH_ERR("[Session] The context has no %s.\n", entries[i].name);
         memset(&session_gl, 0, sizeof(session_gl));
         return false;
      }
      memcpy((char*)&session_gl + entries[i].at, &entry, sizeof(entry));
   }
   return true;
}

#ifdef HAVE_VULKAN
#define SESSION_HW_IS_VULKAN() \
   (video_driver_get_hw_context()->context_type == RETRO_HW_CONTEXT_VULKAN)
#else
#define SESSION_HW_IS_VULKAN() false
#endif
#ifdef HAVE_METAL
#define SESSION_HW_IS_METAL() \
   (video_driver_get_hw_context()->context_type == RETRO_HW_CONTEXT_METAL)
#else
#define SESSION_HW_IS_METAL() false
#endif

#if defined(HAVE_VULKAN) || defined(HAVE_METAL)
/* NULL while the driver has none to give */
static const struct retro_hw_render_interface *session_hw_driver(void)
{
   const video_driver_state_t *video_st           = video_state_get_ptr();
   const struct retro_hw_render_interface *driver = NULL;
   if (     !video_st->poke || !video_st->poke->get_hw_render_interface
         || !video_st->poke->get_hw_render_interface(video_st->data,
            &driver))
      return NULL;
   return driver;
}
#endif

static void session_hw_target_free(session_hw_console_t *hw)
{
   if (hw->framebuffer)
      session_gl.delete_framebuffers(1, &hw->framebuffer);
   if (hw->texture)
      session_gl.delete_textures(1, &hw->texture);
   if (hw->renderbuffer)
      session_gl.delete_renderbuffers(1, &hw->renderbuffer);
   hw->framebuffer  = 0;
   hw->texture      = 0;
   hw->renderbuffer = 0;
   hw->dims         = 0;
}

/* As the drivers make theirs for a core */
static bool session_hw_target_make(session_hw_console_t *hw)
{
   const struct retro_hw_render_callback *cb = video_driver_get_hw_context();
   unsigned dims = video_state_get_ptr()->session_cell_dims;
   int width     = (int)VIDEO_SCALE_W(dims);
   int height    = (int)VIDEO_SCALE_H(dims);
   unsigned mask = SESSION_GL_COLOR_BUFFER_BIT;
   unsigned status;

   if (     SESSION_HW_IS_VULKAN() || SESSION_HW_IS_METAL()
         || (hw->framebuffer && hw->dims == dims))
      return true;
   if (!width || !height || (!session_gl.clear && !session_gl_load()))
      return false;
   session_hw_target_free(hw);

   session_gl.gen_textures(1, &hw->texture);
   session_gl.bind_texture(SESSION_GL_TEXTURE_2D, hw->texture);
   session_gl.tex_parameter(SESSION_GL_TEXTURE_2D,
         SESSION_GL_TEXTURE_MIN_FILTER, SESSION_GL_LINEAR);
   session_gl.tex_parameter(SESSION_GL_TEXTURE_2D,
         SESSION_GL_TEXTURE_MAG_FILTER, SESSION_GL_LINEAR);
   session_gl.tex_image(SESSION_GL_TEXTURE_2D, 0, SESSION_GL_RGBA8,
         width, height, 0, SESSION_GL_RGBA, SESSION_GL_UNSIGNED_BYTE, NULL);
   session_gl.bind_texture(SESSION_GL_TEXTURE_2D, 0);

   session_gl.gen_framebuffers(1, &hw->framebuffer);
   session_gl.bind_framebuffer(SESSION_GL_FRAMEBUFFER, hw->framebuffer);
   session_gl.framebuffer_texture(SESSION_GL_FRAMEBUFFER,
         SESSION_GL_COLOR_ATTACHMENT0, SESSION_GL_TEXTURE_2D, hw->texture, 0);
   if (cb->depth)
   {
      session_gl.gen_renderbuffers(1, &hw->renderbuffer);
      session_gl.bind_renderbuffer(SESSION_GL_RENDERBUFFER, hw->renderbuffer);
      session_gl.renderbuffer_storage(SESSION_GL_RENDERBUFFER,
            cb->stencil ? SESSION_GL_DEPTH24_STENCIL8
                        : SESSION_GL_DEPTH_COMPONENT16, width, height);
      session_gl.bind_renderbuffer(SESSION_GL_RENDERBUFFER, 0);
      session_gl.framebuffer_renderbuffer(SESSION_GL_FRAMEBUFFER,
            SESSION_GL_DEPTH_ATTACHMENT, SESSION_GL_RENDERBUFFER,
            hw->renderbuffer);
      mask |= SESSION_GL_DEPTH_BUFFER_BIT;
      if (cb->stencil)
      {
         session_gl.framebuffer_renderbuffer(SESSION_GL_FRAMEBUFFER,
               SESSION_GL_STENCIL_ATTACHMENT, SESSION_GL_RENDERBUFFER,
               hw->renderbuffer);
         mask |= SESSION_GL_STENCIL_BUFFER_BIT;
      }
   }
   status = session_gl.check_framebuffer(SESSION_GL_FRAMEBUFFER);
   if (status != SESSION_GL_FRAMEBUFFER_COMPLETE)
   {
      RARCH_ERR("[Session] A %ux%u target is not complete (0x%x).\n",
            VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims), status);
      session_gl.bind_framebuffer(SESSION_GL_FRAMEBUFFER, 0);
      session_hw_target_free(hw);
      return false;
   }
   session_gl.disable(SESSION_GL_SCISSOR_TEST);
   session_gl.color_mask(1, 1, 1, 1);
   session_gl.clear_color(0.0f, 0.0f, 0.0f, 0.0f);
   session_gl.clear(mask);
   session_gl.bind_framebuffer(SESSION_GL_FRAMEBUFFER, 0);
   hw->dims = dims;
   return true;
}

bool video_session_hw_supported(enum retro_hw_context_type type)
{
   switch (type)
   {
      case RETRO_HW_CONTEXT_OPENGL:
      case RETRO_HW_CONTEXT_OPENGL_CORE:
      case RETRO_HW_CONTEXT_OPENGLES3:
      case RETRO_HW_CONTEXT_OPENGLES_VERSION:
#ifdef HAVE_VULKAN
      case RETRO_HW_CONTEXT_VULKAN:
#endif
#ifdef HAVE_METAL
      case RETRO_HW_CONTEXT_METAL:
#endif
         return true;
      default:
         break;
   }
   return false;
}

void video_session_hw_begin(void)
{
   session_hw_is_active = true;
}

bool video_session_hw_active(void)
{
   return session_hw_is_active;
}

void video_session_hw_end(void)
{
   /* console 0's target; what is left of it went with the context */
   if (session_gl.clear && session_hw_consoles[0].framebuffer)
      session_hw_target_free(&session_hw_consoles[0]);
#ifdef HAVE_VULKAN
   video_session_vulkan_free();
#endif
#ifdef HAVE_METAL
   video_session_metal_free();
#endif
   memset(session_hw_consoles, 0, sizeof(session_hw_consoles));
   memset(&session_gl, 0, sizeof(session_gl));
   session_hw_is_active = false;
}

bool video_session_hw_request(unsigned console,
      struct retro_hw_render_callback *cb)
{
   const struct retro_hw_render_callback *first =
      video_driver_get_hw_context();

   if (     !session_hw_is_active || !cb || !console
         || console >= VIDEO_SESSION_CONSOLES
         || cb->context_type       != first->context_type
         || cb->version_major      != first->version_major
         || cb->version_minor      != first->version_minor
         || cb->bottom_left_origin != first->bottom_left_origin)
      return false;
   cb->get_current_framebuffer = video_driver_get_current_framebuffer_slot[
      CORE_INSTANCE_CONSOLE_SLOT(console)];
   cb->get_proc_address        = video_driver_get_proc_address;
   session_hw_consoles[console].cb        = *cb;
   session_hw_consoles[console].requested = true;
   return true;
}

bool video_session_hw_negotiation(unsigned console,
      const struct retro_hw_render_context_negotiation_interface *iface)
{
#ifdef HAVE_VULKAN
   if (     session_hw_is_active && SESSION_HW_IS_VULKAN()
         && console && console < VIDEO_SESSION_CONSOLES
         && (!iface || video_session_vulkan_adoptable(iface)))
   {
      session_hw_consoles[console].negotiation = iface;
      return true;
   }
#else
   (void)console;
   (void)iface;
#endif
   return false;
}

/* The console's context_reset, its negotiation first */
static bool session_hw_console_tell(session_hw_console_t *hw)
{
#ifdef HAVE_VULKAN
   if (hw->negotiation)
   {
      const struct retro_hw_render_interface *driver = session_hw_driver();
      if (!driver || !video_session_vulkan_adopt(hw->negotiation, driver))
      {
         RARCH_ERR("[Session] Console %u does not take the first one's"
               " device.\n", (unsigned)(hw - session_hw_consoles) + 1);
         return false;
      }
   }
#endif
   hw->told = true;
   if (hw->cb.context_reset)
      hw->cb.context_reset();
   return true;
}

bool video_session_hw_console_up(unsigned console)
{
   session_hw_console_t *hw = &session_hw_consoles[console];

   if (!hw->requested)
      return !session_hw_is_active;
   if (     !session_hw_target_make(&session_hw_consoles[0])
         || !session_hw_target_make(hw))
      return false;
   hw->up = true;
   return session_hw_console_tell(hw);
}

void video_session_hw_console_down(unsigned console)
{
   session_hw_console_t *hw = &session_hw_consoles[console];

   if (hw->told && hw->cb.context_destroy)
      hw->cb.context_destroy();
   if (session_gl.clear)
      session_hw_target_free(hw);
#ifdef HAVE_VULKAN
   video_session_vulkan_drop(console);
#endif
#ifdef HAVE_METAL
   video_session_metal_drop(console);
#endif
   memset(hw, 0, sizeof(*hw));
}

uintptr_t video_session_hw_framebuffer(unsigned console)
{
   return session_hw_consoles[console].framebuffer;
}

void video_session_hw_context_destroy(void)
{
   unsigned k;

   if (!session_hw_is_active)
      return;
   for (k = VIDEO_SESSION_CONSOLES; k-- > 0;)
   {
      session_hw_console_t *hw = &session_hw_consoles[k];
      if (hw->told && hw->cb.context_destroy)
         hw->cb.context_destroy();
      hw->told = false;
      if (session_gl.clear)
         session_hw_target_free(hw);
   }
   memset(&session_gl, 0, sizeof(session_gl));
#ifdef HAVE_VULKAN
   video_session_vulkan_free();
#endif
#ifdef HAVE_METAL
   video_session_metal_free();
#endif
}

const struct retro_hw_render_interface *video_session_hw_interface(
      unsigned console, const struct retro_hw_render_interface *driver)
{
   const struct retro_hw_render_interface *iface = NULL;
   (void)console;
   (void)driver;
#ifdef HAVE_VULKAN
   iface = video_session_vulkan_interface(console, driver);
#endif
#ifdef HAVE_METAL
   if (!iface)
      iface = video_session_metal_interface(console, driver);
#endif
   return iface;
}

void video_session_hw_context_reset(bool kept)
{
   unsigned k;

   if (!session_hw_is_active)
      return;
#ifdef HAVE_VULKAN
   if (kept && SESSION_HW_IS_VULKAN())
      video_session_vulkan_refresh(session_hw_driver());
#endif
#ifdef HAVE_METAL
   if (kept && SESSION_HW_IS_METAL())
   {
      const struct retro_hw_render_interface *driver = session_hw_driver();
      /* on another GPU; the caller did the same for console 0 */
      for (k = 1; k < VIDEO_SESSION_CONSOLES; k++)
      {
         session_hw_console_t *hw = &session_hw_consoles[k];
         if (!video_session_metal_refresh(k, driver) || !hw->up)
            continue;
         if (hw->told && hw->cb.context_destroy)
            hw->cb.context_destroy();
         hw->told = false;
         session_hw_console_tell(hw);
      }
   }
#endif
   if (!kept)
      memset(&session_gl, 0, sizeof(session_gl));
   for (k = 0; k < VIDEO_SESSION_CONSOLES; k++)
   {
      session_hw_console_t *hw = &session_hw_consoles[k];
      if (!kept)
      {
         /* names of a context that is gone */
         hw->framebuffer  = 0;
         hw->texture      = 0;
         hw->renderbuffer = 0;
         hw->dims         = 0;
      }
      /* before the consoles are up, each gets its target as it is */
      if (k && !hw->up)
         continue;
      if (!k && !session_hw_consoles[1].up)
         continue;
      if (!session_hw_target_make(hw))
         continue;
      if (k && !kept)
         session_hw_console_tell(hw);
   }
}

void video_session_hw_staged(unsigned console)
{
   (void)console;
#ifdef HAVE_VULKAN
   if (SESSION_HW_IS_VULKAN())
      video_session_vulkan_staged(console);
#endif
#ifdef HAVE_METAL
   if (SESSION_HW_IS_METAL())
      video_session_metal_staged(console);
#endif
}

bool video_session_hw_compose(unsigned fresh, bool all)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   const video_poke_interface_t *poke = video_st->poke;
   bool bottom_left = video_driver_get_hw_context()->bottom_left_origin;
   int frame_h      = (int)VIDEO_SCALE_H(video_st->session_frame_dims);
   unsigned cell_w  = VIDEO_SCALE_W(video_st->session_cell_dims);
   unsigned cell_h  = VIDEO_SCALE_H(video_st->session_cell_dims);
   unsigned k;

#ifdef HAVE_VULKAN
   if (SESSION_HW_IS_VULKAN())
      return video_session_vulkan_compose(fresh, all);
#endif
#ifdef HAVE_METAL
   if (SESSION_HW_IS_METAL())
      return video_session_metal_compose(fresh, all);
#endif
   (void)fresh;
   (void)all;
   if (!session_gl.clear || !poke || !poke->get_current_framebuffer)
      return false;

   session_gl.disable(SESSION_GL_SCISSOR_TEST);
   session_gl.color_mask(1, 1, 1, 1);
   session_gl.clear_color(0.0f, 0.0f, 0.0f, 0.0f);
   session_gl.bind_framebuffer(SESSION_GL_FRAMEBUFFER,
         (unsigned)poke->get_current_framebuffer(video_st->data));
   /* The driver's target may be another one each frame, so every cell is
    * copied and nothing of what it held is needed. */
   session_gl.clear(SESSION_GL_COLOR_BUFFER_BIT);
   for (k = 0; k < video_st->session_consoles; k++)
   {
      const video_session_frame_t *frame = &video_st->session_frames[k];
      int x = (int)VIDEO_POS_X(video_st->session_origins[k]);
      int y = (int)VIDEO_POS_Y(video_st->session_origins[k]);
      int w = (int)MIN(frame->width, cell_w);
      int h = (int)MIN(frame->height, cell_h);
      int from;

      if (     frame->data != RETRO_HW_FRAME_BUFFER_VALID
            || !session_hw_consoles[k].framebuffer)
         continue;
      /* a frame taller than its cell keeps its top */
      from = bottom_left ? (int)frame->height - h : 0;
      if (bottom_left)
         y = frame_h - y - h;
      session_gl.bind_framebuffer(SESSION_GL_READ_FRAMEBUFFER,
            session_hw_consoles[k].framebuffer);
      session_gl.blit_framebuffer(0, from, w, from + h, x, y, x + w, y + h,
            SESSION_GL_COLOR_BUFFER_BIT, SESSION_GL_NEAREST);
   }
   session_gl.bind_framebuffer(SESSION_GL_FRAMEBUFFER, 0);
   return true;
}
#endif
