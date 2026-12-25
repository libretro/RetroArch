/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *  Copyright (C) 2016-2019 - Brad Parker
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

/* Possible improvement list:
 * Add vid/pid to autoconf profile step, if autoconf matching needs testing
 * Multiple device autoconf profiles, with different analog/digital setup, analog buttons, extra buttons, unconfigured buttons...
 * Unimplemented functions (rumble)
 */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <libretro.h>

#include <file/file_path.h>
#include <string/stdstring.h>
#include <streams/file_stream.h>
#include <formats/rjson.h>
#include <formats/rjson_stream.h>

#include <compat/strl.h>

#include "../../config.def.h"
#include "../../command.h"
#include "../../configuration.h"
#include "../../verbosity.h"
#include "../input_driver.h"
#include "../include/input_pad_view.h"
#include "../../tasks/tasks_internal.h"
#include "../../gfx/video_driver.h"

#define MAX_TEST_STEPS 200
#define TEST_JOYPAD_AXES 10

#define JOYPAD_TEST_COMMAND_ADD_CONTROLLER          1
#define JOYPAD_TEST_COMMAND_REMOVE_CONTROLLER       2
/* Save Controller Profile for the port in param_num, as the menu does */
#define JOYPAD_TEST_COMMAND_SAVE_PROFILE            3
/* Quit, once what the steps before it started has been applied */
#define JOYPAD_TEST_COMMAND_QUIT                    4
#define JOYPAD_TEST_COMMAND_BUTTON_PRESS_FIRST     16
#define JOYPAD_TEST_COMMAND_BUTTON_PRESS_LAST      31
#define JOYPAD_TEST_COMMAND_BUTTON_RELEASE_FIRST   32
#define JOYPAD_TEST_COMMAND_BUTTON_RELEASE_LAST    47
#define JOYPAD_TEST_COMMAND_BUTTON_AXIS_FIRST    1000
#define JOYPAD_TEST_COMMAND_BUTTON_AXIS_LAST     JOYPAD_TEST_COMMAND_BUTTON_AXIS_FIRST+TEST_JOYPAD_AXES*DEFAULT_MAX_PADS

typedef struct
{
   char* name;
   /* what the script has pressed and moved: the first 32 buttons and
    * TEST_JOYPAD_AXES axes, changed only in the poll and read through
    * input_pad_view.h */
   input_pad_view_t view;
} test_joypad_data;

static test_joypad_data test_joypads[MAX_USERS];

typedef struct
{
   unsigned frame;
   unsigned action;
   unsigned param_num;
   char param_str[256];
   bool handled;
} input_test_step_t;

/* Allocated when the test driver or core actually starts; a static
 * array here is load-resident forever on platforms without demand
 * paging, for a feature almost no session activates. */
static input_test_step_t *input_test_steps;

static unsigned last_test_step;
static unsigned first_pending_step;

/************************************/
/* JSON Helpers for test input file */
/************************************/

typedef struct
{
   unsigned *current_entry_uint_val;
   bool reading_string;
   unsigned frame;
   unsigned action;
   unsigned param_num;
   char *param_str;
} JTifJSONContext;

static bool JTifJSONObjectEndHandler(void* context)
{
   JTifJSONContext *pCtx = (JTifJSONContext*)context;
   input_test_step_t *step;

   /* Too long input is handled elsewhere, it should not lead to parse error */
   if (last_test_step >= MAX_TEST_STEPS)
      return true;

   step = &input_test_steps[last_test_step];
   /* Copy values read from JSON file + fill defaults */
   if (last_test_step && pCtx->frame == 0xffff)
      step->frame  = step[-1].frame + 60;
   else
      step->frame  = pCtx->frame;

   step->action    = pCtx->action;
   step->param_num = pCtx->param_num;
   step->handled   = false;

   /* Missing strings inherit the previous value. Only a plug needs
    * its own writable copy when the step is played. */
   if (pCtx->action == JOYPAD_TEST_COMMAND_ADD_CONTROLLER
         && pCtx->param_str != step->param_str)
      strlcpy(step->param_str, pCtx->param_str ? pCtx->param_str : "",
            sizeof(step->param_str));

   RARCH_DBG(
      "[Test joypad] Test step %02d read from file: frame %d, action %x, num %x, str %s\n",
      last_test_step,
      step->frame,
      step->action,
      step->param_num,
      pCtx->param_str ? pCtx->param_str : "");
   last_test_step++;
   pCtx->frame = 0xffff;
   return true;
}

