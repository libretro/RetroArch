/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2026 - The RetroArch team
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

#ifndef __COMPANION_CONTROLS_H
#define __COMPANION_CONTROLS_H

#include <stddef.h>
#include <stdint.h>
#include <boolean.h>
#include <retro_common_api.h>
#include <retro_miscellaneous.h>

#include "../../msg_hash.h"
#include "../../setting_list.h"

RETRO_BEGIN_DECLS

/* The Controls window's logic, for every frontend: which port is
 * shown, the core's inputs and the controller buttons that give them,
 * setting one by pressing a button, and the settings page's entries. A
 * frontend draws the rows and the widgets and calls in on its events. */

#define COMPANION_CONTROLS_BIND_LEN 300

/* What the rows list. */
enum companion_controls_kind
{
   COMPANION_CONTROLS_NONE = 0, /* no mapping for this device */
   COMPANION_CONTROLS_JOYPAD,
   COMPANION_CONTROLS_KEYBOARD
};

/* label is borrowed from the core's description or the key's name, or
 * points into label_buf (a stick's direction added): a row is filled in
 * place, never copied. */
typedef struct companion_controls_row
{
   const char *label;
   char     label_buf[NAME_MAX_LENGTH];
   char     mapped[COMPANION_CONTROLS_BIND_LEN];
   unsigned descriptor;  /* the core input, or the keyboard device's key */
   bool     keyboard;
   bool     has_default; /* the RetroPad's own input of that number */
} companion_controls_row_t;

typedef struct companion_controls
{
   unsigned    user;          /* the port shown, 0-based */
   bool        settings_page;

   /* the input being set, from which user; the controller input found
    * and whether all had been let go first */
   bool        detecting;
   bool        detect_keyboard;
   bool        detect_released;
   unsigned    detect_descriptor;
   unsigned    detect_user;
   int         detect_found;

   /* what the rows were built for */
   bool        built;
   const char *built_core;
   unsigned    built_port;
   unsigned    built_device;
   uint32_t    built_descriptors;
} companion_controls_t;

enum companion_controls_group
{
   COMPANION_CONTROLS_GROUP_TURBO = 0,
   COMPANION_CONTROLS_GROUP_HAPTIC,
   COMPANION_CONTROLS_GROUP_ANALOG
};

/* How a menu setting is edited. */
enum companion_msetting_kind
{
   COMPANION_MSETTING_NONE = 0,
   COMPANION_MSETTING_CHECK,
   COMPANION_MSETTING_COMBO,  /* choices: the values from min by step */
   COMPANION_MSETTING_SPIN,   /* an integer */
   COMPANION_MSETTING_FLOAT,  /* a decimal number */
   COMPANION_MSETTING_SLIDER  /* a decimal number: a slider and a spin box */
};

#define COMPANION_CONTROLS_SETTINGS_MAX 32

void companion_controls_init(companion_controls_t *c);

/* The core port the shown port's input goes to, or MAX_USERS. */
unsigned companion_controls_mapped_port(const companion_controls_t *c);
/* "Port N" */
void companion_controls_port_label(unsigned port, char *s, size_t len);
/* The port's Mapped Port: MAX_USERS for none. */
unsigned companion_controls_remap_port(const companion_controls_t *c);
void companion_controls_set_remap_port(companion_controls_t *c, unsigned port);
/* The mapped port's device types, and which is current. */
size_t companion_controls_device_count(const companion_controls_t *c);
bool companion_controls_device(const companion_controls_t *c, size_t i,
      unsigned *device, char *name, size_t len, bool *current);
void companion_controls_set_device(const companion_controls_t *c,
      unsigned device);
/* The Analog to Digital Type setting of the shown port. */
rarch_setting_t *companion_controls_adc_setting(const companion_controls_t *c);
/* A menu setting by its label (NULL when there is none) */
rarch_setting_t *companion_msetting_find(enum msg_hash_enums label);

/* The core's name and the controller the port's input comes from. */
void companion_controls_title(const companion_controls_t *c,
      char *core, size_t core_len, char *controller, size_t len);

enum companion_controls_kind companion_controls_kind(
      const companion_controls_t *c);
/* The rows of the current device, in order. */
size_t companion_controls_row_count(const companion_controls_t *c);
bool companion_controls_row(const companion_controls_t *c, size_t i,
      companion_controls_row_t *row);
/* The rows in order without a scan from the first for each: *@cursor
 * starts at 0 and is moved on past the row given; false past the last.
 * @mapped: whether the row's mapped text is wanted, or only its label. */
bool companion_controls_row_next(const companion_controls_t *c,
      size_t *cursor, companion_controls_row_t *row, bool mapped);
void companion_controls_mapped_text(const companion_controls_t *c,
      unsigned descriptor, bool keyboard, char *s, size_t len);

/* No controller button gives the input / the RetroPad's own does. */
void companion_controls_clear(const companion_controls_t *c,
      unsigned descriptor, bool keyboard);
void companion_controls_set_default(const companion_controls_t *c,
      unsigned descriptor);

/* Setting an input by pressing a controller button. Iterate once a
 * frame while detecting: true when the input was set and the rows
 * need their text again. */
void companion_controls_detect_start(companion_controls_t *c,
      unsigned descriptor, bool keyboard);
void companion_controls_detect_stop(companion_controls_t *c);
bool companion_controls_detect_iterate(companion_controls_t *c);

/* True when the rows are not those of the core, mapped port, device
 * type and descriptions now. */
bool companion_controls_stale(const companion_controls_t *c);
void companion_controls_mark_built(companion_controls_t *c);

/* The settings page's entries of a group, in order; how each is
 * edited, its range and its value. */
size_t companion_controls_settings(enum companion_controls_group group, unsigned user,
      rarch_setting_t **out, size_t max);
enum companion_msetting_kind companion_msetting_kind(
      const rarch_setting_t *setting);
void   companion_msetting_range(const rarch_setting_t *setting,
      double *min, double *max, double *step, unsigned *decimals);
double companion_msetting_get(const rarch_setting_t *setting);
void   companion_msetting_set(rarch_setting_t *setting, double value);
void   companion_msetting_reset(rarch_setting_t *setting);
size_t companion_msetting_choice_count(const rarch_setting_t *setting);
bool   companion_msetting_choice(rarch_setting_t *setting, size_t i,
      unsigned *value, char *text, size_t len);

RETRO_END_DECLS

#endif
