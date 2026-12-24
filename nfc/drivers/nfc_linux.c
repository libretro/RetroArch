/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2026 - The RetroArch team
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

/* A reader on the Linux NFC stack: the "nfc" generic netlink family to
 * find an adapter and poll for tags, an AF_NFC raw socket to talk to
 * one. Any adapter with a kernel driver works; neard is neither needed
 * nor started. Bringing an adapter up takes CAP_NET_ADMIN. */

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <linux/netlink.h>
#include <linux/genetlink.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "../nfc_reader.h"
#include "../../verbosity.h"

#ifndef AF_NFC
#define AF_NFC 39
#endif
#ifndef SOL_NETLINK
#define SOL_NETLINK 270
#endif

/* include/uapi/linux/nfc.h */
#define NFC_LINUX_CMD_GET_DEVICE        1
#define NFC_LINUX_CMD_DEV_UP            2
#define NFC_LINUX_CMD_DEV_DOWN          3
#define NFC_LINUX_CMD_START_POLL        6
#define NFC_LINUX_CMD_STOP_POLL         7
#define NFC_LINUX_CMD_GET_TARGET        8
#define NFC_LINUX_EVENT_TARGETS_FOUND   9
#define NFC_LINUX_EVENT_DEVICE_REMOVED  11
#define NFC_LINUX_ATTR_DEVICE_INDEX     1
#define NFC_LINUX_ATTR_PROTOCOLS        3
#define NFC_LINUX_ATTR_TARGET_INDEX     4
#define NFC_LINUX_ATTR_TARGET_SEL_RES   6
#define NFC_LINUX_ATTR_TARGET_NFCID1    7
#define NFC_LINUX_ATTR_IM_PROTOCOLS     13
#define NFC_LINUX_ATTR_MAX              16
/* Type 2 tags are polled for and connected to as NFC_PROTO_MIFARE,
 * Type 1 tags as NFC_PROTO_JEWEL */
#define NFC_LINUX_PROTO_JEWEL           1
#define NFC_LINUX_PROTO_MIFARE          2
#define NFC_LINUX_SOCKPROTO_RAW         0

/* Bounds of the waits, each by the wait itself */
#define NFC_LINUX_REPLY_MS   500   /* a netlink reply */
#define NFC_LINUX_DETECT_MS  1000  /* a tag in the field to be reported */
#define NFC_LINUX_TAG_MS     1000  /* a tag's answer */
#define NFC_LINUX_IDLE_MS    500   /* between two looks */
#define NFC_LINUX_WAKEUPS    16    /* messages read within one wait */
/* A lone command can meet the driver's own polling and fail at once */
#define NFC_LINUX_TAG_TRIES  4

#define NFC_LINUX_NLA_ALIGN(len) (((len) + 3) & ~3)

struct nfc_linux_sockaddr
{
   unsigned short family;
   uint32_t dev_idx;
   uint32_t target_idx;
   uint32_t protocol;
};

typedef struct nfc_linux_attrs
{
   const uint8_t *data[NFC_LINUX_ATTR_MAX];
   int len[NFC_LINUX_ATTR_MAX];
} nfc_linux_attrs_t;

typedef struct nfc_linux
{
   uint32_t seq;
   uint32_t dev_idx;
   uint32_t target_idx;
   uint32_t protocols;      /* the adapter's, a bit each */
   uint32_t protocol;       /* the target's */
   int wake_fd[2];
   int nl_fd;               /* -1 with no adapter in use */
   int tag_fd;              /* -1 with no tag connected */
   int family;
   unsigned uid_len;
   uint8_t uid[10];
   bool up;
   bool refused;            /* said once */
   /* MIFARE Classic commands take the key in the command itself, as the
    * Joy-Con driver's do, not after an authentication of their own */
   bool inline_key;
} nfc_linux_t;

/* 1 once @fd can be read, 0 after @timeout_ms, -1 if woken. @fd may be
 * -1 to wait for the wake alone. */
