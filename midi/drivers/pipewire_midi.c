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

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>

#include <spa/control/control.h>
#include <spa/node/io.h>
#include <spa/pod/builder.h>
#include <spa/pod/iter.h>
#include <spa/utils/string.h>

#include <pipewire/filter.h>
#include <pipewire/keys.h>
#include <pipewire/pipewire.h>
#include <pipewire/port.h>
#include <pipewire/thread-loop.h>

#include <libretro.h>
#include <lists/string_list.h>
#include <retro_assert.h>
#include <retro_atomic.h>
#include <string/stdstring.h>

#include "../../audio/common/pipewire.h"
#include "../../verbosity.h"
#include "../midi_driver.h"

#define PIPEWIRE_MIDI_QUEUE_SIZE 256
#define PIPEWIRE_MIDI_MAX_EVENT_SIZE 512

/* Static caches for port discovery: .data = short name, .attr.i = system ID */
static struct string_list *cached_input_ports  = NULL;
static struct string_list *cached_output_ports = NULL;

typedef struct
{
   uint32_t delta_time;
   uint8_t data[PIPEWIRE_MIDI_MAX_EVENT_SIZE];
   size_t data_size;
} pipewire_midi_event_t;

typedef struct
{
   pipewire_midi_event_t events[PIPEWIRE_MIDI_QUEUE_SIZE];
   retro_atomic_int_t rd_idx;
   retro_atomic_int_t wr_idx;
} pipewire_midi_queue_t;

typedef struct pipewire_midi_port
{
   pipewire_core_t *pw;
   struct pw_filter *filter;
   struct pw_filter_port *filter_port;
   struct pw_registry *registry;
   struct pw_proxy *link_proxy;
   struct spa_io_position *position;
   char *target_name;

   struct spa_hook filter_listener;
   pipewire_midi_queue_t queue;

   enum pw_direction dir;
   uint32_t our_port_id;
   uint32_t system_port_id;
} pipewire_midi_port_t;

typedef struct pipewire_midi
{
   pipewire_midi_port_t *input;
   pipewire_midi_port_t *output;
} pipewire_midi_t;

typedef struct
{
   struct midi_device_names *ports;
   enum pw_direction dir;
} midi_port_scan_data_t;

static bool midi_queue_read(pipewire_midi_queue_t *q, midi_event_t *ev)
{
   pipewire_midi_event_t *src;
   int rd = retro_atomic_load_relaxed_int(&q->rd_idx);
   int wr = retro_atomic_load_acquire_int(&q->wr_idx);

   if (rd == wr)
      return false;

   src = &q->events[rd];
   if (ev->data_size < src->data_size)
      return false;

   memcpy(ev->data, src->data, src->data_size);
   ev->data_size  = src->data_size;
   ev->delta_time = src->delta_time;

   retro_atomic_store_release_int(&q->rd_idx,
         (rd + 1) % PIPEWIRE_MIDI_QUEUE_SIZE);
   return true;
}

/**
 * pipewire_create_direct_link:
 * Creates a forced direct link between two specific ports.
 * Both arguments must be Port IDs (not Node IDs).
 */
