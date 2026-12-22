/*  RetroArch - A frontend for libretro.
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

#include <compat/strl.h>
#include <stdlib.h>
#include <configuration.h>
#include <string.h>

#include "../bluetooth_driver.h"
#include "../../retroarch.h"

#define BLUETOOTHCTL_MAX_DEVICES 256

struct bluetoothctl_device
{
   char address[18];
   char name[64];
   bool connected;
   unsigned char poll_count;
};

typedef struct
{
   struct bluetoothctl_device *devices;
   unsigned count;
   unsigned capacity;
   char command[256];
   /* The running "scan on", between scan_begin and scan_end. */
   FILE *scan_pipe;
} bluetoothctl_t;

/* bluetoothctl prints "Device XX:XX:XX:XX:XX:XX <name>". An advertised
 * name can contain newlines and produce forged output lines, so check
 * each record before using its address in a shell command. */
static bool bluetoothctl_valid_device(const char *line)
{
   size_t i;

   if (!line || strncmp(line, "Device ", 7) != 0 || strlen(line) < 25 ||
         line[24] != ' ')
      return false;

   for (i = 0; i < 17; i++)
   {
      unsigned char c = (unsigned char)line[7 + i];
      if (i % 3 == 2)
      {
         if (c != ':')
            return false;
      }
      else if (!((c >= '0' && c <= '9') ||
                 (c >= 'A' && c <= 'F') ||
                 (c >= 'a' && c <= 'f')))
         return false;
   }

   return true;
}

static void *bluetoothctl_init(void)
{
   return calloc(1, sizeof(bluetoothctl_t));
}

static void bluetoothctl_free(void *data)
{
   bluetoothctl_t *btctl = (bluetoothctl_t*)data;
   if (!btctl)
      return;
   if (btctl->scan_pipe)
      pclose(btctl->scan_pipe);
   free(btctl->devices);
   free(btctl);
}

/* Starts "scan on" for the scan window and returns: bluetoothctl
 * stops by itself when its timeout runs out, and scan_end collects it.
 * The pclose() of it used to be here, blocking for the whole window. */
static void bluetoothctl_scan_begin(void *data)
{
   bluetoothctl_t *btctl = (bluetoothctl_t*) data;

   pclose(popen("bluetoothctl -- power on", "r"));

   if (btctl->scan_pipe)
      pclose(btctl->scan_pipe);
   btctl->scan_pipe = popen("bluetoothctl --timeout 10 scan on", "r");
}

static void bluetoothctl_scan_end(void *data)
{
   char line[512];
   unsigned previous_count;
   const char *msg;
   FILE *dev_file                   = NULL;
   bluetoothctl_t *btctl            = (bluetoothctl_t*) data;

   /* At the end of the window its timeout has run out, so this returns
    * at once; on a cancel it waits out what is left of it. */
   if (btctl->scan_pipe)
   {
      pclose(btctl->scan_pipe);
      btctl->scan_pipe = NULL;
   }

   previous_count = btctl->count;
   btctl->count   = 0;

   msg = msg_hash_to_str(MSG_BLUETOOTH_SCAN_COMPLETE);

   runloop_msg_queue_push(msg, strlen(msg),
         1, 180, true, NULL, MESSAGE_QUEUE_ICON_DEFAULT,
         MESSAGE_QUEUE_CATEGORY_INFO);

   dev_file = popen("bluetoothctl -- devices", "r");

   if (!dev_file)
      return;

   while (fgets(line, 512, dev_file))
   {
      size_t _len = strlen(line);
      if (_len > 0 && line[_len - 1] == '\n')
         line[--_len] = '\0';

      if (btctl->count < BLUETOOTHCTL_MAX_DEVICES &&
            bluetoothctl_valid_device(line))
      {
         struct bluetoothctl_device *device;
         if (btctl->count == btctl->capacity)
         {
            unsigned cap = btctl->capacity ? btctl->capacity * 2 : 8;
            struct bluetoothctl_device *devices;
            if (cap > BLUETOOTHCTL_MAX_DEVICES)
               cap = BLUETOOTHCTL_MAX_DEVICES;
            devices = (struct bluetoothctl_device*)realloc(btctl->devices,
                  cap * sizeof(*devices));
            if (!devices)
               continue;
            btctl->devices  = devices;
            btctl->capacity = cap;
         }
         device = &btctl->devices[btctl->count];
         if (btctl->count >= previous_count ||
               memcmp(device->address, line + 7, 17) != 0)
         {
            device->connected  = false;
            device->poll_count = 0;
         }
         memcpy(device->address, line + 7, 17);
         device->address[17] = '\0';
         strlcpy(device->name, line + 25, sizeof(device->name));
         btctl->count++;
      }
   }

   pclose(dev_file);
}

