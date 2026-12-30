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

#include <windows.h>
#include <mmsystem.h>

#include <libretro.h>
#include <string/stdstring.h>

#include "../../verbosity.h"
#include "../midi_driver.h"
#include "coremidi_queue.h"

/* One is always kept out of the stream's queue, for what comes next. */
#define WINMM_MIDI_BUF_CNT 8
/* With this many still to play the core is ahead of the stream: what
 * follows is not made to wait between messages, until it has caught up. */
#define WINMM_MIDI_AHEAD   3
#define WINMM_MIDI_BUF_LEN 1024

typedef struct
{
   MIDIHDR header;
   DWORD data[WINMM_MIDI_BUF_LEN];
} winmm_midi_buffer_t;

/* Where Windows puts an incoming SysEx. One larger than the queue takes
 * would come in pieces, and is dropped. */
#define WINMM_MIDI_IN_BUF_CNT 4

typedef struct
{
   MIDIHDR header;
   uint8_t data[COREMIDI_MAX_EVENT_SIZE];
   retro_atomic_int_t used;   /* by the callback; back to Windows it goes */
} winmm_midi_in_buffer_t;

typedef struct
{
   HMIDIIN in_dev;
   HMIDISTRM out_dev;
   coremidi_queue_t in_queue;
   winmm_midi_in_buffer_t in_bufs[WINMM_MIDI_IN_BUF_CNT];
   winmm_midi_buffer_t out_bufs[WINMM_MIDI_BUF_CNT];
   int out_buf_idx;
   double tick_dur;
   double tick_rest;          /* part of a tick not yet waited for */
} winmm_midi_t;

static void winmm_midi_free(void *p);

/* On a thread of Windows', where little may be called: a buffer is given
 * back by the next read. */
static void CALLBACK winmm_midi_input_callback(HMIDIIN dev, UINT msg,
      DWORD_PTR p, DWORD_PTR par1, DWORD_PTR par2)
{
   winmm_midi_t *d = (winmm_midi_t*)p;

   (void)dev;
   (void)par2;

   if (msg == MIM_DATA)
   {
      uint8_t data[3];
      data[0] = (uint8_t)(par1 & 0xFF);
      data[1] = (uint8_t)((par1 >> 8) & 0xFF);
      data[2] = (uint8_t)((par1 >> 16) & 0xFF);
      coremidi_queue_write(&d->in_queue, data,
            midi_driver_get_event_size(data[0]), 0);
   }
   else if (msg == MIM_LONGDATA)
   {
      winmm_midi_in_buffer_t *buf =
         (winmm_midi_in_buffer_t*)((LPMIDIHDR)par1)->dwUser;
      DWORD size                  = buf->header.dwBytesRecorded;
      /* Nothing in it: the device is being closed. */
      if (!size)
         return;
      if (buf->data[0] == 0xF0 && buf->data[size - 1] == 0xF7)
         coremidi_queue_write(&d->in_queue, buf->data, size, 0);
      retro_atomic_store_release_int(&buf->used, 1);
   }
}

static void winmm_midi_close_input(winmm_midi_t *d)
{
   unsigned i;

   if (!d->in_dev)
      return;

   midiInStop(d->in_dev);
   midiInReset(d->in_dev);    /* hands back the buffers */
   for (i = 0; i < WINMM_MIDI_IN_BUF_CNT; ++i)
      if (d->in_bufs[i].header.dwFlags & MHDR_PREPARED)
         midiInUnprepareHeader(d->in_dev, &d->in_bufs[i].header,
               sizeof(MIDIHDR));
   midiInClose(d->in_dev);
   d->in_dev = NULL;
}