static struct pw_proxy *pipewire_create_direct_link(struct pw_core *core,
      uint32_t our_port_id, const char *target_port_id_str,
      const enum pw_direction dir)
{
   uint32_t target_port_id;
   struct pw_properties *link_props = NULL;
   struct pw_proxy *link_proxy      = NULL;
   char out_str[16];
   char in_str[16];
   uint32_t out_id;
   uint32_t in_id;

   if (!core || !target_port_id_str || strlen(target_port_id_str) == 0
         || our_port_id == 0)
      return NULL;

   target_port_id = (uint32_t)strtoul(target_port_id_str, NULL, 10);
   if (target_port_id == 0)
      return NULL;

   out_id = (dir == PW_DIRECTION_OUTPUT) ? our_port_id : target_port_id;
   in_id  = (dir == PW_DIRECTION_OUTPUT) ? target_port_id : our_port_id;

   snprintf(out_str, sizeof(out_str), "%u", out_id);
   snprintf(in_str, sizeof(in_str), "%u", in_id);

   RARCH_DBG("[MIDI] Creating direct link: output port %s -> input port %s\n",
         out_str, in_str);

   /* Note: the PipeWire factory name is "link-factory", not "link" */
   link_props = pw_properties_new(
         "link.output.port", out_str,
         "link.input.port", in_str,
         PW_KEY_LINK_PASSIVE, "false",
         PW_KEY_OBJECT_LINGER, "true",
         NULL);

   if (!link_props)
      return NULL;

   link_proxy = pw_core_create_object(core, "link-factory",
         PW_TYPE_INTERFACE_Link, PW_VERSION_LINK, &link_props->dict, 0);

   pw_properties_free(link_props);

   if (link_proxy)
   {
      RARCH_DBG("[MIDI] Direct link created successfully.\n");
      return link_proxy;
   }

   RARCH_ERR("[MIDI] Failed to create direct link via link-factory.\n");
   return NULL;
}

/**
 * registry_ports_cb:
 * Monitors PipeWire registry events to locate our filter port and the
 * target MIDI port, establishing a direct link between them once both
 * port IDs are discovered.
 */
static void registry_ports_cb(void *data, uint32_t id,
      uint32_t permissions, const char *type, uint32_t version,
      const struct spa_dict *props)
{
   pipewire_midi_port_t *port = (pipewire_midi_port_t*)data;
   const char *sys_port_name  = NULL;
   const char *format         = NULL;
   const char *node_id_str    = NULL;
   const char *direction      = NULL;
   uint32_t our_node_id;
   bool is_own_port           = false;
   bool target_dir_ok         = false;

   if (!port || !port->pw || !spa_streq(type, PW_TYPE_INTERFACE_Port))
      return;

   sys_port_name = spa_dict_lookup(props, PW_KEY_PORT_NAME);
   if (!sys_port_name)
      return;

   direction = spa_dict_lookup(props, PW_KEY_PORT_DIRECTION);

   our_node_id = pw_filter_get_node_id(port->filter);

   if (our_node_id != SPA_ID_INVALID)
   {
      node_id_str = spa_dict_lookup(props, PW_KEY_NODE_ID);
      if (node_id_str && (uint32_t)strtoul(node_id_str, NULL, 10) == our_node_id)
      {
         is_own_port = true;
         if (port->our_port_id == 0)
         {
            port->our_port_id = id;
            RARCH_DBG("[MIDI] Found own filter port ID: %u\n", id);
         }
      }
   }

   format = spa_dict_lookup(props, PW_KEY_FORMAT_DSP);
   if (!is_own_port && (!format || !strstr(format, "midi")))
      return;

   RARCH_DBG("[MIDI] Port seen: id=%u, name='%s', target_name='%s'\n", id,
          sys_port_name, port->target_name ? port->target_name : "(null)");

   /* Check direction compatibility for target port:
    * our OUTPUT connects to target INPUT ("in"/"capture"),
    * our INPUT connects to target OUTPUT ("out"/"playback"). */
   if (direction)
   {
      if (port->dir == PW_DIRECTION_OUTPUT)
         target_dir_ok = (strstr(direction, "in") != NULL || strstr(direction, "capture") != NULL);
      else
         target_dir_ok = (strstr(direction, "out") != NULL || strstr(direction, "playback") != NULL);
   }

   /* Search target port even before our own node_id becomes valid */
   if (!is_own_port && port->system_port_id == 0 && target_dir_ok
         && port->target_name && strstr(sys_port_name, port->target_name) != NULL)
   {
      port->system_port_id = id;
      RARCH_DBG("[MIDI] Found target port '%s' (ID: %u)\n", sys_port_name, id);
   }

   /* Create direct link once both our port ID and target port ID are known */
   if (!port->link_proxy && port->our_port_id != 0 && port->system_port_id != 0)
   {
      char target_id_str[16];
      snprintf(target_id_str, sizeof(target_id_str), "%u", port->system_port_id);
      port->link_proxy = pipewire_create_direct_link(port->pw->core, port->our_port_id,
            target_id_str, port->dir);
      if (port->link_proxy && port->target_name)
      {
         free(port->target_name);
         port->target_name = NULL;
      }
   }
}

