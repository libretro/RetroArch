/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2024-2026 The RetroArch team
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

#include <spa/control/control.h>
#include <spa/param/buffers.h>
#include <spa/pod/builder.h>
#include <spa/pod/iter.h>
#include <spa/utils/string.h>

#include <pipewire/filter.h>
#include <pipewire/keys.h>
#include <pipewire/pipewire.h>

#include <boolean.h>
#include <compat/strl.h>
#include <retro_atomic.h>
#include <retro_miscellaneous.h>
#include <retro_spsc.h>
#include <string/stdstring.h>

#include "../../audio/common/pipewire.h"
#include "../../verbosity.h"
#include "../midi_driver.h"

#define PIPEWIRE_MIDI_QUEUE_SIZE  65536
/* What the frontend's own buffer holds. */
#define PIPEWIRE_MIDI_EVENT_MAX   4096
/* Asked of the graph, for the largest event to fit in one. */
#define PIPEWIRE_MIDI_BUFFER_SIZE 16384
/* Up to PipeWire 1.2 a port's mixer passes on this much a cycle, and
 * nothing of what is longer. */
#define PIPEWIRE_MIDI_CYCLE_MAX   4096
/* SPA's headers and padding around an event. */
#define PIPEWIRE_MIDI_EVENT_POD   32
/* With this much still to play the core is ahead of the graph: nothing
 * is put off further until that has caught up. */
#define PIPEWIRE_MIDI_AHEAD_USEC  100000
#define PIPEWIRE_MIDI_DRAIN_MS    100
/* SPA_CONTROL_UMP, which older headers do not have. */
#define PIPEWIRE_MIDI_CONTROL_UMP 4

/* Goes before each event's bytes in a queue. */
typedef struct
{
   uint32_t delta_time;
   uint32_t stamp;            /* the sum of them up to this event */
   uint32_t size;
} pipewire_midi_header_t;

/* A MIDI port in the graph, or a node that has some. */
typedef struct
{
   uint32_t id;
   uint32_t node_id;
   enum pw_direction dir;
   bool is_node;
   char name[NAME_MAX_LENGTH];
} pipewire_midi_object_t;

struct pipewire_midi;

/* A port of ours, and the device it goes with. */
typedef struct pipewire_midi_port
{
   double last_usec;          /* graph: last event, from this cycle's start */
   struct pipewire_midi *midi;
   struct pipewire_midi_port *next;
   struct pw_filter *filter;
   void *filter_port;
   struct pw_proxy *link;
   struct spa_hook filter_listener;
   retro_spsc_t queue;        /* output's */
   enum pw_direction dir;
   uint32_t device_id;        /* what link goes to */
   uint32_t stamp;            /* writer */
   retro_atomic_int_t written; /* stamp of the newest event */
   retro_atomic_int_t gone;   /* the device was unplugged */
   retro_atomic_int_t skip;   /* what is queued is from before that */
   retro_atomic_int_t closing;
   retro_atomic_int_t drained;
   bool started;              /* graph: last_usec is an event's */
   char device[NAME_MAX_LENGTH];
} pipewire_midi_port_t;

typedef struct pipewire_midi
{
   pipewire_core_t *pw;
   struct spa_source *drain_event;
   pipewire_midi_port_t *input;
   pipewire_midi_port_t *output;
   pipewire_midi_port_t *closing; /* outputs with something left to send */
   pipewire_midi_object_t *objects;
   size_t objects_count;
   size_t objects_cap;
   retro_spsc_t in_queue;     /* outlives a port: read() lends from it */
   size_t in_lent;            /* given back at the next read */
   retro_atomic_int_t dead;   /* the daemon went away */
} pipewire_midi_t;

static pipewire_midi_object_t *pipewire_midi_find_device(
      pipewire_midi_t *midi, enum pw_direction dir, const char *name)
{
   size_t i;
   for (i = 0; i < midi->objects_count; i++)
   {
      pipewire_midi_object_t *obj = &midi->objects[i];
      if (     !obj->is_node
            && obj->dir == dir
            && string_is_equal_case_insensitive(obj->name, name))
         return obj;
   }
   return NULL;
}

