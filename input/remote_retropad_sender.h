#ifndef INPUT_REMOTE_RETROPAD_SENDER_H
#define INPUT_REMOTE_RETROPAD_SENDER_H

#include <string.h>
#include <libretro.h>
#include <net/net_compat.h>
#include <net/net_socket.h>
#include "remote_retropad.h"

struct remote_pad_sender
{
   struct sockaddr_in target;
   int fd;
   uint16_t buttons;
   int16_t axes[4];
   uint8_t age[20];
};

/* Numeric addresses only. Never block the frontend on DNS. */
static bool remote_pad_parse(struct sockaddr_in *target, const char *address)
{
   uint32_t ip = 0;
   unsigned i, port = 55400;
   if (!address)
      return false;
   for (i = 0; i < 4; i++)
   {
      unsigned part = 0;
      if (*address < '0' || *address > '9')
         return false;
      do
      {
         part = part * 10 + (*address++ - '0');
         if (part > 255)
            return false;
      } while (*address >= '0' && *address <= '9');
      ip = (ip << 8) | part;
      if (i < 3 && *address++ != '.')
         return false;
   }
   if (*address == ':')
   {
      address++;
      port = 0;
      while (*address >= '0' && *address <= '9')
      {
         port = port * 10 + (*address++ - '0');
         if (port > 65535)
            return false;
      }
   }
   if (*address || !port || !ip || (ip >> 24) >= 224 || !network_init())
      return false;

   memset(target, 0, sizeof(*target));
   target->sin_family      = AF_INET;
   target->sin_addr.s_addr = htonl(ip);
   target->sin_port        = htons(port);
   return true;
}

static bool remote_pad_open(struct remote_pad_sender *pad, const char *address)
{
   memset(pad, 0, sizeof(*pad));
   if (!remote_pad_parse(&pad->target, address))
      return false;
   memset(pad->age, REMOTE_PAD_SETTLED, sizeof(pad->age));
   pad->fd = socket_create("retropad", SOCKET_DOMAIN_INET,
         SOCKET_TYPE_DATAGRAM, SOCKET_PROTOCOL_UDP);
   if (pad->fd < 0)
      return false;
   if (socket_nonblock(pad->fd))
      return true;
   socket_close(pad->fd);
   return false;
}

static bool remote_pad_send(struct remote_pad_sender *pad,
      uint16_t buttons, const int16_t *axes)
{
   unsigned i;
   uint16_t changed = pad->buttons ^ buttons;
   bool ok = true;

   for (i = 0; i < 20; i++)
   {
      struct remote_message msg;
      bool digital = i < 16;
      if (digital ? (changed & (1u << i)) : (axes[i-16] != pad->axes[i-16]))
         pad->age[i] = 0;
      else if (!remote_pad_repeat(&pad->age[i]))
         continue;

      memset(&msg, 0, sizeof(msg));
      msg.device = digital ? RETRO_DEVICE_JOYPAD : RETRO_DEVICE_ANALOG;
      msg.index  = digital ? 0 : (i - 16) / 2;
      msg.id     = digital ? i : (i & 1);
      msg.state  = digital ? ((buttons >> i) & 1) : (uint16_t)axes[i-16];
      if (sendto(pad->fd, (const char*)&msg, sizeof(msg), 0,
               (struct sockaddr*)&pad->target, sizeof(pad->target)) != sizeof(msg))
         ok = false;
   }
   pad->buttons = buttons;
   memcpy(pad->axes, axes, sizeof(pad->axes));
   return ok;
}

static void remote_pad_close(struct remote_pad_sender *pad)
{
   unsigned i;
   static const int16_t zero[4] = {0};
   /* Include recently released controls whose repeats are still pending. */
   for (i = 0; i < 20; i++)
      if (pad->age[i] < REMOTE_PAD_SETTLED)
         pad->age[i] = 4;
   remote_pad_send(pad, 0, zero);
   socket_close(pad->fd);
}

#endif