/* Without its buffers a device still sends all but SysEx. */
static bool winmm_midi_start_input(winmm_midi_t *d)
{
   unsigned i;
   MMRESULT mmr;

   for (i = 0; i < WINMM_MIDI_IN_BUF_CNT; ++i)
   {
      winmm_midi_in_buffer_t *buf = &d->in_bufs[i];
      memset(&buf->header, 0, sizeof(buf->header));
      buf->header.lpData          = (LPSTR)buf->data;
      buf->header.dwBufferLength  = sizeof(buf->data);
      buf->header.dwUser          = (DWORD_PTR)buf;
      retro_atomic_store_release_int(&buf->used, 0);

      mmr = midiInPrepareHeader(d->in_dev, &buf->header, sizeof(MIDIHDR));
      if (mmr == MMSYSERR_NOERROR)
         mmr = midiInAddBuffer(d->in_dev, &buf->header, sizeof(MIDIHDR));
      if (mmr != MMSYSERR_NOERROR)
      {
         RARCH_WARN("[MIDI] No buffer for SysEx input (error %d).\n", mmr);
         break;
      }
   }

   mmr = midiInStart(d->in_dev);
   if (mmr == MMSYSERR_NOERROR)
      return true;

   RARCH_ERR("[MIDI] midiInStart failed with error %d.\n", mmr);
   winmm_midi_close_input(d);
   return false;
}

static HMIDIIN winmm_midi_open_input_device(const char *dev_name,
      winmm_midi_t *d)
{
   unsigned i;
   UINT dev_count = midiInGetNumDevs();
   HMIDIIN dev    = NULL;

   for (i = 0; i < dev_count; ++i)
   {
      MIDIINCAPSA caps;
      MMRESULT mmr = midiInGetDevCapsA((UINT)i, &caps, sizeof(caps));
      if (mmr == MMSYSERR_NOERROR)
      {
         if (string_is_equal(caps.szPname, dev_name))
         {
            mmr = midiInOpen(&dev, (UINT)i, (DWORD_PTR)winmm_midi_input_callback,
                  (DWORD_PTR)d, CALLBACK_FUNCTION);
            if (mmr != MMSYSERR_NOERROR)
               RARCH_ERR("[MIDI] midiInOpen failed with error %d.\n", mmr);
            break;
         }
      }
      else
         RARCH_WARN("[MIDI] midiInGetDevCapsA failed with error %d.\n", mmr);
   }

   return dev;
}

static HMIDISTRM winmm_midi_open_output_device(const char *dev_name)
{
   unsigned i;
   UINT dev_count = midiOutGetNumDevs();
   HMIDISTRM dev  = NULL;

   for (i = 0; i < dev_count; ++i)
   {
      MIDIOUTCAPSA caps;
      MMRESULT mmr = midiOutGetDevCapsA(i, &caps, sizeof(caps));
      if (mmr == MMSYSERR_NOERROR)
      {
         if (string_is_equal(caps.szPname, dev_name))
         {
            mmr = midiStreamOpen(&dev, &i, 1, 0, 0, CALLBACK_NULL);
            if (mmr != MMSYSERR_NOERROR)
               RARCH_ERR("[MIDI] midiStreamOpen failed with error %d.\n", mmr);
            break;
         }
      }
      else
         RARCH_WARN("[MIDI] midiOutGetDevCapsA failed with error %d.\n", mmr);
   }

   return dev;
}

static bool winmm_midi_init_clock(HMIDISTRM out_dev, double *tick_dur)
{
   MIDIPROPTIMEDIV division;
   MIDIPROPTEMPO tempo;
   MMRESULT mmr;

   tempo.cbStruct = sizeof(tempo);
   mmr = midiStreamProperty(out_dev, (LPBYTE)&tempo,
         MIDIPROP_GET | MIDIPROP_TEMPO);
   if (mmr != MMSYSERR_NOERROR)
   {
      RARCH_ERR("[MIDI] Current tempo unavailable (error %d).\n", mmr);
      return false;
   }

   division.dwTimeDiv = 3;
   while (tempo.dwTempo / division.dwTimeDiv > 320)
      division.dwTimeDiv *= 2;

   division.cbStruct = sizeof(division);
   mmr = midiStreamProperty(out_dev, (LPBYTE)&division,
         MIDIPROP_SET | MIDIPROP_TIMEDIV);
   if (mmr != MMSYSERR_NOERROR)
   {
      RARCH_ERR("[MIDI] Time division change failed (error %d).\n", mmr);
      return false;
   }

   *tick_dur = (double)tempo.dwTempo / (double)division.dwTimeDiv;
#ifdef DEBUG
   RARCH_DBG("[MIDI] Tick duration %f us.\n", *tick_dur);
#endif
   return true;
}