static bool JTifJSONObjectMemberHandler(void* context, const char *pValue, size_t len)
{
   JTifJSONContext *pCtx = (JTifJSONContext*)context;

   /* something went wrong */
   if (pCtx->reading_string)
      return false;

   if (len)
   {
      if (string_is_equal(pValue, "frame"))
         pCtx->current_entry_uint_val = &pCtx->frame;
      else if (string_is_equal(pValue, "action"))
         pCtx->current_entry_uint_val = &pCtx->action;
      else if (string_is_equal(pValue, "param_num"))
         pCtx->current_entry_uint_val = &pCtx->param_num;
      else if (string_is_equal(pValue, "param_str"))
         pCtx->reading_string = true;
      /* ignore unknown members */
   }

   return true;
}

static bool JTifJSONNumberHandler(void* context, const char *pValue, size_t len)
{
   JTifJSONContext *pCtx = (JTifJSONContext*)context;

   if (pCtx->current_entry_uint_val && len && pValue && *pValue)
      *pCtx->current_entry_uint_val = string_to_unsigned(pValue);
   /* ignore unknown members */

   pCtx->current_entry_uint_val = NULL;

   return true;
}

static bool JTifJSONStringHandler(void* context, const char *pValue, size_t len)
{
   JTifJSONContext *pCtx = (JTifJSONContext*)context;

   if (pCtx->reading_string && len && pValue && *pValue
         && last_test_step < MAX_TEST_STEPS)
   {
      input_test_step_t *step = &input_test_steps[last_test_step];
      strlcpy(step->param_str, pValue, sizeof(step->param_str));
      pCtx->param_str = step->param_str;
   }
   pCtx->reading_string = false;
   return true;
}

/* Parses test input file referenced by file_path.
 * Does nothing if test input file does not exist. */
static bool input_test_file_read(const char* file_path)
{
   bool success            = false;
   JTifJSONContext context = {0};
   uint8_t *file_buf       = NULL;
   int64_t file_len        = 0;
   rjson_t* parser;

   /* Sanity check */
   if (!file_path || !*file_path)
   {
      RARCH_DBG("[Test joypad] No test input file supplied.\n");
      return false;
   }

   /* Read the whole file in one operation: it is tiny and always
    * parsed in full, so a single open/size/read/close beats a
    * pre-open stat plus the chunked callback path (which itself
    * sizes the stream with an extra fstat).  The stat below runs
    * only to classify a failure. */
   if (!filestream_read_file(file_path,
         (void**)&file_buf, &file_len))
   {
      if (!path_is_valid(file_path))
         RARCH_DBG("[Test joypad] No test input file supplied.\n");
      else
         RARCH_ERR("[Test joypad] Failed to open test input file: \"%s\".\n",
               file_path);
      return false;
   }

   /* Initialise JSON parser */
   if (!(parser = rjson_open_lent(file_buf, (size_t)file_len)))
   {
      RARCH_ERR("[Test joypad] Failed to create JSON parser.\n");
      goto end;
   }

   /* Configure parser */
   rjson_set_options(parser, RJSON_OPTION_ALLOW_UTF8BOM);

   /* Read file */
   if (rjson_parse(parser, &context,
         JTifJSONObjectMemberHandler,
         JTifJSONStringHandler,
         JTifJSONNumberHandler,
         NULL, JTifJSONObjectEndHandler, NULL, NULL, /* object/array handlers */
         NULL, NULL) /* unused boolean/null handlers */
         != RJSON_DONE)
   {
      if (rjson_get_source_context_len(parser))
      {
         RARCH_ERR(
               "[Test joypad] Error parsing chunk of test input file: %s\n---snip---\n%.*s\n---snip---\n",
               file_path,
               rjson_get_source_context_len(parser),
               rjson_get_source_context_buf(parser));
      }
      RARCH_WARN(
            "[Test joypad] Error parsing test input file: \"%s\".\n",
            file_path);
      RARCH_ERR(
            "[Test joypad] Error: Invalid JSON at line %d, column %d - %s.\n",
            (int)rjson_get_source_line(parser),
            (int)rjson_get_source_column(parser),
            (*rjson_get_error(parser) ? rjson_get_error(parser) : "format error"));
   }

   /* Free parser */
   rjson_free(parser);

   success = true;
end:
   /* Release file contents */
   free(file_buf);

   if (last_test_step >= MAX_TEST_STEPS)
   {
      RARCH_WARN("[Test joypad] Too long test input json, maximum size: %d.\n",MAX_TEST_STEPS);
   }
   return success;
}