static void bluetoothctl_get_devices(void *data,
      bluetooth_device_cb_t visit, void *userdata)
{
   unsigned i;
   bluetoothctl_t *btctl = (bluetoothctl_t*) data;

   for (i = 0; i < btctl->count; i++)
      visit(userdata, btctl->devices[i].name);
}

static bool bluetoothctl_device_is_connected(void *data, unsigned i)
{
   bluetoothctl_t *btctl = (bluetoothctl_t*) data;
   char ln[512]          = {0};
   const char *device;
   FILE *command_file    = NULL;

   if (i >= btctl->count)
      return false;
   device = btctl->devices[i].address;

   if (btctl->devices[i].poll_count == 60)
   {
      btctl->devices[i].poll_count  = 0;

      snprintf(btctl->command, sizeof(btctl->command), "\
            bluetoothctl -- info %s | grep 'Connected: yes'",
            device);

      command_file = popen(btctl->command, "r");

      if (!command_file)
         return false;

      btctl->devices[i].connected = fgets(ln, sizeof(ln), command_file) != NULL;
      pclose(command_file);
      return btctl->devices[i].connected;
   }
   btctl->devices[i].poll_count++;
   return btctl->devices[i].connected;
}

static bool bluetoothctl_connect_device(void *data, unsigned idx)
{
   bluetoothctl_t *btctl               = (bluetoothctl_t*) data;
   const char *device;

   if (idx >= btctl->count)
      return false;
   device = btctl->devices[idx].address;

   snprintf(btctl->command, sizeof(btctl->command), "\
         bluetoothctl -- pairable on");

   pclose(popen(btctl->command, "r"));

   snprintf(btctl->command, sizeof(btctl->command), "\
         bluetoothctl -- pair %s",
         device);

   pclose(popen(btctl->command, "r"));

   snprintf(btctl->command, sizeof(btctl->command), "\
         bluetoothctl -- trust %s",
         device);

   pclose(popen(btctl->command, "r"));

   snprintf(btctl->command, sizeof(btctl->command), "\
         bluetoothctl -- connect %s",
         device);

   pclose(popen(btctl->command, "r"));

   btctl->devices[idx].poll_count = 0;
   return true;
}

static bool bluetoothctl_remove_device(void *data, unsigned idx)
{
   const char *msg                     = NULL;
   bluetoothctl_t *btctl               = (bluetoothctl_t*) data;
   const char *device;

   if (idx >= btctl->count)
      return false;
   device = btctl->devices[idx].address;

   snprintf(btctl->command, sizeof(btctl->command), "\
         bluetoothctl -- disconnect %s",
         device);

   pclose(popen(btctl->command, "r"));

   snprintf(btctl->command, sizeof(btctl->command), "\
         bluetoothctl -- remove %s",
         device);

   pclose(popen(btctl->command, "r"));

   msg = msg_hash_to_str(MSG_BLUETOOTH_PAIRING_REMOVED);

   runloop_msg_queue_push(msg, strlen(msg),
         1, 180, true, NULL, MESSAGE_QUEUE_ICON_DEFAULT,
         MESSAGE_QUEUE_CATEGORY_INFO);

   btctl->devices[idx].poll_count = 0;
   return true;
}

static void bluetoothctl_device_get_sublabel(
      void *data, char *s, unsigned i, size_t len)
{
   bluetoothctl_t *btctl = (bluetoothctl_t*) data;

   if (!s || !len)
      return;
   *s = '\0';
   if (i < btctl->count)
      strlcpy(s, btctl->devices[i].address, len);
}

bluetooth_driver_t bluetooth_bluetoothctl = {
   bluetoothctl_init,
   bluetoothctl_free,
   bluetoothctl_scan_begin,
   bluetoothctl_scan_end,
   bluetoothctl_get_devices,
   bluetoothctl_device_is_connected,
   bluetoothctl_device_get_sublabel,
   bluetoothctl_connect_device,
   bluetoothctl_remove_device,
   "bluetoothctl",
};
