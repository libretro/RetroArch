/* Remote RetroPad discovery and liveness. The legacy input sockets never
 * carry control messages. All network fields here are in network order. */
#ifndef INPUT_REMOTE_RETROPAD_LAN_H
#define INPUT_REMOTE_RETROPAD_LAN_H

#include <string.h>
#include <net/net_compat.h>
#include <net/net_socket.h>
#include <retro_timers.h>
#include <retro_inline.h>

#ifndef REMOTE_PAD_LAN_PORT
#define REMOTE_PAD_LAN_PORT 55399
#endif
#define REMOTE_PAD_LAN_PLAYERS 16
#define REMOTE_PAD_LAN_QUERY 0x52505131u /* RPQ1 */
#define REMOTE_PAD_LAN_REPLY 0x52504131u /* RPA1 */

/* An opt-in heartbeat uses the otherwise zero query payload. Older
 * receivers ignore it and still return the usual player list. */
#define REMOTE_PAD_LAN_LAYOUT 0x52504132u /* RPA2 */
#define REMOTE_PAD_LAYOUT_SIZE ((REMOTE_PAD_LAN_PLAYERS - 1) * 2)

/* Named discovery uses a base port, a bitmap of visible players and
 * 28 bytes of display text. No address is taken from the payload. */
#define REMOTE_PAD_LAN_NAMED 0x52504e31u /* RPN1 */
#include "remote_retropad.h"

/* Equal sized request and response. Zero means no listener for that
 * player. The peer address always comes from recvfrom, never the payload. */
struct remote_pad_packet
{
   uint32_t magic;
   uint32_t ticket;
   uint16_t port[REMOTE_PAD_LAN_PLAYERS];
};

static INLINE void remote_pad_pack_name(struct remote_pad_packet *packet,
      const char *name)
{
   unsigned i, mask = 0, base = 0;
   if (!*name || !remote_pad_name_valid(name))
      return;
   for (i = 0; i < REMOTE_PAD_LAN_PLAYERS; i++)
      if (packet->port[i])
      {
         unsigned port = ntohs(packet->port[i]);
         if (port <= i || (base && port != base + i))
            return;
         base = port - i;
         mask |= 1u << i;
      }
   if (!mask)
      return;
   packet->magic = htonl(REMOTE_PAD_LAN_NAMED);
   packet->port[0] = htons(base);
   packet->port[1] = htons(mask);
   memset(packet->port + 2, 0, REMOTE_PAD_NAME_SIZE);
   memcpy(packet->port + 2, name, strlen(name));
}

static INLINE bool remote_pad_unpack_name(struct remote_pad_packet *packet, char *name)
{
   unsigned i, base = ntohs(packet->port[0]), mask = ntohs(packet->port[1]);
   if (!base || !mask || !remote_pad_name_valid((const char*)(packet->port + 2)))
      return false;
   memcpy(name, packet->port + 2, REMOTE_PAD_NAME_SIZE);
   for (i = 0; i < REMOTE_PAD_LAN_PLAYERS; i++)
   {
      if ((mask & (1u << i)) && base + i > 65535)
         return false;
      packet->port[i] = mask & (1u << i) ? htons(base + i) : 0;
   }
   packet->magic = htonl(REMOTE_PAD_LAN_REPLY);
   return true;
}

struct remote_pad_link
{
   int fd;
   uint32_t ticket;
   retro_time_t next;
   retro_time_t last;
   retro_time_t poll;
   bool connected;
   uint16_t layout_port;
   bool layout_pending;
   char layout[REMOTE_PAD_LAYOUT_SIZE];
};

static int remote_pad_lan_socket(bool listener)
{
   struct sockaddr_in addr;
   int fd = socket_create("retropad-lan", SOCKET_DOMAIN_INET,
         SOCKET_TYPE_DATAGRAM, SOCKET_PROTOCOL_UDP);
   if (fd < 0)
      return -1;
   memset(&addr, 0, sizeof(addr));
   addr.sin_family = AF_INET;
   addr.sin_port = listener ? htons(REMOTE_PAD_LAN_PORT) : 0;
   if (socket_nonblock(fd) && bind(fd, (struct sockaddr*)&addr, sizeof(addr)) == 0)
      return fd;
   socket_close(fd);
   return -1;
}

