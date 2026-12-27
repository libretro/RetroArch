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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <compat/strl.h>
#include "../../menu/menu_rows.h"

#include "companion_controls.h"
#include "../../configuration.h"
#include "../../command.h"
#include "../../msg_hash.h"
#include "../../runloop.h"
#include "../../input/input_driver.h"
#include "../../input/input_remapping.h"
#ifdef HAVE_MENU
#include "../../menu/menu_driver.h"
#include "../../menu/menu_displaylist.h"
#include "../../menu/menu_cbs.h"
#include "../../menu/menu_input.h"
#include "../../menu/menu_setting.h"
#endif

void companion_controls_init(companion_controls_t *c)
{
   memset(c, 0, sizeof(*c));
   c->detect_found      = -1;
   c->detect_descriptor = RARCH_UNMAPPED;
   c->built_port        = MAX_USERS;
   c->built_device      = RETRO_DEVICE_NONE;
}

unsigned companion_controls_remap_port(const companion_controls_t *c)
{
   return config_get_ptr()->uints.input_remap_ports[c->user];
}

unsigned companion_controls_mapped_port(const companion_controls_t *c)
{
   return input_remapping_user_port(c->user);
}

void companion_controls_port_label(unsigned port, char *s, size_t len)
{
   snprintf(s, len, "%s %u",
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PORT), port + 1);
}

/* as the menu's Mapped Port does */
void companion_controls_set_remap_port(companion_controls_t *c, unsigned port)
{
   if (port > MAX_USERS)
      return;
   config_get_ptr()->uints.input_remap_ports[c->user] = port;
   input_first_press_set_by_hand(c->user);
   input_remapping_update_port_map();
   /* a core port left unused is set to no device */
   command_event(CMD_EVENT_CONTROLLER_INIT, NULL);
}

#ifdef HAVE_MENU
size_t companion_controls_device_count(const companion_controls_t *c)
{
   unsigned devices[128];
   unsigned port = companion_controls_mapped_port(c);
   if (port >= MAX_USERS)
      return 0;
   return libretro_device_get_size(devices, ARRAY_SIZE(devices), port);
}

bool companion_controls_device(const companion_controls_t *c, size_t i,
      unsigned *device, char *name, size_t len, bool *current)
{
   unsigned devices[128];
   unsigned port = companion_controls_mapped_port(c);
   size_t types;

   if (port >= MAX_USERS)
      return false;
   types = libretro_device_get_size(devices, ARRAY_SIZE(devices), port);
   if (i >= types)
      return false;
   *device  = devices[i];
   *current = devices[i] == input_config_get_device(port);
   strlcpy(name, menu_setting_libretro_device_name(port, devices[i]), len);
   return true;
}

void companion_controls_set_device(const companion_controls_t *c,
      unsigned device)
{
   unsigned port = companion_controls_mapped_port(c);
   if (port < MAX_USERS)
      menu_setting_libretro_device_set(port, device);
}

rarch_setting_t *companion_controls_adc_setting(const companion_controls_t *c)
{
   return menu_setting_find_enum((enum msg_hash_enums)
         (MENU_ENUM_LABEL_INPUT_PLAYER_ANALOG_DPAD_MODE + c->user));
}
rarch_setting_t *companion_msetting_find(enum msg_hash_enums label)
{
   return menu_setting_find_enum(label);
}
#else
size_t companion_controls_device_count(const companion_controls_t *c)
{ (void)c; return 0; }
bool companion_controls_device(const companion_controls_t *c, size_t i,
      unsigned *device, char *name, size_t len, bool *current)
{ (void)c; (void)i; (void)device; (void)name; (void)len; (void)current;
  return false; }
void companion_controls_set_device(const companion_controls_t *c,
      unsigned device)
{ (void)c; (void)device; }
rarch_setting_t *companion_controls_adc_setting(const companion_controls_t *c)
{ (void)c; return NULL; }
rarch_setting_t *companion_msetting_find(enum msg_hash_enums label)
{ (void)label; return NULL; }
#endif