/********************************/
/* Test input file handling end */
/********************************/

static const char *test_joypad_name(unsigned pad)
{
   return pad < MAX_USERS ? test_joypads[pad].name : NULL;
}

static void test_joypad_autodetect_add(unsigned autoconf_pad)
{
   char *phys       = NULL;
   char *uniq       = NULL;
   char *name       = test_joypads[autoconf_pad].name;
   char *suffix     = strstr(name, ") ");
   unsigned int vid = 0;
   unsigned int pid = 0;
   const char *tmp  = strchr(name, '(');

   if (tmp)
   {
      vid = (unsigned int)strtoul(tmp + 1, NULL, 16);
      tmp = strchr(tmp + 1, ':');
      if (tmp)
         pid = (unsigned int)strtoul(tmp + 1, NULL, 16);
   }
   RARCH_DBG("[Test input] Autoconf vid/pid %x:%x.\n", vid, pid);

   /* Each plug owns its step until destroy. Split the name, port
    * and serial there once, after the whole script has been read. */
   if (suffix)
      name = suffix + 2;
   if ((phys = strstr(name, "@@")))
   {
      *phys = '\0';
      phys += 2;
      if ((uniq = strstr(phys, "@@")))
      {
         *uniq = '\0';
         uniq += 2;
      }
      else
         uniq = phys + strlen(phys);
   }
   test_joypads[autoconf_pad].name = *name ? name : NULL;

   input_autoconfigure_connect_uniq(
         test_joypad_name(autoconf_pad),
         NULL, phys, uniq,
         "test",
         autoconf_pad,
         vid,
         pid
         );
}

/* Plugs in the pad a step names, on a port the driver has */
static void test_joypad_add(input_test_step_t *step)
{
   if (step->param_num >= DEFAULT_MAX_PADS)
   {
      RARCH_WARN("[Test joypad] No port %u to plug into, skipping.\n",
            step->param_num);
      return;
   }
   test_joypads[step->param_num].name = step->param_str;
   test_joypad_autodetect_add(step->param_num);
}

static void test_joypad_autodetect_remove(unsigned autoconf_pad)
{
   RARCH_DBG("[Test input] Autoremove port %d.\n", autoconf_pad);

   input_autoconfigure_disconnect(autoconf_pad, test_joypad_name(autoconf_pad));
}

static void *test_joypad_init(void *data)
{
   unsigned i;

   if (!input_test_steps)
      input_test_steps = (input_test_step_t*)
            calloc(MAX_TEST_STEPS, sizeof(*input_test_steps));
   if (!input_test_steps)
      return NULL;

   first_pending_step = 0;
   last_test_step     = 0;
   input_test_file_read(input_config_get_test_input_file(true));

   for(i=0; i<last_test_step; i++)
   {
      if (input_test_steps[i].frame > 0)
         continue;
      if (input_test_steps[i].action == JOYPAD_TEST_COMMAND_ADD_CONTROLLER)
      {
         test_joypad_add(&input_test_steps[i]);
         input_test_steps[i].handled = true;
      }

   }
   return (void*)-1;
}