static INLINE bool remote_pad_query(struct remote_pad_link *link,
      uint32_t address, retro_time_t now)
{
   struct sockaddr_in to;
   struct remote_pad_packet packet;
   memset(&to, 0, sizeof(to));
   to.sin_family = AF_INET;
   to.sin_port = htons(REMOTE_PAD_LAN_PORT);
   to.sin_addr.s_addr = address;
   memset(&packet, 0, sizeof(packet));
   link->ticket = htonl((uint32_t)now);
   packet.magic = htonl(REMOTE_PAD_LAN_QUERY);
   packet.ticket = link->ticket;
   if (address == htonl(0xffffffffu))
      memcpy(packet.port, "NAME", 4);
   else if (link->layout_port)
   {
      packet.port[0] = link->layout_port;
      memcpy(packet.port + 1, "PAD1", 4);
   }
   return sendto(link->fd, (const char*)&packet, sizeof(packet), 0,
         (struct sockaddr*)&to, sizeof(to)) == sizeof(packet);
}

/* Read one extra byte so truncated oversized datagrams cannot match. */
static bool remote_pad_read(int fd, struct sockaddr_in *from,
      struct remote_pad_packet *packet)
{
   socklen_t len = sizeof(*from);
   unsigned char bytes[sizeof(*packet) + 1];
   ssize_t got = recvfrom(fd, (char*)bytes, sizeof(bytes), 0,
         (struct sockaddr*)from, &len);
   if (got < 0)
      return false;
   if (got == (ssize_t)sizeof(*packet))
      memcpy(packet, bytes, sizeof(*packet));
   else
      memset(packet, 0, sizeof(*packet));
   return true;
}

static INLINE bool remote_pad_reply_matches(const struct remote_pad_link *link,
      const struct sockaddr_in *from, const struct remote_pad_packet *packet)
{
   return packet->magic == htonl(REMOTE_PAD_LAN_REPLY)
      && packet->ticket == link->ticket
      && from->sin_port == htons(REMOTE_PAD_LAN_PORT)
      && from->sin_addr.s_addr && (ntohl(from->sin_addr.s_addr) >> 24) < 224;
}

/* Return +1 on acknowledgement, -1 on timeout, zero while unchanged.
 * Missing control support must never stop legacy input. */
static INLINE int remote_pad_heartbeat(struct remote_pad_link *link,
      const struct sockaddr_in *target, retro_time_t now)
{
   unsigned i, n;
   struct sockaddr_in from;
   struct remote_pad_packet packet;
   bool was_connected = link->connected;
   if (link->fd < 0 || now < link->poll)
      return 0;
   link->poll = now + 50000;
   for (n = 0; n < 4 && remote_pad_read(link->fd, &from, &packet); n++)
   {
      bool layout = packet.magic == htonl(REMOTE_PAD_LAN_LAYOUT);
      if (layout)
      {
         if (!link->layout_port || packet.port[0] != target->sin_port
               || !memchr(packet.port + 1, 0, sizeof(link->layout)))
            continue;
         packet.magic = htonl(REMOTE_PAD_LAN_REPLY);
      }
      if (!remote_pad_reply_matches(link, &from, &packet)
            || from.sin_addr.s_addr != target->sin_addr.s_addr)
         continue;
      for (i = 0; i < REMOTE_PAD_LAN_PLAYERS; i++)
         if (packet.port[i] == target->sin_port)
         {
            if (link->layout_port)
            {
               const char *name = layout ? (const char*)(packet.port + 1) : "";
               if (strcmp(link->layout, name))
               {
                  memcpy(link->layout, name, strlen(name) + 1);
                  link->layout_pending = true;
               }
            }
            link->last = now;
            link->connected = true;
            break;
         }
   }
   if (link->connected && now - link->last >= 3500000)
      link->connected = false;
   if (now >= link->next)
   {
      remote_pad_query(link, target->sin_addr.s_addr, now);
      link->next = now + 1000000;
   }
   return (int)link->connected - (int)was_connected;
}
#endif