static int nfc_linux_wait(nfc_linux_t *nl, int fd, int timeout_ms)
{
   struct pollfd fds[2];
   fds[0].fd      = nl->wake_fd[0];
   fds[0].events  = POLLIN;
   fds[0].revents = 0;
   fds[1].fd      = fd;
   fds[1].events  = POLLIN;
   fds[1].revents = 0;
   if (poll(fds, fd >= 0 ? 2 : 1, timeout_ms) <= 0)
      return 0;
   if (fds[0].revents)
   {
      char drain[16];
      while (read(nl->wake_fd[0], drain, sizeof(drain)) > 0);
      return -1;
   }
   return 1;
}

static size_t nfc_linux_put_attr(uint8_t *buf, size_t at, unsigned type,
      const void *data, size_t len)
{
   struct nlattr attr;
   attr.nla_type = (unsigned short)type;
   attr.nla_len  = (unsigned short)(sizeof(attr) + len);
   memcpy(buf + at, &attr, sizeof(attr));
   memcpy(buf + at + sizeof(attr), data, len);
   return at + NFC_LINUX_NLA_ALIGN(sizeof(attr) + len);
}

/* The attributes of the message at @msg, of @len bytes received. False
 * if it is cut short or no generic netlink message. */
static bool nfc_linux_attrs(const uint8_t *msg, int len,
      struct nlmsghdr *hdr, unsigned *cmd, nfc_linux_attrs_t *attrs)
{
   struct genlmsghdr genl;
   size_t at  = NLMSG_HDRLEN + GENL_HDRLEN;
   size_t end;

   memset(attrs, 0, sizeof(*attrs));
   *cmd = 0;
   if (len < (int)NLMSG_HDRLEN)
      return false;
   memcpy(hdr, msg, sizeof(*hdr));
   if (hdr->nlmsg_len < NLMSG_HDRLEN || hdr->nlmsg_len > (uint32_t)len)
      return false;
   if (hdr->nlmsg_type == NLMSG_ERROR || hdr->nlmsg_type == NLMSG_DONE)
      return true;
   end = hdr->nlmsg_len;
   if (end < at)
      return false;
   memcpy(&genl, msg + NLMSG_HDRLEN, sizeof(genl));
   *cmd = genl.cmd;

   while (at + sizeof(struct nlattr) <= end)
   {
      struct nlattr attr;
      unsigned type;
      memcpy(&attr, msg + at, sizeof(attr));
      if (attr.nla_len < sizeof(attr) || at + attr.nla_len > end)
         break;
      type = attr.nla_type & NLA_TYPE_MASK;
      if (type < NFC_LINUX_ATTR_MAX)
      {
         attrs->data[type] = msg + at + sizeof(attr);
         attrs->len[type]  = (int)(attr.nla_len - sizeof(attr));
      }
      at += NFC_LINUX_NLA_ALIGN(attr.nla_len);
   }
   return true;
}

/* Sends one request of the family, with the device and one more u32
 * attribute where @attr is not 0. */
static bool nfc_linux_send(nfc_linux_t *nl, unsigned cmd, unsigned flags,
      bool device, unsigned attr, uint32_t value)
{
   uint8_t buf[64];
   struct nlmsghdr hdr;
   struct genlmsghdr genl;
   size_t at = NLMSG_HDRLEN + GENL_HDRLEN;

   memset(buf, 0, sizeof(buf));
   if (device)
      at = nfc_linux_put_attr(buf, at, NFC_LINUX_ATTR_DEVICE_INDEX,
            &nl->dev_idx, sizeof(nl->dev_idx));
   if (attr)
      at = nfc_linux_put_attr(buf, at, attr, &value, sizeof(value));
   memset(&hdr, 0, sizeof(hdr));
   hdr.nlmsg_len   = (uint32_t)at;
   hdr.nlmsg_type  = (unsigned short)nl->family;
   hdr.nlmsg_flags = (unsigned short)(NLM_F_REQUEST | flags);
   hdr.nlmsg_seq   = ++nl->seq;
   memset(&genl, 0, sizeof(genl));
   genl.cmd        = (unsigned char)cmd;
   genl.version    = 1;
   memcpy(buf, &hdr, sizeof(hdr));
   memcpy(buf + NLMSG_HDRLEN, &genl, sizeof(genl));
   return send(nl->nl_fd, buf, at, 0) == (ssize_t)at;
}

/* The kernel's answer to the request last sent with NLM_F_ACK: 0, or
 * the errno it refused it with; EIO if none came, -1 if woken. */
