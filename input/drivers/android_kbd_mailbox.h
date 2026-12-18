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


#ifndef ANDROID_KBD_MAILBOX_H
#define ANDROID_KBD_MAILBOX_H

#include <boolean.h>
#include <retro_atomic.h>
#include <compat/strl.h>
#include <string.h>

/* One UI writer, one pending snapshot and one input-thread reader.
 * A slot is claimed before writing and stays claimed across publication
 * until the thread that takes or supersedes it releases it. */
struct android_kbd_msg
{
   retro_atomic_int_t busy;
   size_t len;
   char text[ANDROID_KBD_BUFFER_SIZE];
   bool finished;
   bool cancel;
};

static struct android_kbd_msg android_kbd_slots[3];
static retro_atomic_ptr_t android_kbd_pending;

static struct android_kbd_msg *android_kbd_claim(void)
{
   unsigned i;
   for (i = 0; i < 3; i++)
      if (!retro_atomic_exchange_int(&android_kbd_slots[i].busy, 1))
         return &android_kbd_slots[i];
   return NULL;
}

static void android_kbd_fill(struct android_kbd_msg *node,
      const char *text, bool finished, bool cancel)
{
   size_t len = strlcpy(node->text, text ? text : "", sizeof(node->text));
   node->len = len < sizeof(node->text) ? len : sizeof(node->text) - 1;
   node->finished = finished;
   node->cancel   = cancel;
}

static void android_kbd_release(struct android_kbd_msg *node)
{
   if (node)
   {
      /* Do not retain typed text in idle slots between sessions. */
      memset(node->text, 0, node->len);
      retro_atomic_store_release_int(&node->busy, 0);
   }
}

static void android_kbd_publish(struct android_kbd_msg *node)
{
   android_kbd_release((struct android_kbd_msg *)
         retro_atomic_exchange_ptr(&android_kbd_pending, node));
}

static struct android_kbd_msg *android_kbd_take(void)
{
   return (struct android_kbd_msg *)
         retro_atomic_exchange_ptr(&android_kbd_pending, NULL);
}

static void android_kbd_drain_pending(void)
{
   android_kbd_release(android_kbd_take());
}

#endif