static int32_t test_joypad_button(unsigned port_num, uint16_t joykey)
{
   if (port_num >= DEFAULT_MAX_PADS)
      return 0;
   return input_pad_view_button(&test_joypads[port_num].view, joykey);
}

static void test_joypad_get_buttons(unsigned port_num, input_bits_t *state)
{
   if (port_num < DEFAULT_MAX_PADS)
      *state = test_joypads[port_num].view.buttons;
   else
      BIT256_CLEAR_ALL_PTR(state);
}

static int16_t test_joypad_axis(unsigned port_num, uint32_t joyaxis)
{
   if (port_num >= DEFAULT_MAX_PADS)
      return 0;
   return input_pad_view_axis(&test_joypads[port_num].view, joyaxis);
}

static int16_t test_joypad_state(
      rarch_joypad_info_t *joypad_info,
      const uint16_t *joykeys,
      const uint32_t *joyaxes,
      unsigned port)
{
   uint16_t port_idx = joypad_info->joy_idx;
   if (port_idx >= DEFAULT_MAX_PADS)
      return 0;
   return input_pad_view_state(&test_joypads[port_idx].view, joypad_info,
         joykeys, joyaxes);
}

/* Lent to the snapshot bridge where a harness turns it on for this
 * driver */
static const input_pad_view_t *test_joypad_view(unsigned port)
{
   return (port < DEFAULT_MAX_PADS) ? &test_joypads[port].view : NULL;
}