/* Links a port to its device once the graph has both. */
static void pipewire_midi_link(pipewire_midi_port_t *port)
{
   size_t i;
   char out_id[16];
   char in_id[16];
   struct pw_properties *props;
   pipewire_midi_object_t *dev;
   uint32_t our_id       = SPA_ID_INVALID;
   pipewire_midi_t *midi = port->midi;
   uint32_t node_id      = pw_filter_get_node_id(port->filter);

   if (port->link || node_id == SPA_ID_INVALID)
      return;

   for (i = 0; i < midi->objects_count; i++)
   {
      if (!midi->objects[i].is_node && midi->objects[i].node_id == node_id)
         our_id = midi->objects[i].id;
   }

   dev = pipewire_midi_find_device(midi,
         port->dir == PW_DIRECTION_OUTPUT
         ? PW_DIRECTION_INPUT : PW_DIRECTION_OUTPUT, port->device);
   if (!dev || our_id == SPA_ID_INVALID)
      return;

   snprintf(out_id, sizeof(out_id), "%u",
         port->dir == PW_DIRECTION_OUTPUT ? our_id : dev->id);
   snprintf(in_id, sizeof(in_id), "%u",
         port->dir == PW_DIRECTION_OUTPUT ? dev->id : our_id);

   if (!(props = pw_properties_new(
               PW_KEY_LINK_OUTPUT_PORT, out_id,
               PW_KEY_LINK_INPUT_PORT,  in_id,
               NULL)))
      return;
   port->link      = (struct pw_proxy*)pw_core_create_object(midi->pw->core,
         "link-factory", PW_TYPE_INTERFACE_Link, PW_VERSION_LINK,
         &props->dict, 0);
   port->device_id = dev->id;
   pw_properties_free(props);

   if (!port->link)
      RARCH_ERR("[MIDI] Failed to link to \"%s\".\n", port->device);
   else if (retro_atomic_load_acquire_int(&port->gone))
   {
      retro_atomic_store_release_int(&port->skip, 1);
      retro_atomic_store_release_int(&port->gone, 0);
      RARCH_LOG("[MIDI] \"%s\" is back.\n", port->device);
   }
}

static void pipewire_midi_link_ports(pipewire_midi_t *midi)
{
   if (midi->input)
      pipewire_midi_link(midi->input);
   if (midi->output)
      pipewire_midi_link(midi->output);
}

static void pipewire_midi_port_free(pipewire_midi_port_t *port)
{
   if (!port)
      return;
   if (port->link)
      pw_proxy_destroy(port->link);
   if (port->filter)
      pw_filter_destroy(port->filter);
   retro_spsc_free(&port->queue);
   free(port);
}

/* Frees the closing outputs that are done, or that no device hears. */
static void pipewire_midi_reap(pipewire_midi_t *midi, bool all)
{
   pipewire_midi_port_t **next = &midi->closing;
   while (*next)
   {
      pipewire_midi_port_t *port = *next;
      if (     all
            || !port->link
            || retro_atomic_load_acquire_int(&port->drained))
      {
         *next = port->next;
         pipewire_midi_port_free(port);
      }
      else
         next = &port->next;
   }
}

static void pipewire_midi_drain_cb(void *data, uint64_t count)
{
   pipewire_midi_t *midi = (pipewire_midi_t*)data;
   pipewire_midi_reap(midi, false);
   pw_thread_loop_signal(midi->pw->thread_loop, false);
}

static void pipewire_midi_unlink(pipewire_midi_port_t *port, uint32_t id)
{
   if (!port || !port->link || port->device_id != id)
      return;
   RARCH_WARN("[MIDI] \"%s\" was disconnected.\n", port->device);
   retro_atomic_store_release_int(&port->gone, 1);
   pw_proxy_destroy(port->link);
   port->link = NULL;
}

