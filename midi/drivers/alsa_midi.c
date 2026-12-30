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

#include <alsa/asoundlib.h>

#include <libretro.h>
#include <string/stdstring.h>

#include "../midi_driver.h"
#include "../../verbosity.h"

/* Events the kernel holds for us, as many as it allows, and bytes of them
 * on our side. What does not fit is lost. */
#define ALSA_MIDI_POOL     2000
#define ALSA_MIDI_OUT_SIZE 65536
/* How far ahead of its clock the core may run, in nanoseconds, before the
 * time it leaves between events is not kept to. */
#define ALSA_MIDI_AHEAD    100000000

/* A port number is unsigned, and no port of ours is this one. */
#define ALSA_MIDI_NO_PORT 0xFF

typedef struct
{
   snd_seq_t *seq;
   snd_seq_addr_t in;
   snd_seq_addr_t in_dest;
   snd_seq_addr_t out;
   snd_seq_addr_t out_src;
   int out_queue;
   snd_seq_real_time_t out_ev_time;  /* time of the last output event */
   snd_seq_real_time_t out_now;      /* the queue's clock at the last flush */
   bool out_flushed;                 /* none written since a flush */
   bool out_ahead;                   /* they are far ahead of that clock */
} alsa_midi_t;

static const snd_seq_event_type_t alsa_midi_ev_map[8] =
{
   SND_SEQ_EVENT_NOTEOFF,
   SND_SEQ_EVENT_NOTEON,
   SND_SEQ_EVENT_KEYPRESS,
   SND_SEQ_EVENT_CONTROLLER,
   SND_SEQ_EVENT_PGMCHANGE,
   SND_SEQ_EVENT_CHANPRESS,
   SND_SEQ_EVENT_PITCHBEND,
   SND_SEQ_EVENT_SYSEX
};

static bool alsa_midi_get_avail_ports(struct midi_device_names *ports, unsigned caps)
{
   int r;
   snd_seq_t *seq;
   snd_seq_client_info_t *client_info;
   snd_seq_port_info_t *port_info;


   snd_seq_client_info_alloca(&client_info);
   snd_seq_port_info_alloca(&port_info);

   r = snd_seq_open(&seq, "default", SND_SEQ_OPEN_DUPLEX, SND_SEQ_NONBLOCK);
   if (r < 0)
   {
      RARCH_ERR("[MIDI] snd_seq_open failed with error %d.\n", r);
      return false;
   }

   snd_seq_client_info_set_client(client_info, -1);

   while (snd_seq_query_next_client(seq, client_info) == 0)
   {
      int client = snd_seq_client_info_get_client(client_info);

      snd_seq_port_info_set_client(port_info, client);
      snd_seq_port_info_set_port(port_info, -1);

      while (snd_seq_query_next_port(seq, port_info) == 0)
      {
         unsigned port_caps = snd_seq_port_info_get_capability(port_info);
         unsigned port_type = snd_seq_port_info_get_type(port_info);

         if ((port_type & SND_SEQ_PORT_TYPE_MIDI_GENERIC) &&
               (port_caps & caps) == caps)
         {
            const char *port_name = snd_seq_port_info_get_name(port_info);

            if (!midi_device_names_append(ports, port_name))
            {
               RARCH_ERR("[MIDI] Adding MIDI device name failed.\n");
               snd_seq_close(seq);

               return false;
            }
         }
      }
   }

   snd_seq_close(seq);

   return true;
}

static bool alsa_midi_get_port(snd_seq_t *seq, const char *name, unsigned caps,
      snd_seq_addr_t *addr)
{
   snd_seq_client_info_t *client_info;
   snd_seq_port_info_t *port_info;

   snd_seq_client_info_alloca(&client_info);
   snd_seq_port_info_alloca(&port_info);

   snd_seq_client_info_set_client(client_info, -1);
   while (snd_seq_query_next_client(seq, client_info) == 0)
   {
      int client_id = snd_seq_client_info_get_client(client_info);

      snd_seq_port_info_set_client(port_info, client_id);
      snd_seq_port_info_set_port(port_info, -1);

      while (snd_seq_query_next_port(seq, port_info) == 0)
      {
         unsigned port_caps = snd_seq_port_info_get_capability(port_info);
         unsigned type      = snd_seq_port_info_get_type(port_info);

         if ((type & SND_SEQ_PORT_TYPE_MIDI_GENERIC) && (port_caps & caps) == caps)
         {
            const char *port_name = snd_seq_port_info_get_name(port_info);

            if (string_is_equal(port_name, name))
            {
               addr->client = client_id;
               addr->port   = snd_seq_port_info_get_port(port_info);

               return true;
            }
         }
      }
   }

   return false;
}

