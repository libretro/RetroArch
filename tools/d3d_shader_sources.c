/* Offline source extraction; compile as C, never part of the frontend. */
#include <stdio.h>
#include <string.h>
#include "../gfx/common/menu_ribbon_shader.h"
#include "../gfx/drivers/d3d_sm4_shaders/music_mesh_sm4.hlsl.h"
static const char shader_opaque[] =
#include "../gfx/drivers/d3d_sm5_shaders/opaque_sm5.hlsl.h"
;
static const char shader_mesh[] =
#include "../gfx/drivers/d3d_sm4_shaders/mesh_sm4.hlsl.h"
;
static const char shader_sprite[] =
#include "../gfx/drivers/d3d_sm4_shaders/sprite_sm4.hlsl.h"
;
static const char shader_views[] =
#include "../gfx/drivers/d3d_sm4_shaders/views_sm4.hlsl.h"
;
static const char shader_hdr[] =
#include "../gfx/drivers/d3d_sm5_shaders/hdr_sm5.hlsl.h"
;
static const char shader_mipmapgen[] =
#include "../gfx/drivers/d3d_sm5_shaders/mipmapgen_sm5.h"
;
static const char shader_planar11[] =
#include "../gfx/drivers/d3d_sm5_shaders/planar_d3d11.hlsl.h"
;
#define D3D11_PLANAR_ARRAY
static const char shader_planar11_array[] =
#include "../gfx/drivers/d3d_sm5_shaders/planar_d3d11.hlsl.h"
;
#undef D3D11_PLANAR_ARRAY
static const char shader_planar12[] =
#include "../gfx/drivers/d3d_sm5_shaders/planar_d3d12.hlsl.h"
;
static const char shader_nv12[] =
#include "../gfx/drivers/d3d_sm5_shaders/nv12_d3d12.hlsl.h"
;
static const char shader_ribbon_simple[] =
#include "../gfx/drivers/d3d_sm4_shaders/effects/ribbon_simple_sm4.hlsl.h"
;
static const char shader_simple_snow[] =
#include "../gfx/drivers/d3d_sm4_shaders/effects/simple_snow_sm4.hlsl.h"
;
static const char shader_snow[] =
#include "../gfx/drivers/d3d_sm4_shaders/effects/snow_sm4.hlsl.h"
;
static const char shader_bokeh[] =
#include "../gfx/drivers/d3d_sm4_shaders/effects/bokeh_sm4.hlsl.h"
;
static const char shader_snowflake[] =
#include "../gfx/drivers/d3d_sm4_shaders/effects/snowflake_sm4.hlsl.h"
;
#include "../gfx/drivers/d3d_sm4_shaders/effects/bloom_sm4.hlsl.h"
/* d3d9_hlsl's programs, by the names its catalog has them under. CG()
 * is each backend's shaders_common.h's, and a harness that includes
 * this file takes its own later. */
