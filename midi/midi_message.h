/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2018 The RetroArch team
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

#ifndef __MIDI_MESSAGE_H
#define __MIDI_MESSAGE_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#include <boolean.h>
#include <retro_inline.h>

#include "../midi_driver.h"

/* Puts the bytes a core writes together into messages. A core may leave
 * out a channel message's status byte where it is the last one's again
 * (running status), and may put a real-time byte, which is a message by
 * itself, in the middle of any other. */
typedef struct
{
   uint8_t *data;          /* the message so far                       */
   size_t   capacity;
   size_t   size;
   size_t   want;          /* its full size; 0 for a SysEx             */
   uint32_t delta_time;    /* since the last message handed out        */
   uint8_t  running;       /* status a lone data byte goes with, or 0  */
   uint8_t  realtime;      /* where a real-time message is handed out  */
   bool     sysex;         /* in one, kept or not                      */
   bool     overflow;      /* and it did not fit: to be dropped        */
} midi_message_t;

static INLINE void midi_message_init(midi_message_t *m,
      uint8_t *data, size_t capacity)
{
   memset(m, 0, sizeof(*m));
   m->data     = data;
   m->capacity = capacity;
}

static INLINE bool midi_message_done(midi_message_t *m, midi_event_t *event,
      uint8_t *data, size_t size)
{
   event->data       = data;
   event->data_size  = size;
   event->delta_time = m->delta_time;
   m->delta_time     = 0;
   return true;
}

/* Takes one byte. True when it completed a message, in event, which is
 * good until the next call. */
static INLINE bool midi_message_put(midi_message_t *m, uint8_t byte,
      uint32_t delta_time, midi_event_t *event)
{
   m->delta_time += delta_time;

   if (byte >= 0xF8)
   {
      m->realtime = byte;
      return midi_message_done(m, event, &m->realtime, 1);
   }

   if (byte >= 0x80)
   {
      bool ended = m->sysex && !m->overflow;
      m->sysex   = false;

      if (byte == 0xF7)
      {
         size_t size = m->size;
         m->size     = 0;
         if (!ended)                 /* of nothing, or of what was too long */
            return false;
         m->data[size] = byte;       /* there is always room for this one */
         return midi_message_done(m, event, m->data, size + 1);
      }

      /* A SysEx any other status cuts short is incomplete: it goes. */
      m->data[0]  = byte;
      m->size     = 1;
      m->running  = (byte < 0xF0) ? byte : 0;
      m->overflow = false;
      m->sysex    = (byte == 0xF0);
      m->want     = m->sysex ? 0 : midi_driver_get_event_size(byte);
   }
   else
   {
      if (!m->size)
      {
         if (!m->running)
            return false;
         m->data[0] = m->running;
         m->size    = 1;
         m->want    = midi_driver_get_event_size(m->running);
      }
      if (m->size + 1 >= m->capacity)
      {
         m->overflow = true;
         return false;
      }
      m->data[m->size++] = byte;
   }

   if (m->sysex || m->size < m->want)
      return false;
   m->size = 0;
   return midi_message_done(m, event, m->data, m->want);
}

#endif
