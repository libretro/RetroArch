/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2014-2018 - Ali Bouhlel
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

#define CINTERFACE

#include <string.h>

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "d3dcompiler_common.h"
#include "dxgi_common.h"
#include "../../verbosity.h"

#if defined(HAVE_DYLIB) && !defined(__WINRT__)
#include <dynamic/dylib.h>

/* TODO/FIXME - static globals */
static dylib_t     d3dcompiler_dll;
static const char* d3dcompiler_dll_list[] = {
   "D3DCompiler_47.dll", "D3DCompiler_46.dll", "D3DCompiler_45.dll", "D3DCompiler_44.dll",
   "D3DCompiler_43.dll", "D3DCompiler_42.dll", "D3DCompiler_41.dll", "D3DCompiler_40.dll",
   "D3DCompiler_39.dll", "D3DCompiler_38.dll", "D3DCompiler_37.dll", "D3DCompiler_36.dll",
   "D3DCompiler_35.dll", "D3DCompiler_34.dll", "D3DCompiler_33.dll", NULL,
};

static pD3DCompile d3dcompile_fp;

/* Resolves D3DCompile once.  The deferred shader loads compile on the
 * task threads, several at a time, so they call this from the thread
 * that starts the load first and only ever read what it wrote. */
static bool d3d_compiler_resolve(void)
{
   const char** dll_name = d3dcompiler_dll_list;
   if (d3dcompile_fp)
      return true;
   while (!d3dcompiler_dll && *dll_name)
      d3dcompiler_dll = dylib_load(*dll_name++);
   if (!d3dcompiler_dll)
      return false;
   d3dcompile_fp = (pD3DCompile)dylib_proc(d3dcompiler_dll, "D3DCompile");
   return d3dcompile_fp != NULL;
}

HRESULT WINAPI D3DCompile(
      LPCVOID pSrcData,
      SIZE_T  SrcDataSize,
      LPCSTR  pSourceName,
      CONST D3D_SHADER_MACRO* pDefines,
      ID3DInclude*            pInclude,
      LPCSTR                  pEntrypoint,
      LPCSTR                  pTarget,
      UINT                    Flags1,
      UINT                    Flags2,
      ID3DBlob**              ppCode,
      ID3DBlob**              ppErrorMsgs)
{
   if (!d3d_compiler_resolve())
      return d3dcompiler_dll ? TYPE_E_DLLFUNCTIONNOTFOUND
         : TYPE_E_CANTLOADLIBRARY;
   return d3dcompile_fp(
         pSrcData, SrcDataSize, pSourceName,
         pDefines, pInclude, pEntrypoint, pTarget,
         Flags1,   Flags2, ppCode, ppErrorMsgs);
}

HRESULT WINAPI D3DCompileFromFile(
      LPCWSTR                 pFileName,
      const D3D_SHADER_MACRO* pDefines,
      ID3DInclude*            pInclude,
      LPCSTR                  pEntrypoint,
      LPCSTR                  pTarget,
      UINT                    Flags1,
      UINT                    Flags2,
      ID3DBlob**              ppCode,
      ID3DBlob**              ppErrorMsgs)
{
   typedef HRESULT(WINAPI * pD3DCompileFromFile)(
         LPCWSTR, const D3D_SHADER_MACRO*, ID3DInclude*, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob**,
         ID3DBlob**);
   static pD3DCompileFromFile fp;
   const char** dll_name = d3dcompiler_dll_list;
   while (!d3dcompiler_dll && *dll_name)
      d3dcompiler_dll = dylib_load(*dll_name++);

   if (!d3dcompiler_dll)
	   return TYPE_E_CANTLOADLIBRARY;

   if (!fp)
      if (!(fp = (pD3DCompileFromFile)dylib_proc(d3dcompiler_dll,
"D3DCompileFromFile")))
         return TYPE_E_DLLFUNCTIONNOTFOUND;
   return fp(
         pFileName, pDefines, pInclude, pEntrypoint, pTarget, Flags1, Flags2, ppCode, ppErrorMsgs);
}

HRESULT WINAPI
        D3DReflect(LPCVOID pSrcData, SIZE_T SrcDataSize, REFIID pInterface, void** ppReflector)
{
   typedef HRESULT(WINAPI * pD3DCompileFromFile)(LPCVOID, SIZE_T, REFIID, void**);
   static pD3DCompileFromFile fp;

   const char** dll_name = d3dcompiler_dll_list;
   while (!d3dcompiler_dll && *dll_name)
      d3dcompiler_dll = dylib_load(*dll_name++);

   if (!d3dcompiler_dll)
      return TYPE_E_CANTLOADLIBRARY;

   if (!fp)
      if (!(fp = (pD3DCompileFromFile)dylib_proc(d3dcompiler_dll,
"D3DReflect")))
         return TYPE_E_DLLFUNCTIONNOTFOUND;
   return fp(pSrcData, SrcDataSize, pInterface, ppReflector);
}
#endif

bool d3d_compiler_load(void)
{
#if defined(HAVE_DYLIB) && !defined(__WINRT__)
   return d3d_compiler_resolve();
#else
   return true;
#endif
}

