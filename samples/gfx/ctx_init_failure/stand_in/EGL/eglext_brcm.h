/* Stand-in: what gfx/drivers_context/vc_egl_ctx.c needs of Broadcom's
 * extensions, and of the VideoCore beyond tools/platform_stubs. */
#ifndef CTX_STAND_IN_EGLEXT_BRCM_H
#define CTX_STAND_IN_EGLEXT_BRCM_H
#include <EGL/eglext.h>
#include <bcm_host.h>
typedef struct
{
   DISPMANX_ELEMENT_HANDLE_T element;
   int width, height;
} EGL_DISPMANX_WINDOW_T;
typedef struct { int32_t width, height; } DISPMANX_MODEINFO_T;
int vc_dispmanx_display_get_info(DISPMANX_DISPLAY_HANDLE_T display,
      DISPMANX_MODEINFO_T *info);
int vc_dispmanx_vsync_callback(DISPMANX_DISPLAY_HANDLE_T display,
      DISPMANX_CALLBACK_FUNC_T cb, void *arg);
#endif
