#ifdef D3D_BUILTIN_TEST
/* Exercise the production source keys, immutable blobs and COM lifetime. */
#define main source_dump_main
#include "../../../tools/d3d_shader_sources.c"
#undef main
#include "../../../gfx/common/d3d_builtin.h"
#include <assert.h>
#include <d3d9.h>
#include "../../../gfx/include/dxsdk/d3d11.h"
/* Whether @code's constant table names @name: what d3d9_hlsl finds
 * each register by */
static int d3d9_names(const void *code, size_t bytes, const char *name)
{
   size_t i, n = strlen(name) + 1;
   if (strncmp((const char*)code + 8, "CTAB", 4))
      return 0;
   for (i = 12; i + n <= bytes; i++)
      if (!memcmp((const char*)code + i, name, n))
         return 1;
   return 0;
}
int main(void)
{
   struct shader_case { const char *program, *entry, *profile, *source; };
   struct shader_case cases[] = {
#include ".generated/d3d_builtin_cases.h"
   };
   /* The constants d3d9_hlsl sets by name */
   static const struct { const char *program, *entry, *name; } named9[] = {
      { "d3d9_stock", "main_vertex", "modelViewProj" },
      { "d3d9_ribbon", "main_vertex", "Ribbon" },
      { "d3d9_ribbon_simple", "main_vertex", "time" },
      { "d3d9_ribbon_simple", "main_fragment", "alpha" },
      { "d3d9_simple_snow", "main_vertex", "modelViewProj" },
      { "d3d9_simple_snow", "main_vertex", "OutputSize" },
      { "d3d9_snow", "main_vertex", "OutputSize" },
      { "d3d9_bokeh", "main_vertex", "time" },
      { "d3d9_snowflake", "main_vertex", "OutputSize" },
      { "d3d9_views_ps_rect", "main_fragment", "views_c" },
      { "d3d9_views_ps_blend", "main_fragment", "views_c" },
      { "d3d9_bloom", "main_fragment", "p" }
   };
   size_t i, j, count9 = 0, stages9 = 0, names9 = 0;
   ID3D11Device *device = NULL;
   IDirect3D9 *d3d9 = Direct3DCreate9(D3D_SDK_VERSION);
   IDirect3DDevice9 *device9 = NULL;
   D3DPRESENT_PARAMETERS pp;
   D3DCAPS9 caps;
   assert(SUCCEEDED(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL,
            0, NULL, 0, D3D11_SDK_VERSION, &device, NULL, NULL)));
   memset(&pp, 0, sizeof(pp));
   pp.Windowed         = TRUE;
   pp.SwapEffect       = D3DSWAPEFFECT_DISCARD;
   pp.BackBufferWidth  = 16;
   pp.BackBufferHeight = 16;
   pp.hDeviceWindow    = GetDesktopWindow();
   assert(d3d9);
   assert(SUCCEEDED(d3d9->lpVtbl->CreateDevice(d3d9, D3DADAPTER_DEFAULT,
            D3DDEVTYPE_HAL, pp.hDeviceWindow,
            D3DCREATE_SOFTWARE_VERTEXPROCESSING, &pp, &device9)));
   assert(SUCCEEDED(device9->lpVtbl->GetDeviceCaps(device9, &caps)));
   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
   {
      D3DBlob named = NULL, keyed = NULL;
      void *unknown = NULL;
      const void *data;
      assert(d3d_builtin_shader_named(cases[i].program, cases[i].entry, cases[i].profile, &named));
      data = named->lpVtbl->GetBufferPointer(named);
      assert(named->lpVtbl->GetBufferSize(named) > 16);
      assert(SUCCEEDED(named->lpVtbl->QueryInterface(named, &IID_IUnknown, &unknown)));
      assert(unknown == named);
      assert(named->lpVtbl->Release(named) == 1);
      if (cases[i].source)
      {
         assert(d3d_builtin_shader(cases[i].source, 0, cases[i].entry, cases[i].profile, &keyed));
         assert(keyed->lpVtbl->GetBufferPointer(keyed) == data);
         keyed->lpVtbl->Release(keyed);
         assert(d3d_builtin_shader(cases[i].source, strlen(cases[i].source)+1,
                  cases[i].entry, cases[i].profile, &keyed));
         keyed->lpVtbl->Release(keyed);
      }
      if (cases[i].profile[3] == '4' || cases[i].profile[3] == '5')
      {
         IUnknown *shader = NULL;
         size_t bytes = named->lpVtbl->GetBufferSize(named);
         HRESULT result;
         switch (cases[i].profile[0])
         {
            case 'v': result = device->lpVtbl->CreateVertexShader(device,
                         data, bytes, NULL, (ID3D11VertexShader**)&shader); break;
            case 'p': result = device->lpVtbl->CreatePixelShader(device,
                         data, bytes, NULL, (ID3D11PixelShader**)&shader); break;
            case 'g': result = device->lpVtbl->CreateGeometryShader(device,
                         data, bytes, NULL, (ID3D11GeometryShader**)&shader); break;
            default: result = device->lpVtbl->CreateComputeShader(device,
                         data, bytes, NULL, (ID3D11ComputeShader**)&shader); break;
         }
         assert(SUCCEEDED(result));
         shader->lpVtbl->Release(shader);
      }
      /* d3d9_hlsl's: the device takes each its model reaches, and the
       * driver reads the same bytes with no wrapper */
      if (!strncmp(cases[i].program, "d3d9_", 5))
      {
         IUnknown *shader = NULL;
         size_t bytes     = 0;
         unsigned model   = (unsigned)(cases[i].profile[3] - '0');
         count9++;
         assert(d3d_builtin_shader_data(cases[i].program, cases[i].entry,
                  cases[i].profile, &bytes) == data);
         assert(bytes == named->lpVtbl->GetBufferSize(named));
         for (j = 0; j < sizeof(named9) / sizeof(named9[0]); j++)
            if (     !strcmp(named9[j].program, cases[i].program)
                  && !strcmp(named9[j].entry, cases[i].entry))
            {
               assert(d3d9_names(data, bytes, named9[j].name));
               names9++;
            }
         if (cases[i].profile[0] == 'v'
               && caps.VertexShaderVersion >= D3DVS_VERSION(model, 0))
         {
            assert(SUCCEEDED(device9->lpVtbl->CreateVertexShader(device9,
                        (const DWORD*)data, (IDirect3DVertexShader9**)&shader)));
            shader->lpVtbl->Release(shader);
            stages9++;
         }
         else if (cases[i].profile[0] == 'p'
               && caps.PixelShaderVersion >= D3DPS_VERSION(model, 0))
         {
            assert(SUCCEEDED(device9->lpVtbl->CreatePixelShader(device9,
                        (const DWORD*)data, (IDirect3DPixelShader9**)&shader)));
            shader->lpVtbl->Release(shader);
            stages9++;
         }
      }
      assert(named->lpVtbl->Release(named) == 0);
   }
   /* 12 names at shader model 2, and 10 at 3, which has no views */
   assert(names9 == 22);
   assert(count9 == 36);
   assert(stages9 == count9 || caps.PixelShaderVersion < D3DPS_VERSION(3, 0));
   /* The Xbox 360's set: every d3d9_hlsl program once, each a container
    * of the console's (its words in the console's byte order) with a
    * constant table right behind the header */
   {
      static const char *const x360[][2] = {
         { "d3d9_stock", "main_vertex" }, { "d3d9_stock", "main_fragment" },
         { "d3d9_plastic", "main" }, { "d3d9_font_plastic", "main" },
         { "d3d9_views_ps_rect", "main_fragment" },
         { "d3d9_views_ps_blend", "main_fragment" },
         { "d3d9_views_ps_layer", "main_fragment" },
         { "d3d9_bloom", "main_fragment" },
         { "d3d9_ribbon", "main_vertex" }, { "d3d9_ribbon", "main_fragment" },
         { "d3d9_ribbon_simple", "main_vertex" },
         { "d3d9_ribbon_simple", "main_fragment" },
         { "d3d9_simple_snow", "main_vertex" },
         { "d3d9_simple_snow", "main_fragment" },
         { "d3d9_snow", "main_vertex" }, { "d3d9_snow", "main_fragment" },
         { "d3d9_bokeh", "main_vertex" }, { "d3d9_bokeh", "main_fragment" },
         { "d3d9_snowflake", "main_vertex" },
         { "d3d9_snowflake", "main_fragment" } };
      for (i = 0; i < sizeof(x360) / sizeof(x360[0]); i++)
      {
         size_t x360_bytes         = 0;
         int x360_vertex           = !strcmp(x360[i][1], "main_vertex");
         unsigned x360_magic       = x360_vertex ? 0x102A1101u : 0x102A1100u;
         const unsigned *x360_code = (const unsigned*)d3d_builtin_shader_data(
               x360[i][0], x360[i][1], x360_vertex ? "xvs_3_0" : "xps_3_0",
               &x360_bytes);
         assert(x360_code && x360_bytes >= 44 && !(x360_bytes & 3));
         assert((unsigned)x360_code[0] == (unsigned)x360_magic);
         assert((size_t)(unsigned)x360_code[1] + (unsigned)x360_code[2] == x360_bytes);
         assert((unsigned)x360_code[4] == 36u && (unsigned)x360_code[9] >= 28u);
         assert((unsigned)x360_code[10] == 0x1Cu);
         assert(!d3d_builtin_shader_data(x360[i][0], x360[i][1],
                  x360_vertex ? "xps_3_0" : "xvs_3_0", NULL));
      }
   }
   device9->lpVtbl->Release(device9);
   d3d9->lpVtbl->Release(d3d9);
   device->lpVtbl->Release(device);
   printf("PASS: %lu native stages, %lu of d3d9_hlsl's on a Direct3D 9 device, "
         "source lookup, borrowed bytes and COM lifetime\n",
         (unsigned long)(sizeof(cases) / sizeof(cases[0])),
         (unsigned long)stages9);
   return 0;
}