static const struct pw_registry_events registry_ports = {
   PW_VERSION_REGISTRY_EVENTS,
   .global = registry_ports_cb,
};

static void filter_state_changed_cb(void *data,
      enum pw_filter_state old, enum pw_filter_state state, const char *error)
{
   pipewire_midi_port_t *port = (pipewire_midi_port_t*)data;

   RARCH_DBG("[MIDI] Filter state: %s -> %s\n",
         pw_filter_state_as_string(old),
         pw_filter_state_as_string(state));

   pw_thread_loop_signal(port->pw->thread_loop, false);
}

static void filter_io_changed_cb(void *data, void *port, uint32_t id,
      void *area, uint32_t size)
{
   pipewire_midi_port_t *port_data = (pipewire_midi_port_t*)data;
   (void)size;

   if (id == SPA_IO_Position)
      port_data->position = (struct spa_io_position*)area;
}

static void pipewire_midi_process_input(pipewire_midi_port_t *port,
      struct spa_data *d, double rate)
{
   pipewire_midi_queue_t *q = &port->queue;
   struct spa_pod *pod;
   struct spa_pod_sequence *seq;
   struct spa_pod_control *c;
   uint32_t prev_offset = 0;
   bool first           = true;

   if (!d->data || !d->chunk || d->chunk->size == 0)
      return;

   pod = (struct spa_pod*)SPA_PTROFF(d->data, d->chunk->offset, void);
   if (!spa_pod_is_sequence(pod))
      return;

   seq = (struct spa_pod_sequence*)pod;

   SPA_POD_SEQUENCE_FOREACH(seq, c)
   {
      if (c->type == SPA_CONTROL_Midi)
      {
         const uint8_t *midi_data = (const uint8_t*)SPA_POD_BODY(&c->value);
         uint32_t midi_size       = SPA_POD_BODY_SIZE(&c->value);

         if (midi_data && midi_size > 0
               && midi_size <= sizeof(q->events[0].data))
         {
            int wr      = retro_atomic_load_relaxed_int(&q->wr_idx);
            int next_wr = (wr + 1) % PIPEWIRE_MIDI_QUEUE_SIZE;
            if (next_wr != retro_atomic_load_acquire_int(&q->rd_idx))
            {
               uint32_t delta_frames = first ? 0 : (c->offset - prev_offset);
               q->events[wr].delta_time =
                  (uint32_t)(((double)delta_frames / rate) * 1000000.0);
               q->events[wr].data_size = midi_size;
               memcpy(q->events[wr].data, midi_data, midi_size);

               retro_atomic_store_release_int(&q->wr_idx, next_wr);
               prev_offset = c->offset;
               first       = false;
            }
         }
      }
   }
}

