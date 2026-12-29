/* Stand-in: what gfx/drivers_context/emscripten*_ctx.c needs of the SDK. */
#ifndef CTX_STAND_IN_HTML5_H
#define CTX_STAND_IN_HTML5_H
#include <stdint.h>
#include <emscripten/emscripten.h>
typedef uintptr_t EMSCRIPTEN_WEBGL_CONTEXT_HANDLE;
typedef struct
{
   int alpha, depth, stencil, antialias, powerPreference;
   int majorVersion, minorVersion, enableExtensionsByDefault;
   int explicitSwapControl, renderViaOffscreenBackBuffer;
   int proxyContextToMainThread;
} EmscriptenWebGLContextAttributes;
#define EM_WEBGL_POWER_PREFERENCE_HIGH_PERFORMANCE 2
#define EMSCRIPTEN_WEBGL_CONTEXT_PROXY_DISALLOW 0
void emscripten_webgl_init_context_attributes(EmscriptenWebGLContextAttributes *a);
EMSCRIPTEN_WEBGL_CONTEXT_HANDLE emscripten_webgl_create_context(const char *t,
      const EmscriptenWebGLContextAttributes *a);
int emscripten_webgl_destroy_context(EMSCRIPTEN_WEBGL_CONTEXT_HANDLE ctx);
int emscripten_webgl_make_context_current(EMSCRIPTEN_WEBGL_CONTEXT_HANDLE ctx);
int emscripten_webgl_get_drawing_buffer_size(EMSCRIPTEN_WEBGL_CONTEXT_HANDLE ctx,
      int *width, int *height);
#endif