static bool alsa_midi_get_avail_inputs(struct midi_device_names *inputs)
{
   return alsa_midi_get_avail_ports(inputs, SND_SEQ_PORT_CAP_READ |
         SND_SEQ_PORT_CAP_SUBS_READ);
}

static bool alsa_midi_get_avail_outputs(struct midi_device_names *outputs)
{
   return alsa_midi_get_avail_ports(outputs, SND_SEQ_PORT_CAP_WRITE |
         SND_SEQ_PORT_CAP_SUBS_WRITE);
}

static void alsa_midi_close_output(alsa_midi_t *d);

static void alsa_midi_free(void *p)
{
   alsa_midi_t *d = (alsa_midi_t*)p;

   if (d)
   {
      if (d->seq)
      {
         alsa_midi_close_output(d);
         snd_seq_close(d->seq);
      }

      free(d);
   }
}

static void alsa_midi_close_input(alsa_midi_t *d)
{
   if (d->in_dest.port != ALSA_MIDI_NO_PORT)
      snd_seq_delete_simple_port(d->seq, d->in_dest.port);
   d->in_dest.port = ALSA_MIDI_NO_PORT;
}

static void alsa_midi_close_output(alsa_midi_t *d)
{
   /* What is not yet due goes with the queue, a note-off among it maybe:
    * the device is silenced past it. */
   if (d->out_queue >= 0)
   {
      snd_seq_stop_queue(d->seq, d->out_queue, NULL);
      snd_seq_free_queue(d->seq, d->out_queue);
   }
   if (d->out_src.port != ALSA_MIDI_NO_PORT)
   {
      int i;
      snd_seq_event_t ev;
      snd_seq_drop_output(d->seq);
      snd_seq_ev_clear(&ev);
      ev.type               = SND_SEQ_EVENT_CONTROLLER;
      ev.queue              = SND_SEQ_QUEUE_DIRECT;
      ev.source.port        = d->out_src.port;
      ev.dest.client        = SND_SEQ_ADDRESS_SUBSCRIBERS;
      ev.data.control.param = 120;      /* all sound off */
      for (i = 0; i < 16; i++)
      {
         ev.data.control.channel = i;
         snd_seq_event_output_direct(d->seq, &ev);
      }
      snd_seq_delete_simple_port(d->seq, d->out_src.port);
   }
   d->out_queue    = -1;
   d->out_src.port = ALSA_MIDI_NO_PORT;
}

static bool alsa_midi_set_input(void *p, const char *input)
{
   int r;
   snd_seq_addr_t in, in_dest;
   snd_seq_port_subscribe_t *sub;
   alsa_midi_t *d = (alsa_midi_t*)p;

   if (!input)
   {
      alsa_midi_close_input(d);
      return true;
   }

   if (!alsa_midi_get_port(d->seq, input, SND_SEQ_PORT_CAP_READ |
         SND_SEQ_PORT_CAP_SUBS_READ, &in))
      return false;

   r = snd_seq_create_simple_port(d->seq, "in", SND_SEQ_PORT_CAP_WRITE |
         SND_SEQ_PORT_CAP_SUBS_WRITE, SND_SEQ_PORT_TYPE_APPLICATION);
   if (r < 0)
   {
      RARCH_ERR("[MIDI] snd_seq_create_simple_port failed with error %d.\n", r);
      return false;
   }

   in_dest.client = snd_seq_client_id(d->seq);
   in_dest.port   = r;

   snd_seq_port_subscribe_alloca(&sub);
   snd_seq_port_subscribe_set_sender(sub, &in);
   snd_seq_port_subscribe_set_dest(sub, &in_dest);
   r = snd_seq_subscribe_port(d->seq, sub);
   if (r < 0)
   {
      RARCH_ERR("[MIDI] snd_seq_subscribe_port failed with error %d.\n", r);
      snd_seq_delete_simple_port(d->seq, in_dest.port);
      return false;
   }

   /* The new device is there: the last one stops being heard. */
   alsa_midi_close_input(d);
   d->in      = in;
   d->in_dest = in_dest;
   return true;
}