/* the core's name and the controller the port's input comes from */
void companion_controls_title(const companion_controls_t *c,
      char *core, size_t core_len, char *controller, size_t len)
{
   char name[NAME_MAX_LENGTH];
   unsigned port         = companion_controls_mapped_port(c);
   const char *library   = runloop_state_get_ptr()->system.info.library_name;
   const char *device    = NULL;
   size_t _len           = 0;

   strlcpy(core, library ? library : "", core_len);
   controller[0] = '\0';
   if (port >= MAX_USERS)
      return;
   device = input_config_get_device_display_name(port);
   if (!device || !*device)
      device = input_config_get_device_name(port);
   name[0] = '\0';
   if (device && *device)
   {
      _len  = strlcpy(name, device, sizeof(name));
      if (_len < sizeof(name))
         _len += input_config_get_device_tag(port, true,
               name + _len, sizeof(name) - _len);
      if (     !input_config_get_device_autoconfigured(port)
            && _len < sizeof(name))
         snprintf(name + _len, sizeof(name) - _len, " (%s)",
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PORT_DEVICE_NO_PROFILE));
      snprintf(controller, len, msg_hash_to_str(
               MENU_ENUM_LABEL_VALUE_QT_CONTROLS_DEVICE_ON_PORT),
            name, port + 1);
   }
   else
      snprintf(controller, len, msg_hash_to_str(
               MENU_ENUM_LABEL_VALUE_QT_CONTROLS_NO_DEVICE_ON_PORT),
            port + 1);
}

static unsigned controls_device(const companion_controls_t *c)
{
   unsigned port = companion_controls_mapped_port(c);
   return (port < MAX_USERS)
      ? config_get_ptr()->uints.input_libretro_device[port]
      : RETRO_DEVICE_NONE;
}

/* The core's button descriptions for @port, hashed (FNV-1a): the rows
 * the joypad page has. A new core or new content can name them anew
 * without the core's name changing. */
static uint32_t controls_descriptors_hash(unsigned port)
{
   unsigned d;
   uint32_t hash            = 2166136261u;
   rarch_system_info_t *sys = &runloop_state_get_ptr()->system;
   if (port >= MAX_USERS)
      return hash;
   for (d = 0; d < RARCH_FIRST_META_KEY; d++)
   {
      const char *desc = sys->input_desc_btn[port][d];
      if (desc)
         for (; *desc; desc++)
            hash = (hash ^ (uint8_t)*desc) * 16777619u;
      hash = (hash ^ 0xffu) * 16777619u;
   }
   return hash;
}

bool companion_controls_stale(const companion_controls_t *c)
{
   unsigned port = companion_controls_mapped_port(c);
   return     !c->built
           || c->built_core != runloop_state_get_ptr()->system.info.library_name
           || c->built_port != port
           || c->built_device != controls_device(c)
           || c->built_descriptors != controls_descriptors_hash(port);
}

void companion_controls_mark_built(companion_controls_t *c)
{
   unsigned port       = companion_controls_mapped_port(c);
   c->built            = true;
   c->built_core       = runloop_state_get_ptr()->system.info.library_name;
   c->built_port       = port;
   c->built_device     = controls_device(c);
   c->built_descriptors = controls_descriptors_hash(port);
}

enum companion_controls_kind companion_controls_kind(
      const companion_controls_t *c)
{
   unsigned port   = companion_controls_mapped_port(c);
   unsigned device = controls_device(c) & RETRO_DEVICE_MASK;
   if (port >= MAX_USERS)
      return COMPANION_CONTROLS_NONE;
   if (device == RETRO_DEVICE_KEYBOARD)
      return COMPANION_CONTROLS_KEYBOARD;
   if (device == RETRO_DEVICE_JOYPAD || device == RETRO_DEVICE_ANALOG)
      return COMPANION_CONTROLS_JOYPAD;
   return COMPANION_CONTROLS_NONE;
}

/* The controller input bound to @retro_id, written at @_len after a
 * separator; the new length (@_len again when it has none) */