static int nfc_linux_ack(nfc_linux_t *nl)
{
   uint8_t buf[512];
   unsigned wakeups;

   for (wakeups = 0; wakeups < NFC_LINUX_WAKEUPS; wakeups++)
   {
      struct nlmsghdr hdr;
      nfc_linux_attrs_t attrs;
      unsigned cmd;
      int len;
      int waited = nfc_linux_wait(nl, nl->nl_fd, NFC_LINUX_REPLY_MS);
      if (waited < 0)
         return -1;
      if (!waited)
         break;
      len = (int)recv(nl->nl_fd, buf, sizeof(buf), MSG_DONTWAIT);
      if (     nfc_linux_attrs(buf, len, &hdr, &cmd, &attrs)
            && hdr.nlmsg_type == NLMSG_ERROR
            && hdr.nlmsg_seq  == nl->seq
            && len >= (int)(NLMSG_HDRLEN + sizeof(int)))
      {
         int error;
         memcpy(&error, buf + NLMSG_HDRLEN, sizeof(error));
         return -error;
      }
   }
   return EIO;
}

static void nfc_linux_disconnect(void *data)
{
   nfc_linux_t *nl = (nfc_linux_t*)data;
   if (nl->tag_fd >= 0)
      close(nl->tag_fd);
   nl->tag_fd = -1;
}

/* Field off: what makes the next poll report a tag still there */
static void nfc_linux_down(nfc_linux_t *nl)
{
   nfc_linux_disconnect(nl);
   if (nl->nl_fd < 0 || !nl->up)
      return;
   nfc_linux_send(nl, NFC_LINUX_CMD_STOP_POLL, 0, true, 0, 0);
   nfc_linux_send(nl, NFC_LINUX_CMD_DEV_DOWN, 0, true, 0, 0);
   nl->up = false;
}

static void nfc_linux_forget(nfc_linux_t *nl)
{
   nfc_linux_down(nl);
   if (nl->nl_fd >= 0)
      close(nl->nl_fd);
   nl->nl_fd = -1;
}

/* Resolves the family and its event group, and picks the first adapter */
static bool nfc_linux_adapter(nfc_linux_t *nl)
{
   uint8_t buf[2048];
   struct nlmsghdr hdr;
   struct genlmsghdr genl;
   nfc_linux_attrs_t attrs;
   unsigned cmd, wakeups;
   int len;
   int group  = -1;
   bool found = false;
#ifdef NETLINK_NO_ENOBUFS
   int one    = 1;
#endif
   size_t at  = NLMSG_HDRLEN + GENL_HDRLEN;

   if (nl->nl_fd >= 0)
      return true;
   if ((nl->nl_fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC,
               NETLINK_GENERIC)) < 0)
      return false;
#ifdef NETLINK_NO_ENOBUFS
   /* Events missed under load are made up for by the next look */
   setsockopt(nl->nl_fd, SOL_NETLINK, NETLINK_NO_ENOBUFS, &one, sizeof(one));
