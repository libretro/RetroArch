/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2014-2015 - Mike Robinson
 *  Copyright (C) 2011-2017 - Daniel De Matteis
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
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <limits.h>
#include <stdio.h>

#include <linux/parport.h>
#include <linux/ppdev.h>
#include <sys/ioctl.h>
#include <fcntl.h>

#include <compat/intrinsics.h>
#include <compat/strl.h>

#include "../input_driver.h"
#include "../include/input_pad_view.h"

#include "../../configuration.h"
#include "../../verbosity.h"

#include "../../tasks/tasks_internal.h"

/* Linux parport driver does not support reading the control register
   Other platforms may support up to 17 buttons */
#define PARPORT_NUM_BUTTONS 13
#define PARPORT_BUTTON_MASK ((1u << PARPORT_NUM_BUTTONS) - 1)

struct parport_joypad
{
   char *ident;
   /* the pad as its poll left it, lent to the readers (input_pad_view.h):
    * its thirteen buttons */
   input_pad_view_t view;
   int fd;
   char saved_data;
   char saved_control;
   uint16_t button_enable;
};

/* TODO/FIXME - static global */
static struct parport_joypad parport_pads[MAX_USERS];

static uint32_t parport_active;

static bool parport_poll_pad(struct parport_joypad *pad)
{
   /* RetroArch uses an extended version of the Linux
   * Multisystem 2-button joystick protocol for parallel port
   * joypads:
   *
   * | Function    | Pin | Register | Bit | Active |
   * |-------------|-----|----------|-----|--------|
   * | Up          | 2   | Data     | 0   | Low    |
   * | Down        | 3   | Data     | 1   | Low    |
   * | Left        | 4   | Data     | 2   | Low    |
   * | Right       | 5   | Data     | 3   | Low    |
   * | A           | 6   | Data     | 4   | Low    |
   * | B           | 7   | Data     | 5   | Low    |
   * | Start       | 8   | Data     | 6   | Low    |
   * | Select      | 9   | Data     | 7   | Low    |
   * | Menu toggle | 10  | Status   | 6   | Low    |
   * | X           | 11  | Status   | 7   | Low*   |
   * | Y           | 12  | Status   | 5   | Low    |
   * | L1          | 13  | Status   | 4   | Low    |
   * | R1          | 15  | Status   | 3   | Low    |
   *
   * (*) Pin is hardware inverted, but RetroArch inverts it
   *     back again so the same pullup scheme may be used for
   *     all pins.
   *
   * Pin 1 is set high so it can be used for pullups.
   *
   * RetroArch does not perform debouncing, and so long as
   * the button settling time is less than the frame time
   * no bouncing will be observed. This replicates the latching
   * behavior common in old games consoles. For optimum latency
   * and jitter a high performance debouncing routine should be
   * implemented in the controller hardware.
   */

   uint8_t data;
   uint8_t status;
   unsigned pins;

   if (ioctl(pad->fd, PPRDATA, &data) < 0
         || ioctl(pad->fd, PPRSTATUS, &status) < 0)
      return false;

   /* Data bits 0..7 and status bits 3..7 in binding order.
    * Only the hardware-inverted BUSY bit is active high. */
   pins = data | ((unsigned)(status & 0xf8) << 5);
   pad->view.buttons.data[0] = (pins ^ 0xfffu) & pad->button_enable;
   return true;
}

static bool parport_joypad_init_pad(
      const char *path, struct parport_joypad *pad)
{
   char data;
   struct ppdev_frob_struct frob;
   int datadir          = 1; /* read */
   bool set_control     = false;
   int mode             = IEEE1284_MODE_BYTE;

   if (pad->fd >= 0)
      return false;

   if (access(path, R_OK | W_OK) < 0)
      return false;

   pad->fd     = open(path, O_RDWR | O_NONBLOCK);
   *pad->ident = '\0';

   /* Found parallel port? */
   if (pad->fd >= 0)
   {
      /* Parport driver does not log failures with
       * RARCH_ERR because they could be
       * a normal result of connected non-joypad devices. */

      /* Failed to claim? */
      if (ioctl(pad->fd, PPCLAIM) < 0)
         goto error;
      /* Failed to set byte mode? */
      if (ioctl(pad->fd, PPSETMODE, &mode) < 0)
         goto error;
      /* Failed to set data direction to input */
      if (ioctl(pad->fd, PPDATADIR, &datadir) < 0)
         goto error;
      /* Failed to save original data register */
      if (ioctl(pad->fd, PPRDATA, &data) < 0)
         goto error;

      pad->saved_data = data;

      if (ioctl(pad->fd, PPRCONTROL, &data) == 0)
      {
         pad->saved_control = data;
         /* Clear strobe bit to set strobe high for pullup +V */
         /* Clear control bit 4 to disable interrupts */
         frob.mask          = PARPORT_CONTROL_STROBE | (UINT8_C(1 << 4));
         frob.val           = 0;
         if (ioctl(pad->fd, PPFCONTROL, &frob) == 0)
            set_control = true;
      }
      else
      {
         data = pad->saved_data;
#if 0
         if (ioctl(pad->fd, PPWDATA, &data) < 0)
            RARCH_WARN("[Parport] Failed to restore original data register on %s.\n", path);
         RARCH_WARN("[Parport] Failed to save original control register on %s.\n", path);
#endif
         goto error;
      }

      /* Failure to enable strobe can break Linux Multisystem style controllers.
       * Controllers using an alternative power source will still work.
       * Failure to disable interrupts slightly increases CPU usage. */
      if (!set_control)
         RARCH_WARN("[Parport] Failed to clear nStrobe and nIRQ bits on %s.\n", path);

      pad->button_enable = PARPORT_BUTTON_MASK;
      return true;
error:
      close(pad->fd);
      pad->fd = -1;
      return false;
   }

   return false;
}