static size_t controls_append_bind(char *s, size_t _len, size_t len,
      settings_t *settings, unsigned user, unsigned retro_id)
{
   size_t n, start = _len;
   if (_len)
   {
      if (_len + 2 >= len)
         return _len;
      s[_len++] = ',';
      s[_len++] = ' ';
   }
   s[_len] = '\0';
   /* which controller input, not where its bind came from: a remap
    * leaves an autoconfigured bind autoconfigured */
   n = input_config_get_bind_string(settings, s + _len,
         input_config_bind(user, retro_id),
         input_config_get_bind_auto(user, retro_id),
         input_config_bind_names(user, retro_id),
         input_autoconf_bind_names(user, retro_id),
         false, len - _len);
   if (!n)
   {
      s[start] = '\0';
      return start;
   }
   return _len + n;
}

/* The controller inputs giving core input @d (a keyboard device's key
 * @d), or the unbound mark. */
void companion_controls_mapped_text(const companion_controls_t *c,
      unsigned d, bool keyboard, char *s, size_t len)
{
   unsigned retro_id;
   size_t _len          = 0;
   settings_t *settings = config_get_ptr();

   s[0] = '\0';
   for (retro_id = 0; retro_id < RARCH_ANALOG_BIND_LIST_END; retro_id++)
      if ((keyboard
               ? settings->uints.input_keymapper_ids[c->user][retro_id]
               : settings->uints.input_remap_ids[c->user][retro_id]) == d)
         _len = controls_append_bind(s, _len, len, settings, c->user,
               retro_id);
   if (!_len)
      strlcpy(s, RARCH_NO_BIND, len);
}

/* The @i'th row of a joypad: the inputs the core describes, in the
 * menu's order. */
/* The next joypad row from scan position *@cursor: the inputs the core
 * describes, in the menu's order */
static bool controls_joypad_next(const companion_controls_t *c,
      size_t *cursor, companion_controls_row_t *row, bool mapped)
{
   size_t j;
   unsigned port            = companion_controls_mapped_port(c);
   rarch_system_info_t *sys = &runloop_state_get_ptr()->system;

   for (j = *cursor; j < RARCH_CUSTOM_BIND_LIST_END; j++)
   {
      unsigned d       = (j < RARCH_ANALOG_BIND_LIST_END)
         ? input_config_bind_order[j] : (unsigned)j;
      const char *desc = sys->input_desc_btn[port][d];

      if (!desc || !*desc)
         continue;
      *cursor = j + 1;
      if (!row)
         return true;
      row->label = desc;
      /* the sticks' and the rest past the buttons, by direction */
      if (d >= RARCH_FIRST_CUSTOM_BIND)
      {
         size_t _len = strlcpy(row->label_buf, desc,
               sizeof(row->label_buf));
         if (_len + 1 < sizeof(row->label_buf))
         {
            row->label_buf[_len++] = (d % 2) == 0 ? '+' : '-';
            row->label_buf[_len]   = '\0';
         }
         row->label = row->label_buf;
      }
      row->descriptor  = d;
      row->keyboard    = false;
      row->has_default = d < RARCH_ANALOG_BIND_LIST_END;
      row->mapped[0]   = '\0';
      if (mapped)
         companion_controls_mapped_text(c, d, false,
               row->mapped, sizeof(row->mapped));
      return true;
   }
   *cursor = j;
   return false;
}

#ifdef HAVE_MENU
/* A keyboard device's: a row per key, set as a joypad's are. There is
 * no default: unmapped is the menu's. */
static bool controls_keyboard_next(const companion_controls_t *c,
      size_t *cursor, companion_controls_row_t *row, bool mapped)
{
   size_t k;

   for (k = *cursor; k < RARCH_MAX_KEYS; k++)
   {
      unsigned key     = key_descriptors[k].key;
      const char *name = key_descriptors[k].desc;

      if (!name || !*name || key == RETROK_FIRST)
         continue;
      *cursor = k + 1;
      if (!row)
         return true;
      row->label       = name;
      row->descriptor  = key;
      row->keyboard    = true;
      row->has_default = false;
      row->mapped[0]   = '\0';
      if (mapped)
         companion_controls_mapped_text(c, key, true,
               row->mapped, sizeof(row->mapped));
      return true;
   }
   *cursor = k;
   return false;
}
#endif

