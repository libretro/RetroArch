/* Host macro expansion must never leak C tokens into runtime shader text. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define bool host_bool_marker
#define true host_true_marker
#define false host_false_marker
#include "../../../gfx/common/music_visualizer_glsl.h"
#include "../../../gfx/drivers/d3d_sm4_shaders/music_mesh_sm4.hlsl.h"
static void check_source(char *source)
{
   assert(source && strlen(source) > 3000);
   assert(!strstr(source, "host_bool_marker") && !strstr(source, "host_true_marker")
         && !strstr(source, "host_false_marker") && !strstr(source, "_Bool"));
   free(source);
}
int main(void)
{
   check_source(gfx_music_deform_glsl());
   check_source(gfx_music_deform_source(music_hlsl_prefix, music_hlsl_suffix));
   puts("PASS: C89 shader literals and host boolean macros preserve GLSL/HLSL source");
   return 0;
}