static void pipewire_midi_global_cb(void *data, uint32_t id,
      uint32_t permissions, const char *type, uint32_t version,
      const struct spa_dict *props)
{
   char name[NAME_MAX_LENGTH];
   pipewire_midi_object_t *obj;
   unsigned same              = 1;
   uint32_t node_id           = id;
   enum pw_direction dir      = PW_DIRECTION_INPUT;
   bool is_node               = spa_streq(type, PW_TYPE_INTERFACE_Node);
   pipewire_midi_t *midi      = (pipewire_midi_t*)data;

   if (!props)
      return;

   if (is_node)
   {
      const char *str = spa_dict_lookup(props, PW_KEY_MEDIA_CLASS);
      if (!str || !strstr(str, "Midi"))
         return;
      if (     !(str = spa_dict_lookup(props, PW_KEY_NODE_DESCRIPTION))
            && !(str = spa_dict_lookup(props, PW_KEY_NODE_NAME)))
         return;
      strlcpy(name, str, sizeof(name));
   }
   else if (spa_streq(type, PW_TYPE_INTERFACE_Port))
   {
      const char *format = spa_dict_lookup(props, PW_KEY_FORMAT_DSP);
      const char *dir_s  = spa_dict_lookup(props, PW_KEY_PORT_DIRECTION);
      const char *node   = spa_dict_lookup(props, PW_KEY_NODE_ID);
      const char *alias  = spa_dict_lookup(props, PW_KEY_PORT_ALIAS);

      /* PipeWire 1.4.0 to 1.4.3 call them "32 bit raw UMP". */
      if (     !format || !dir_s || !node
            || (!strstr(format, "midi") && !strstr(format, "UMP")))
         return;
      if (     (!alias || !*alias)
            && !(alias = spa_dict_lookup(props, PW_KEY_PORT_NAME)))
         return;
      if (spa_streq(dir_s, "out"))
         dir  = PW_DIRECTION_OUTPUT;
      node_id = (uint32_t)strtoul(node, NULL, 10);
      strlcpy(name, alias, sizeof(name));

      /* A Bluetooth device's are just "in" and "out". */
      if (!strchr(alias, ':'))
      {
         size_t i;
         for (i = 0; i < midi->objects_count; i++)
         {
            obj = &midi->objects[i];
            if (obj->is_node && obj->id == node_id)
            {
               size_t _len = strlcpy(name, obj->name, sizeof(name));
               if (_len < sizeof(name))
                  snprintf(name + _len, sizeof(name) - _len, ":%s", alias);
               break;
            }
         }
      }
   }
   else
      return;

   if (midi->objects_count == midi->objects_cap)
   {
      size_t cap = midi->objects_cap ? midi->objects_cap * 2 : 16;
      if (!(obj = (pipewire_midi_object_t*)realloc(midi->objects,
                  cap * sizeof(*obj))))
         return;
      midi->objects     = obj;
      midi->objects_cap = cap;
   }

   obj          = &midi->objects[midi->objects_count];
   obj->id      = id;
   obj->node_id = node_id;
   obj->dir     = dir;
   obj->is_node = is_node;
   strlcpy(obj->name, name, sizeof(obj->name));
   /* Two of the same device are told apart by number. */
   while (!is_node && pipewire_midi_find_device(midi, dir, obj->name))
   {
      char num[16];
      size_t _len = snprintf(num, sizeof(num), " #%u", ++same);
      size_t pos  = strlen(name);
      if (pos + _len >= sizeof(obj->name))
         pos      = sizeof(obj->name) - _len - 1;
      memcpy(obj->name + pos, num, _len + 1);
   }
   midi->objects_count++;

   pipewire_midi_link_ports(midi);
}

static void pipewire_midi_global_remove_cb(void *data, uint32_t id)
{
   size_t i;
   pipewire_midi_port_t *port;
   pipewire_midi_t *midi = (pipewire_midi_t*)data;

   for (i = 0; i < midi->objects_count; i++)
   {
      if (midi->objects[i].id == id)
      {
         memmove(&midi->objects[i], &midi->objects[i + 1],
               (--midi->objects_count - i) * sizeof(midi->objects[i]));
         break;
      }
   }

   pipewire_midi_unlink(midi->input, id);
   pipewire_midi_unlink(midi->output, id);
   for (port = midi->closing; port; port = port->next)
      pipewire_midi_unlink(port, id);
   pipewire_midi_drain_cb(midi, 0);
}

static const struct pw_registry_events pipewire_midi_registry_events = {
   PW_VERSION_REGISTRY_EVENTS,
   pipewire_midi_global_cb,
   pipewire_midi_global_remove_cb
};

static void pipewire_midi_state_cb(void *data, enum pw_filter_state old,
      enum pw_filter_state state, const char *error)
{
   pipewire_midi_port_t *port = (pipewire_midi_port_t*)data;
   if (state == PW_FILTER_STATE_ERROR)
      RARCH_ERR("[MIDI] PipeWire port for \"%s\" failed: %s.\n",
            port->device, error ? error : "?");
   else if (state == PW_FILTER_STATE_PAUSED)
      pipewire_midi_link(port);
}