#endif

   memset(buf, 0, 64);
   at = nfc_linux_put_attr(buf, at, CTRL_ATTR_FAMILY_NAME, "nfc", 4);
   memset(&hdr, 0, sizeof(hdr));
   hdr.nlmsg_len   = (uint32_t)at;
   hdr.nlmsg_type  = GENL_ID_CTRL;
   hdr.nlmsg_flags = NLM_F_REQUEST;
   hdr.nlmsg_seq   = ++nl->seq;
   memset(&genl, 0, sizeof(genl));
   genl.cmd        = CTRL_CMD_GETFAMILY;
   genl.version    = 1;
   memcpy(buf, &hdr, sizeof(hdr));
   memcpy(buf + NLMSG_HDRLEN, &genl, sizeof(genl));
   if (     send(nl->nl_fd, buf, at, 0) != (ssize_t)at
         || nfc_linux_wait(nl, nl->nl_fd, NFC_LINUX_REPLY_MS) <= 0)
      goto fail;
   len = (int)recv(nl->nl_fd, buf, sizeof(buf), MSG_DONTWAIT);
   if (     !nfc_linux_attrs(buf, len, &hdr, &cmd, &attrs)
         || hdr.nlmsg_type != GENL_ID_CTRL
         || attrs.len[CTRL_ATTR_FAMILY_ID] < 2)
      goto fail;
   {
      unsigned short id;
      memcpy(&id, attrs.data[CTRL_ATTR_FAMILY_ID], sizeof(id));
      nl->family = id;
   }

   /* CTRL_ATTR_MCAST_GROUPS nests one attribute per group, each nesting
    * its name and id */
   if (attrs.data[CTRL_ATTR_MCAST_GROUPS])
   {
      const uint8_t *groups = attrs.data[CTRL_ATTR_MCAST_GROUPS];
      size_t groups_len     = (size_t)attrs.len[CTRL_ATTR_MCAST_GROUPS];
      size_t g              = 0;
      while (g + sizeof(struct nlattr) <= groups_len)
      {
         struct nlattr outer;
         size_t i, end;
         const char *name = NULL;
         int id           = -1;
         memcpy(&outer, groups + g, sizeof(outer));
         if (outer.nla_len < sizeof(outer) || g + outer.nla_len > groups_len)
            break;
         i   = g + sizeof(outer);
         end = g + outer.nla_len;
         while (i + sizeof(struct nlattr) <= end)
         {
            struct nlattr inner;
            memcpy(&inner, groups + i, sizeof(inner));
            if (inner.nla_len < sizeof(inner) || i + inner.nla_len > end)
               break;
            if (     inner.nla_type == CTRL_ATTR_MCAST_GRP_NAME
                  && inner.nla_len  == sizeof(inner) + sizeof("events"))
               name = (const char*)groups + i + sizeof(inner);
            else if (inner.nla_type == CTRL_ATTR_MCAST_GRP_ID
                  && inner.nla_len  >= sizeof(inner) + sizeof(id))
               memcpy(&id, groups + i + sizeof(inner), sizeof(id));
            i += NFC_LINUX_NLA_ALIGN(inner.nla_len);
         }
         if (name && !memcmp(name, "events", sizeof("events")))
            group = id;
         g += NFC_LINUX_NLA_ALIGN(outer.nla_len);
      }
   }
   if (     group < 0
         || setsockopt(nl->nl_fd, SOL_NETLINK, NETLINK_ADD_MEMBERSHIP,
               &group, sizeof(group)) < 0)
      goto fail;

   if (!nfc_linux_send(nl, NFC_LINUX_CMD_GET_DEVICE, NLM_F_DUMP, false, 0, 0))
      goto fail;
   for (wakeups = 0; wakeups < NFC_LINUX_WAKEUPS; wakeups++)
   {
      if (nfc_linux_wait(nl, nl->nl_fd, NFC_LINUX_REPLY_MS) <= 0)
         break;
      len = (int)recv(nl->nl_fd, buf, sizeof(buf), MSG_DONTWAIT);
      if (     !nfc_linux_attrs(buf, len, &hdr, &cmd, &attrs)
            || hdr.nlmsg_type == NLMSG_DONE
            || hdr.nlmsg_type == NLMSG_ERROR)
         break;
      if (     !found
            && hdr.nlmsg_seq == nl->seq
            && attrs.len[NFC_LINUX_ATTR_DEVICE_INDEX] >= 4)
      {
         memcpy(&nl->dev_idx, attrs.data[NFC_LINUX_ATTR_DEVICE_INDEX], 4);
         nl->protocols = 0;
         if (attrs.len[NFC_LINUX_ATTR_PROTOCOLS] >= 4)
            memcpy(&nl->protocols, attrs.data[NFC_LINUX_ATTR_PROTOCOLS], 4);
         found = true;
      }
   }
   if (found)
   {
      char path[64];
      char driver[128];
      ssize_t driver_len;
      snprintf(path, sizeof(path), "/sys/class/nfc/nfc%u/device/driver",
            (unsigned)nl->dev_idx);
      driver_len = readlink(path, driver, sizeof(driver) - 1);
      if (driver_len < 0)
         driver_len = 0;
      driver[driver_len] = '\0';
      nl->inline_key     = strstr(driver, "nintendo")
            || strstr(driver, "joycon");
      RARCH_LOG("[NFC] Using adapter nfc%u.\n", (unsigned)nl->dev_idx);
      return true;
   }