static bool alsa_midi_set_output(void *p, const char *output)
{
   int r;
   alsa_midi_t next;
   alsa_midi_t *d = (alsa_midi_t*)p;

   if (!output)
   {
      alsa_midi_close_output(d);
      return true;
   }

   next              = *d;
   next.out_src.port = ALSA_MIDI_NO_PORT;
   next.out_queue    = -1;

   if (!alsa_midi_get_port(d->seq, output, SND_SEQ_PORT_CAP_WRITE |
         SND_SEQ_PORT_CAP_SUBS_WRITE, &next.out))
      return false;

   r = snd_seq_create_simple_port(d->seq, "out", SND_SEQ_PORT_CAP_READ |
         SND_SEQ_PORT_CAP_SUBS_READ, SND_SEQ_PORT_TYPE_APPLICATION);
   if (r < 0)
   {
      RARCH_ERR("[MIDI] snd_seq_create_simple_port failed with error %d.\n", r);
      return false;
   }

   next.out_src.client = snd_seq_client_id(d->seq);
   next.out_src.port   = r;

   r = snd_seq_connect_to(d->seq, next.out_src.port,
         next.out.client, next.out.port);
   if (r < 0)
      RARCH_ERR("[MIDI] snd_seq_connect_to failed with error %d.\n", r);
   else if ((r = next.out_queue = snd_seq_alloc_queue(d->seq)) < 0)
      RARCH_ERR("[MIDI] snd_seq_alloc_queue failed with error %d.\n", r);
   else if ((r = snd_seq_start_queue(d->seq, next.out_queue, NULL)) < 0)
      RARCH_ERR("[MIDI] snd_seq_start_queue failed with error %d.\n", r);

   if (r < 0)
   {
      alsa_midi_close_output(&next);
      return false;
   }

   /* The new device is there: the last one goes, with its queue, and the
    * new queue's clock starts from nothing. */
   alsa_midi_close_output(d);
   next.out_ev_time.tv_sec  = 0;
   next.out_ev_time.tv_nsec = 0;
   next.out_now             = next.out_ev_time;
   next.out_flushed         = true;
   next.out_ahead           = false;
   *d                       = next;
   return true;
}

static void *alsa_midi_init(const char *input, const char *output)
{
   int r;
   bool err       = false;
   alsa_midi_t *d = (alsa_midi_t*)calloc(sizeof(alsa_midi_t), 1);

   if (!d)
   {
      RARCH_ERR("[MIDI] Out of memory.\n");
      return NULL;
   }

   d->in_dest.port = ALSA_MIDI_NO_PORT;
   d->out_src.port = ALSA_MIDI_NO_PORT;
   d->out_queue    = -1;

   r = snd_seq_open(&d->seq, "default", SND_SEQ_OPEN_DUPLEX, SND_SEQ_NONBLOCK);
   if (r < 0)
   {
      RARCH_ERR("[MIDI] snd_seq_open failed with error %d.\n", r);
      err = true;
   }
   else
   {
      snd_seq_set_output_buffer_size(d->seq, ALSA_MIDI_OUT_SIZE);
      snd_seq_set_client_pool_output(d->seq, ALSA_MIDI_POOL);
      err =    !alsa_midi_set_input(d, input)
            || !alsa_midi_set_output(d, output);
   }

   if (err)
   {
      alsa_midi_free(d);
      d = NULL;
   }

   return d;
}