/* From here to the filter's events: on the graph's real-time thread. */
static void pipewire_midi_queue_input(pipewire_midi_port_t *port,
      const uint8_t *data, size_t size, double usec)
{
   pipewire_midi_header_t hdr;

   if (!size || size > PIPEWIRE_MIDI_EVENT_MAX)
      return;

   hdr.size       = (uint32_t)size;
   hdr.stamp      = 0;
   hdr.delta_time = 0;
   if (port->started && usec > port->last_usec)
      hdr.delta_time = usec - port->last_usec < 4294967295.0
         ? (uint32_t)(usec - port->last_usec) : UINT32_MAX;

   if (retro_spsc_write_pair(&port->midi->in_queue, &hdr, sizeof(hdr),
            data, size))
   {
      port->last_usec = usec;
      port->started   = true;
   }
}

/* PipeWire 1.4.0 to 1.4.3 hand MIDI over in Universal MIDI Packets. */
static void pipewire_midi_queue_ump(pipewire_midi_port_t *port,
      const uint32_t *ump, size_t words, double usec)
{
   static const uint8_t packet_words[16] = {
      1, 1, 1, 2, 2, 4, 1, 1, 2, 2, 2, 3, 3, 4, 4, 4
   };

   while (words)
   {
      uint8_t data[8];
      size_t size    = 0;
      unsigned type  = ump[0] >> 28;
      if (packet_words[type] > words)
         break;
      if (type == 1 || type == 2)
      {
         data[0] = (ump[0] >> 16) & 0xFF;
         data[1] = (ump[0] >> 8)  & 0x7F;
         data[2] = ump[0]         & 0x7F;
         size    = midi_driver_get_event_size(data[0]);
      }
      else if (type == 3) /* a piece of a SysEx, up to six bytes */
      {
         unsigned i;
         unsigned part  = (ump[0] >> 20) & 0xF;
         unsigned count = (ump[0] >> 16) & 0xF;
         if (part < 2)
            data[size++] = 0xF0;
         for (i = 0; i < count && i < 6; i++)
            data[size++] = (i < 2
                  ? ump[0] >> (8 - 8 * i)
                  : ump[1] >> (40 - 8 * i)) & 0x7F;
         if (part == 0 || part == 3)
            data[size++] = 0xF7;
      }
      else if (type == 4) /* MIDI 2.0: its values are 16 or 32 bits wide */
      {
         uint8_t status = (ump[0] >> 16) & 0xFF;
         data[0]        = status;
         data[1]        = (ump[0] >> 8) & 0x7F;
         data[2]        = ump[1] >> 25;
         size           = 3;
         switch (status >> 4)
         {
            case 0x8:
            case 0xA:
            case 0xB:
               break;
            case 0x9:
               /* 0 would be a note-off here, and is none there. */
               if (!data[2])
                  data[2] = 1;
               break;
            case 0xC:
               size       = 0;
               if (ump[0] & 1) /* with a bank */
               {
                  data[size++] = 0xB0 | (status & 0xF);
                  data[size++] = 0;
                  data[size++] = (ump[1] >> 8) & 0x7F;
                  data[size++] = 0xB0 | (status & 0xF);
                  data[size++] = 32;
                  data[size++] = ump[1] & 0x7F;
               }
               data[size++] = status;
               data[size++] = (ump[1] >> 24) & 0x7F;
               break;
            case 0xD:
               data[1]    = data[2];
               size       = 2;
               break;
            case 0xE:
               data[1]    = (ump[1] >> 18) & 0x7F;
               break;
            default:
               size       = 0;
               break;
         }
      }
      pipewire_midi_queue_input(port, data, size, usec);
      ump   += packet_words[type];
      words -= packet_words[type];
   }
}

static void pipewire_midi_process_input(pipewire_midi_port_t *port,
      struct spa_data *d, double rate)
{
   struct spa_pod_control *c;
   struct spa_pod *pod = (struct spa_pod*)spa_pod_from_data(d->data,
         d->maxsize, d->chunk->offset, d->chunk->size);

   if (!pod || !spa_pod_is_sequence(pod))
      return;