static void pipewire_midi_process_output(pipewire_midi_port_t *port,
      struct pw_buffer *b, struct spa_data *d,
      uint32_t duration, double rate)
{
   pipewire_midi_queue_t *q = &port->queue;
   uint8_t *p               = d->data;
   uint32_t current_offset  = 0;
   struct spa_pod_builder builder;
   struct spa_pod_frame f;
   bool first               = true;

   if (!p || d->maxsize == 0)
      return;

   d->chunk->offset = 0;
   d->chunk->size   = 0;

   spa_zero(builder);
   spa_pod_builder_init(&builder, p, d->maxsize);

   /* Open a single shared sequence for all MIDI events in this quantum */
   spa_pod_builder_push_sequence(&builder, &f, 0);

   while (retro_atomic_load_relaxed_int(&q->rd_idx)
         != retro_atomic_load_acquire_int(&q->wr_idx))
   {
      int rd                    = retro_atomic_load_relaxed_int(&q->rd_idx);
      pipewire_midi_event_t *ev = &q->events[rd];
      uint32_t delta_frames     = 0;

      /* Drop events that can never fit into a single PipeWire buffer */
      if (ev->data_size + 32 >= d->maxsize)
      {
         retro_atomic_store_release_int(&q->rd_idx,
               (rd + 1) % PIPEWIRE_MIDI_QUEUE_SIZE);
         continue;
      }

      /* Reserve 32 bytes for SPA control header and 8-byte alignment */
      if (builder.state.offset + ev->data_size + 32 >= d->maxsize)
         break;

      if (ev->delta_time > 0)
         delta_frames = (uint32_t)(((double)ev->delta_time / 1000000.0) * rate);

      if (!first && delta_frames == 0)
         delta_frames = 1;

      current_offset += delta_frames;
      if (current_offset >= duration)
         current_offset = duration - 1;

      spa_pod_builder_control(&builder, current_offset, SPA_CONTROL_Midi);
      spa_pod_builder_bytes(&builder, ev->data, ev->data_size);

      retro_atomic_store_release_int(&q->rd_idx,
            (rd + 1) % PIPEWIRE_MIDI_QUEUE_SIZE);
      first = false;
   }

   spa_pod_builder_pop(&builder, &f);

   d->chunk->size = builder.state.offset;
   if (d->chunk->size > 0)
   {
      d->chunk->stride = 1;
      b->size          = d->chunk->size;
   }
}

static void filter_process_cb(void *data, struct spa_io_position *position)
{
   pipewire_midi_port_t *port = (pipewire_midi_port_t*)data;
   struct pw_buffer *b;
   struct spa_buffer *buf;
   double rate                = 48000.0;
   uint32_t duration          = 1024;

   if (!port || !port->filter_port)
      return;

   b = pw_filter_dequeue_buffer(port->filter_port);
   if (!b)
      return;

   buf = b->buffer;
   if (!buf || buf->n_datas == 0)
   {
      pw_filter_queue_buffer(port->filter_port, b);
      return;
   }

   if (position)
   {
      if (position->clock.rate.denom > 0 && position->clock.rate.num > 0)
         rate = (double)position->clock.rate.denom / (double)position->clock.rate.num;
      if (position->clock.duration > 0)
         duration = position->clock.duration;
   }

   if (port->dir == PW_DIRECTION_INPUT)
      pipewire_midi_process_input(port, &buf->datas[0], rate);
   else if (port->dir == PW_DIRECTION_OUTPUT)
      pipewire_midi_process_output(port, b, &buf->datas[0], duration, rate);

   pw_filter_queue_buffer(port->filter_port, b);
}

static const struct pw_filter_events filter_events = {
   PW_VERSION_FILTER_EVENTS,
   .state_changed = filter_state_changed_cb,
   .io_changed    = filter_io_changed_cb,
   .process       = filter_process_cb,
};

/**
 * registry_scan_ports_cb:
 * Collects information about all MIDI ports in the system.
 * Stores their IDs and names for later use.
 */