fail:
   close(nl->nl_fd);
   nl->nl_fd = -1;
   return false;
}

/* The first target the adapter holds: its index, protocol, UID and SAK */
static bool nfc_linux_target(nfc_linux_t *nl, uint8_t *uid,
      unsigned *uid_len, uint8_t *sak)
{
   uint8_t buf[512];
   unsigned wakeups;
   bool found = false;

   if (!nfc_linux_send(nl, NFC_LINUX_CMD_GET_TARGET, NLM_F_DUMP, true, 0, 0))
      return false;
   /* Read to the end of the dump, which holds the device until then */
   for (wakeups = 0; wakeups < NFC_LINUX_WAKEUPS; wakeups++)
   {
      struct nlmsghdr hdr;
      nfc_linux_attrs_t attrs;
      unsigned cmd;
      int len;
      if (nfc_linux_wait(nl, nl->nl_fd, NFC_LINUX_REPLY_MS) <= 0)
         break;
      len = (int)recv(nl->nl_fd, buf, sizeof(buf), MSG_DONTWAIT);
      if (     !nfc_linux_attrs(buf, len, &hdr, &cmd, &attrs)
            || hdr.nlmsg_type == NLMSG_ERROR)
         break;
      if (hdr.nlmsg_seq != nl->seq)
         continue;
      if (hdr.nlmsg_type == NLMSG_DONE)
         break;
      if (!found && attrs.len[NFC_LINUX_ATTR_TARGET_INDEX] >= 4)
      {
         uint32_t protocols = 0;
         int id_len         = attrs.len[NFC_LINUX_ATTR_TARGET_NFCID1];
         if (id_len > 10)
            id_len = 10;
         if (attrs.len[NFC_LINUX_ATTR_PROTOCOLS] >= 4)
            memcpy(&protocols, attrs.data[NFC_LINUX_ATTR_PROTOCOLS], 4);
         nl->protocol = (protocols & (1u << NFC_LINUX_PROTO_JEWEL))
               ? NFC_LINUX_PROTO_JEWEL : NFC_LINUX_PROTO_MIFARE;
         memcpy(&nl->target_idx,
               attrs.data[NFC_LINUX_ATTR_TARGET_INDEX], 4);
         if (id_len > 0)
            memcpy(uid, attrs.data[NFC_LINUX_ATTR_TARGET_NFCID1],
                  (size_t)id_len);
         *uid_len = (unsigned)id_len;
         if (attrs.len[NFC_LINUX_ATTR_TARGET_SEL_RES] >= 1)
            *sak = attrs.data[NFC_LINUX_ATTR_TARGET_SEL_RES][0];
         nl->uid_len = *uid_len;
         memcpy(nl->uid, uid, *uid_len);
         found    = true;
      }
   }
   return found;
}