static bool alsa_midi_read(void *p, midi_event_t *event)
{
   int r;
   snd_seq_event_t *ev;
   alsa_midi_t *d = (alsa_midi_t*)p;

   r = snd_seq_event_input(d->seq, &ev);
   if (r < 0)
   {
#ifdef DEBUG
      if (r != -EAGAIN)
         RARCH_ERR("[MIDI] snd_seq_event_input failed with error %d.\n", r);
#endif
      return false;
   }

   if (ev->type == SND_SEQ_EVENT_NOTEOFF)
   {
      event->data[0]   = 0x80 | ev->data.note.channel;
      event->data[1]   = ev->data.note.note;
      event->data[2]   = ev->data.note.velocity;
      event->data_size = 3;
   }
   else if (ev->type == SND_SEQ_EVENT_NOTEON)
   {
      event->data[0]   = 0x90 | ev->data.note.channel;
      event->data[1]   = ev->data.note.note;
      event->data[2]   = ev->data.note.velocity;
      event->data_size = 3;
   }
   else if (ev->type == SND_SEQ_EVENT_KEYPRESS)
   {
      event->data[0]   = 0xA0 | ev->data.note.channel;
      event->data[1]   = ev->data.note.note;
      event->data[2]   = ev->data.note.velocity;
      event->data_size = 3;
   }
   else if (ev->type == SND_SEQ_EVENT_CONTROLLER)
   {
      event->data[0]   = 0xB0 | ev->data.control.channel;
      event->data[1]   = ev->data.control.param;
      event->data[2]   = ev->data.control.value;
      event->data_size = 3;
   }
   else if (ev->type == SND_SEQ_EVENT_PGMCHANGE)
   {
      event->data[0]   = 0xC0 | ev->data.control.channel;
      event->data[1]   = ev->data.control.value;
      event->data_size = 2;
   }
   else if (ev->type == SND_SEQ_EVENT_CHANPRESS)
   {
      event->data[0]   = 0xD0 | ev->data.control.channel;
      event->data[1]   = ev->data.control.value;
      event->data_size = 2;
   }
   else if (ev->type == SND_SEQ_EVENT_PITCHBEND)
   {
      /* ALSA centres the bend on 0, MIDI on 0x2000. */
      int bend         = ev->data.control.value + 0x2000;
      event->data[0]   = 0xE0 | ev->data.control.channel;
      event->data[1]   = bend & 127;
      event->data[2]   = (bend >> 7) & 127;
      event->data_size = 3;
   }
   else if (ev->type == SND_SEQ_EVENT_SYSEX)
   {
      if (ev->data.ext.len <= event->data_size)
      {
         size_t i;
         uint8_t *ev_data = (uint8_t*)ev->data.ext.ptr;

         for (i = 0; i < ev->data.ext.len; ++i)
            event->data[i] = ev_data[i];

         event->data_size = ev->data.ext.len;
      }
      else
      {
#ifdef DEBUG
         RARCH_ERR("[MIDI] SysEx event too big.\n");
#endif
         r = -1;
      }
   }
   else
      r = -1;

   event->delta_time = 0;
   snd_seq_free_event(ev);

   return r >= 0;
}

/* Reads the queue's clock, which the time of the events until the next
 * flush is held against. */
static void alsa_midi_sync_time(alsa_midi_t *d)
{
   snd_seq_queue_status_t *status;

   snd_seq_queue_status_alloca(&status);
   if (snd_seq_get_queue_status(d->seq, d->out_queue, status) < 0)
      return;

   d->out_now   = *snd_seq_queue_status_get_real_time(status);
   d->out_ahead = ((int64_t)d->out_ev_time.tv_sec
            - (int64_t)d->out_now.tv_sec) * 1000000000
         + (int64_t)d->out_ev_time.tv_nsec
         - (int64_t)d->out_now.tv_nsec > ALSA_MIDI_AHEAD;
}