static void registry_scan_ports_cb(void *data, uint32_t id,
      uint32_t permissions, const char *type, uint32_t version,
      const struct spa_dict *props)
{
   midi_port_scan_data_t *scan_data = (midi_port_scan_data_t*)data;
   const char *port_name            = NULL;
   const char *direction            = NULL;
   const char *format               = NULL;
   bool is_input;
   bool is_output;
   char *cleaned_name;
   char *suffix;
   union string_list_elem_attr attr;

   if (!scan_data || !scan_data->ports)
      return;

   if (!spa_streq(type, PW_TYPE_INTERFACE_Port))
   {
      RARCH_DBG("[MIDI] Not a port (type=%s), skipping\n",
            type ? type : "(null)");
      return;
   }

   format = spa_dict_lookup(props, PW_KEY_FORMAT_DSP);
   if (!format || !strstr(format, "midi"))
   {
      RARCH_DBG("[MIDI] Not MIDI format (format=%s), skipping\n",
            format ? format : "(null)");
      return;
   }

   port_name = spa_dict_lookup(props, PW_KEY_PORT_NAME);
   if (!port_name)
   {
      RARCH_DBG("[MIDI] No port name, skipping\n");
      return;
   }

   direction = spa_dict_lookup(props, PW_KEY_PORT_DIRECTION);
   if (!direction)
   {
      RARCH_DBG("[MIDI] No direction, skipping\n");
      return;
   }

   RARCH_DBG("[MIDI] Found port: '%s' (id=%d, dir=%s, format=%s)\n",
         port_name, id, direction, format);

   is_input  = strstr(direction, "in")  || strstr(direction, "capture");
   is_output = strstr(direction, "out") || strstr(direction, "playback");

   if (scan_data->dir == PW_DIRECTION_INPUT && !is_input)
      return;
   if (scan_data->dir == PW_DIRECTION_OUTPUT && !is_output)
      return;

   /* Strip (playback)/(capture) suffix from the name */
   cleaned_name = strdup(port_name);
   if (!cleaned_name)
      return;

   if ((suffix = strstr(cleaned_name, " (playback)")))
      *suffix = '\0';
   else if ((suffix = strstr(cleaned_name, " (capture)")))
      *suffix = '\0';

   attr.i = id;
   midi_device_names_append(scan_data->ports, cleaned_name);
   RARCH_DBG("[MIDI] Added port: '%s' (id=%d)\n", cleaned_name, id);

   if (scan_data->dir == PW_DIRECTION_OUTPUT)
   {
      if (cached_input_ports)
         string_list_append(cached_input_ports, cleaned_name, attr);
   }
   else
   {
      if (cached_output_ports)
         string_list_append(cached_output_ports, cleaned_name, attr);
   }

   free(cleaned_name);
}

static const struct pw_registry_events registry_scan_ports = {
   PW_VERSION_REGISTRY_EVENTS,
   .global = registry_scan_ports_cb,
};

static bool pipewire_midi_get_ports(struct midi_device_names *ports,
      enum pw_direction dir)
{
   bool res = false;
   size_t i;
   pipewire_core_t *pw = NULL;
   midi_port_scan_data_t scan_data;

   if (!ports)
      return false;

   res = pipewire_core_init(&pw, "midi_scan", NULL);
   if (!res)
   {
      RARCH_ERR("[MIDI] Failed to init PipeWire core for scanning\n");
      return false;
   }

   pw->registry = pw_core_get_registry(pw->core, PW_VERSION_REGISTRY, 0);
   if (!pw->registry)
   {
      pipewire_core_deinit(pw);
      return false;
   }

   scan_data.ports = ports;
   scan_data.dir   = dir;

   if (dir == PW_DIRECTION_OUTPUT)
   {
      if (cached_input_ports)
         string_list_free(cached_input_ports);
      cached_input_ports = string_list_new();
   }
   else
   {
      if (cached_output_ports)
         string_list_free(cached_output_ports);
      cached_output_ports = string_list_new();
   }

   pw_registry_add_listener(pw->registry, &pw->registry_listener,
         &registry_scan_ports, &scan_data);

   pipewire_core_wait_resync(pw);
   pw_thread_loop_unlock(pw->thread_loop);

   RARCH_DBG("[MIDI] Scan complete, found %zu ports\n", ports->count);

   for (i = 0; i < ports->count; i++)
      RARCH_DBG("[MIDI]   Port %zu: '%s'\n", i, midi_device_name_at(ports, i));

   pipewire_core_deinit(pw);
   return true;
}

/**
 * find_id_from_cache:
 * Searches the discovered port list for one whose name contains the
 * short name from the configuration. Returns a string with the numeric
 * ID (e.g. "42") or NULL for the default autoconnect behavior.
 */
