/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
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
#include <stdlib.h>
#include <unistd.h>
#include <string.h>
#include <limits.h>
#include <errno.h>
#include <stdio.h>

#include <sys/types.h>
#include <sys/inotify.h>
#include <linux/joystick.h>
#include "../common/linux_gamepad.h"

#include <fcntl.h>
#include <sys/epoll.h>

#include <string/stdstring.h>

#include "../input_driver.h"
#include "../include/input_pad_view.h"

#include "../../verbosity.h"
#include "../../tasks/tasks_internal.h"

#define NUM_BUTTONS 32
#define NUM_AXES 32

struct linuxraw_joypad
{
   char *ident;
   /* the pad as its poll left it, lent to the readers (input_pad_view.h):
    * its 32 buttons and its first 16 axes */
   input_pad_view_t view;
   int fd;
   /* the axes past the view's */
   int16_t axes_hi[NUM_AXES - INPUT_PAD_VIEW_AXES];
};

/* TODO/FIXME - static globals */
static struct linuxraw_joypad linuxraw_pads[MAX_USERS];
static int linuxraw_epoll                              = 0;
static int linuxraw_inotify                            = 0;
static bool linuxraw_hotplug                           = false;

/* JSIOCGBTNMAP and JSIOCGAXMAP return the codes in js_event order. */
bool linuxraw_joypad_is_xpad(unsigned port)
{
   unsigned short buttons[KEY_MAX - BTN_MISC + 1] = {0};
   unsigned char axes[ABS_CNT] = {0};
   unsigned char nb, na;
   int fd;
   if (port >= MAX_USERS || (fd = linuxraw_pads[port].fd) < 0)
      return false;
   return ioctl(fd, JSIOCGBUTTONS, &nb) >= 0 && nb == ARRAY_SIZE(linux_xpad_buttons) &&
          ioctl(fd, JSIOCGAXES, &na) >= 0 && na == ARRAY_SIZE(linux_xpad_axes) &&
          ioctl(fd, JSIOCGBTNMAP, buttons) >= 0 &&
          ioctl(fd, JSIOCGAXMAP, axes) >= 0 &&
          !memcmp(buttons, linux_xpad_buttons, sizeof(linux_xpad_buttons)) &&
          !memcmp(axes, linux_xpad_axes, sizeof(linux_xpad_axes));
}

static void linuxraw_poll_pad(struct linuxraw_joypad *pad)
{
   struct js_event events[32];
   ssize_t bytes;

   /* Drain nonblocking bursts in order, including the initial state. */
   while ((bytes = read(pad->fd, events, sizeof(events))) > 0)
   {
      size_t i;
      size_t count = (size_t)bytes / sizeof(events[0]);
      for (i = 0; i < count; i++)
      {
         const struct js_event *event = &events[i];
         unsigned type = event->type & ~JS_EVENT_INIT;

         switch (type)
         {
            case JS_EVENT_BUTTON:
               if (event->number < NUM_BUTTONS)
               {
                  if (event->value)
                     BIT256_SET(pad->view.buttons, event->number);
                  else
                     BIT256_CLEAR(pad->view.buttons, event->number);
               }
               break;

            case JS_EVENT_AXIS:
               if (event->number < INPUT_PAD_VIEW_AXES)
                  pad->view.axes[event->number] = event->value;
               else if (event->number < NUM_AXES)
                  pad->axes_hi[event->number - INPUT_PAD_VIEW_AXES] = event->value;
               break;
         }
      }
   }
}

static bool linuxraw_joypad_init_pad(unsigned idx)
{
   struct linuxraw_joypad *pad = &linuxraw_pads[idx];
   char path[sizeof("/dev/input/js4294967295")];
   int fd;

   if (pad->fd >= 0)
      return false;
   snprintf(path, sizeof(path), "/dev/input/js%u", idx);
   RARCH_DBG("[LinuxRaw] Scanning path \"%s\".\n", path);

   /* IN_ATTRIB signals when a newly created device becomes accessible. */
   if (access(path, R_OK) < 0)
      return false;

   fd = open(path, O_RDONLY | O_NONBLOCK);
   if (fd >= 0)
   {
      struct epoll_event event;
      size_t capacity = input_config_get_device_name_size(idx);

      event.events   = EPOLLIN;
      event.data.ptr = pad;
      if (epoll_ctl(linuxraw_epoll, EPOLL_CTL_ADD, fd, &event) < 0)
      {
         close(fd);
         return false;
      }

      pad->fd     = fd;
      *pad->ident = '\0';
      ioctl(fd, JSIOCGNAME(capacity), pad->ident);
      pad->ident[capacity - 1] = '\0';
      RARCH_LOG("[LinuxRaw] Device name is \"%s\".\n", pad->ident);
      input_autoconfigure_connect(pad->ident, NULL, NULL, "linuxraw",
            idx, 0, 0);
      return true;
   }

   return false;
}

