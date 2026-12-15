/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2026 - The RetroArch team
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Foundation,
 *  either version 3 of the License, or (at your option) any later version.
 */

#ifndef RARCH_CONFIGURATION_BASELINE_H
#define RARCH_CONFIGURATION_BASELINE_H

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

#if defined(HAVE_CONFIGFILE) && defined(HAVE_MENU)
struct settings;
struct rarch_setting;

/* Main thread, on menu open: rebuilds the comparison baseline when the
 * global configuration changed since it was built, or on disk. */
void config_baseline_menu_open(void);

/* Any thread drawing the menu. False when this setting cannot be
 * compared or no baseline is built; never builds one itself. */
bool config_baseline_compare_setting(const struct settings *current,
      const struct rarch_setting *setting, int source, bool *differs);
#endif

RETRO_END_DECLS

#endif