#else
#include "../../../gfx/common/d3d_builtin.h"
#include <assert.h>
#include <stdio.h>
int main(void)
{
   D3DBlob blob = NULL;
   static const char *entries[] = {
      "VSMain", "PSRect", "PSLayer", "PSAnaglyph", "PSInterlaced", "PSCompose"
   };
   unsigned model, i;
   for (model = 4; model <= 6; model++)
      for (i = 0; i < sizeof(entries) / sizeof(entries[0]); i++)
      {
         char profile[7];
         snprintf(profile, sizeof(profile), "%cs_%u_0", i ? 'p' : 'v', model);
         assert(d3d_builtin_shader_named("views", entries[i], profile, &blob));
         blob->lpVtbl->Release(blob);
      }
   assert(!d3d_builtin_shader_named("opaque", "VSMain", "vs_2_0", &blob));
   assert(!d3d_builtin_shader_named("opaque", "VSMain", "vs_3_0", &blob));
   /* d3d9_hlsl's own, at both shader models */
   for (model = 2; model <= 3; model++)
   {
      static const char *programs[] = {
         "d3d9_stock", "d3d9_ribbon", "d3d9_ribbon_simple",
         "d3d9_simple_snow", "d3d9_snow", "d3d9_bokeh", "d3d9_snowflake"
      };
      char profile[7];
      for (i = 0; i < sizeof(programs) / sizeof(programs[0]); i++)
      {
         snprintf(profile, sizeof(profile), "vs_%u_0", model);
         assert(d3d_builtin_shader_data(programs[i], "main_vertex", profile, NULL));
         snprintf(profile, sizeof(profile), "ps_%u_0", model);
         assert(d3d_builtin_shader_data(programs[i], "main_fragment", profile, NULL));
      }
      assert(d3d_builtin_shader_data("d3d9_plastic", "main", profile, NULL));
      assert(d3d_builtin_shader_data("d3d9_bloom", "main_fragment", profile, NULL));
   }
   assert(d3d_builtin_shader_data("d3d9_font_plastic", "main", "ps_3_0", NULL));
   assert(!d3d_builtin_shader_data("d3d9_font_plastic", "main", "ps_2_0", NULL));
   assert(d3d_builtin_shader_data("d3d9_views_ps_rect", "main_fragment", "ps_2_0", NULL));
   assert(d3d_builtin_shader_data("d3d9_views_ps_blend", "main_fragment", "ps_2_0", NULL));
   assert(d3d_builtin_shader_data("d3d9_views_ps_layer", "main_fragment", "ps_2_0", NULL));
   assert(!d3d_builtin_shader_named("planar11", "main", "cs_6_0", &blob));
   assert(!d3d_builtin_shader_named("planar", "PSMain", "ps_4_0", &blob));
   assert(d3d_builtin_shader_named("opaque", "VSMain", "vs_4_0", &blob));
   blob->lpVtbl->Release(blob);
   assert(d3d_builtin_shader_named("mask_array", "PSMain", "ps_4_0", &blob));
   blob->lpVtbl->Release(blob);
   assert(d3d_builtin_shader_named("planar11", "main", "cs_5_0", &blob));
   blob->lpVtbl->Release(blob);
   assert(d3d_builtin_shader_named("planar12", "main", "cs_6_0", &blob));
   blob->lpVtbl->Release(blob);
   puts("PASS: production catalog omits unused fallbacks and retains native paths");
   return 0;
}
#endif