static const char *linuxraw_joypad_name(unsigned pad)
{
   if (pad >= MAX_USERS)
      return NULL;
   return linuxraw_pads[pad].ident;
}

/* Only the kernel's decimal jsN names identify slots. */
static unsigned linuxraw_joypad_index(const char *name)
{
   unsigned idx = 0;
   if (name[0] != 'j' || name[1] != 's' || !name[2]
         || (name[2] == '0' && name[3]))
      return MAX_USERS;
   name += 2;
   do
   {
      unsigned digit = (unsigned)(*name - '0');
      if (digit > 9)
         return MAX_USERS;
      idx = idx * 10 + digit;
      if (idx >= MAX_USERS)
         return MAX_USERS;
   } while (*++name);
   return idx;
}

static void linuxraw_joypad_poll(void)
{
   int i, ret;
   struct epoll_event events[MAX_USERS + 1];

retry:
   ret = epoll_wait(linuxraw_epoll, events, MAX_USERS + 1, 0);
   if (ret < 0 && errno == EINTR)
      goto retry;

   for (i = 0; i < ret; i++)
   {
      struct linuxraw_joypad *ptr = (struct linuxraw_joypad*)
         events[i].data.ptr;

      if (ptr)
         linuxraw_poll_pad(ptr);
      else
      {
         /* handle plugged pad */
         int j, rc;
         /* One maximum-length name or several shorter records.
          * inotify pads each record to the alignment of the first. */
         union
         {
            struct inotify_event first;
            uint8_t bytes[sizeof(struct inotify_event) + NAME_MAX + 1];
         } batch;

         while ((rc = (int)read(linuxraw_inotify,
                     batch.bytes, sizeof(batch.bytes))) > 0)
         {
            for (j = 0; j < rc; )
            {
               const struct inotify_event *event =
                  (const struct inotify_event*)&batch.bytes[j];
               unsigned idx;

               j += sizeof(*event) + event->len;
               /* Named events include the terminator in len. */
               if (!event->len)
                  continue;

               idx = linuxraw_joypad_index(event->name);
               if (idx >= MAX_USERS)
                  continue;

               if (event->mask & IN_DELETE)
               {
                  if (linuxraw_pads[idx].fd >= 0)
                  {
                     if (linuxraw_hotplug)
                     {
                        input_autoconfigure_disconnect(idx,
                              linuxraw_pads[idx].ident);
                        RARCH_LOG("[LinuxRaw] Disconnected \"%s\".\n",
                              linuxraw_pads[idx].ident);
                     }

                     close(linuxraw_pads[idx].fd);
                     memset(&linuxraw_pads[idx].view, 0,
                           sizeof(linuxraw_pads[idx].view));
                     memset(linuxraw_pads[idx].axes_hi, 0,
                           sizeof(linuxraw_pads[idx].axes_hi));
                     linuxraw_pads[idx].fd = -1;
                     *linuxraw_pads[idx].ident = '\0';
                  }
               }
               /* Sometimes, device will be created before
                * access to it is established. */
               else if (event->mask & (IN_CREATE | IN_ATTRIB))
               {
                  if (linuxraw_joypad_init_pad(idx))
                     RARCH_LOG("[LinuxRaw] Reconnected \"%s\".\n", linuxraw_pads[idx].ident);
               }
            }
         }
      }
   }
}

static void *linuxraw_joypad_init(void *data)
{
   unsigned i;
   int fd      = epoll_create(32);

   if (fd < 0)
      return NULL;

   linuxraw_epoll = fd;

   for (i = 0; i < MAX_USERS; i++)
   {
      struct linuxraw_joypad *pad = (struct linuxraw_joypad*)&linuxraw_pads[i];

      pad->fd    = -1;
      pad->ident = input_config_get_device_name_ptr(i);

      if (linuxraw_joypad_init_pad(i))
         linuxraw_poll_pad(pad);
   }

   linuxraw_inotify = inotify_init();

   if (linuxraw_inotify >= 0)
   {
      struct epoll_event event;

      fcntl(linuxraw_inotify, F_SETFL, fcntl(linuxraw_inotify, F_GETFL) | O_NONBLOCK);
      inotify_add_watch(linuxraw_inotify, "/dev/input", IN_DELETE | IN_CREATE | IN_ATTRIB);

      event.events             = EPOLLIN;
      event.data.ptr           = NULL;

      /* Shouldn't happen, but just check it. */
      if (epoll_ctl(linuxraw_epoll, EPOLL_CTL_ADD, linuxraw_inotify, &event) < 0)
      {
         RARCH_ERR("[LinuxRaw] Failed to add FD (%d) to epoll list (%s).\n",
               linuxraw_inotify, strerror(errno));
      }
   }

   linuxraw_hotplug = true;

   return (void*)-1;
}

