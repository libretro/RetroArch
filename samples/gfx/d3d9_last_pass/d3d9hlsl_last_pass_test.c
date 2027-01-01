/* gfx/drivers/d3d9hlsl.c's preset setup (d3d9_last_pass_cases.h has the
 * cases): a stock pass is appended after the last pass only when drawing
 * that pass straight to the backbuffer would give a different image. */

#include "../../../gfx/drivers/d3d9hlsl.c"
#include "d3d9_last_pass_cases.h"

static bool preset_init(d3d9_video_t *d3d, const char *path)
{
   return d3d9_hlsl_preset_read(&d3d->shader, path, NULL, NULL);
}

int main(void)
{
   return run_cases(preset_init);
}