#ifndef CG
#define CG(src) "" #src
#define D3D9_SOURCES_CG
#endif
#include "../gfx/drivers/d3d_sm3_shaders/d3d9_stock_sm3.hlsl.h"
#include "../gfx/drivers/d3d_sm3_shaders/effects/ribbon_sm3.hlsl.h"
#include "../gfx/drivers/d3d_sm3_shaders/effects/ribbon_simple_sm3.hlsl.h"
#include "../gfx/drivers/d3d_sm3_shaders/effects/simple_snow_sm3.hlsl.h"
#include "../gfx/drivers/d3d_sm3_shaders/effects/snow_sm3.hlsl.h"
#include "../gfx/drivers/d3d_sm3_shaders/effects/bokeh_sm3.hlsl.h"
#include "../gfx/drivers/d3d_sm3_shaders/effects/snowflake_sm3.hlsl.h"
#include "../gfx/drivers/d3d_sm3_shaders/effects/bloom_sm3.hlsl.h"
#include "../gfx/drivers/d3d_sm3_shaders/effects/xmb_plastic_sm3.h"
#include "../gfx/drivers/d3d_sm2_shaders/views_sm2.hlsl.h"
#ifdef D3D9_SOURCES_CG
#undef CG
#undef D3D9_SOURCES_CG
#endif
static const char *ribbon_source(void) { static char ribbon[4096]; return
#include "../gfx/drivers/d3d_sm4_shaders/effects/ribbon_sm4.hlsl.h"
;}
static const char *music_source(void)
{
   static const char entry[] = "float4 PSMainHDR(MusicOut i):SV_TARGET { if(any(abs(i.source)>1.0)) discard; return SpriteEncodeHDR(i.color); }\n";
   const char *begin = strstr(shader_sprite, "cbuffer SpriteHDR");
   const char *end = begin ? strstr(begin, "float4 PSMainHDR") : NULL;
   char *base, *source;
   size_t n, hdr;
   if (!end) return NULL;
   base = gfx_music_deform_source(music_hlsl_prefix, music_hlsl_suffix);
   if (!base) return NULL;
   n = strlen(base); hdr = (size_t)(end - begin);
   source = (char*)malloc(n + hdr + sizeof(entry));
   if (source)
   {
      memcpy(source, base, n);
      memcpy(source + n, begin, hdr);
      memcpy(source + n + hdr, entry, sizeof(entry));
   }
   free(base);
   return source;
}
static const char *d3d9_source(const char *name)
{
   static char plastic[2][1536];
   bool font = !strcmp(name, "d3d9_font_plastic");
   if (!strcmp(name, "d3d9_stock")) return stock_hlsl_program;
   if (!strcmp(name, "d3d9_ribbon")) return hlsl_ribbon_program();
   if (!strcmp(name, "d3d9_ribbon_simple")) return hlsl_ribbon_simple_program;
   if (!strcmp(name, "d3d9_simple_snow")) return hlsl_simple_snow_program;
   if (!strcmp(name, "d3d9_snow")) return hlsl_snow_program;
   if (!strcmp(name, "d3d9_bokeh")) return hlsl_bokeh_program;
   if (!strcmp(name, "d3d9_snowflake")) return hlsl_snowflake_program;
   if (!strcmp(name, "d3d9_bloom")) return bloom_sm3_ps_source;
   if (!strcmp(name, "d3d9_views_ps_rect")) return d3d9_views_ps_rect;
   if (!strcmp(name, "d3d9_views_ps_blend")) return d3d9_views_ps_blend;
   if (!strcmp(name, "d3d9_views_ps_layer")) return d3d9_views_ps_layer;
   if (font || !strcmp(name, "d3d9_plastic"))
      return xmb_plastic_source(plastic[font], sizeof(plastic[font]),
            XMB_PLASTIC_SM3_PREFIX, "return plastic;}", font)
         ? plastic[font] : NULL;
   return NULL;
}
int main(int argc, char **argv) {
   const char *source = NULL;
   if (argc != 2) return 2;
   if (!strncmp(argv[1], "d3d9_", 5)) source = d3d9_source(argv[1]);
   if (!strcmp(argv[1], "opaque")) source = shader_opaque;
   if (!strcmp(argv[1], "mesh")) source = shader_mesh;
   if (!strcmp(argv[1], "music_mesh")) source = music_source();
   if (!strcmp(argv[1], "sprite")) source = shader_sprite;
   if (!strcmp(argv[1], "views")) source = shader_views;
   if (!strcmp(argv[1], "hdr")) source = shader_hdr;
   if (!strcmp(argv[1], "mipmapgen")) source = shader_mipmapgen;
   if (!strcmp(argv[1], "planar11")) source = shader_planar11;
   if (!strcmp(argv[1], "planar11_array")) source = shader_planar11_array;
   if (!strcmp(argv[1], "planar12")) source = shader_planar12;
   if (!strcmp(argv[1], "nv12")) source = shader_nv12;
   if (!strcmp(argv[1], "ribbon_simple")) source = shader_ribbon_simple;
   if (!strcmp(argv[1], "simple_snow")) source = shader_simple_snow;
   if (!strcmp(argv[1], "snow")) source = shader_snow;
   if (!strcmp(argv[1], "bokeh")) source = shader_bokeh;
   if (!strcmp(argv[1], "snowflake")) source = shader_snowflake;
   if (!strcmp(argv[1], "ribbon")) source = ribbon_source();
   if (!strcmp(argv[1], "bloom_vs")) source = bloom_vs_source;
   if (!strcmp(argv[1], "bloom_ps")) source = bloom_ps_source;
   if (!source) return 2;
   return fwrite(source, 1, strlen(source), stdout) != strlen(source);
}