   SPA_POD_SEQUENCE_FOREACH((struct spa_pod_sequence*)pod, c)
   {
      double usec = c->offset * 1000000.0 / rate;
      if (c->type == SPA_CONTROL_Midi)
         pipewire_midi_queue_input(port,
               (const uint8_t*)SPA_POD_BODY(&c->value),
               SPA_POD_BODY_SIZE(&c->value), usec);
      else if (c->type == PIPEWIRE_MIDI_CONTROL_UMP)
         pipewire_midi_queue_ump(port,
               (const uint32_t*)SPA_POD_BODY(&c->value),
               SPA_POD_BODY_SIZE(&c->value) / sizeof(uint32_t), usec);
   }
}

/* An event comes its time after the last one, but no earlier than now. */
static void pipewire_midi_process_output(pipewire_midi_port_t *port,
      struct spa_data *d, uint32_t duration, double rate, bool closing)
{
   struct spa_pod_frame frame;
   struct spa_pod_builder b;
   pipewire_midi_header_t hdr;
   uint32_t empty;

   spa_pod_builder_init(&b, d->data, d->maxsize);
   spa_pod_builder_push_sequence(&b, &frame, 0);
   empty = b.state.offset;

   while (retro_spsc_peek(&port->queue, &hdr, sizeof(hdr)) == sizeof(hdr))
   {
      void *dst;
      uint32_t behind, offset;
      double usec = port->last_usec;

      size_t room = b.state.offset + hdr.size + PIPEWIRE_MIDI_EVENT_POD;

      if (room > PIPEWIRE_MIDI_CYCLE_MAX && b.state.offset != empty)
         break;
      if (room > d->maxsize)
      {
         /* No buffer will ever take it. */
         retro_spsc_skip(&port->queue, sizeof(hdr) + hdr.size);
         continue;
      }

      behind = (uint32_t)retro_atomic_load_acquire_int(&port->written)
         - hdr.stamp;
      if (!closing && behind <= PIPEWIRE_MIDI_AHEAD_USEC)
         usec += hdr.delta_time;
      if (!port->started || usec < 0.0)
         usec  = 0.0;
      offset   = (uint32_t)(usec * rate / 1000000.0 + 0.5);
      if (offset >= duration)
         break;

      spa_pod_builder_control(&b, offset, SPA_CONTROL_Midi);
      dst = spa_pod_builder_reserve_bytes(&b, hdr.size);
      retro_spsc_skip(&port->queue, sizeof(hdr));
      if (dst)
         retro_spsc_read(&port->queue, dst, hdr.size);
      else
         retro_spsc_skip(&port->queue, hdr.size);
      port->last_usec = usec;
      port->started   = true;
   }

   spa_pod_builder_pop(&b, &frame);
   d->chunk->offset = 0;
   d->chunk->size   = b.state.offset;
   d->chunk->stride = 1;
}

static void pipewire_midi_process_cb(void *data,
      struct spa_io_position *position)
{
   struct pw_buffer *b;
   pipewire_midi_port_t *port = (pipewire_midi_port_t*)data;
   uint32_t duration          = 1024;
   double rate                = 48000.0;
   bool closing               = retro_atomic_load_acquire_int(&port->closing);

   if (position && position->clock.duration && position->clock.rate.num
         && position->clock.rate.denom)
   {
      duration = (uint32_t)position->clock.duration;
      rate     = (double)position->clock.rate.denom
         / position->clock.rate.num;
   }

   if (port->dir == PW_DIRECTION_OUTPUT)
   {
      if (retro_atomic_load_acquire_int(&port->skip))
      {
         retro_atomic_store_release_int(&port->skip, 0);
         retro_spsc_skip(&port->queue, retro_spsc_read_avail(&port->queue));
      }
      /* The last of it went out a cycle ago: the device has it. */
      if (     closing
            && !retro_spsc_read_avail(&port->queue)
            && !retro_atomic_load_relaxed_int(&port->drained))
      {
         retro_atomic_store_release_int(&port->drained, 1);
         pw_loop_signal_event(
               pw_thread_loop_get_loop(port->midi->pw->thread_loop),
               port->midi->drain_event);
      }
   }

   if ((b = pw_filter_dequeue_buffer(port->filter_port)))
   {
      struct spa_data *d = b->buffer->n_datas ? &b->buffer->datas[0] : NULL;
      if (d && d->data)
      {
         if (port->dir == PW_DIRECTION_INPUT)
            pipewire_midi_process_input(port, d, rate);
         else
            pipewire_midi_process_output(port, d, duration, rate, closing);
      }
      pw_filter_queue_buffer(port->filter_port, b);
   }