bool companion_controls_row_next(const companion_controls_t *c,
      size_t *cursor, companion_controls_row_t *row, bool mapped)
{
   switch (companion_controls_kind(c))
   {
      case COMPANION_CONTROLS_JOYPAD:
         return controls_joypad_next(c, cursor, row, mapped);
#ifdef HAVE_MENU
      case COMPANION_CONTROLS_KEYBOARD:
         return controls_keyboard_next(c, cursor, row, mapped);
#endif
      default:
         break;
   }
   return false;
}

bool companion_controls_row(const companion_controls_t *c, size_t i,
      companion_controls_row_t *row)
{
   size_t cursor = 0;
   while (i--)
      if (!companion_controls_row_next(c, &cursor, NULL, false))
         return false;
   return companion_controls_row_next(c, &cursor, row, true);
}

size_t companion_controls_row_count(const companion_controls_t *c)
{
   size_t n = 0;
   unsigned j;
   switch (companion_controls_kind(c))
   {
      case COMPANION_CONTROLS_JOYPAD:
         {
            unsigned port            = companion_controls_mapped_port(c);
            rarch_system_info_t *sys = &runloop_state_get_ptr()->system;
            for (j = 0; j < RARCH_CUSTOM_BIND_LIST_END; j++)
            {
               const char *desc = sys->input_desc_btn[port][j];
               if (desc && *desc)
                  n++;
            }
         }
         break;
#ifdef HAVE_MENU
      case COMPANION_CONTROLS_KEYBOARD:
         for (j = 0; j < RARCH_MAX_KEYS; j++)
         {
            const char *name = key_descriptors[j].desc;
            if (name && *name && key_descriptors[j].key != RETROK_FIRST)
               n++;
         }
         break;
#endif
      default:
         break;
   }
   return n;
}

void companion_controls_clear(const companion_controls_t *c,
      unsigned descriptor, bool keyboard)
{
   unsigned i;
   settings_t *settings = config_get_ptr();

   for (i = 0; i < RARCH_ANALOG_BIND_LIST_END; i++)
   {
      if (keyboard)
      {
         if (settings->uints.input_keymapper_ids[c->user][i] == descriptor)
            settings->uints.input_keymapper_ids[c->user][i] = RETROK_FIRST;
      }
      else if (settings->uints.input_remap_ids[c->user][i] == descriptor)
         input_config_set_remap_id(c->user, i, RARCH_UNMAPPED);
   }
}

void companion_controls_set_default(const companion_controls_t *c,
      unsigned descriptor)
{
   if (descriptor >= RARCH_ANALOG_BIND_LIST_END)
      return;
   companion_controls_clear(c, descriptor, false);
   input_config_set_remap_id(c->user, descriptor, descriptor);
}

void companion_controls_detect_stop(companion_controls_t *c)
{
   c->detecting         = false;
   c->detect_descriptor = RARCH_UNMAPPED;
   c->detect_found      = -1;
}

void companion_controls_detect_start(companion_controls_t *c,
      unsigned descriptor, bool keyboard)
{
   companion_controls_detect_stop(c);
   c->detecting         = true;
   c->detect_descriptor = descriptor;
   c->detect_keyboard   = keyboard;
   c->detect_user       = c->user;
   c->detect_released   = false;
}

/* Once a frame, as the menu's own "find" reads it: everything let go,
 * then the first button pressed, set once it is let go again so that
 * it acts on nothing else. A button before a stick, when both answer. */