static int nfc_linux_detect(void *data, uint8_t *uid, unsigned *uid_len,
      uint8_t *sak)
{
   nfc_linux_t *nl = (nfc_linux_t*)data;
   uint8_t buf[512];
   unsigned wakeups;
   int error;

   if (!nfc_linux_adapter(nl))
      return nfc_linux_wait(nl, -1, NFC_LINUX_DETECT_MS) < 0 ? -1 : 0;

   nfc_linux_down(nl);
   /* What the adapter said before this look */
   while (recv(nl->nl_fd, buf, sizeof(buf), MSG_DONTWAIT) > 0);

   error = nfc_linux_send(nl, NFC_LINUX_CMD_DEV_UP, NLM_F_ACK, true, 0, 0)
         ? nfc_linux_ack(nl) : EIO;
   if (error < 0)
      return -1;
   if (error && error != EALREADY)
   {
      if (!nl->refused)
         RARCH_WARN("[NFC] Adapter nfc%u cannot be brought up: %s.%s\n",
               (unsigned)nl->dev_idx, strerror(error),
               (error == EPERM || error == EACCES)
               ? " It takes CAP_NET_ADMIN." : "");
      nl->refused = true;
      /* Gone, or not ours to use: looked up afresh next time */
      nfc_linux_forget(nl);
      return nfc_linux_wait(nl, -1, NFC_LINUX_DETECT_MS) < 0 ? -1 : 0;
   }
   nl->up      = true;
   nl->refused = false;
   /* Type 1 tags too where the adapter says it reads them */
   if (!nfc_linux_send(nl, NFC_LINUX_CMD_START_POLL, 0, true,
            NFC_LINUX_ATTR_IM_PROTOCOLS, (1u << NFC_LINUX_PROTO_MIFARE)
            | (nl->protocols & (1u << NFC_LINUX_PROTO_JEWEL))))
      return 0;

   for (wakeups = 0; wakeups < NFC_LINUX_WAKEUPS; wakeups++)
   {
      struct nlmsghdr hdr;
      nfc_linux_attrs_t attrs;
      unsigned cmd;
      int len;
      int waited = nfc_linux_wait(nl, nl->nl_fd, NFC_LINUX_DETECT_MS);
      if (waited <= 0)
         return waited;
      len = (int)recv(nl->nl_fd, buf, sizeof(buf), MSG_DONTWAIT);
      if (     !nfc_linux_attrs(buf, len, &hdr, &cmd, &attrs)
            || hdr.nlmsg_type == NLMSG_ERROR
            || hdr.nlmsg_type == NLMSG_DONE)
         continue;
      if (cmd == NFC_LINUX_EVENT_DEVICE_REMOVED)
      {
         nfc_linux_forget(nl);
         return 0;
      }
      if (cmd == NFC_LINUX_EVENT_TARGETS_FOUND)
      {
         if (!nfc_linux_target(nl, uid, uid_len, sak))
            return 0;
         return nl->protocol == NFC_LINUX_PROTO_JEWEL ? 2 : 1;
      }
   }
   return 0;
}

static bool nfc_linux_connect(void *data)
{
   nfc_linux_t *nl = (nfc_linux_t*)data;
   struct nfc_linux_sockaddr addr;

   nfc_linux_disconnect(nl);
   if (nl->nl_fd < 0)
      return false;
   if ((nl->tag_fd = socket(AF_NFC, SOCK_SEQPACKET | SOCK_CLOEXEC,
               NFC_LINUX_SOCKPROTO_RAW)) < 0)
      return false;
   memset(&addr, 0, sizeof(addr));
   addr.family     = AF_NFC;
   addr.dev_idx    = nl->dev_idx;
   addr.target_idx = nl->target_idx;
   addr.protocol   = nl->protocol;
   if (connect(nl->tag_fd, (struct sockaddr*)&addr, sizeof(addr)) < 0)
   {
      nfc_linux_disconnect(nl);
      return false;
   }
   return true;
}

/* One command to the connected tag: the bytes of its reply, -1 on
 * failure. A reply of no bytes is a failure unless @empty_ok. */
static int nfc_linux_command(nfc_linux_t *nl, const uint8_t *tx,
      unsigned tx_len, uint8_t *rx, unsigned rx_cap, bool empty_ok)
{
   unsigned tries;

   if (nl->tag_fd < 0)
      return -1;
   for (tries = 0; tries < NFC_LINUX_TAG_TRIES; tries++)
   {
      /* The raw socket puts one status byte before the tag's reply,
       * which lands in the caller's buffer as it is */
      struct msghdr msg;
      struct iovec iov[2];
      uint8_t status;
      ssize_t len;

      if (send(nl->tag_fd, tx, tx_len, 0) < 0)
         return -1;
      if (nfc_linux_wait(nl, nl->tag_fd, NFC_LINUX_TAG_MS) < 0)
         return -1;
      memset(&msg, 0, sizeof(msg));
      iov[0].iov_base = &status;
      iov[0].iov_len  = 1;
      iov[1].iov_base = rx;
      iov[1].iov_len  = rx_cap;
      msg.msg_iov     = iov;
      msg.msg_iovlen  = 2;
      len             = recvmsg(nl->tag_fd, &msg, MSG_DONTWAIT);
      if (len > 1)
         return (int)(len - 1);
      /* An acknowledgement the reader kept to itself */
      if (len == 1 && empty_ok)
         return 0;
   }
   return -1;
}

static int nfc_linux_transceive(void *data, const uint8_t *tx,
      unsigned tx_len, uint8_t *rx, unsigned rx_cap)
{
   return nfc_linux_command((nfc_linux_t*)data, tx, tx_len, rx, rx_cap,
         tx_len && tx[0] == 0xA2);
}