   port->last_usec -= duration * 1000000.0 / rate;
}

static const struct pw_filter_events pipewire_midi_filter_events = {
   PW_VERSION_FILTER_EVENTS,
   NULL,          /* destroy */
   pipewire_midi_state_cb,
   NULL,          /* io_changed */
   NULL,          /* param_changed */
   NULL,          /* add_buffer */
   NULL,          /* remove_buffer */
   pipewire_midi_process_cb
};

static pipewire_midi_port_t *pipewire_midi_port_new(pipewire_midi_t *midi,
      enum pw_direction dir, const char *device)
{
   uint8_t buf[256];
   struct spa_pod_builder b;
   const struct spa_pod *params[2];
   bool is_output             = dir == PW_DIRECTION_OUTPUT;
   pipewire_midi_port_t *port = (pipewire_midi_port_t*)
      calloc(1, sizeof(*port));

   if (!port)
      return NULL;

   port->midi = midi;
   port->dir  = dir;
   strlcpy(port->device, device, sizeof(port->device));
   retro_atomic_int_init(&port->written, 0);
   retro_atomic_int_init(&port->gone,    0);
   retro_atomic_int_init(&port->skip,    0);
   retro_atomic_int_init(&port->closing, 0);
   retro_atomic_int_init(&port->drained, 0);

   if (is_output && !retro_spsc_init(&port->queue, PIPEWIRE_MIDI_QUEUE_SIZE))
      goto error;

   if (!(port->filter = pw_filter_new(midi->pw->core, PW_RARCH_APPNAME,
               pw_properties_new(
                  PW_KEY_MEDIA_TYPE,     PW_RARCH_MEDIA_TYPE_MIDI,
                  PW_KEY_MEDIA_CATEGORY, is_output
                     ? PW_RARCH_MEDIA_CATEGORY_PLAYBACK
                     : PW_RARCH_MEDIA_CATEGORY_RECORD,
                  PW_KEY_MEDIA_ROLE,     PW_RARCH_MEDIA_ROLE,
                  PW_KEY_APP_NAME,       PW_RARCH_APPNAME,
                  PW_KEY_NODE_NAME,      is_output
                     ? PW_RARCH_APPNAME "_midi_out"
                     : PW_RARCH_APPNAME "_midi_in",
                  NULL))))
      goto error;
   pw_filter_add_listener(port->filter, &port->filter_listener,
         &pipewire_midi_filter_events, port);

   spa_pod_builder_init(&b, buf, sizeof(buf));
   params[0] = (const struct spa_pod*)spa_pod_builder_add_object(&b,
         SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
         SPA_PARAM_BUFFERS_blocks, SPA_POD_Int(1),
         SPA_PARAM_BUFFERS_size,   SPA_POD_CHOICE_RANGE_Int(
            PIPEWIRE_MIDI_BUFFER_SIZE, PIPEWIRE_MIDI_EVENT_MAX, INT32_MAX),
         SPA_PARAM_BUFFERS_stride, SPA_POD_Int(1));
   params[1] = (const struct spa_pod*)spa_pod_builder_add_object(&b,
         SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat,
         SPA_FORMAT_mediaType,    SPA_POD_Id(SPA_MEDIA_TYPE_application),
         SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_control));

   if (!(port->filter_port = pw_filter_add_port(port->filter, dir,
               PW_FILTER_PORT_FLAG_MAP_BUFFERS, 0,
               pw_properties_new(
                  PW_KEY_PORT_NAME,  is_output ? "playback" : "capture",
                  PW_KEY_FORMAT_DSP, "8 bit raw midi",
                  NULL),
               params, 2)))
      goto error;
   if (pw_filter_connect(port->filter, PW_FILTER_FLAG_RT_PROCESS,
            NULL, 0) < 0)
      goto error;
   return port;

error:
   RARCH_ERR("[MIDI] Failed to create a PipeWire port.\n");
   pipewire_midi_port_free(port);
   return NULL;
}

/* An output first sends what it has, all sound off among it. Nothing
 * waits for that: the graph says when it is done. */
static void pipewire_midi_port_close(pipewire_midi_port_t *port)
{
   if (port && port->dir == PW_DIRECTION_OUTPUT && port->link)
   {
      port->next          = port->midi->closing;
      port->midi->closing = port;
      retro_atomic_store_release_int(&port->closing, 1);
   }
   else
      pipewire_midi_port_free(port);
}