UINT32 d3d_compiler_id(void)
{
   UINT32 id = D3D_COMPILER_VERSION;
#if defined(HAVE_DYLIB) && !defined(__WINRT__)
   /* What the linker stamped the library with: a new build of it, in an
    * update of the system or of Wine, has the same file name */
   if (d3d_compiler_resolve())
   {
      const BYTE *base            = (const BYTE*)d3dcompiler_dll;
      const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER*)base;
      if (dos->e_magic == IMAGE_DOS_SIGNATURE)
      {
         const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS*)
            (base + dos->e_lfanew);
         if (nt->Signature == IMAGE_NT_SIGNATURE)
         {
            id = id * 16777619u ^ (UINT32)nt->FileHeader.TimeDateStamp;
            id = id * 16777619u ^ (UINT32)nt->OptionalHeader.CheckSum;
            id = id * 16777619u ^ (UINT32)nt->OptionalHeader.SizeOfImage;
         }
      }
   }
#endif
   return id;
}

bool d3d_compile(const char* src, size_t len,
      LPCSTR src_name, LPCSTR entrypoint, LPCSTR target, D3DBlob* out)
{
   return d3d_compile_for(src, len, src_name, entrypoint, target, out, NULL);
}

bool d3d_compile_for(const char* src, size_t len,
      LPCSTR src_name, LPCSTR entrypoint, LPCSTR target, D3DBlob* out,
      retro_atomic_int_t *dropped)
{
   D3DBlob err = NULL;
#ifdef DEBUG
   UINT compileflags = D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#else
   UINT compileflags = 0;
#endif
   HRESULT hr;

   if (!len)
      len = strlen(src);

   *out = NULL;
   hr   = D3DCompile(src, len, src_name, NULL, NULL,
         entrypoint, target, compileflags, 0, out, &err);
   if (FAILED(hr) && strstr(src, "RSLC_RETRY"))
   {
      /* rslc's text has a form for what D3DCompile refuses of legal GLSL:
       * at 1 the out parameters that a function may not write start as 0,
       * and at 2 a lookup in a loop, which would need the loop unrolled for
       * the level it takes from its neighbours, reads the top level too. */
      static const D3D_SHADER_MACRO retry[2][2] = {
         { { "RSLC_RETRY", "1" }, { NULL, NULL } },
         { { "RSLC_RETRY", "2" }, { NULL, NULL } } };
      unsigned i;
      for (i = 0; i < 2 && FAILED(hr); i++)
      {
         D3DBlob again = NULL;
         Release(*out);
         *out = NULL;
         hr   = D3DCompile(src, len, src_name, retry[i], NULL,
               entrypoint, target, compileflags, 0, out, &again);
         Release(again);
      }
   }
   if (FAILED(hr))
   {
      if (err)
      {
         const char* msg = (const char*)err->lpVtbl->GetBufferPointer(err);
         if (     msg
               && !(dropped && retro_atomic_load_acquire_int(dropped)))
         {
            RARCH_ERR("D3DCompile failed: %s.\n", msg);
            /* Place a breakpoint here, if you want,
               to see shader compilation issues */
         }
         Release(err);
      }
      return false;
   }

   return true;
}

bool d3d_compile_cg(const char* src, size_t len,
      LPCSTR src_name, LPCSTR entrypoint, LPCSTR target, D3DBlob* out,
      retro_atomic_int_t *dropped)
{
#ifdef _XBOX
   /* The console's compiler has neither flag */
   return d3d_compile_for(src, len, src_name, entrypoint, target, out,
         dropped);
#else
   D3DBlob err = NULL;
   HRESULT hr;

   if (!len)
      len = strlen(src);

   hr = D3DCompile(src, len, src_name, NULL, NULL, entrypoint, target,
         D3DCOMPILE_ENABLE_BACKWARDS_COMPATIBILITY, 0, out, &err);
   if (FAILED(hr))
   {
      /* A shader with many unrolled texture fetches (a 29-tap FIR filter)
       * can exceed shader model 3's temporaries as it is compiled by
       * default. The top level, free to use loops, needs fewer. */
      Release(err);
      Release(*out);
      err  = NULL;
      *out = NULL;
      hr   = D3DCompile(src, len, src_name, NULL, NULL, entrypoint, target,
            D3DCOMPILE_ENABLE_BACKWARDS_COMPATIBILITY
            | D3DCOMPILE_OPTIMIZATION_LEVEL3
            | D3DCOMPILE_PREFER_FLOW_CONTROL, 0, out, &err);
   }
   if (FAILED(hr) && !(dropped && retro_atomic_load_acquire_int(dropped)))
      RARCH_ERR("D3DCompile failed: %s.\n", err
            ? (const char*)err->lpVtbl->GetBufferPointer(err)
            : "no compiler");
   Release(err);
   return SUCCEEDED(hr);
#endif
}

bool d3d_compile_from_file(LPCWSTR filename,
      LPCSTR entrypoint, LPCSTR target, D3DBlob* out)
{
   D3DBlob err = NULL;
#ifdef DEBUG
   UINT compileflags = D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#else
   UINT compileflags = 0;
#endif

   if (FAILED(D3DCompileFromFile(
             filename, NULL, NULL, entrypoint,
             target, compileflags, 0, out, &err)))
   {
      if (err)
      {
         const char* msg = (const char*)err->lpVtbl->GetBufferPointer(err);
         if (msg)
            RARCH_ERR("D3DCompile failed: %s.\n", msg);
         Release(err);
      }
      return false;
   }

   return true;
}