static bool winmm_midi_init_output_buffers(HMIDISTRM dev,
      winmm_midi_buffer_t *bufs)
{
   unsigned i;

   for (i = 0; i < WINMM_MIDI_BUF_CNT; ++i)
   {
      MMRESULT mmr;

      bufs[i].header.dwBufferLength  = sizeof(DWORD) * WINMM_MIDI_BUF_LEN;
      bufs[i].header.dwBytesRecorded = 0;
      bufs[i].header.dwFlags         = 0;
      bufs[i].header.lpData          = (LPSTR)bufs[i].data;

      mmr = midiOutPrepareHeader((HMIDIOUT)dev, &bufs[i].header, sizeof(MIDIHDR));
      if (mmr != MMSYSERR_NOERROR)
      {
         RARCH_ERR("[MIDI] midiOutPrepareHeader failed with error %d.\n", mmr);

         while (i-- > 0)
            midiOutUnprepareHeader((HMIDIOUT)dev, &bufs[i].header, sizeof(MIDIHDR));

         return false;
      }
   }

   return true;
}

static void winmm_midi_free_output_buffers(HMIDISTRM dev, winmm_midi_buffer_t *bufs)
{
   unsigned i;

   for (i = 0; i < WINMM_MIDI_BUF_CNT; ++i)
   {
      MMRESULT mmr = midiOutUnprepareHeader(
            (HMIDIOUT)dev, &bufs[i].header, sizeof(MIDIHDR));
      if (mmr != MMSYSERR_NOERROR)
         RARCH_ERR("[MIDI] midiOutUnprepareHeader failed with error %d.\n", mmr);
   }
}

static bool winmm_midi_write_short_event(winmm_midi_buffer_t *buf,
      const uint8_t *data, size_t data_size, DWORD delta_time)
{
   DWORD i = buf->header.dwBytesRecorded / sizeof(DWORD);

   if (buf->header.dwBytesRecorded + sizeof(DWORD) * 3 >
         sizeof(DWORD) * WINMM_MIDI_BUF_LEN)
      return false;

   buf->data[i++] = delta_time;
   buf->data[i++] = 0;
   buf->data[i] = MEVT_F_SHORT;
   if (data_size == 0)
      buf->data[i] |= MEVT_NOP;
   else
   {
      buf->data[i] |= MEVT_SHORTMSG << 24 | data[0];
      if (data_size > 1)
         buf->data[i] |= data[1] << 8;
      if (data_size > 2)
         buf->data[i] |= data[2] << 16;
   }

   buf->header.dwBytesRecorded += sizeof(DWORD) * 3;

   return true;
}

static bool winmm_midi_write_long_event(winmm_midi_buffer_t *buf,
      const uint8_t *data, size_t data_size, DWORD delta_time)
{
   DWORD i       = buf->header.dwBytesRecorded / sizeof(DWORD);
   /* The event says how long the message is; the next one starts at a
    * whole DWORD all the same. */
   size_t padded = (data_size + (sizeof(DWORD) - 1)) & ~(sizeof(DWORD) - 1);

   if (buf->header.dwBytesRecorded + sizeof(DWORD) * 3 + padded >
         sizeof(DWORD) * WINMM_MIDI_BUF_LEN)
      return false;

   buf->data[i++] = delta_time;
   buf->data[i++] = 0;
   buf->data[i++] = MEVT_F_LONG | MEVT_LONGMSG << 24 | (DWORD)data_size;

   memset((uint8_t*)&buf->data[i] + data_size, 0, padded - data_size);
   memcpy(&buf->data[i], data, data_size);
   buf->header.dwBytesRecorded += (DWORD)(sizeof(DWORD) * 3 + padded);

   return true;
}

static bool winmm_midi_get_avail_inputs(struct midi_device_names *inputs)
{
   unsigned i;

   UINT dev_count                   = midiInGetNumDevs();

   for (i = 0; i < dev_count; ++i)
   {
      MIDIINCAPSA caps;
      MMRESULT mmr = midiInGetDevCapsA((UINT)i, &caps, sizeof(caps));
      if (mmr != MMSYSERR_NOERROR)
      {
         RARCH_ERR("[MIDI] midiInGetDevCapsA failed with error %d.\n", mmr);
         return false;
      }

      if (!midi_device_names_append(inputs, caps.szPname))
      {
         RARCH_ERR("[MIDI] Adding MIDI device name failed.\n");
         return false;
      }
   }

   return true;
}

