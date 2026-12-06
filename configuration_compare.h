/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2026 - The RetroArch team
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Foundation,
 *  either version 3 of the License, or (at your option) any later version.
 */

#ifndef RARCH_CONFIGURATION_COMPARE_H
#define RARCH_CONFIGURATION_COMPARE_H

#include <stddef.h>
#include <boolean.h>
#include <libretro.h>
#include <retro_common_api.h>
#include <string/stdstring.h>

#include "input/input_defines.h"
#include "input/input_types.h"

static INLINE bool config_bool_differs(bool a, bool b)
{
   return a != b;
}

static INLINE bool config_int_differs(int a, int b)
{
   return a != b;
}

static INLINE bool config_uint_differs(unsigned a, unsigned b)
{
   return a != b;
}

static INLINE bool config_size_differs(size_t a, size_t b)
{
   return a != b;
}

static INLINE bool config_float_differs(float a, float b)
{
   return a != b;
}

static INLINE bool config_string_differs(const char *a, const char *b)
{
   return !string_is_equal(a, b);
}

static INLINE bool config_bind_differs(
      const struct retro_keybind *a, const struct retro_keybind *b)
{
   return a->joyaxis != b->joyaxis
       || a->joykey  != b->joykey
       || RETRO_KEYBIND_KEY(a) != RETRO_KEYBIND_KEY(b)
       || RETRO_KEYBIND_MBUTTON(a) != RETRO_KEYBIND_MBUTTON(b);
}

#endif