static void parport_joypad_poll(void)
{
   uint32_t active;
   for (active = parport_active; active; active &= active - 1)
      parport_poll_pad(&parport_pads[compat_ctz(active)]);
}

static void parport_free_pad(struct parport_joypad *pad)
{
   char data = pad->saved_data;

   if (ioctl(pad->fd, PPWDATA, &data) < 0)
      RARCH_ERR("[Parport] Failed to restore original data register on %s.\n", pad->ident);

   data = pad->saved_control;
   if (ioctl(pad->fd, PPWCONTROL, &data) < 0)
      RARCH_ERR("[Parport] Failed to restore original control register on %s.\n", pad->ident);

   if (ioctl(pad->fd, PPRELEASE) < 0)
      RARCH_ERR("[Parport] Failed to release parallel port %s.\n", pad->ident);

   close(pad->fd);
   pad->fd = -1;
}

static void *parport_joypad_init(void *data)
{
   unsigned i;
   char path[sizeof("/dev/parport4294967295")];

   parport_active = 0;
   for (i = 0; i < MAX_USERS; i++)
   {
      struct parport_joypad *pad = &parport_pads[i];
      unsigned disabled;

      pad->fd    = -1;
      pad->ident = input_config_get_device_name_ptr(i);
      snprintf(path, sizeof(path), "/dev/parport%u", i);
      if (!parport_joypad_init_pad(path, pad))
         continue;

      strlcpy(pad->ident, path, input_config_get_device_name_size(i));
      if (!parport_poll_pad(pad))
      {
         parport_free_pad(pad);
         *pad->ident = '\0';
         continue;
      }

      /* Pins asserted at startup are assumed disconnected. */
      disabled = pad->view.buttons.data[0];
      pad->view.buttons.data[0] = 0;
      pad->button_enable = PARPORT_BUTTON_MASK & ~disabled;
      if (!pad->button_enable)
      {
         RARCH_WARN("[Parport] All pins low on %s, assuming"
               " nothing connected.\n", path);
         parport_free_pad(pad);
         *pad->ident = '\0';
         continue;
      }
      if (disabled)
      {
         char buf[PARPORT_NUM_BUTTONS * 3 + 1];
         size_t used = 0;
         for (; disabled; disabled &= disabled - 1)
            used += snprintf(buf + used, sizeof(buf) - used, "%d ",
                  compat_ctz(disabled));
         RARCH_WARN("[Parport] Pin(s) %son %s were low"
               " on init, assuming not connected.\n", buf, path);
      }

      parport_active |= 1u << i;
      input_autoconfigure_connect("Generic Parallel Port device",
            NULL, NULL, "parport", i, 0, 0);
   }

   return (void*)-1;
}

static void parport_joypad_destroy(void)
{
   int i;
   for (i = 0; i < MAX_USERS; i++)
   {
      struct parport_joypad *pad = (struct parport_joypad*)&parport_pads[i];
      if (pad->fd >= 0)
         parport_free_pad(pad);
   }

   parport_active = 0;
   memset(parport_pads, 0, sizeof(parport_pads));
   for (i = 0; i < MAX_USERS; i++)
      parport_pads[i].fd = -1;
}

static int32_t parport_joypad_button(unsigned port, uint16_t joykey)
{
   if (port >= DEFAULT_MAX_PADS)
      return 0;
   return input_pad_view_button(&parport_pads[port].view, joykey);
}

/* TODO/FIXME - Parport does not support analog sticks */
static int16_t parport_joypad_axis(unsigned port, uint32_t joyaxis) { return 0; }

static int16_t parport_joypad_state(
      rarch_joypad_info_t *joypad_info,
      const uint16_t *joykeys,
      const uint32_t *joyaxes,
      unsigned port)
{
   uint16_t port_idx = joypad_info->joy_idx;
   if (port_idx >= DEFAULT_MAX_PADS)
      return 0;
   return input_pad_view_state(&parport_pads[port_idx].view, joypad_info,
         joykeys, joyaxes);
}

static void parport_joypad_get_buttons(unsigned port, input_bits_t *state)
{
   if (port < DEFAULT_MAX_PADS)
      *state = parport_pads[port].view.buttons;
   else
      BIT256_CLEAR_ALL_PTR(state);
}

/* Read in the poll alone: the same until the next */
static const input_pad_view_t *parport_joypad_view(unsigned port)
{
   return (port < DEFAULT_MAX_PADS) ? &parport_pads[port].view : NULL;
}

static bool parport_joypad_query_pad(unsigned pad)
{
   return pad < MAX_USERS && parport_pads[pad].fd >= 0;
}

static const char *parport_joypad_name(unsigned pad)
{
   if (!parport_joypad_query_pad(pad))
      return NULL;

   return *parport_pads[pad].ident ? parport_pads[pad].ident : NULL;
}

input_device_driver_t parport_joypad = {
   parport_joypad_init,
   parport_joypad_query_pad,
   parport_joypad_destroy,
   parport_joypad_button,
   parport_joypad_state,
   parport_joypad_get_buttons,
   parport_joypad_axis,
   parport_joypad_poll,
   NULL, /* set_rumble */
   NULL, /* set_rumble_gain */
   NULL, /* set_sensor_state */
   NULL, /* get_sensor_input */
   parport_joypad_name,
   "parport",
   NULL, /* get_bt_host */
   NULL, /* set_bt_host */
   NULL, /* survives_video */
   NULL, /* set_player */
   parport_joypad_view
};
