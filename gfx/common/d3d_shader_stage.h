/* D3D10/11 shader creation consumes the bytes synchronously. */
#ifndef GFX_D3D_SHADER_STAGE_H
#define GFX_D3D_SHADER_STAGE_H

#include "d3d_builtin.h"

typedef struct d3d_shader_stage
{
   const void *data;
   size_t size;
   D3DBlob owner;
} d3d_shader_stage_t;

/* A built-in borrows executable storage. Only compiled stages have
 * an owner to release after creating the shader and input layout. */
static bool d3d_shader_stage_load(d3d_shader_stage_t *stage,
      const char *src, size_t size, const void *src_name,
      const char *entry, const char *profile)
{
   bool success;
   if (!entry)
      return true;
   if (src && !src_name)
   {
      stage->data = d3d_builtin_shader_data(src, entry, profile, &stage->size);
      return stage->data != NULL;
   }
   if (src)
      success = d3d_compile(src, size, (LPCSTR)src_name, entry, profile, &stage->owner);
   else
      success = d3d_compile_from_file((LPCWSTR)src_name, entry, profile, &stage->owner);
   if (!success || !stage->owner)
      return false;
   stage->data = stage->owner->lpVtbl->GetBufferPointer(stage->owner);
   stage->size = stage->owner->lpVtbl->GetBufferSize(stage->owner);
   return true;
}

#endif
