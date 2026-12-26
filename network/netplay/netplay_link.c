/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2011-2026 - Daniel De Matteis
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

/* The link cable of a core (RETRO_ENVIRONMENT_GET_LINK_INTERFACE) over
 * netplay: link_net.c does the linking, and netplay's netpacket mode, where
 * each player runs a game of their own, carries it. The core knows neither. */

#include <stdio.h>
#include <string.h>

#include <features/features_cpu.h>
#include <link/link_net.h>

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#include "netplay.h"
#include "../../configuration.h"
#include "../../msg_hash.h"
#include "../../runloop.h"
#include "../../verbosity.h"

/* A wait looks up this often, to see whether it has gone on for too long */
#define NETPLAY_LINK_WAIT_MS 100

typedef struct
{
   link_net_t *net;
   retro_netpacket_send_t send_packet;
   retro_netpacket_poll_receive_t poll_receive;
   unsigned joined;   /* the consoles last told the user of */
   bool lost;
} netplay_link_state_t;

static netplay_link_state_t netplay_link_st;

/* ---- what link_net asks of the network ----------------------------- */

static void netplay_link_io_send(void *user, const void *buf, size_t len, uint16_t to)
{
   const netplay_link_state_t *st = (const netplay_link_state_t*)user;
   if (st->send_packet)
      st->send_packet(RETRO_NETPACKET_RELIABLE | RETRO_NETPACKET_FLUSH_HINT, buf, len,
            to == LINK_NET_ALL ? RETRO_NETPACKET_BROADCAST : to);
}

static void netplay_link_io_poll(void *user)
{
   const netplay_link_state_t *st = (const netplay_link_state_t*)user;
   if (st->poll_receive)
      st->poll_receive();
   /* what the host passes on between the others goes at once as well */
   if (st->send_packet)
      st->send_packet(RETRO_NETPACKET_FLUSH_HINT, NULL, 0, RETRO_NETPACKET_BROADCAST);
}

static bool netplay_link_io_wait(void *user)
{
   (void)user;
   return netplay_netpacket_wait(NETPLAY_LINK_WAIT_MS);
}

static uint64_t netplay_link_io_usec(void *user)
{
   (void)user;
   return (uint64_t)cpu_features_get_time_usec();
}

/* ---- what netplay asks of a netpacket core ------------------------- */

static void RETRO_CALLCONV netplay_link_start(uint16_t client_id,
      retro_netpacket_send_t send_fn, retro_netpacket_poll_receive_t poll_receive_fn)
{
   netplay_link_state_t *st = &netplay_link_st;
   st->send_packet  = send_fn;
   st->poll_receive = poll_receive_fn;
   st->joined       = 0;
   st->lost         = false;
   if (st->net)
      link_net_start(st->net, client_id);
}

static void RETRO_CALLCONV netplay_link_receive(const void *buf, size_t len, uint16_t client_id)
{
   if (netplay_link_st.net)
      link_net_receive(netplay_link_st.net, buf, len, client_id);
}

static void RETRO_CALLCONV netplay_link_stop(void)
{
   netplay_link_state_t *st = &netplay_link_st;
   st->send_packet  = NULL;
   st->poll_receive = NULL;
   if (st->net)
      link_net_stop(st->net);
}

static void netplay_link_tell(const char *msg)
{
   RARCH_LOG("[Netplay] %s\n", msg);
   runloop_msg_queue_push(msg, strlen(msg), 1, 180, false, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
}

/* Between two frames */
static void RETRO_CALLCONV netplay_link_poll(void)
{
   netplay_link_state_t *st = &netplay_link_st;
   unsigned joined;
   bool lost;

   if (!st->net)
      return;
   joined = link_net_joined(st->net);
   lost   = link_net_gave_up(st->net);
   if (joined != st->joined)
   {
      if (joined)
      {
         char msg[128];
         snprintf(msg, sizeof(msg), msg_hash_to_str(MSG_NETPLAY_LINK_JOINED), joined);
         netplay_link_tell(msg);
         RARCH_LOG("[Netplay] Messages on the link land %u us later than on a cable.\n",
               link_net_delay(st->net));
      }
      st->joined = joined;
   }
   if (lost && !st->lost)
      netplay_link_tell(msg_hash_to_str(MSG_NETPLAY_LINK_LOST));
   st->lost = lost;
   link_net_edge(st->net);
}

static void RETRO_CALLCONV netplay_link_disconnected(uint16_t client_id)
{
   if (netplay_link_st.net)
      link_net_left(netplay_link_st.net, client_id);
}

/* ---- the frontend -------------------------------------------------- */

bool netplay_link_environment(void *data)
{
   netplay_link_state_t *st = &netplay_link_st;

   if (!data)
      return false;
   if (!st->net)
   {
      struct link_net_io io;
      struct retro_netpacket_callback cb;

      if (!config_get_ptr()->bools.netplay_link)
         return false;
      memset(&io, 0, sizeof(io));
      io.user             = st;
      io.link_send        = netplay_link_io_send;
      io.poll             = netplay_link_io_poll;
      io.wait             = netplay_link_io_wait;
      io.usec             = netplay_link_io_usec;
      memset(&cb, 0, sizeof(cb));
      cb.start            = netplay_link_start;
      cb.receive          = netplay_link_receive;
      cb.stop             = netplay_link_stop;
      cb.poll             = netplay_link_poll;
      cb.disconnected     = netplay_link_disconnected;
      cb.protocol_version = "link cable 1";
      if (!(st->net = link_net_new(&io)))
         return false;
      if (     !netplay_driver_ctl(RARCH_NETPLAY_CTL_SET_CORE_PACKET_INTERFACE, &cb)
            || !netplay_driver_ctl(RARCH_NETPLAY_CTL_USE_CORE_PACKET_INTERFACE, NULL))
      {
         RARCH_WARN("[Netplay] The link cable has to be asked for before netplay starts.\n");
         link_net_free(st->net);
         st->net = NULL;
         return false;
      }
      RARCH_LOG("[Netplay] The core's link cable goes over netplay.\n");
   }
   return link_net_environment(st->net, data);
}

bool netplay_link_active(void)
{
   return netplay_link_st.net != NULL;
}

void netplay_link_unload(void)
{
   netplay_link_state_t *st = &netplay_link_st;
   if (!st->net)
      return;
   netplay_driver_ctl(RARCH_NETPLAY_CTL_SET_CORE_PACKET_INTERFACE, NULL);
   link_net_unload(st->net);
   link_net_stop(st->net);
   link_net_free(st->net);
   memset(st, 0, sizeof(*st));
}