static void linuxraw_joypad_destroy(void)
{
   int i;

   for (i = 0; i < MAX_USERS; i++)
   {
      if (linuxraw_pads[i].fd >= 0)
         close(linuxraw_pads[i].fd);
   }

   memset(linuxraw_pads, 0, sizeof(linuxraw_pads));

   for (i = 0; i < MAX_USERS; i++)
      linuxraw_pads[i].fd = -1;

   if (linuxraw_inotify >= 0)
      close(linuxraw_inotify);
   linuxraw_inotify = -1;

   if (linuxraw_epoll >= 0)
      close(linuxraw_epoll);
   linuxraw_epoll = -1;

   linuxraw_hotplug = false;
}

static int32_t linuxraw_joypad_button(unsigned port, uint16_t joykey)
{
   if (port >= MAX_USERS)
      return 0;
   return input_pad_view_button(&linuxraw_pads[port].view, joykey);
}

static void linuxraw_joypad_get_buttons(unsigned port, input_bits_t *state)
{
   if (port < MAX_USERS)
      *state = linuxraw_pads[port].view.buttons;
   else
      BIT256_CLEAR_ALL_PTR(state);
}

static int16_t linuxraw_joypad_axis(unsigned port, uint32_t joyaxis)
{
   const struct linuxraw_joypad *pad;
   unsigned i;
   int16_t val;
   if (port >= MAX_USERS)
      return 0;
   pad = &linuxraw_pads[port];
   /* Kernel returns values in range [-0x7fff, 0x7fff]. */
   if (AXIS_NEG_GET(joyaxis) < INPUT_PAD_VIEW_AXES
         || AXIS_POS_GET(joyaxis) < INPUT_PAD_VIEW_AXES)
      return input_pad_view_axis(&pad->view, joyaxis);
   if (AXIS_NEG_GET(joyaxis) < NUM_AXES)
   {
      i   = AXIS_NEG_GET(joyaxis);
      val = pad->axes_hi[i - INPUT_PAD_VIEW_AXES];
      return (val < 0) ? val : 0;
   }
   if (AXIS_POS_GET(joyaxis) < NUM_AXES)
   {
      i   = AXIS_POS_GET(joyaxis);
      val = pad->axes_hi[i - INPUT_PAD_VIEW_AXES];
      return (val > 0) ? val : 0;
   }
   return 0;
}

static int16_t linuxraw_joypad_state(
      rarch_joypad_info_t *joypad_info,
      const uint16_t *joykeys,
      const uint32_t *joyaxes,
      unsigned port)
{
   int i;
   int16_t ret       = 0;
   uint16_t port_idx = joypad_info->joy_idx;
   const input_pad_view_t *v;

   if (port_idx >= MAX_USERS)
      return 0;
   v = &linuxraw_pads[port_idx].view;

   /* the common loop, with the axes past the view's read from the pad */
   for (i = 0; i < RARCH_FIRST_CUSTOM_BIND; i++)
   {
      if (joykeys[i] != NO_BTN && input_pad_view_button(v, joykeys[i]))
         ret |= (1 << i);
      else if (joyaxes[i] != AXIS_NONE &&
            ((float)abs(linuxraw_joypad_axis(port_idx, joyaxes[i]))
             / 0x8000) > joypad_info->axis_threshold)
         ret |= (1 << i);
   }

   return ret;
}

/* Read in the poll alone: the same until the next */
static const input_pad_view_t *linuxraw_joypad_view(unsigned port)
{
   return (port < MAX_USERS) ? &linuxraw_pads[port].view : NULL;
}

static bool linuxraw_joypad_query_pad(unsigned pad)
{
   return pad < MAX_USERS && linuxraw_pads[pad].fd >= 0;
}

input_device_driver_t linuxraw_joypad = {
   linuxraw_joypad_init,
   linuxraw_joypad_query_pad,
   linuxraw_joypad_destroy,
   linuxraw_joypad_button,
   linuxraw_joypad_state,
   linuxraw_joypad_get_buttons,
   linuxraw_joypad_axis,
   linuxraw_joypad_poll,
   NULL, /* set_rumble */
   NULL, /* set_rumble_gain */
   NULL, /* set_sensor_state */
   NULL, /* get_sensor_input */
   linuxraw_joypad_name,
   "linuxraw",
   NULL, /* get_bt_host */
   NULL, /* set_bt_host */
   NULL, /* survives_video */
   NULL, /* set_player */
   linuxraw_joypad_view
};