static bool alsa_midi_write(void *p, const midi_event_t *event)
{
   int r;
   snd_seq_event_t ev;
   uint32_t delta_time;
   alsa_midi_t *d = (alsa_midi_t*)p;

   /* An event comes its time after the last one, but no earlier than now,
    * so that times go on from here after a pause. While they are far ahead,
    * as in fast-forward, nothing is put off further. They never go back,
    * which would put a note-off before its note.
    * The clock is read once a flush: it is a call into the kernel. */
   if (d->out_flushed)
      alsa_midi_sync_time(d);
   d->out_flushed = false;
   delta_time     = d->out_ahead ? 0 : event->delta_time;

   snd_seq_ev_clear(&ev);
   ev.type  = alsa_midi_ev_map[(event->data[0] >> 4) & 7];
   ev.flags = SND_SEQ_TIME_STAMP_REAL | SND_SEQ_TIME_MODE_ABS;
   ev.queue = d->out_queue;
   ev.time.time.tv_sec  = d->out_ev_time.tv_sec + delta_time / 1000000;
   ev.time.time.tv_nsec = d->out_ev_time.tv_nsec +
         (delta_time % 1000000) * 1000;

   if (ev.time.time.tv_nsec >= 1000000000)
   {
       ev.time.time.tv_sec  += 1;
       ev.time.time.tv_nsec -= 1000000000;
   }
   if (     ev.time.time.tv_sec < d->out_now.tv_sec
         || (  ev.time.time.tv_sec == d->out_now.tv_sec
            && ev.time.time.tv_nsec < d->out_now.tv_nsec))
      ev.time.time = d->out_now;
   ev.source.port = d->out_src.port;
   ev.dest.client = SND_SEQ_ADDRESS_SUBSCRIBERS;

   if (ev.type == SND_SEQ_EVENT_NOTEOFF || ev.type == SND_SEQ_EVENT_NOTEON ||
         ev.type == SND_SEQ_EVENT_KEYPRESS)
   {
      ev.data.note.channel  = event->data[0] & 0x0F;
      ev.data.note.note     = event->data[1];
      ev.data.note.velocity = event->data[2];
   }
   else if (ev.type == SND_SEQ_EVENT_CONTROLLER)
   {
      ev.data.control.channel = event->data[0] & 0x0F;
      ev.data.control.param   = event->data[1];
      ev.data.control.value   = event->data[2];
   }
   else if (ev.type == SND_SEQ_EVENT_PGMCHANGE ||
         ev.type == SND_SEQ_EVENT_CHANPRESS)
   {
      ev.data.control.channel = event->data[0] & 0x0F;
      ev.data.control.value   = event->data[1];
   }
   else if (ev.type == SND_SEQ_EVENT_PITCHBEND)
   {
      ev.data.control.channel = event->data[0] & 0x0F;
      ev.data.control.value   = (event->data[1] | (event->data[2] << 7)) - 0x2000;
   }
   else if (ev.type == SND_SEQ_EVENT_SYSEX)
   {
      ev.flags |= SND_SEQ_EVENT_LENGTH_VARIABLE;
      ev.data.ext.ptr = event->data;
      ev.data.ext.len = (unsigned)event->data_size;
   }

   r = snd_seq_event_output(d->seq, &ev);
#ifdef DEBUG
   if (r < 0)
      RARCH_ERR("[MIDI] snd_seq_event_output failed with error %d.\n", r);
#endif

   d->out_ev_time.tv_sec  = ev.time.time.tv_sec;
   d->out_ev_time.tv_nsec = ev.time.time.tv_nsec;

   return r >= 0;
}

static bool alsa_midi_flush(void *p)
{
   int r;
   alsa_midi_t *d = (alsa_midi_t*)p;

   r              = snd_seq_drain_output(d->seq);
   d->out_flushed = true;
#ifdef DEBUG
   if (r < 0)
      RARCH_ERR("[MIDI] snd_seq_drain_output failed with error %d.\n", r);
#endif

   return r == 0;
}

midi_driver_t midi_alsa = {
   "alsa",
   alsa_midi_get_avail_inputs,
   alsa_midi_get_avail_outputs,
   alsa_midi_init,
   alsa_midi_free,
   alsa_midi_set_input,
   alsa_midi_set_output,
   alsa_midi_read,
   alsa_midi_write,
   alsa_midi_flush
};