static const char *find_id_from_cache(const char *short_name,
      const enum pw_direction dir, char *id_buf, size_t buf_size)
{
   unsigned i;
   struct string_list *cache = (dir == PW_DIRECTION_OUTPUT)
         ? cached_output_ports : cached_input_ports;

   if (!cache || !short_name || strlen(short_name) == 0)
      return NULL;

   for (i = 0; i < cache->size; i++)
   {
      if (string_is_equal(cache->elems[i].data, short_name))
      {
         uint32_t port_id = cache->elems[i].attr.i;
         RARCH_DBG("[MIDI] Cache hit! Short name '%s' matched to ID %u\n",
               short_name, port_id);
         snprintf(id_buf, buf_size, "%u", port_id);
         return id_buf;
      }
   }

   return NULL;
}

static void pipewire_midi_port_free(pipewire_midi_port_t *port);

static bool pipewire_midi_port_init(pipewire_midi_port_t *port,
      const char *port_name, const enum pw_direction dir)
{
   struct pw_properties *props      = NULL;
   struct pw_properties *port_props = NULL;
   struct pw_filter *filter         = NULL;
   void *filter_port                = NULL;
   const struct spa_pod *params[1];
   uint8_t buffer[1024];
   struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));
   int res;

   char id_buffer[16] = {0};
   const char *target_id = NULL;

   retro_assert(dir == PW_DIRECTION_INPUT || dir == PW_DIRECTION_OUTPUT);

   if (!port || !pipewire_core_init(&port->pw, "midi_driver", NULL))
      goto error;

   retro_atomic_int_init(&port->queue.rd_idx, 0);
   retro_atomic_int_init(&port->queue.wr_idx, 0);
   port->our_port_id    = 0;
   port->system_port_id = 0;
   port->link_proxy     = NULL;

   if (port_name)
      port->target_name = strdup(port_name);
   else
      port->target_name = NULL;

   target_id = find_id_from_cache(port_name, dir, id_buffer, sizeof(id_buffer));
   if (target_id)
      port->system_port_id = (uint32_t)strtoul(target_id, NULL, 10);

   props = pw_properties_new(
         PW_KEY_MEDIA_TYPE,     PW_RARCH_MEDIA_TYPE_MIDI,
         PW_KEY_MEDIA_CATEGORY, dir == PW_DIRECTION_OUTPUT
                                ? PW_RARCH_MEDIA_CATEGORY_PLAYBACK
                                : PW_RARCH_MEDIA_CATEGORY_RECORD,
         PW_KEY_MEDIA_ROLE,     PW_RARCH_MEDIA_ROLE,
         PW_KEY_APP_NAME,       PW_RARCH_APPNAME,
         PW_KEY_NODE_NAME, dir == PW_DIRECTION_OUTPUT
               ? PW_RARCH_APPNAME "_midi_out"
               : PW_RARCH_APPNAME "_midi_in",
         NULL);
   if (!props)
      goto unlock_error;

   filter = pw_filter_new(port->pw->core, PW_RARCH_APPNAME, props);
   if (!filter)
   {
      RARCH_ERR("[MIDI] Failed to create filter\n");
      goto unlock_error;
   }

   pw_filter_add_listener(filter, &port->filter_listener, &filter_events, port);

   port_props = pw_properties_new(
         PW_KEY_PORT_NAME, dir == PW_DIRECTION_OUTPUT ? "playback" : "capture",
         PW_KEY_FORMAT_DSP, "8 bit raw midi",
         NULL);
   if (!port_props)
   {
      RARCH_ERR("[MIDI] Failed to create port properties\n");
      goto unlock_error;
   }

   params[0] = spa_pod_builder_add_object(&b,
         SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat,
         SPA_FORMAT_mediaType,    SPA_POD_Id(SPA_MEDIA_TYPE_application),
         SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_control));

   filter_port = pw_filter_add_port(filter, dir,
         PW_FILTER_PORT_FLAG_MAP_BUFFERS, 0, port_props, params, 1);
   if (!filter_port)
   {
      RARCH_ERR("[MIDI] Failed to add port\n");
      pw_properties_free(port_props);
      goto unlock_error;
   }

   port->filter      = filter;
   port->filter_port = filter_port;
   port->dir         = dir;

   res = pw_filter_connect(filter, PW_FILTER_FLAG_RT_PROCESS, NULL, 0);
   if (res < 0)
   {
      RARCH_ERR("[MIDI] Failed to connect filter: %s\n", strerror(-res));
      goto unlock_error;
   }

   /* Asynchronously monitor the registry for our filter: as soon as
    * PipeWire reports the target port, the callback creates the link. */
   {
      port->registry = pw_core_get_registry(port->pw->core, PW_VERSION_REGISTRY, 0);
      if (port->registry)
         pw_registry_add_listener(port->registry, &port->pw->registry_listener,
                &registry_ports, port);
   }

   pw_thread_loop_unlock(port->pw->thread_loop);
   RARCH_DBG("[MIDI] Port initialized successfully (dir=%d, target_id=%s)\n",
         dir, target_id ? target_id : "auto");

   return true;