static bool winmm_midi_get_avail_outputs(struct midi_device_names *outputs)
{
   unsigned i;

   UINT dev_count                   = midiOutGetNumDevs();

   for (i = 0; i < dev_count; ++i)
   {
      MIDIOUTCAPSA caps;
      MMRESULT mmr = midiOutGetDevCapsA((UINT)i, &caps, sizeof(caps));
      if (mmr != MMSYSERR_NOERROR)
      {
         RARCH_ERR("[MIDI] midiOutGetDevCapsA failed with error %d.\n", mmr);
         return false;
      }

      if (!midi_device_names_append(outputs, caps.szPname))
      {
         RARCH_ERR("[MIDI] Adding MIDI device name failed.\n");
         return false;
      }
   }

   return true;
}

static void *winmm_midi_init(const char *input, const char *output)
{
   MMRESULT mmr;
   bool err        = false;
   winmm_midi_t *d = (winmm_midi_t*)calloc(sizeof(winmm_midi_t), 1);

   if (!d)
   {
      RARCH_ERR("[MIDI] Out of memory.\n");
      return NULL;
   }

   coremidi_queue_init(&d->in_queue);

   if (input)
   {
      d->in_dev = winmm_midi_open_input_device(input, d);
      if (!d->in_dev || !winmm_midi_start_input(d))
         err = true;
   }

   if (output)
   {
      d->out_dev = winmm_midi_open_output_device(output);
      if (!d->out_dev)
         err = true;
      else if (!winmm_midi_init_clock(d->out_dev, &d->tick_dur))
         err = true;
      else if (!winmm_midi_init_output_buffers(d->out_dev, d->out_bufs))
         err = true;
      else
      {
         mmr = midiStreamRestart(d->out_dev);
         if (mmr != MMSYSERR_NOERROR)
         {
            RARCH_ERR("[MIDI] midiStreamRestart failed with error %d.\n", mmr);
            err = true;
         }
      }
   }

   if (err)
   {
      winmm_midi_free(d);
      return NULL;
   }

   return d;
}

static void winmm_midi_free(void *p)
{
   winmm_midi_t *d = (winmm_midi_t*)p;

   if (!d)
      return;

   winmm_midi_close_input(d);

   if (d->out_dev)
   {
      /* Hands back the buffers still queued: they are in d. */
      midiStreamStop(d->out_dev);
      winmm_midi_free_output_buffers(d->out_dev, d->out_bufs);
      midiStreamClose(d->out_dev);
   }

   free(d);
}

static bool winmm_midi_set_input(void *p, const char *input)
{
   winmm_midi_t *d = (winmm_midi_t*)p;
   HMIDIIN new_dev = NULL;

   if (input)
   {
      new_dev = winmm_midi_open_input_device(input, d);
      if (!new_dev)
         return false;
   }

   /* The new device is not started before the last one is closed: only
    * one of them writes to the queue at a time. */
   winmm_midi_close_input(d);
   coremidi_queue_clear(&d->in_queue);
   d->in_dev = new_dev;
   return !new_dev || winmm_midi_start_input(d);
}

static bool winmm_midi_set_output(void *p, const char *output)
{
   winmm_midi_t *d   = (winmm_midi_t*)p;
   HMIDISTRM new_dev = NULL;

   if (output)
   {
      new_dev = winmm_midi_open_output_device(output);
      if (!new_dev)
         return false;
   }

   if (d->out_dev)
   {
      midiStreamStop(d->out_dev);
      winmm_midi_free_output_buffers(d->out_dev, d->out_bufs);
      midiStreamClose(d->out_dev);
   }

   d->out_dev = new_dev;
   if (d->out_dev)
   {
      MMRESULT mmr;
      if (     !winmm_midi_init_clock(d->out_dev, &d->tick_dur)
            || !winmm_midi_init_output_buffers(d->out_dev, d->out_bufs))
      {
         midiStreamClose(d->out_dev);
         d->out_dev = NULL;
         return false;
      }

      d->out_buf_idx = 0;
      d->tick_rest   = 0.0;

      mmr = midiStreamRestart(d->out_dev);
      if (mmr != MMSYSERR_NOERROR)
      {
         RARCH_ERR("[MIDI] midiStreamRestart failed with error %d.\n", mmr);
         winmm_midi_free_output_buffers(d->out_dev, d->out_bufs);
         midiStreamClose(d->out_dev);
         d->out_dev = NULL;
         return false;
      }
   }

   return true;
}

