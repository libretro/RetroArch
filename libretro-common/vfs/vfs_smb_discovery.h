/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef VFS_SMB_DISCOVERY_H
#define VFS_SMB_DISCOVERY_H
#ifdef HAVE_IFINFO
#include <net/net_ifinfo.h>
#endif

struct smb_discovery
{
   char *buf;
   uint64_t started;
   unsigned count;
   int fd, local_fd;
   bool sent, repeated;
   char hosts[64][16];
#ifdef HAVE_IFINFO
   net_ifinfo_t interfaces;
#endif
};

void smb_discovery_free(struct smb_discovery *d)
{
   if (!d) return;
   if (d->fd >= 0) socket_close(d->fd);
   if (d->local_fd >= 0) socket_close(d->local_fd);
#ifdef HAVE_IFINFO
   net_ifinfo_free(&d->interfaces);
#endif
   free(d->buf);
   free(d);
}

struct smb_discovery *smb_discovery_new(void)
{
   struct smb_discovery *d;
   if (!network_init()) return NULL;
   d = (struct smb_discovery*)calloc(1, sizeof(*d));
   if (!d) return NULL;
   d->local_fd = -1;
   d->fd = socket(AF_INET, SOCK_DGRAM, 0);
   d->buf = (char*)malloc(8192);
   if (d->fd < 0 || !d->buf || !socket_nonblock(d->fd))
   {
      smb_discovery_free(d);
      return NULL;
   }
#ifdef HAVE_IFINFO
   net_ifinfo_new(&d->interfaces);
#endif
   /* A local SMB server need not advertise itself through WSD. Probe
    * loopback without waiting, then finish the connect in poll(). */
   d->local_fd = socket(AF_INET, SOCK_STREAM, 0);
   if (d->local_fd >= 0)
   {
      struct sockaddr_in local;
      memset(&local, 0, sizeof(local));
      local.sin_family = AF_INET;
      local.sin_port = htons(445);
      inet_pton(AF_INET, "127.0.0.1", &local.sin_addr);
      if (socket_nonblock(d->local_fd))
         connect(d->local_fd, (struct sockaddr*)&local, sizeof(local));
      else
      {
         socket_close(d->local_fd);
         d->local_fd = -1;
      }
   }
   return d;
}

/* No waits and at most eight received datagrams per invocation. The caller
 * supplies time and schedules the next poll; this works without threads. */
bool smb_discovery_poll(struct smb_discovery *d, uint64_t now)
{
   static const char probe[] =
      "<s:Envelope xmlns:s=\"http://www.w3.org/2003/05/soap-envelope\" "
      "xmlns:a=\"http://schemas.xmlsoap.org/ws/2004/08/addressing\" "
      "xmlns:d=\"http://schemas.xmlsoap.org/ws/2005/04/discovery\" "
      "xmlns:p=\"http://schemas.microsoft.com/windows/pub/2005/07\">"
      "<s:Header><a:Action>http://schemas.xmlsoap.org/ws/2005/04/discovery/Probe</a:Action>"
      "<a:MessageID>urn:uuid:929714df-5a29-4f41-9753-261d6d493a83</a:MessageID>"
      "<a:ReplyTo><a:Address>http://schemas.xmlsoap.org/ws/2004/08/addressing/role/anonymous"
      "</a:Address></a:ReplyTo><a:To>urn:schemas-xmlsoap-org:ws:2005:04:discovery</a:To>"
      "</s:Header><s:Body><d:Probe><d:Types>p:Computer</d:Types></d:Probe></s:Body></s:Envelope>";
   struct sockaddr_in group;
   unsigned packet;
   uint64_t elapsed = d->sent ? now - d->started : 0;
   if (!d->sent || (!d->repeated && elapsed >= 1600000))
   {
      memset(&group, 0, sizeof(group));
      group.sin_family = AF_INET;
      group.sin_port = htons(3702);
      inet_pton(AF_INET, "239.255.255.250", &group.sin_addr);
#if defined(HAVE_IFINFO) && defined(IP_MULTICAST_IF)
      /* Per interface where the stack can pick one (not libctru) */
      {
         size_t link;
         for (link = 0; link < d->interfaces.size; link++)
         {
            struct in_addr address;
            if (inet_pton(AF_INET, d->interfaces.entries[link].host, &address) != 1)
               continue;
            if (setsockopt(d->fd, IPPROTO_IP, IP_MULTICAST_IF,
                     (const char*)&address, sizeof(address)) == 0)
               sendto(d->fd, probe, sizeof(probe) - 1, 0,
                     (struct sockaddr*)&group, sizeof(group));
         }
      }
      if (!d->interfaces.size)
#endif
         sendto(d->fd, probe, sizeof(probe) - 1, 0,
               (struct sockaddr*)&group, sizeof(group));
      if (d->sent) d->repeated = true;
      else d->started = now;
      d->sent = true;
   }
   if (d->local_fd >= 0)
   {
      bool wr = true;
      bool valid = socket_wait(d->local_fd, NULL, &wr, 0);
      if (!valid || wr || elapsed >= 3200000)
      {
         int error = -1;
         socklen_t len = sizeof(error);
         if (valid && wr && getsockopt(d->local_fd, SOL_SOCKET, SO_ERROR,
                  (char*)&error, &len) == 0 && !error && d->count < 64)
            strlcpy_lit(d->hosts[d->count++], "127.0.0.1", sizeof(d->hosts[0]));
         socket_close(d->local_fd);
         d->local_fd = -1;
      }
   }
   for (packet = 0; packet < 8 && d->count < 64; packet++)
   {
      struct sockaddr_in peer;
      socklen_t peer_len = sizeof(peer);
      char host[16];
      unsigned i;
      int n = recvfrom(d->fd, d->buf, 8191, 0,
            (struct sockaddr*)&peer, &peer_len);
      if (n <= 0) break;
      d->buf[n] = '\0';
      if (!strstr(d->buf, "ProbeMatches") || !strstr(d->buf,
               "929714df-5a29-4f41-9753-261d6d493a83")
            || !inet_ntop(AF_INET, &peer.sin_addr, host, sizeof(host)))
         continue;
      for (i = 0; i < d->count; i++)
         if (!strcmp(d->hosts[i], host)) break;
      if (i == d->count)
         strlcpy(d->hosts[d->count++], host, sizeof(d->hosts[0]));
   }
   return elapsed >= 3200000 || d->count == 64;
}

unsigned smb_discovery_count(const struct smb_discovery *d)
{
   return d->count;
}

const char *smb_discovery_host(const struct smb_discovery *d, unsigned i)
{
   return i < d->count ? d->hosts[i] : NULL;
}

/* Synchronous VFS callers retain the opendir contract. Interactive menus
 * use the incremental API above instead of entering this wait. */
static bool smb_discover_servers(char ***out, unsigned *out_count)
{
   struct smb_discovery *d = smb_discovery_new();
   unsigned step, i;
   char **hosts;
   *out = NULL;
   *out_count = 0;
   if (!d) return false;
   for (step = 0; !smb_discovery_poll(d, (uint64_t)step * 100000); step++)
   {
      bool rd = true;
      socket_wait(d->fd, &rd, NULL, 100);
   }
   hosts = (char**)calloc(d->count ? d->count : 1, sizeof(*hosts));
   if (!hosts) { smb_discovery_free(d); return false; }
   for (i = 0; i < d->count; i++)
      if (!(hosts[i] = strdup(d->hosts[i]))) break;
   *out = hosts;
   *out_count = i;
   smb_discovery_free(d);
   return true;
}
#endif