unlock_error:
   pw_thread_loop_unlock(port->pw->thread_loop);
error:
   RARCH_ERR("[MIDI] [PipeWire]: Failed to initialize driver\n");
   pipewire_midi_port_free(port);
   return false;
}

static void pipewire_midi_port_free(pipewire_midi_port_t *port)
{
   if (!port || !port->pw)
      return;

   if (port->pw->thread_loop)
      pw_thread_loop_lock(port->pw->thread_loop);

   if (port->link_proxy)
   {
      pw_proxy_destroy(port->link_proxy);
      port->link_proxy = NULL;
   }

   if (port->registry)
   {
      spa_hook_remove(&port->pw->registry_listener);
      pw_proxy_destroy((struct pw_proxy*)port->registry);
      port->registry = NULL;
   }

   if (port->filter)
      pw_filter_disconnect(port->filter);

   if (port->pw->thread_loop)
   {
      pw_thread_loop_unlock(port->pw->thread_loop);
      pw_thread_loop_stop(port->pw->thread_loop);
   }

   if (port->filter)
   {
      pw_filter_destroy(port->filter);
      port->filter = NULL;
   }

   if (port->pw)
   {
      pipewire_core_deinit(port->pw);
      port->pw = NULL;
   }

   if (port->target_name)
   {
      free(port->target_name);
      port->target_name = NULL;
   }
}

static bool pwire_midi_get_avail_inputs(struct midi_device_names *inputs)
{
   return pipewire_midi_get_ports(inputs, PW_DIRECTION_OUTPUT);
}

static bool pwire_midi_get_avail_outputs(struct midi_device_names *outputs)
{
   return pipewire_midi_get_ports(outputs, PW_DIRECTION_INPUT);
}

static void *pwire_midi_init(const char *input, const char *output)
{
   pipewire_midi_t *midi = (pipewire_midi_t*)calloc(1, sizeof(*midi));
   if (!midi)
      return NULL;

   if (input && !string_is_equal_noncase(input, "off"))
   {
      midi->input = (pipewire_midi_port_t*)calloc(1, sizeof(*(midi->input)));
      if (!pipewire_midi_port_init(midi->input, input, PW_DIRECTION_INPUT))
      {
         RARCH_ERR("[MIDI] Failed to init input port\n");
         goto error;
      }
   }

   if (output && !string_is_equal_noncase(output, "off"))
   {
      midi->output = (pipewire_midi_port_t*)calloc(1, sizeof(*(midi->output)));
      if (!pipewire_midi_port_init(midi->output, output, PW_DIRECTION_OUTPUT))
      {
         RARCH_ERR("[MIDI] Failed to init output port\n");
         goto error;
      }
   }

   RARCH_DBG("[MIDI] init: input=%p, output=%p\n",
         (void*)midi->input, (void*)midi->output);

   return midi;

error:
   pipewire_midi_port_free(midi->input);
   free(midi->input);
   pipewire_midi_port_free(midi->output);
   free(midi->output);
   free(midi);
   return NULL;
}

