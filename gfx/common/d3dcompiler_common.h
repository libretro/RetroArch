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

#ifndef _D3DCOMPILER_COMMON_H
#define _D3DCOMPILER_COMMON_H

#include <retro_inline.h>
#include <retro_atomic.h>
#include <boolean.h>

#include "../include/dxsdk/d3dcompiler.h"
#include "../include/dxsdk/d3dcommon.h"

typedef ID3DBlob*                D3DBlob;

/* Loads the compiler now rather than at the first compile, so threads
 * compiling at once find it loaded.  False when it cannot be had. */
bool d3d_compiler_load(void);

/* A number that tells the compiler that d3d_compile() uses from other
 * ones and other builds of it, the same in every run */
UINT32 d3d_compiler_id(void);

bool d3d_compile(const char* src, size_t len,
      LPCSTR src_name, LPCSTR entrypoint, LPCSTR target, D3DBlob* out);

/* The same, saying nothing of a source that does not compile once
 * @dropped, if given, is set */
bool d3d_compile_for(const char* src, size_t len,
      LPCSTR src_name, LPCSTR entrypoint, LPCSTR target, D3DBlob* out,
      retro_atomic_int_t *dropped);

/* The same for @src in Cg's syntax, as Direct3D 9's presets have it */
bool d3d_compile_cg(const char* src, size_t len,
      LPCSTR src_name, LPCSTR entrypoint, LPCSTR target, D3DBlob* out,
      retro_atomic_int_t *dropped);

bool d3d_compile_from_file(LPCWSTR filename, LPCSTR entrypoint, LPCSTR target, D3DBlob* out);

#endif