bool companion_controls_detect_iterate(companion_controls_t *c)
{
   uint32_t held;

   if (!c->detecting)
      return false;
   held = input_driver_user_controls_bound(c->detect_user);
   if (c->detect_found >= 0)
   {
      if (held)
         return false;
      if (c->detect_keyboard)
         config_get_ptr()->uints.input_keymapper_ids[c->detect_user]
            [c->detect_found] = c->detect_descriptor;
      else
         input_config_set_remap_id(c->detect_user,
               (unsigned)c->detect_found, c->detect_descriptor);
      companion_controls_detect_stop(c);
      return true;
   }
   if (!c->detect_released)
   {
      if (!held)
         c->detect_released = true;
   }
   else if (held)
   {
      unsigned id;
      for (id = 0; id < RARCH_ANALOG_BIND_LIST_END; id++)
         if (held & (1U << id))
            break;
      c->detect_found = (int)id;
   }
   return false;
}

/* The settings page's entries. */
#ifdef HAVE_MENU
static bool controls_setting_listed(enum msg_hash_enums idx,
      const enum msg_hash_enums *only, size_t only_count)
{
   size_t i;
   if (!only_count)
      return true;
   for (i = 0; i < only_count; i++)
      if (only[i] == idx)
         return true;
   return false;
}

static size_t controls_settings_of(enum menu_displaylist_ctl_state state,
      const enum msg_hash_enums *only, size_t only_count,
      rarch_setting_t **out, size_t max)
{
   size_t i, n = 0;
   menu_rows_t list;

   memset(&list, 0, sizeof(list));
   menu_displaylist_build_list(&list, config_get_ptr(), state, true);
   for (i = 0; i < list.size && n < max; i++)
   {
      rarch_setting_t *setting;
      const menu_file_list_cbs_t *cbs = (const menu_file_list_cbs_t*)
         list.list[i].actiondata;

      if (!cbs || !controls_setting_listed((enum msg_hash_enums)cbs->enum_idx, only, only_count))
         continue;
      if (     (setting = menu_setting_find_enum((enum msg_hash_enums)cbs->enum_idx))
            && companion_msetting_kind(setting) != COMPANION_MSETTING_NONE)
         out[n++] = setting;
   }
   menu_rows_deinitialize(&list);
   return n;
}
#endif

size_t companion_controls_settings(enum companion_controls_group group,
      rarch_setting_t **out, size_t max)
{
#ifdef HAVE_MENU
   static const enum msg_hash_enums analog[] = {
      MENU_ENUM_LABEL_INPUT_BUTTON_AXIS_THRESHOLD,
      MENU_ENUM_LABEL_INPUT_ANALOG_DEADZONE,
      MENU_ENUM_LABEL_INPUT_ANALOG_TRIGGER_DEADZONE,
      MENU_ENUM_LABEL_INPUT_ANALOG_OUTER_DEADZONE,
      MENU_ENUM_LABEL_INPUT_ANALOG_ANTI_DEADZONE,
      MENU_ENUM_LABEL_INPUT_ANALOG_RESPONSE_CURVE,
      MENU_ENUM_LABEL_INPUT_ANALOG_SENSITIVITY
   };
   switch (group)
   {
      case COMPANION_CONTROLS_GROUP_TURBO:
         return controls_settings_of(
               DISPLAYLIST_INPUT_TURBO_FIRE_SETTINGS_LIST, NULL, 0, out, max);
      case COMPANION_CONTROLS_GROUP_HAPTIC:
         return controls_settings_of(
               DISPLAYLIST_INPUT_HAPTIC_FEEDBACK_SETTINGS_LIST,
               NULL, 0, out, max);
      case COMPANION_CONTROLS_GROUP_ANALOG:
         return controls_settings_of(DISPLAYLIST_INPUT_SETTINGS_LIST,
               analog, ARRAY_SIZE(analog), out, max);
   }
#else
   (void)group; (void)out; (void)max;
#endif
   return 0;
}

