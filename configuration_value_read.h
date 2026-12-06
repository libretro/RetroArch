/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2026 - The RetroArch team
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Foundation,
 *  either version 3 of the License, or (at your option) any later version.
 */

#ifndef RARCH_CONFIGURATION_VALUE_READ_H
#define RARCH_CONFIGURATION_VALUE_READ_H

#include <file/config_file.h>
#include <retro_inline.h>
#include <string/stdstring.h>

static INLINE void config_read_bool_value(
      config_file_t *conf, const char *key, bool *value)
{
   bool tmp = false;
   if (config_get_bool(conf, key, &tmp))
      *value = tmp;
}

static INLINE void config_read_int_value(
      config_file_t *conf, const char *key, int *value)
{
   int tmp = 0;
   if (config_get_int(conf, key, &tmp))
      *value = tmp;
}

static INLINE void config_read_uint_value(
      config_file_t *conf, const char *key, unsigned *value)
{
   int tmp = 0;
   if (config_get_int(conf, key, &tmp))
   {
      if (tmp < 0 && string_is_equal(key, "audio_wasapi_sh_buffer_length"))
         *value = 0;
      else
         *value = (unsigned)tmp;
   }
}

static INLINE void config_read_size_value(
      config_file_t *conf, const char *key, size_t *value)
{
   size_t tmp = 0;
   if (config_get_size_t(conf, key, &tmp))
      *value = tmp;
   if (string_is_equal(key, "rewind_buffer_size") && *value < 10000)
      *value = *value * 1024 * 1024;
}

static INLINE void config_read_float_value(
      config_file_t *conf, const char *key, float *value)
{
   float tmp = 0.0f;
   if (config_get_float(conf, key, &tmp))
      *value = tmp;
}

#endif
