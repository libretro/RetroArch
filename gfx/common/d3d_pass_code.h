/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2026 - The RetroArch team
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

#ifndef _D3D_PASS_CODE_H
#define _D3D_PASS_CODE_H

#include <stddef.h>

#include <boolean.h>
#include <retro_atomic.h>
#ifdef HAVE_THREADS
#include <rthreads/rthreads.h>
#endif

/* The bytecode of a preset's stages, for Direct3D 9 to 12: each source
 * is compiled once for the preset however many of its passes have it,
 * and kept in the shader cache, where the next load finds it and
 * compiles nothing. */
struct d3d_pass_code_entry;

typedef struct d3d_pass_codes
{
   struct d3d_pass_code_entry *head;
#ifdef HAVE_THREADS
   slock_t *lock;
   scond_t *cond;
#endif
   char *cache;               /* the shader cache's directory, or NULL */
   retro_atomic_int_t dropped;
} d3d_pass_codes_t;

/* The set's own: it lies there until d3d_pass_codes_free() */
typedef struct d3d_pass_code
{
   const void *data;
   size_t      len;
} d3d_pass_code_t;

bool d3d_pass_codes_init(d3d_pass_codes_t *codes);

/* Nobody waits for the set's compiles any more: those that run say
 * nothing of a source that does not compile. They read no setting, so one
 * may go on while the program ends. */
void d3d_pass_codes_drop(d3d_pass_codes_t *codes);

/* With no compile running. A zeroed set is an empty one. */
void d3d_pass_codes_free(d3d_pass_codes_t *codes);

/* @src compiled for @target ("ps_5_0"), its entry point main; @name is
 * for the compiler's messages. On any thread, several at once: one that
 * asks for what another is compiling waits for it. False when it does
 * not compile. */
bool d3d_pass_code_get(d3d_pass_codes_t *codes, const char *src,
      const char *name, const char *target, d3d_pass_code_t *out);

/* The same for a source in Cg's syntax and its entry point @entry */
bool d3d_pass_code_get_cg(d3d_pass_codes_t *codes, const char *src,
      const char *name, const char *entry, const char *target,
      d3d_pass_code_t *out);

#endif