static void test_joypad_poll(void)
{

   uint64_t curr_frame            = video_driver_get_frame_count();
   unsigned i;

   /* Frames may be out of order. Skip only a completed prefix. */
   while (first_pending_step < last_test_step
         && input_test_steps[first_pending_step].handled)
      first_pending_step++;
   for (i = first_pending_step; i < last_test_step; i++)
   {
      if (!input_test_steps[i].handled && curr_frame > input_test_steps[i].frame)
      {
         if (input_test_steps[i].action == JOYPAD_TEST_COMMAND_ADD_CONTROLLER)
         {
            test_joypad_add(&input_test_steps[i]);
            input_test_steps[i].handled = true;
         }
         else if (input_test_steps[i].action == JOYPAD_TEST_COMMAND_REMOVE_CONTROLLER)
         {
            if (input_test_steps[i].param_num < DEFAULT_MAX_PADS)
               test_joypad_autodetect_remove(input_test_steps[i].param_num);
            else
               RARCH_WARN("[Test joypad] No port %u to unplug, skipping.\n",
                     input_test_steps[i].param_num);
            input_test_steps[i].handled = true;
         }
         else if (input_test_steps[i].action == JOYPAD_TEST_COMMAND_SAVE_PROFILE)
         {
#ifdef HAVE_CONFIGFILE
            unsigned port        = input_test_steps[i].param_num;
            /* A controller added by an earlier step is only there
             * once its autoconfig task has been applied, and frames
             * do not wait for that.  The menu has no entry to save
             * until then, so neither does the script: the step stays
             * due and is taken on the first poll after, and the steps
             * behind it wait their turn. */
            if (input_autoconfigure_pending())
               break;
            if (port < MAX_USERS)
            {
               unsigned dev     = input_config_get_joypad_index(port);
               const char *name = (dev < MAX_USERS)
                  ? input_config_get_device_name(dev) : NULL;
               RARCH_LOG("[Test joypad] Save profile for port %u: %s.\n",
                     port + 1,
                     (name && *name && config_save_autoconf_profile(name, port))
                     ? "saved" : "failed");
            }
#endif
            input_test_steps[i].handled = true;
         }
         else if (input_test_steps[i].action == JOYPAD_TEST_COMMAND_QUIT)
         {
            /* A script that ends here ends the run, instead of the
             * run idling until something outside kills it.  A connect
             * or disconnect still in flight is part of the script, so
             * it is applied - and logged - first. */
            if (input_autoconfigure_pending())
               break;
            input_test_steps[i].handled = true;
            input_driver_platform_request(INPUT_PLATFORM_QUIT);
            break;
         }
         else if (   input_test_steps[i].action >= JOYPAD_TEST_COMMAND_BUTTON_PRESS_FIRST
                  && input_test_steps[i].action <= JOYPAD_TEST_COMMAND_BUTTON_PRESS_LAST)
         {
            unsigned targetpad = input_test_steps[i].action - JOYPAD_TEST_COMMAND_BUTTON_PRESS_FIRST;
            if (targetpad < DEFAULT_MAX_PADS)
               test_joypads[targetpad].view.buttons.data[0] |= input_test_steps[i].param_num;
            input_test_steps[i].handled = true;
            RARCH_DBG(
               "[Test joypad] Pressing device %d buttons %x.\n",
               targetpad, input_test_steps[i].param_num);
         }
         else if (   input_test_steps[i].action >= JOYPAD_TEST_COMMAND_BUTTON_RELEASE_FIRST
                  && input_test_steps[i].action <= JOYPAD_TEST_COMMAND_BUTTON_RELEASE_LAST)
         {
            unsigned targetpad = input_test_steps[i].action - JOYPAD_TEST_COMMAND_BUTTON_RELEASE_FIRST;
            if (targetpad < DEFAULT_MAX_PADS)
               test_joypads[targetpad].view.buttons.data[0] &= ~input_test_steps[i].param_num;
            input_test_steps[i].handled = true;
            RARCH_DBG(
               "[Test joypad] Releasing device %d buttons %x.\n",
               targetpad, input_test_steps[i].param_num);
         }
         else if (   input_test_steps[i].action >= JOYPAD_TEST_COMMAND_BUTTON_AXIS_FIRST
                  && input_test_steps[i].action <= JOYPAD_TEST_COMMAND_BUTTON_AXIS_LAST)
         {
            unsigned targetpad =
               (input_test_steps[i].action - JOYPAD_TEST_COMMAND_BUTTON_AXIS_FIRST) / TEST_JOYPAD_AXES;
            unsigned targetaxis =
               input_test_steps[i].action - JOYPAD_TEST_COMMAND_BUTTON_AXIS_FIRST - (targetpad*TEST_JOYPAD_AXES);
            if (targetpad < DEFAULT_MAX_PADS && targetaxis < TEST_JOYPAD_AXES)
               test_joypads[targetpad].view.axes[targetaxis] = (int16_t)input_test_steps[i].param_num;
            else
               RARCH_WARN(
                  "[Test joypad] Decoded axis outside target range: action %d pad %d axis %d.\n",
                  input_test_steps[i].action, targetpad, targetaxis);

            input_test_steps[i].handled = true;
            RARCH_DBG(
               "[Test joypad] Setting axis device %d axis %d value %d.\n",
               targetpad, targetaxis, (int16_t)input_test_steps[i].param_num);
         }
         else
         {
            input_test_steps[i].handled = true;
            RARCH_WARN(
               "[Test joypad] Unrecognized action %d in step %d, skipping.\n",
               input_test_steps[i].action,i);
         }

      }
   }
}

static bool test_joypad_query_pad(unsigned pad)
{
   return (pad < MAX_USERS);
}

/* Pads' names are the steps' strings: they go with them, and an init
 * after reads the script from its first step again */
static void test_joypad_destroy(void)
{
   if (input_test_steps)
      free(input_test_steps);
   input_test_steps  = NULL;
   last_test_step    = 0;
   memset(test_joypads, 0, sizeof(test_joypads));
}

input_device_driver_t test_joypad = {
   test_joypad_init,
   test_joypad_query_pad,
   test_joypad_destroy,
   test_joypad_button,
   test_joypad_state,
   test_joypad_get_buttons,
   test_joypad_axis,
   test_joypad_poll,
   NULL, /* set_rumble */
   NULL, /* set_rumble_gain */
   NULL, /* set_sensor_state */
   NULL, /* get_sensor_input */
   test_joypad_name,
   "test",
   NULL, /* get_bt_host */
   NULL, /* set_bt_host */
   NULL, /* survives_video */
   NULL, /* set_player */
   test_joypad_view
};