static void pwire_midi_free(void *data)
{
   pipewire_midi_t *midi = (pipewire_midi_t*)data;
   if (!midi)
      return;

   if (midi->input)
   {
      pipewire_midi_port_free(midi->input);
      free(midi->input);
   }
   if (midi->output)
   {
      pipewire_midi_port_free(midi->output);
      free(midi->output);
   }
   free(midi);

   if (cached_input_ports)
   {
      string_list_free(cached_input_ports);
      cached_input_ports = NULL;
   }

   if (cached_output_ports)
   {
      string_list_free(cached_output_ports);
      cached_output_ports = NULL;
   }
}

static bool pwire_midi_set_input(void *p, const char *input)
{
   pipewire_midi_t *midi = (pipewire_midi_t*)p;
   if (!midi)
      return false;

   if (midi->input)
   {
      pipewire_midi_port_free(midi->input);
      free(midi->input);
      midi->input = NULL;
   }

   if (!input || string_is_equal_noncase(input, "off"))
      return true;

   midi->input = (pipewire_midi_port_t*)calloc(1, sizeof(*(midi->input)));
   if (!midi->input)
      return false;

   return pipewire_midi_port_init(midi->input, input, PW_DIRECTION_INPUT);
}

static bool pwire_midi_set_output(void *p, const char *output)
{
   pipewire_midi_t *midi = (pipewire_midi_t*)p;
   if (!midi)
      return false;

   if (midi->output)
   {
      pipewire_midi_port_free(midi->output);
      free(midi->output);
      midi->output = NULL;
   }

   if (!output || string_is_equal_noncase(output, "off"))
      return true;

   midi->output = (pipewire_midi_port_t*)calloc(1, sizeof(*(midi->output)));
   if (!midi->output)
      return false;

   return pipewire_midi_port_init(midi->output, output, PW_DIRECTION_OUTPUT);
}

static bool pwire_midi_read(void *p, midi_event_t *event)
{
   pipewire_midi_t *midi = (pipewire_midi_t*)p;

   if (!midi || !midi->input)
      return false;

   return midi_queue_read(&midi->input->queue, event);
}

static bool pwire_midi_write(void *p, const midi_event_t *event)
{
   pipewire_midi_t *midi = (pipewire_midi_t*)p;
   pipewire_midi_port_t *out_port;
   pipewire_midi_queue_t *q;
   int wr;
   int next_wr;

   if (!midi || !midi->output || !event
         || event->data_size > sizeof(q->events[0].data))
      return false;

   out_port = midi->output;
   q        = &out_port->queue;
   wr       = retro_atomic_load_relaxed_int(&q->wr_idx);
   next_wr  = (wr + 1) % PIPEWIRE_MIDI_QUEUE_SIZE;

   if (next_wr == retro_atomic_load_acquire_int(&q->rd_idx))
      return false;

   q->events[wr].delta_time = event->delta_time;
   q->events[wr].data_size  = event->data_size;
   memcpy(q->events[wr].data, event->data, event->data_size);

   retro_atomic_store_release_int(&q->wr_idx, next_wr);
   return true;
}

static bool pwire_midi_flush(void *p)
{
   pipewire_midi_t *midi = (pipewire_midi_t*)p;
   if (!midi || !midi->output)
      return false;

   /* With the async scheme, flush happens automatically in the process
    * callback when the next audio quantum is due. */
   return true;
}

midi_driver_t midi_pipewire = {
   "pipewire",
   pwire_midi_get_avail_inputs,
   pwire_midi_get_avail_outputs,
   pwire_midi_init,
   pwire_midi_free,
   pwire_midi_set_input,
   pwire_midi_set_output,
   pwire_midi_read,
   pwire_midi_write,
   pwire_midi_flush,
   NULL  /* render */
};
