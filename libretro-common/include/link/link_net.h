/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (link_net.h).
 * ---------------------------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge,
 * to any person obtaining a copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

/* The frontend side of the link interface (RETRO_ENVIRONMENT_GET_LINK_INTERFACE)
 * for one console whose peers run on other machines: link_bus.h joins the
 * consoles of one process, this joins those of a network session.
 *
 * Player 0 hosts. Ports of the same number and protocol are one bus, in the
 * order of the players' numbers. Every console keeps running only as far as
 * the others have promised to send nothing, so what a core sees on its link
 * is what it would see beside them, whatever the network does: a slow
 * network makes the consoles wait. On protocols that carry whole packets
 * every message also takes a little longer to land, as the network does,
 * which lets the consoles wait less; the host measures how much.
 *
 * A player who joins or leaves pulls the cable of everyone for a frame.
 * There are no save states while consoles are joined.
 *
 * It takes a reliable, ordered path between every two players on which what
 * the host sends reaches a player before anything others send in answer to
 * it; one relayed by the host is. Everything runs on the thread that runs
 * the core. Nothing is allocated but as a session's players change. */

#ifndef __LIBRETRO_SDK_LINK_NET_H
#define __LIBRETRO_SDK_LINK_NET_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <libretro.h>

RETRO_BEGIN_DECLS

#define LINK_NET_ALL 0xFFFF

typedef struct link_net link_net_t;

struct link_net_io
{
   void *user;
   /* To player to, or LINK_NET_ALL. At once, without waiting for more. */
   void (*link_send)(void *user, const void *buf, size_t len, uint16_t to);
   /* Hands link_net_receive all that has arrived, without waiting. */
   void (*poll)(void *user);
   /* Returns once something may have arrived, or after a while; false when
    * the session is over. */
   bool (*wait)(void *user);
   uint64_t (*usec)(void *user);
};

link_net_t *link_net_new(const struct link_net_io *io);
void link_net_free(link_net_t *n);

/* RETRO_ENVIRONMENT_GET_LINK_INTERFACE: the functions handed out act on
 * the one link_net last asked, so a process has one. */
bool link_net_environment(link_net_t *n, void *data);

/* The session: this console is player self, 0 the host. */
void link_net_start(link_net_t *n, uint16_t self);
void link_net_stop(link_net_t *n);
void link_net_receive(link_net_t *n, const void *buf, size_t len, uint16_t from);
/* Host: a player is gone. */
void link_net_left(link_net_t *n, uint16_t player);
/* Before every retro_run while the session lasts. */
void link_net_edge(link_net_t *n);
/* After retro_unload_game: the ports the core left attached go. */
void link_net_unload(link_net_t *n);

/* The consoles joined, this one included; 0 for none. */
unsigned link_net_joined(const link_net_t *n);
/* What a message takes longer to land, in microseconds, where it does. */
unsigned link_net_delay(const link_net_t *n);
/* Another console said nothing for so long that the link was given up. */
bool link_net_gave_up(const link_net_t *n);

RETRO_END_DECLS

#endif