static bool winmm_midi_read(void *p, midi_event_t *event)
{
   unsigned i;
   const coremidi_event_t *ev;
   winmm_midi_t *d = (winmm_midi_t*)p;

   if (d->in_dev)
      for (i = 0; i < WINMM_MIDI_IN_BUF_CNT; ++i)
         if (retro_atomic_load_acquire_int(&d->in_bufs[i].used))
         {
            retro_atomic_store_release_int(&d->in_bufs[i].used, 0);
            midiInAddBuffer(d->in_dev, &d->in_bufs[i].header,
                  sizeof(MIDIHDR));
         }

   if (!(ev = coremidi_queue_read(&d->in_queue)))
      return false;

   /* Borrowed from the queue, until the next read. */
   event->data       = (uint8_t*)ev->data;
   event->data_size  = ev->data_size;
   event->delta_time = ev->delta_time;
   return true;
}

static bool winmm_midi_flush(void *p)
{
   MMRESULT mmr;
   unsigned i, queued;
   winmm_midi_t *d           = (winmm_midi_t*)p;
   winmm_midi_buffer_t *buf  = &d->out_bufs[d->out_buf_idx];
   winmm_midi_buffer_t *next = &d->out_bufs[(d->out_buf_idx + 1)
      % WINMM_MIDI_BUF_CNT];

   if (!d->out_dev || !buf->header.dwBytesRecorded)
      return true;

   /* Every other buffer is with the stream: this one goes on filling. */
   if (next->header.dwFlags & MHDR_INQUEUE)
      return false;

   for (i = queued = 0; i < WINMM_MIDI_BUF_CNT; ++i)
      if (d->out_bufs[i].header.dwFlags & MHDR_INQUEUE)
         ++queued;
   if (queued >= WINMM_MIDI_AHEAD)
   {
      DWORD at, len = buf->header.dwBytesRecorded / sizeof(DWORD);
      for (at = 0; at < len; at += 3)
      {
         DWORD event   = buf->data[at + 2];
         buf->data[at] = 0;
         if (event & MEVT_F_LONG)
            at += ((event & 0xFFFFFF) + sizeof(DWORD) - 1) / sizeof(DWORD);
      }
   }

   mmr = midiStreamOut(d->out_dev, &buf->header, sizeof(buf->header));
   if (mmr != MMSYSERR_NOERROR)
   {
#ifdef DEBUG
      RARCH_ERR("[MIDI] midiStreamOut failed with error %d.\n", mmr);
#endif
      /* The core sent something the device does not take. */
      buf->header.dwBytesRecorded = 0;
      return false;
   }

   d->out_buf_idx               = (d->out_buf_idx + 1) % WINMM_MIDI_BUF_CNT;
   next->header.dwBytesRecorded = 0;
   next->header.dwFlags        &= ~MHDR_DONE;
   return true;
}

static bool winmm_midi_write(void *p, const midi_event_t *event)
{
   unsigned tries;
   winmm_midi_t *d = (winmm_midi_t*)p;

   if (!d->out_dev)
      return false;

   for (tries = 0; tries < 2; ++tries)
   {
      winmm_midi_buffer_t *buf = &d->out_bufs[d->out_buf_idx];
      /* The stream counts whole ticks. What is left over goes to the next
       * event, or many small times would add up to none. */
      double ticks             = (double)event->delta_time / d->tick_dur
         + d->tick_rest;
      DWORD delta_time         = (DWORD)ticks;

      if (event->data_size < 4
            ? winmm_midi_write_short_event(buf, event->data,
               event->data_size, delta_time)
            : winmm_midi_write_long_event(buf, event->data,
               event->data_size, delta_time))
      {
         d->tick_rest = ticks - (double)delta_time;
         return true;
      }

      /* Full: on to the next, if there is one. */
      if (!winmm_midi_flush(d))
         break;
   }

   return false;
}

midi_driver_t midi_winmm = {
   "winmm",
   winmm_midi_get_avail_inputs,
   winmm_midi_get_avail_outputs,
   winmm_midi_init,
   winmm_midi_free,
   winmm_midi_set_input,
   winmm_midi_set_output,
   winmm_midi_read,
   winmm_midi_write,
   winmm_midi_flush
};