/* AUTH with key A or B: the block, the key, the UID's last four bytes.
 * The reader does the cipher from there on. */
static bool nfc_linux_mifare_auth(nfc_linux_t *nl, unsigned block,
      const uint8_t *key)
{
   uint8_t cmd[12];
   uint8_t reply[16];
   if (nl->uid_len < 4)
      return false;
   cmd[0] = key[6] ? 0x61 : 0x60;
   cmd[1] = (uint8_t)block;
   memcpy(cmd + 2, key, 6);
   memcpy(cmd + 8, nl->uid + nl->uid_len - 4, 4);
   return nfc_linux_command(nl, cmd, sizeof(cmd), reply, sizeof(reply),
         true) >= 0;
}

static bool nfc_linux_mifare_read(void *data, unsigned block,
      const uint8_t *key, uint8_t *out)
{
   nfc_linux_t *nl = (nfc_linux_t*)data;
   uint8_t cmd[8];
   if (nl->inline_key)
   {
      cmd[0] = key[6] ? 0x61 : 0x60;
      cmd[1] = (uint8_t)block;
      memcpy(cmd + 2, key, 6);
      return nfc_linux_command(nl, cmd, 8, out, 16, false) == 16;
   }
   if (!nfc_linux_mifare_auth(nl, block, key))
      return false;
   cmd[0] = 0x30;
   cmd[1] = (uint8_t)block;
   return nfc_linux_command(nl, cmd, 2, out, 16, false) == 16;
}

static bool nfc_linux_mifare_write(void *data, unsigned block,
      const uint8_t *key, const uint8_t *in)
{
   nfc_linux_t *nl = (nfc_linux_t*)data;
   uint8_t cmd[25];
   uint8_t reply[16];
   unsigned len    = 18;
   cmd[0] = 0xA0;
   cmd[1] = (uint8_t)block;
   memcpy(cmd + 2, in, 16);
   if (nl->inline_key)
   {
      /* The key follows the data, key B behind its own command byte */
      if (key[6])
         cmd[len++] = 0x61;
      memcpy(cmd + len, key, 6);
      len += 6;
      return nfc_linux_command(nl, cmd, len, reply, sizeof(reply), false)
            >= 1 && !reply[0];
   }
   if (!nfc_linux_mifare_auth(nl, block, key))
      return false;
   return nfc_linux_command(nl, cmd, len, reply, sizeof(reply), true) >= 0;
}

static void nfc_linux_idle(void *data)
{
   nfc_linux_wait((nfc_linux_t*)data, -1, NFC_LINUX_IDLE_MS);
}

static void nfc_linux_wake(void *data)
{
   nfc_linux_t *nl = (nfc_linux_t*)data;
   ssize_t written = write(nl->wake_fd[1], "", 1);
   /* A full pipe has wakes enough in it */
   (void)written;
}

static void nfc_linux_close(void *data)
{
   nfc_linux_t *nl = (nfc_linux_t*)data;
   nfc_linux_forget(nl);
   close(nl->wake_fd[0]);
   close(nl->wake_fd[1]);
   free(nl);
}

static void *nfc_linux_open(void)
{
   nfc_linux_t *nl = (nfc_linux_t*)calloc(1, sizeof(*nl));
   if (!nl)
      return NULL;
   nl->nl_fd  = -1;
   nl->tag_fd = -1;
   if (pipe(nl->wake_fd) < 0)
   {
      free(nl);
      return NULL;
   }
   fcntl(nl->wake_fd[0], F_SETFL, O_NONBLOCK);
   fcntl(nl->wake_fd[1], F_SETFL, O_NONBLOCK);
   fcntl(nl->wake_fd[0], F_SETFD, FD_CLOEXEC);
   fcntl(nl->wake_fd[1], F_SETFD, FD_CLOEXEC);
   return nl;
}

const nfc_transport_t nfc_transport_linux = {
   nfc_linux_open,
   nfc_linux_close,
   nfc_linux_detect,
   nfc_linux_connect,
   nfc_linux_disconnect,
   nfc_linux_transceive,
   nfc_linux_mifare_read,
   nfc_linux_mifare_write,
   nfc_linux_idle,
   nfc_linux_wake
};
