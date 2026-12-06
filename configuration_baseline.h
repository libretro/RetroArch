/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2026 - The RetroArch team
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Foundation,
 *  either version 3 of the License, or (at your option) any later version.
 */

#ifndef RARCH_CONFIGURATION_BASELINE_H
#define RARCH_CONFIGURATION_BASELINE_H

#include <stddef.h>
#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

#ifdef HAVE_CONFIGFILE
enum config_baseline_type
{
   CONFIG_BASELINE_BOOL,
   CONFIG_BASELINE_INT,
   CONFIG_BASELINE_INT_HI,
   CONFIG_BASELINE_INT_LO,
   CONFIG_BASELINE_UINT,
   CONFIG_BASELINE_UINT_HI,
   CONFIG_BASELINE_UINT_LO,
   CONFIG_BASELINE_SIZE,
   CONFIG_BASELINE_FLOAT,
   CONFIG_BASELINE_STRING,
   CONFIG_BASELINE_PATH
};

typedef struct config_baseline config_baseline_t;
struct settings;
struct retro_keybind;
struct rarch_setting;

/* Reads registered numeric, array-string and path settings, including
 * supported numeric settings stored outside settings_t. Defaults must be
 * captured before the global configuration is loaded. Some loader
 * transformations are not yet applied. Recreate after file changes. */
config_baseline_t *config_baseline_new(
      const char *path, const struct settings *defaults);
void config_baseline_free(config_baseline_t *baseline);

/* Returns false for an unsupported value or an unavailable baseline.
 * The raw snapshot must not be used as a final menu comparison until
 * loader migrations and normalization have been applied. */
bool config_baseline_compare_raw(const config_baseline_t *baseline,
      const struct settings *current, const void *value,
      enum config_baseline_type type, bool *differs);

bool config_baseline_compare_string_raw(const config_baseline_t *baseline,
      const struct settings *current, const char *value,
      size_t capacity, bool *differs);

/* Compares supported strings after the loader's pure path normalization.
 * Returns false when a path requires context-dependent migration. */
bool config_baseline_compare_string(const config_baseline_t *baseline,
      const struct settings *current, const char *value,
      size_t capacity, bool *differs);

/* The supplied array contains MAX_USERS * RARCH_BIND_LIST_END defaults,
 * captured after input defaults are initialized and before config loading. */
bool config_baseline_read_binds(config_baseline_t *baseline,
      const struct retro_keybind *defaults);
bool config_baseline_compare_bind(const config_baseline_t *baseline,
      unsigned user, unsigned bind, const struct retro_keybind *current,
      bool *differs);

#ifdef HAVE_MENU
/* Returns false when this menu setting cannot be compared. */
bool config_baseline_compare_setting(const config_baseline_t *baseline,
      const struct settings *current, const struct rarch_setting *setting,
      bool *differs);

/* Refresh on menu entry and lazily after invalidation. An explicit refresh
 * also picks up external edits; failure invalidates the old snapshot. */
bool config_baseline_refresh(void);
void config_baseline_menu_open(void);
const config_baseline_t *config_baseline_get(void);
#endif
#endif

RETRO_END_DECLS

#endif
