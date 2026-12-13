/* A canvas with no layout box keeps the size the page gave it. */
#include <assert.h>
#include <stdio.h>
#include <emscripten.h>

void PlatformEmscriptenCanvasInit(void);
void PlatformEmscriptenWatchCanvasSizeAndDpr(double *dpr);

static int cb_width, cb_height, cb_calls;

EMSCRIPTEN_KEEPALIVE
void platform_emscripten_update_canvas_dimensions_cb(int width, int height,
      double *dpr)
{
   cb_width  = width;
   cb_height = height;
   cb_calls++;
}

int main(void)
{
   double dpr = 0.0;

   PlatformEmscriptenCanvasInit();
   assert(EM_ASM_INT({ return Module.canvas.width; })  == 640);
   assert(EM_ASM_INT({ return Module.canvas.height; }) == 480);

   PlatformEmscriptenWatchCanvasSizeAndDpr(&dpr);
   assert(cb_calls == 1 && cb_width == 640 && cb_height == 480);

   EM_ASM({ CanvasTest.resize(0, 0); });
   assert(cb_calls == 1);

   EM_ASM({ CanvasTest.resize(800, 600); });
   assert(cb_calls == 2 && cb_width == 800 && cb_height == 600);

   puts("Emscripten canvas size: detached canvas keeps its size PASS");
   return 0;
}