static void pipewire_midi_free(void *p)
{
   pipewire_midi_t *midi = (pipewire_midi_t*)p;
   pipewire_core_t *pw   = midi->pw;

   if (pw && pw->thread_loop)
   {
      pw_thread_loop_lock(pw->thread_loop);
      pipewire_midi_port_free(midi->input);
      pipewire_midi_port_close(midi->output);
      midi->input  = NULL;
      midi->output = NULL;
      /* The connection goes too, so here it is waited for: a cycle or two. */
      while (  midi->closing
            && !retro_atomic_load_acquire_int(&midi->dead)
            && pipewire_loop_wait_ms(pw, PIPEWIRE_MIDI_DRAIN_MS));
      pipewire_midi_reap(midi, true);
      if (midi->drain_event)
         pw_loop_destroy_source(pw_thread_loop_get_loop(pw->thread_loop),
               midi->drain_event);
      pw_thread_loop_unlock(pw->thread_loop);
   }
   if (pw)
      pipewire_core_deinit(pw);

   retro_spsc_free(&midi->in_queue);
   free(midi->objects);
   free(midi);
}

/* Connects and learns what devices there are. The loop is locked on
 * success. */
static pipewire_midi_t *pipewire_midi_open(void)
{
   pipewire_core_t *pw;
   pipewire_midi_t *midi = (pipewire_midi_t*)calloc(1, sizeof(*midi));

   if (!midi)
      return NULL;
   retro_atomic_int_init(&midi->dead, 0);

   if (pipewire_core_init(&midi->pw, "midi_driver", NULL))
   {
      pw                 = midi->pw;
      pw->reinit_request = &midi->dead;
      midi->drain_event  = pw_loop_add_event(
            pw_thread_loop_get_loop(pw->thread_loop),
            pipewire_midi_drain_cb, midi);
      pw->registry       = pw_core_get_registry(pw->core,
            PW_VERSION_REGISTRY, 0);
      if (pw->registry)
         pw_registry_add_listener(pw->registry, &pw->registry_listener,
               &pipewire_midi_registry_events, midi);
      if (     midi->drain_event && pw->registry
            && pipewire_core_wait_resync(pw))
         return midi;
      pw_thread_loop_unlock(pw->thread_loop);
   }

   RARCH_ERR("[MIDI] Failed to connect to PipeWire.\n");
   pipewire_midi_free(midi);
   return NULL;
}

static bool pipewire_midi_get_devices(struct midi_device_names *names,
      enum pw_direction dir)
{
   size_t i;
   bool ret              = true;
   pipewire_midi_t *midi = pipewire_midi_open();

   if (!midi)
      return false;
   for (i = 0; ret && i < midi->objects_count; i++)
   {
      if (!midi->objects[i].is_node && midi->objects[i].dir == dir)
         ret = midi_device_names_append(names, midi->objects[i].name);
   }
   pw_thread_loop_unlock(midi->pw->thread_loop);
   pipewire_midi_free(midi);
   return ret;
}

static bool pipewire_midi_get_avail_inputs(struct midi_device_names *inputs)
{
   return pipewire_midi_get_devices(inputs, PW_DIRECTION_OUTPUT);
}

static bool pipewire_midi_get_avail_outputs(struct midi_device_names *outputs)
{
   return pipewire_midi_get_devices(outputs, PW_DIRECTION_INPUT);
}

/* The last device is kept when the new one is not there. */
static bool pipewire_midi_set_port(pipewire_midi_t *midi,
      pipewire_midi_port_t **slot, enum pw_direction dir, const char *device)
{
   pipewire_midi_port_t *port = NULL;

   if (device)
   {
      if (     retro_atomic_load_acquire_int(&midi->dead)
            || !pipewire_midi_find_device(midi, dir == PW_DIRECTION_OUTPUT
                  ? PW_DIRECTION_INPUT : PW_DIRECTION_OUTPUT, device)
            || !(port = pipewire_midi_port_new(midi, dir, device)))
         return false;
   }
   pipewire_midi_port_close(*slot);
   *slot = port;
   return true;
}

