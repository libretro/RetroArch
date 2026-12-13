/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef VFS_SMB_DISCOVERY_H
#define VFS_SMB_DISCOVERY_H

#ifdef HAVE_IFINFO
#include <net/net_ifinfo.h>
#endif

/* Run by the directory-walk worker, like share enumeration. WS-Discovery
 * finds Windows and wsdd-enabled Samba hosts without SMB1 browsing. */
static bool smb_discover_servers(char ***out, unsigned *out_count)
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
   char **hosts;
   char *buf;
   int fd;
   unsigned step, count = 0;
#ifdef HAVE_IFINFO
   net_ifinfo_t interfaces;
#endif
   *out = NULL;
   *out_count = 0;
   if (!network_init())
      return false;
   hosts = (char**)calloc(64, sizeof(*hosts));
   buf = (char*)malloc(8192);
   if (!hosts || !buf)
   {
      free(hosts);
      free(buf);
      return false;
   }
   fd = socket(AF_INET, SOCK_DGRAM, 0);
   if (fd < 0)
   {
      free(hosts);
      free(buf);
      return false;
   }
   memset(&group, 0, sizeof(group));
   group.sin_family = AF_INET;
   group.sin_port = htons(3702);
   inet_pton(AF_INET, "239.255.255.250", &group.sin_addr);
   if (!socket_nonblock(fd))
   {
      socket_close(fd);
      free(hosts);
      free(buf);
      return false;
   }
#ifdef HAVE_IFINFO
   memset(&interfaces, 0, sizeof(interfaces));
   net_ifinfo_new(&interfaces);
#endif
   /* Bounded receive windows, not a clock read or busy polling loop.
    * Two probes tolerate a lost multicast packet. */
   for (step = 0; step < 32 && count < 64; step++)
   {
      struct sockaddr_in peer;
      socklen_t peer_len = sizeof(peer);
      bool rd = true;
      int n;
      char host[64];
      unsigned i;
      if (step == 0 || step == 16)
      {
#ifdef HAVE_IFINFO
         size_t link;
         for (link = 0; link < interfaces.size; link++)
         {
            struct in_addr address;
            if (inet_pton(AF_INET, interfaces.entries[link].host, &address) != 1)
               continue;
            if (setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF,
                     (const char*)&address, sizeof(address)) == 0)
               sendto(fd, probe, sizeof(probe) - 1, 0,
                     (struct sockaddr*)&group, sizeof(group));
         }
         if (!interfaces.size)
#endif
            sendto(fd, probe, sizeof(probe) - 1, 0,
                  (struct sockaddr*)&group, sizeof(group));
      }
      if (!socket_wait(fd, &rd, NULL, 100) || !rd)
         continue;
      n = recvfrom(fd, buf, 8191, 0, (struct sockaddr*)&peer, &peer_len);
      if (n <= 0)
         continue;
      buf[n] = '\0';
      if (!strstr(buf, "ProbeMatches") || !strstr(buf,
               "929714df-5a29-4f41-9753-261d6d493a83")
            || !inet_ntop(AF_INET, &peer.sin_addr, host, sizeof(host)))
         continue;
      for (i = 0; i < count; i++)
         if (!strcmp(hosts[i], host))
            break;
      if (i == count)
      {
         hosts[count] = strdup(host);
         if (!hosts[count])
            break;
         count++;
      }
   }
#ifdef HAVE_IFINFO
   net_ifinfo_free(&interfaces);
#endif
   socket_close(fd);
   free(buf);
   *out = hosts;
   *out_count = count;
   return true;
}
#endif