enum companion_msetting_kind companion_msetting_kind(
      const rarch_setting_t *setting)
{
   if (!setting)
      return COMPANION_MSETTING_NONE;
   switch ((enum ui_setting_type)setting->ui_type)
   {
      case ST_UI_TYPE_CHECKBOX:
         return COMPANION_MSETTING_CHECK;
      case ST_UI_TYPE_UINT_COMBOBOX:
         return COMPANION_MSETTING_COMBO;
      case ST_UI_TYPE_UINT_SPINBOX:
         return COMPANION_MSETTING_SPIN;
      case ST_UI_TYPE_FLOAT_SPINBOX:
         return COMPANION_MSETTING_FLOAT;
      case ST_UI_TYPE_FLOAT_SLIDER_AND_SPINBOX:
         return COMPANION_MSETTING_SLIDER;
      default:
         break;
   }
   return COMPANION_MSETTING_NONE;
}

void companion_msetting_range(const rarch_setting_t *setting,
      double *min, double *max, double *step, unsigned *decimals)
{
   const char *fmt;
   bool is_float = setting->ui_type == ST_UI_TYPE_FLOAT_SPINBOX
      || setting->ui_type == ST_UI_TYPE_FLOAT_SLIDER_AND_SPINBOX;
   double lo     = 0.0;
   double hi     = is_float ? 999.0 : 2147483647.0;

   if (setting->ui_type == ST_UI_TYPE_UINT_COMBOBOX)
      hi = 999.0;
   if ((setting->flags & SD_FLAG_ENFORCE_MINRANGE) && setting->aux.range.min == setting->aux.range.min)
      lo = setting->aux.range.min;
   if ((setting->flags & SD_FLAG_ENFORCE_MAXRANGE) && setting->aux.range.max == setting->aux.range.max)
      hi = setting->aux.range.max;
   *min  = lo;
   *max  = hi;
   *step = setting->data.number.step;
   /* "%.2f" gives two */
   *decimals = is_float ? 3 : 0;
   if (is_float && (fmt = setting_float_format(setting)))
   {
      const char *dot = strchr(fmt, '.');
      if (dot && dot[1] >= '0' && dot[1] <= '9')
         *decimals = (unsigned)(dot[1] - '0');
   }
}

double companion_msetting_get(const rarch_setting_t *setting)
{
   switch (setting->type)
   {
      case ST_BOOL:
         return *setting->value.target.boolean ? 1.0 : 0.0;
      case ST_FLOAT:
         return (double)*setting->value.target.fraction;
      default:
         break;
   }
   return (double)setting_uint_get(setting);
}

void companion_msetting_set(rarch_setting_t *setting, double value)
{
   switch (setting->type)
   {
      case ST_BOOL:
         *setting->value.target.boolean = value != 0.0;
         break;
      case ST_FLOAT:
         *setting->value.target.fraction = (float)value;
         break;
      default:
         setting_uint_set(setting, (unsigned)value);
         break;
   }
#ifdef HAVE_MENU
   setting_generic_handle_change(setting);
#endif
}

void companion_msetting_reset(rarch_setting_t *setting)
{
#ifdef HAVE_MENU
   menu_setting_reset_to_default(setting);
#else
   (void)setting;
#endif
}

size_t companion_msetting_choice_count(const rarch_setting_t *setting)
{
   double min, max, step;
   unsigned decimals;
   size_t n = 0;
   double v;

   companion_msetting_range(setting, &min, &max, &step, &decimals);
   if (step <= 0.0 || !setting->actions || !setting->actions->repr)
      return 0;
   for (v = min; v <= max; v += step)
      n++;
   return n;
}

/* The text of the @i'th choice, as the menu shows it. */
bool companion_msetting_choice(rarch_setting_t *setting, size_t i,
      unsigned *value, char *text, size_t len)
{
   double min, max, step;
   unsigned decimals;
   unsigned orig;

   companion_msetting_range(setting, &min, &max, &step, &decimals);
   if (     step <= 0.0 || !setting->actions || !setting->actions->repr
         || min + (double)i * step > max)
      return false;
   *value = (unsigned)(min + (double)i * step);
   orig   = setting_uint_get(setting);
   setting_uint_set(setting, *value);
   setting->actions->repr(setting, text, len);
   setting_uint_set(setting, orig);
   return true;
}