static bool pipewire_midi_set_input(void *p, const char *input)
{
   bool ret;
   pipewire_midi_t *midi = (pipewire_midi_t*)p;
   pw_thread_loop_lock(midi->pw->thread_loop);
   ret = pipewire_midi_set_port(midi, &midi->input, PW_DIRECTION_INPUT,
         input);
   /* What the last device sent is dropped. */
   if (ret)
      midi->in_lent = retro_spsc_read_avail(&midi->in_queue);
   pw_thread_loop_unlock(midi->pw->thread_loop);
   return ret;
}

static bool pipewire_midi_set_output(void *p, const char *output)
{
   bool ret;
   pipewire_midi_t *midi = (pipewire_midi_t*)p;
   pw_thread_loop_lock(midi->pw->thread_loop);
   ret = pipewire_midi_set_port(midi, &midi->output, PW_DIRECTION_OUTPUT,
         output);
   pw_thread_loop_unlock(midi->pw->thread_loop);
   return ret;
}

static void *pipewire_midi_init(const char *input, const char *output)
{
   bool ret;
   pipewire_midi_t *midi = pipewire_midi_open();

   if (!midi)
      return NULL;
   ret =    retro_spsc_init_mirrored(&midi->in_queue, PIPEWIRE_MIDI_QUEUE_SIZE)
         && pipewire_midi_set_port(midi, &midi->input,
               PW_DIRECTION_INPUT, input)
         && pipewire_midi_set_port(midi, &midi->output,
               PW_DIRECTION_OUTPUT, output);
   pw_thread_loop_unlock(midi->pw->thread_loop);
   if (ret)
      return midi;
   pipewire_midi_free(midi);
   return NULL;
}

static bool pipewire_midi_read(void *p, midi_event_t *event)
{
   const void *ptr;
   pipewire_midi_header_t hdr;
   pipewire_midi_t *midi = (pipewire_midi_t*)p;
   retro_spsc_t *q       = &midi->in_queue;

   retro_spsc_skip(q, midi->in_lent);
   midi->in_lent = 0;

   if (retro_spsc_peek(q, &hdr, sizeof(hdr)) != sizeof(hdr))
      return false;

   if (retro_spsc_read_begin(q, &ptr) >= sizeof(hdr) + hdr.size)
   {
      event->data   = (uint8_t*)ptr + sizeof(hdr);
      midi->in_lent = sizeof(hdr) + hdr.size;
   }
   else
   {
      retro_spsc_skip(q, sizeof(hdr));
      if (hdr.size > event->data_size)
      {
         retro_spsc_skip(q, hdr.size);
         return false;
      }
      retro_spsc_read(q, event->data, hdr.size);
   }
   event->data_size  = hdr.size;
   event->delta_time = hdr.delta_time;
   return true;
}

static bool pipewire_midi_write(void *p, const midi_event_t *event)
{
   pipewire_midi_header_t hdr;
   pipewire_midi_t *midi      = (pipewire_midi_t*)p;
   pipewire_midi_port_t *port = midi->output;

   if (     !port || event->data_size > PIPEWIRE_MIDI_EVENT_MAX
         || retro_atomic_load_acquire_int(&port->gone)
         || retro_atomic_load_acquire_int(&midi->dead))
      return false;

   hdr.delta_time = event->delta_time;
   hdr.stamp      = port->stamp + event->delta_time;
   hdr.size       = (uint32_t)event->data_size;
   if (retro_spsc_write_avail(&port->queue) < sizeof(hdr) + hdr.size)
      return false;
   /* Ahead of the event, which is then never newer than it. */
   retro_atomic_store_release_int(&port->written, (int)hdr.stamp);
   port->stamp    = hdr.stamp;
   retro_spsc_write_pair(&port->queue, &hdr, sizeof(hdr),
         event->data, event->data_size);
   return true;
}

/* The graph takes what was written at its next cycle. */
static bool pipewire_midi_flush(void *p)
{
   pipewire_midi_t *midi = (pipewire_midi_t*)p;
   return    midi->output
          && !retro_atomic_load_acquire_int(&midi->output->gone)
          && !retro_atomic_load_acquire_int(&midi->dead);
}

midi_driver_t midi_pipewire = {
   "pipewire",
   pipewire_midi_get_avail_inputs,
   pipewire_midi_get_avail_outputs,
   pipewire_midi_init,
   pipewire_midi_free,
   pipewire_midi_set_input,
   pipewire_midi_set_output,
   pipewire_midi_read,
   pipewire_midi_write,
   pipewire_midi_flush,
   NULL           /* render */
};
