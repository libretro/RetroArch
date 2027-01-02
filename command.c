/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *  Copyright (C) 2021      - David G.F.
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

#include "input/input_driver.h"
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <stddef.h>
#include <errno.h>
#include <locale.h>
#ifdef HAVE_NETWORKING
#include <net/net_compat.h>
#include <net/net_socket.h>
#elif defined(HAVE_STDIN_CMD) && !defined(_WIN32)
#include <fcntl.h>
#include <unistd.h>
#endif
#include <lists/dir_list.h>
#include <retro_dirent.h>
#include <file/file_path.h>
#include <streams/stdin_stream.h>
#include <streams/file_stream.h>
#include <string/stdstring.h>
#include <features/features_cpu.h>
#include <memory/memdesc.h>

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#ifdef HAVE_CHEEVOS
#include "cheevos/cheevos.h"
#endif

#ifdef HAVE_GFX_WIDGETS
#include "gfx/gfx_widgets.h"
#endif

#ifdef HAVE_MENU
#include "menu/menu_driver.h"
#ifdef HAVE_CORE_SIGNATURES
#include "core_trust_runtime.h"
#endif
#endif

#ifdef HAVE_NETWORKING
#include "network/netplay/netplay.h"
#endif

#include "audio/audio_driver.h"
#include "input/input_remapping.h"
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
#include "gfx/video_shader_parse.h"
#endif
#include "autosave.h"
#include "command.h"
#include "core.h"
#include "core_info.h"
#include "core_session.h"
#include "playlist.h"
#include <queues/task_queue.h>
#include <retro_atomic.h>
#include "cheat_manager.h"
#include "content.h"
#include "dynamic.h"
#include "file_path_special.h"
#include "msg_hash_lbl_str.h"
#include "paths.h"
#include "record/record_driver.h"
#include "retroarch.h"
#include "runloop.h"
#include "verbosity.h"
#include "version.h"
#include "version_git.h"
#include "tasks/task_content.h"
#ifdef HAVE_CORE_LOAD_CHECK
#include "core_load_check.h"
#endif
#ifdef HAVE_TRANSLATE
#include "accessibility.h"
#endif
#ifdef HAVE_SCREENSHOTS
#include "tasks/tasks_internal.h"
#endif
#include <compat/strl.h>
#include <compat/strcasestr.h>
#include <string/rstrtod.h>
#ifdef __MACH__
#include <TargetConditionals.h>
#endif

#define CMD_BUF_SIZE 4096

/* Replies with a failure and why, and marks the reply as one: a line
 * client reads the text, a structured one is told outright. The text
 * opens with @name and ERROR, as a deferred reply's does. */
void command_reply_error(command_t *cmd, const char *name,
      const char *fmt, ...)
{
   char    msg[512];
   int     n;
   size_t  _len;
   va_list ap;

   if (!cmd || !cmd->replier)
      return;

   /* Both of these report the length they wanted rather than the one
    * they wrote, so each is brought back inside the buffer before the
    * next writes past its end. */
   if ((n = snprintf(msg, sizeof(msg), "%s ERROR ", name)) < 0)
      return;
   _len = (size_t)n;
   if (_len >= sizeof(msg))
      _len = sizeof(msg) - 1;

   va_start(ap, fmt);
   n = vsnprintf(msg + _len, sizeof(msg) - _len, fmt, ap);
   va_end(ap);
   if (n > 0)
   {
      _len += (size_t)n;
      if (_len >= sizeof(msg))
         _len = sizeof(msg) - 1;
   }

   cmd->error = true;
   cmd->replier(cmd, msg, _len);
}

#ifdef HAVE_COMMAND
/* Room for a reply of up to @len bytes: the interface's own where it
 * lends it, so the reply is written where it is sent from (@lent set,
 * nothing to free), else from the heap. */
static char *command_reply_alloc(command_t *cmd, size_t len, bool *lent)
{
   char *s = cmd->reply_room ? cmd->reply_room(cmd, len) : NULL;
   *lent   = s != NULL;
   return s ? s : (char*)malloc(len);
}

/* a queued STEPS was dropped since the reply now sent began */
static bool command_queue_ended;
#endif

static void command_post_state_saved(void)
{
#if defined(HAVE_GFX_WIDGETS) && defined(HAVE_SCREENSHOTS)
   gfx_widget_state_slot_show(dispwidget_get_ptr(), NULL, NULL);
#endif
}

static void command_post_state_loaded(void)
{
#ifdef HAVE_COMMAND
   /* steps queued from the state it left would play on from this one */
   command_run_frames_forget();
#endif
#ifdef HAVE_CHEEVOS
   if (rcheevos_hardcore_active())
   {
      const char *_msg = msg_hash_to_str(MSG_CHEEVOS_HARDCORE_MODE_DISABLED);
      rcheevos_pause_hardcore();
      runloop_msg_queue_push(_msg, strlen(_msg), 0, 180, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
   }
#endif
#ifdef HAVE_NETWORKING
   netplay_driver_ctl(RARCH_NETPLAY_CTL_LOAD_SAVESTATE, NULL);
#endif
   {
     video_driver_state_t *video_st                 =
       video_state_get_ptr();
     bool frame_time_counter_auto_reset             =
       config_get_ptr()->bools.frame_time_counter_auto_reset;
     if (frame_time_counter_auto_reset)
        video_st->frame_time_count = 0;
   }
#if defined(HAVE_GFX_WIDGETS) && defined(HAVE_SCREENSHOTS)
   gfx_widget_state_slot_show(dispwidget_get_ptr(), NULL, NULL);
#endif
}

#if defined(HAVE_COMMAND) || defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
/* The length of @path without the blanks that end its line */
static size_t command_path_unblanked(const char *path)
{
   size_t len = strlen(path);
   while (len && (path[len - 1] == ' ' || path[len - 1] == '\t'))
      len--;
   return len;
}
#endif

#if defined(HAVE_COMMAND)

/* Generic command parse utilities */

static bool command_get_arg(const char *tok,
      const char **arg, unsigned *index)
{
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(map); i++)
   {
      if (string_is_equal(tok, map[i].str))
      {
         if (arg)
            *arg = NULL;

         if (index)
            *index = i;

         return true;
      }
   }

   for (i = 0; i < ARRAY_SIZE(action_map); i++)
   {
      const char *str = strstr(tok, action_map[i].str);
      if (str == tok)
      {
         const char *argument = str + strlen(action_map[i].str);
         if (!argument)
            return false;
         if (*argument != ' ' && *argument != '\0')
            return false;

         /* past the separating space; a bare command gets "", not the
          * byte after its terminator */
         if (arg)
            *arg = *argument ? argument + 1 : argument;

         if (index)
            *index = i;

         return true;
      }
   }

   return false;
}

static void command_parse_sub_msg(command_t *handle, const char *tok)
{
   const char *arg = NULL;
   unsigned index  = 0;

   handle->error   = false;

   if (command_get_arg(tok, &arg, &index))
   {
      if (arg)
      {
         if (!action_map[index].action(handle, arg))
            RARCH_ERR("[Command] Command \"%s\" failed.\n", arg);
      }
      else
      {
         /* For MENU_TOGGLE, bypass the press-and-release mechanism
          * by directly invoking the command event.  This avoids
          * timing issues with runahead (single-instance) where the
          * 1-frame pulse from network commands can be lost. */
         if (map[index].id == RARCH_MENU_TOGGLE)
            command_event(CMD_EVENT_MENU_TOGGLE, NULL);
         else
            handle->state[map[index].id] = true;
      }
   }
   else
      RARCH_WARN(msg_hash_to_str(MSG_UNRECOGNIZED_COMMAND), tok);
}

static void command_parse_msg(command_t *handle, char *buf)
{
   char     *save  = NULL;
   char     *tok   = strtok_r(buf, "\n", &save);
   unsigned gen    = input_driver_command_generation();

   while (tok)
   {
      /* a client ending its lines in CRLF leaves no \r on the last word;
       * a \r anywhere else is the command's own */
      size_t len = strlen(tok);
      if (len && tok[len - 1] == '\r')
         tok[len - 1] = '\0';
      command_parse_sub_msg(handle, tok);
      /* The command may have reinitialised the input driver, which
       * owns and has now freed 'handle'. Nothing further may use it. */
      if (input_driver_command_generation() != gen)
         return;
      tok = strtok_r(NULL, "\n", &save);
   }
}

#if defined(HAVE_NETWORK_CMD)
typedef struct
{
   /* Network socket FD */
   int net_fd;
   /* Source address for the command received */
   struct sockaddr_storage cmd_source;
   /* Size of the previous structure in use */
   socklen_t cmd_source_len;
} command_network_t;

static void network_command_reply(command_t *cmd,
   const char *s, size_t len)
{
   command_network_t *netcmd = (command_network_t*)cmd->userptr;
   /* Respond (fire and forget since it's UDP) */
   sendto(netcmd->net_fd, s, (int)len, 0,
      (struct sockaddr*)&netcmd->cmd_source, netcmd->cmd_source_len);
}

typedef struct
{
   struct sockaddr_storage addr;
   socklen_t addr_len;
} command_network_dest_t;

static void *network_command_reply_dest(command_t *cmd)
{
   command_network_t      *netcmd = (command_network_t*)cmd->userptr;
   command_network_dest_t *dest   = (command_network_dest_t*)
      malloc(sizeof(*dest));
   if (dest)
   {
      dest->addr     = netcmd->cmd_source;
      dest->addr_len = netcmd->cmd_source_len;
   }
   return dest;
}

static void network_command_reply_to(command_t *cmd, void *data,
   const char *s, size_t len)
{
   command_network_t      *netcmd = (command_network_t*)cmd->userptr;
   command_network_dest_t *dest   = (command_network_dest_t*)data;
   sendto(netcmd->net_fd, s, (int)len, 0,
      (struct sockaddr*)&dest->addr, dest->addr_len);
}

static void network_command_free(command_t *handle)
{
   command_network_t *netcmd = (command_network_t*)handle->userptr;

   if (netcmd->net_fd >= 0)
      socket_close(netcmd->net_fd);

   free(netcmd);
   free(handle);
}

static void command_network_poll(command_t *handle)
{
   ssize_t ret;
   unsigned gen = input_driver_command_generation();
   char buf[2048];
   command_network_t *netcmd = (command_network_t*)handle->userptr;

   if (netcmd->net_fd < 0)
      return;

   for (;;)
   {
      netcmd->cmd_source_len = sizeof(netcmd->cmd_source);

      if ((ret = recvfrom(netcmd->net_fd, buf, sizeof(buf) - 1, 0,
                  (struct sockaddr*)&netcmd->cmd_source,
                  &netcmd->cmd_source_len)) <= 0)
         return;

      buf[ret] = '\0';

      command_parse_msg(handle, buf);
      /* See command_generation: the command may have freed this
       * object. The remaining datagrams wait for the next poll. */
      if (     input_driver_command_generation() != gen
            || command_interfaces_held())
         return;
   }
}

command_t* command_network_new(uint16_t port, const char *bind_address)
{
   struct addrinfo     *res  = NULL;
   command_t            *cmd = NULL;
   command_network_t *netcmd = NULL;
   int                    fd = -1;

   /* Allocate-then-check in sequence, matching command_uds_new.
    * The previous code allocated cmd + netcmd back-to-back and then
    * assigned netcmd->net_fd / cmd->userptr before NULL-checking
    * either pointer - an OOM on either calloc would NULL-deref on
    * line 252/253.  It also leaked netcmd on the '!cmd' failure
    * path via the 'error' label (which now cleanly frees both
    * because they are initialised to NULL up-front; free(NULL) is
    * a no-op). */
   if (!(cmd = (command_t*)calloc(1, sizeof(*cmd))))
      goto error;

   if (!(netcmd = (command_network_t*)calloc(1, sizeof(command_network_t))))
      goto error;

   /* An empty bind address means every interface (NULL server ->
    * AI_PASSIVE -> 0.0.0.0), which is what this interface has always
    * done. Anyone on that network can then send LOAD_CORE or
    * WRITE_CORE_RAM, so users who only drive RetroArch from the same
    * machine can set network_cmd_bind_address = "127.0.0.1". */
   if (bind_address && !*bind_address)
      bind_address = NULL;

   fd = socket_init((void**)&res, port, bind_address,
         SOCKET_TYPE_DATAGRAM, AF_INET);

   RARCH_LOG("[NetCMD] %s %hu (%s).\n",
         msg_hash_to_str(MSG_BRINGING_UP_COMMAND_INTERFACE_ON_PORT),
         (unsigned short)port,
         bind_address ? bind_address : "all interfaces");

   if (fd < 0)
      goto error;

   netcmd->net_fd = fd;
   cmd->userptr   = netcmd;
   cmd->poll      = command_network_poll;
   cmd->replier    = network_command_reply;
   cmd->reply_dest = network_command_reply_dest;
   cmd->reply_to   = network_command_reply_to;
   cmd->destroy    = network_command_free;

   if (!socket_nonblock(netcmd->net_fd))
      goto error;

   if (!socket_bind(netcmd->net_fd, (void*)res))
   {
      RARCH_ERR("[NetCMD] %s\n",
            msg_hash_to_str(MSG_FAILED_TO_BIND_SOCKET));
      goto error;
   }

   freeaddrinfo_retro(res);
   return cmd;

error:
   if (res)
      freeaddrinfo_retro(res);
   /* The only path that reaches 'error' with fd >= 0 is the
    * socket_nonblock / socket_bind failure after fd was already
    * stored in netcmd->net_fd.  Close it so we don't leak the
    * socket file descriptor along with the allocations. */
   if (fd >= 0)
      socket_close(fd);
   free(netcmd);
   free(cmd);
   return NULL;
}
#endif

#if defined(HAVE_STDIN_CMD)
typedef struct
{
   /* Buffer and pointer for stdin reads */
   size_t stdin_buf_ptr;
   char stdin_buf[CMD_BUF_SIZE];
} command_stdin_t;

static void stdin_command_reply(command_t *cmd,
   const char *s, size_t len)
{
   /* Just write to stdout! */
   fwrite(s, 1, len, stdout);
   fflush(stdout);
}

static void stdin_command_free(command_t *handle)
{
   free(handle->userptr);
   free(handle);
}

static void command_stdin_poll(command_t *handle)
{
   command_stdin_t *stdincmd = (command_stdin_t*)handle->userptr;
   ssize_t               ret = read_stdin(
         stdincmd->stdin_buf + stdincmd->stdin_buf_ptr,
         CMD_BUF_SIZE - stdincmd->stdin_buf_ptr - 1);

   if (ret != 0)
   {
      char *last_newline = NULL;
      stdincmd->stdin_buf_ptr                      += ret;
      
      /* Ensure we don't write past buffer bounds */
      if (stdincmd->stdin_buf_ptr >= CMD_BUF_SIZE)
         stdincmd->stdin_buf_ptr = CMD_BUF_SIZE - 1;
         
      stdincmd->stdin_buf[stdincmd->stdin_buf_ptr]  = '\0';

      last_newline = strrchr(stdincmd->stdin_buf, '\n');

      if (!last_newline)
      {
         /* We're receiving bogus data in pipe
          * (no terminating newline), flush out the buffer. */
         if (stdincmd->stdin_buf_ptr + 1 >= CMD_BUF_SIZE)
         {
            stdincmd->stdin_buf_ptr = 0;
            stdincmd->stdin_buf[0]  = '\0';
         }
      }
      else
      {
         ptrdiff_t msg_len;
         size_t    rest;
         char     *msg;
         *last_newline++ = '\0';
         msg_len         = last_newline - stdincmd->stdin_buf;
         rest            = stdincmd->stdin_buf_ptr - msg_len;

         /* A command can free this object from under us (see
          * command_generation): take the message off the buffer, tidy the
          * buffer, and only then run the message from a private copy,
          * touching nothing of this object afterwards. */
         msg = strdup(stdincmd->stdin_buf);
         memmove(stdincmd->stdin_buf, last_newline, rest);
         stdincmd->stdin_buf_ptr = rest;
         if (msg)
         {
            command_parse_msg(handle, msg);
            free(msg);
         }
         return;
      }
   }
}

command_t* command_stdin_new(void)
{
   command_t *cmd;
   command_stdin_t *stdincmd;

#if !(defined(_WIN32) || defined(__EMSCRIPTEN__))
#ifdef HAVE_NETWORKING
   if (!socket_nonblock(STDIN_FILENO))
      return NULL;
#elif defined(F_GETFL) && defined(O_NONBLOCK)
   /* Or the next poll stops everything until there is a line */
   int flags = fcntl(STDIN_FILENO, F_GETFL);
   if (flags < 0 || fcntl(STDIN_FILENO, F_SETFL, flags | O_NONBLOCK) < 0)
      return NULL;
#endif
#endif

   /* Allocate in order with per-step failure handling.  The earlier
    * form allocated both cmd and stdincmd back-to-back then checked
    * them, which leaked stdincmd on the '!cmd' failure path (the
    * '!cmd' return simply dropped the stdincmd pointer).  Also
    * matches the command_uds_new pattern further down. */
   if (!(cmd = (command_t*)calloc(1, sizeof(command_t))))
      return NULL;

   if (!(stdincmd = (command_stdin_t*)calloc(1, sizeof(command_stdin_t))))
   {
      free(cmd);
      return NULL;
   }

   cmd->userptr = stdincmd;
   cmd->poll    = command_stdin_poll;
   cmd->replier = stdin_command_reply;
   cmd->destroy = stdin_command_free;

   return cmd;
}
#endif

#if defined(__EMSCRIPTEN__)
#include "frontend/drivers/platform_emscripten.h"
typedef struct
{
   char command_buf[CMD_BUF_SIZE];
} command_emscripten_t;

static void emscripten_command_reply(command_t *_cmd,
   const char *s, size_t len)
{
   platform_emscripten_command_reply(s, len);
}

static void emscripten_command_free(command_t *handle)
{
   free(handle->userptr);
   free(handle);
}

static void command_emscripten_poll(command_t *handle)
{
   command_emscripten_t *emscriptencmd = (command_emscripten_t*)handle->userptr;
   ptrdiff_t msg_len = platform_emscripten_command_read((char **)(&emscriptencmd->command_buf), CMD_BUF_SIZE);
   if (msg_len != 0)
      command_parse_msg(handle, emscriptencmd->command_buf);
}

command_t* command_emscripten_new(void)
{
   command_t *cmd;
   command_emscripten_t *emscriptencmd;

   /* Same sequential-allocation-with-per-step-cleanup pattern as
    * command_stdin_new / command_uds_new.  Previously allocated both
    * structs before any NULL check, leaking emscriptencmd on the
    * '!cmd' failure path. */
   if (!(cmd = (command_t*)calloc(1, sizeof(command_t))))
      return NULL;

   if (!(emscriptencmd = (command_emscripten_t*)calloc(1, sizeof(command_emscripten_t))))
   {
      free(cmd);
      return NULL;
   }

   cmd->userptr = emscriptencmd;
   cmd->poll    = command_emscripten_poll;
   cmd->replier = emscripten_command_reply;
   cmd->destroy = emscripten_command_free;

   return cmd;
}
#endif

#if defined(HAVE_LAKKA)
#include <sys/un.h>
#define MAX_USER_CONNECTIONS  4
typedef struct
{
   /* File descriptor for the domain socket */
   int sfd;
   /* Client sockets */
   int userfd[MAX_USER_CONNECTIONS];
   /* Which connection holds each slot: a closed descriptor's number
    * is handed out again, so the number alone does not say. */
   unsigned serial[MAX_USER_CONNECTIONS];
   unsigned next_serial;
   /* Last received user socket */
   int last_fd;
   unsigned last_serial;
} command_uds_t;

typedef struct
{
   int fd;
   unsigned serial;
} command_uds_dest_t;

static void uds_command_reply(command_t *cmd,
      const char *s, size_t len)
{
   command_uds_t *subcmd = (command_uds_t*)cmd->userptr;
   write(subcmd->last_fd, s, len);
}

static void *uds_command_reply_dest(command_t *cmd)
{
   command_uds_t      *subcmd = (command_uds_t*)cmd->userptr;
   command_uds_dest_t *dest   = (command_uds_dest_t*)malloc(sizeof(*dest));
   if (dest)
   {
      dest->fd     = subcmd->last_fd;
      dest->serial = subcmd->last_serial;
   }
   return dest;
}

/* Only to the connection that asked: gone, the reply is dropped. */
static void uds_command_reply_to(command_t *cmd, void *data,
      const char *s, size_t len)
{
   int i;
   command_uds_t      *subcmd = (command_uds_t*)cmd->userptr;
   command_uds_dest_t *dest   = (command_uds_dest_t*)data;
   for (i = 0; i < MAX_USER_CONNECTIONS; i++)
      if (   subcmd->userfd[i] == dest->fd
          && subcmd->serial[i] == dest->serial)
      {
         write(dest->fd, s, len);
         return;
      }
}

static void uds_command_free(command_t *handle)
{
   int i;
   command_uds_t *udscmd = (command_uds_t*)handle->userptr;

   for (i = 0; i < MAX_USER_CONNECTIONS; i++)
      if (udscmd->userfd[i] >= 0)
         socket_close(udscmd->userfd[i]);
   socket_close(udscmd->sfd);

   free(handle->userptr);
   free(handle);
}

static void command_uds_poll(command_t *handle)
{
   unsigned gen = input_driver_command_generation();
   int i;
   int fd;
   ssize_t ret;
   char buf[2048];
   command_uds_t *udscmd = (command_uds_t*)handle->userptr;

   if (udscmd->sfd < 0)
      return;

   /* Read data from clients and process commands */
   for (i = 0; i < MAX_USER_CONNECTIONS; i++)
   {
      bool err = false;

      fd = udscmd->userfd[i];
      if (fd < 0)
         continue;

      ret = socket_receive_all_nonblocking(fd, &err, buf, sizeof(buf) - 1);
      if (!ret)
         continue;

      if (!err)
      {
         buf[ret]            = '\0';
         udscmd->last_fd     = fd;
         udscmd->last_serial = udscmd->serial[i];

         command_parse_msg(handle, buf);
         /* See command_generation: this object may be gone now. */
         if (     input_driver_command_generation() != gen
               || command_interfaces_held())
            return;
      }
      else
      {
         socket_close(fd);
         udscmd->userfd[i] = -1;
      }
   }

   /* Accepts new connections from clients */
   fd = accept(udscmd->sfd, NULL, NULL);
   if (fd >= 0)
   {
      if (socket_nonblock(fd))
      {
         for (i = 0; i < MAX_USER_CONNECTIONS; i++)
         {
            if (udscmd->userfd[i] < 0)
            {
               udscmd->userfd[i] = fd;
               udscmd->serial[i] = ++udscmd->next_serial;
               return;
            }
         }
      }

      socket_close(fd);
   }
}

command_t* command_uds_new(void)
{
   int i;
   command_t *cmd;
   command_uds_t *subcmd;
   struct sockaddr_un addr;
   socklen_t addrsz = offsetof(struct sockaddr_un, sun_path) + STRLEN_CONST("retroarch/cmd") + 1;
   int           fd = socket(AF_UNIX, SOCK_STREAM, 0);
   if (fd < 0)
      return NULL;
   /* use an abstract socket for simplicity */
   memset(&addr, 0, sizeof(addr));
   addr.sun_family = AF_UNIX;
   strlcpy_lit(&addr.sun_path[1], "retroarch/cmd", sizeof(addr.sun_path) - 1);
   if (   bind(fd, (struct sockaddr*)&addr, addrsz) < 0
       || listen(fd, MAX_USER_CONNECTIONS) < 0
       || !socket_nonblock(fd))
   {
      socket_close(fd);
      return NULL;
   }
   cmd = (command_t*)calloc(1, sizeof(command_t));
   if (!cmd)
   {
      socket_close(fd);
      return NULL;
   }
   subcmd = (command_uds_t*)calloc(1, sizeof(command_uds_t));
   if (!subcmd)
   {
      free(cmd);
      socket_close(fd);
      return NULL;
   }
   subcmd->sfd          = fd;
   subcmd->last_fd      = -1;
   for (i = 0; i < MAX_USER_CONNECTIONS; i++)
      subcmd->userfd[i] = -1;
   cmd->userptr         = subcmd;
   cmd->poll            = command_uds_poll;
   cmd->replier         = uds_command_reply;
   cmd->reply_dest      = uds_command_reply_dest;
   cmd->reply_to        = uds_command_reply_to;
   cmd->destroy         = uds_command_free;
   return cmd;
}
#endif


/* Routines used to invoke retroarch command ... */

/* The family tool a command runs for, so its answers carry the tool's
 * name: STATE save 1 rather than SAVE_STATE_SLOT 1. */
struct command_family
{
   const char        *family;
   const char        *word;
   const char        *name;
   command_replier_t  replier;
   /* the command answered, or will */
   bool               answered;
};
static struct command_family command_family_now;

/* @msg under @f's name, allocated, its length in @out_len; NULL where
 * it could not be, or where it is to go as it is. */
static char *command_family_rename(const struct command_family *f,
      const char *msg, size_t len, size_t *out_len)
{
   size_t n    = strlen(f->name);
   size_t size = len + strlen(f->family) + strlen(f->word) + 3;
   bool   tail = len > n && !strncmp(msg, f->name, n)
         && (msg[n] == ' ' || msg[n] == '\n' || msg[n] == ',');
   char  *s;
   int    _len;
   /* rows, which name nothing, are the tool's answer as they are */
   if (!tail && !(len == n && !strncmp(msg, f->name, n)))
      return NULL;
   if (!(s = (char*)malloc(size)))
      return NULL;
   if (tail)
   {
      msg += n;
      len -= n;
      if (!strncmp(msg, " ERROR", 6))
         _len = snprintf(s, size, "%s%.*s", f->family, (int)len, msg);
      else
         _len = snprintf(s, size, "%s %s%.*s", f->family, f->word,
               (int)len, msg);
   }
   else
      _len = snprintf(s, size, "%s %s", f->family, f->word);
   if (_len <= 0 || (size_t)_len >= size)
   {
      free(s);
      return NULL;
   }
   *out_len = (size_t)_len;
   return s;
}

static void command_family_replier(command_t *cmd, const char *data,
      size_t len)
{
   size_t _len = 0;
   char  *msg  = command_family_rename(&command_family_now, data, len,
         &_len);
   command_family_now.answered = true;
   if (msg)
      command_family_now.replier(cmd, msg, _len);
   else
      command_family_now.replier(cmd, data, len);
   free(msg);
}

/* A reply sent after its command has returned: where it goes is taken
 * while the command runs, as afterwards the interface may be answering
 * someone else. */
typedef struct
{
   command_t            *cmd;
   void                 *dest;
   struct command_family family;
   unsigned              gen;
} command_deferred_t;

static void command_deferred_take(command_deferred_t *d, command_t *cmd)
{
   d->cmd  = cmd;
   d->dest = cmd->reply_dest ? cmd->reply_dest(cmd) : NULL;
   d->gen    = input_driver_command_generation();
   d->family = command_family_now;
   if (command_family_now.family)
      command_family_now.answered = true;
}

/* Sends @msg (none when NULL) and releases @d.  Dropped, unsent, if the
 * interface was torn down meanwhile (the command generation moved).
 * @is_error says the reply reports a failure, so the interface sending
 * it is told rather than left to read the text. */
static void command_deferred_send(command_deferred_t *d,
      const char *msg, size_t len, bool is_error)
{
   char *renamed = NULL;
   if (msg && input_driver_command_generation() == d->gen)
   {
      size_t _len = 0;
      if (d->family.family && (renamed = command_family_rename(&d->family,
               msg, len, &_len)))
      {
         msg = renamed;
         len = _len;
      }
      d->cmd->error = is_error;
      if (d->cmd->reply_to && d->dest)
         d->cmd->reply_to(d->cmd, d->dest, msg, len);
      else if (!d->cmd->reply_dest)
         d->cmd->replier(d->cmd, msg, len);
   }
   free(renamed);
   free(d->dest);
   d->dest = NULL;
}

#ifdef HAVE_SCREENSHOTS
/* SCREENSHOT's answer, and GET_FRAME's - the frame written nowhere, so
 * with no path: the picture where the interface takes one, with the
 * file's path or the frame's size as its text. */
static void command_screenshot_done(retro_task_t *task, void *task_data,
      void *user_data, const char *error)
{
   command_deferred_t             *d = (command_deferred_t*)user_data;
   const struct screenshot_result *r = (const struct screenshot_result*)task_data;
   bool                        frame = r && !*r->path;
   char msg[PATH_MAX_LENGTH];
   if (error || !r || (frame && !r->png_base64))
   {
      snprintf(msg, sizeof(msg), "%s ERROR %s",
            frame ? "GET_FRAME" : "SCREENSHOT",
            error ? error : "no result");
      command_deferred_send(d, msg, strlen(msg), true);
   }
   else
   {
      if (frame)
         snprintf(msg, sizeof(msg), "GET_FRAME %ux%u", r->width, r->height);
      else
         strlcpy(msg, r->path, sizeof(msg));
      if (     r->png_base64 && d->cmd->reply_image_to && d->dest
            && input_driver_command_generation() == d->gen)
      {
         d->cmd->reply_image_to(d->cmd, d->dest, msg, strlen(msg),
               "image/png", r->png_base64, r->png_base64_len);
         command_deferred_send(d, NULL, 0, false);
      }
      else
         command_deferred_send(d, msg, strlen(msg), false);
   }
   free(d);
}

/* SCREENSHOT run by command_run(): answered with the file's path once
 * the screenshot task has written it. */
static bool command_screenshot(command_t *cmd)
{
   settings_t      *settings   = config_get_ptr();
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   command_deferred_t *d       = (command_deferred_t*)calloc(1, sizeof(*d));
   if (!d)
      return false;
   /* Threaded (use_thread true), so the callback, which reads @d, runs
    * from the task queue on a later frame, after it is taken below.
    * Unthreaded, the callback would run inside this call and free @d
    * before it was taken. It is taken only once the screenshot is
    * queued, as taking it marks the asking MCP request as waiting. */
   if (!take_screenshot_notify(settings->paths.directory_screenshot,
            runloop_st->runtime_content_path_basename, false,
            video_driver_cached_frame_is_hw_render(), false, true,
            cmd->reply_image_to && cmd->reply_dest, command_screenshot_done, d))
   {
      free(d);
      return false;
   }
   /* the task's callback, which uses this, runs on a later frame */
   command_deferred_take(d, cmd);
   return true;
}

#ifdef HAVE_RPNG
/* GET_FRAME [size]: the frame on screen as image content, scaled to fit
 * a square of @size and never up. Nothing is written: a software core's
 * frame is copied, a hardware core's read back from the GPU. */
bool command_get_frame(command_t *cmd, const char *arg)
{
   command_deferred_t *d;
   unsigned long       size = COMMAND_FRAME_SIZE;
   char               *end  = NULL;
   while (arg && *arg == ' ')
      arg++;
   if (arg && *arg)
   {
      size = strtoul(arg, &end, 10);
      if (     *arg < '0' || *arg > '9' || *end
            || size < COMMAND_FRAME_SIZE_MIN || size > COMMAND_FRAME_SIZE_MAX)
      {
         command_reply_error(cmd, "GET_FRAME", "a size from %u to %u",
               COMMAND_FRAME_SIZE_MIN, COMMAND_FRAME_SIZE_MAX);
         return false;
      }
   }
   /* the line interfaces carry text alone */
   if (!cmd->reply_image_to)
   {
      command_reply_error(cmd, "GET_FRAME", "this interface carries no "
            "image; SCREENSHOT writes one to a file");
      return false;
   }
   if (!(runloop_get_flags() & RUNLOOP_FLAG_CORE_RUNNING))
   {
      command_reply_error(cmd, "GET_FRAME", "no content is running");
      return false;
   }
   if (!(d = (command_deferred_t*)calloc(1, sizeof(*d))))
      return false;
   if (!take_frame_notify((unsigned)size, (unsigned)size,
            command_screenshot_done, d))
   {
      free(d);
      command_reply_error(cmd, "GET_FRAME", "the frame could not be "
            "taken: none has been drawn, or a screenshot is being taken");
      return false;
   }
   command_deferred_take(d, cmd);
   return true;
}
#endif
#endif

/* A command answered once the work it starts is through: by @ok, else
 * by @name and the task's result, or by @name, ERROR and the reason. */
struct command_reply
{
   command_deferred_t   deferred;
   enum event_command   event;
   /* Run instead of the event, when set; false has the failure
    * reported for it. */
   bool               (*start)(struct command_reply *r);
   const char          *name;
   /* REWIND_SECONDS: the seconds asked for */
   unsigned             count;
   char                 ok[64];
   char                 path[PATH_MAX_LENGTH];
   /* a load that ends on the dummy core failed */
   bool                 want_core;
   /* LOAD_CONTENT ... paused: pause once it has loaded */
   bool                 pause;
   /* what succeeded loaded a state */
   bool                 state_loaded;
   bool                 reset;
};

static struct command_reply *command_reply_new(const char *name)
{
   struct command_reply *r = (struct command_reply*)calloc(1, sizeof(*r));
   if (r)
      r->name = name;
   return r;
}

static void command_reply_done(retro_task_t *task, void *task_data,
      void *user_data, const char *error)
{
   struct command_reply *r = (struct command_reply*)user_data;
   char msg[PATH_MAX_LENGTH + 128];
   /* a core that fails to start is replaced by the dummy core, and the
    * load goes on to succeed */
   if (     !error && r->want_core
         && runloop_state_get_ptr()->current_core_type == CORE_TYPE_DUMMY)
      error = msg_hash_to_str(MSG_FAILED_TO_LOAD_CONTENT);
   if (error)
      snprintf(msg, sizeof(msg), "%s ERROR %s", r->name, error);
   else
   {
      if (*r->ok)
         strlcpy(msg, r->ok, sizeof(msg));
      else if (task_data)
         snprintf(msg, sizeof(msg), "%s %s", r->name, (const char*)task_data);
      else
         strlcpy(msg, r->name, sizeof(msg));
      if (r->state_loaded)
         command_post_state_loaded();
#ifdef HAVE_COMMAND
      if (     command_queue_ended
            && (r->state_loaded || r->reset))
         strlcat(msg, ", queue ended", sizeof(msg));
#endif
      /* a pause is dropped with no core running yet, as after a cold
       * start: then it is the first frame's to do */
      if (r->pause)
      {
         if (runloop_get_flags() & RUNLOOP_FLAG_CORE_RUNNING)
            command_event(CMD_EVENT_PAUSE, NULL);
         else
            runloop_frame_work_set(RUNLOOP_WORK_PAUSE_LOADED, true);
      }
   }
   command_deferred_send(&r->deferred, msg, strlen(msg), error != NULL);
   free(r);
}

/* Runs the work from a main-thread task, outside the core's run: a
 * command can arrive from the core's own input poll. */
static void command_reply_handler(retro_task_t *task)
{
   struct command_reply *r = (struct command_reply*)task->state;
   task_notify_t notify;
   task->state      = NULL;
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
   notify.cb        = command_reply_done;
   notify.user_data = r;
#ifdef HAVE_COMMAND
   command_queue_ended = false;
#endif
   if (!(r->start ? r->start(r) : command_event(r->event, &notify)))
      command_reply_done(NULL, NULL, r, "The command failed.");
}

/* Takes @r, NULL included. */
static bool command_reply_push(command_t *cmd, struct command_reply *r)
{
   retro_task_t *task;
   if (!r)
      return false;
   if (!(task = task_init()))
   {
      free(r);
      return false;
   }
   task->handler = command_reply_handler;
   task->state   = r;
   task->flags  |= RETRO_TASK_FLG_MAIN_THREAD | RETRO_TASK_FLG_MUTE;
   if (!task_queue_push(task))
   {
      free(task);
      free(r);
      return false;
   }
   command_deferred_take(&r->deferred, cmd);
   return true;
}

#ifdef HAVE_BSV_MOVIE
/* Pushes @event as the work of command @name. */
static bool command_reply_event(command_t *cmd, enum event_command event,
      const char *name)
{
   struct command_reply *r = command_reply_new(name);
   if (r)
      r->event = event;
   return command_reply_push(cmd, r);
}
#endif

#ifdef HAVE_TRANSLATE
/* AI_SERVICE run by command_run(): one translation of the screen,
 * answered with the service's text. */
static bool command_ai_service_start(struct command_reply *r)
{
   settings_t *settings = config_get_ptr();
   if (!settings->bools.ai_service_enable)
      return false;
   return run_translation_service_notify(settings,
         (runloop_get_flags() & RUNLOOP_FLAG_PAUSED) != 0,
         command_reply_done, r);
}
#endif

/* Answers @cmd once its load or unload is through. With @next, the
 * menu has yet to start the unload. */
static bool command_content_reply(command_t *cmd, const char *name,
      bool next, bool unload, bool pause)
{
   struct command_reply *r;
   /* a line client is answered too where it asked for a pause, which
    * happens here */
   if (     (!cmd->structured && !pause)
         || (!next && !task_content_load_pending())
         || !(r = command_reply_new(name)))
      return true;
   r->want_core = !unload;
   r->pause     = pause;
   task_notify_set(unload ? &content_state_get_ptr()->unload_notify
                        : &content_state_get_ptr()->load_notify,
         command_reply_done, r);
   command_deferred_take(&r->deferred, cmd);
   return true;
}

/* Runs @name with @arg (NULL or "" for none) as if it had arrived as a
 * command line on @handle: replies go to @handle's replier, a hotkey
 * presses on @handle for one frame. For interfaces that receive
 * commands as structured requests rather than lines.
 *
 * Returns: false for an unknown command or one whose handler failed. */
bool command_run(command_t *handle, const char *name, const char *arg)
{
   unsigned i;
   handle->error = false;
   for (i = 0; i < ARRAY_SIZE(action_map); i++)
      if (string_is_equal(name, action_map[i].str))
         return action_map[i].action(handle, arg ? arg : "");
   for (i = 0; i < ARRAY_SIZE(map); i++)
      if (string_is_equal(name, map[i].str))
      {
         if (map[i].id == RARCH_MENU_TOGGLE)
            command_event(CMD_EVENT_MENU_TOGGLE, NULL);
#ifdef HAVE_SCREENSHOTS
         else if (map[i].id == RARCH_SCREENSHOT)
            return command_screenshot(handle);
#endif
#ifdef HAVE_BSV_MOVIE
         else if (map[i].id == RARCH_RECORD_REPLAY_KEY)
            return command_reply_event(handle,
                  CMD_EVENT_RECORD_REPLAY, map[i].str);
         else if (map[i].id == RARCH_SAVE_REPLAY_CHECKPOINT_KEY)
            return command_reply_event(handle,
                  CMD_EVENT_SAVE_REPLAY_CHECKPOINT, map[i].str);
         else if (map[i].id == RARCH_PREV_REPLAY_CHECKPOINT_KEY)
            return command_reply_event(handle,
                  CMD_EVENT_PREV_REPLAY_CHECKPOINT, map[i].str);
         else if (map[i].id == RARCH_NEXT_REPLAY_CHECKPOINT_KEY)
            return command_reply_event(handle,
                  CMD_EVENT_NEXT_REPLAY_CHECKPOINT, map[i].str);
#endif
#ifdef HAVE_TRANSLATE
         else if (map[i].id == RARCH_AI_SERVICE)
         {
            struct command_reply *r = command_reply_new(map[i].str);
            if (r)
               r->start = command_ai_service_start;
            return command_reply_push(handle, r);
         }
#endif
         else
            handle->state[map[i].id] = true;
         /* The press goes out on the next poll and the hotkey acts a
          * frame later, so there is nothing yet to report but that it
          * was sent. A structured client is told that much rather than
          * a bare "done": what the hotkey changed is read back with
          * GET_OPTION. MENU_TOGGLE is the one that has already acted,
          * above, and reports the menu instead. */
         if (handle->structured)
         {
            char   reply[NAME_MAX_LENGTH + 16];
            size_t _len;
#ifdef HAVE_MENU
            if (map[i].id == RARCH_MENU_TOGGLE)
            {
               struct menu_state *menu_st = menu_state_get_ptr();
               _len = (size_t)snprintf(reply, sizeof(reply), "%s %s\n",
                     map[i].str,
                     (menu_st && (menu_st->flags & MENU_ST_FLAG_ALIVE))
                        ? "open" : "closed");
            }
            else
#endif
               _len = (size_t)snprintf(reply, sizeof(reply), "%s pressed\n",
                     map[i].str);
            handle->replier(handle, reply, _len);
         }
         return true;
      }
   return false;
}

/* MENU, DISK, REINIT, STATE, REPLAY and CORE: a family of commands as one,
 * so a structured client is offered one tool with a choice rather than
 * a tool apiece. Each word runs as the command it stands for, which
 * line clients can still send by name; @rest says it takes what
 * follows the word, a slot or a frame. */
struct cmd_choice
{
   const char *word;
   const char *name;
   bool        rest;
};

static bool command_run_choice(command_t *cmd, const char *family,
      const struct cmd_choice *choices, size_t count, const char *values,
      const char *arg)
{
   size_t      i;
   size_t      n;
   const char *rest;
   while (arg && *arg == ' ')
      arg++;
   if (!arg)
      arg = "";
   for (rest = arg; *rest && *rest != ' '; rest++)
      ;
   n = (size_t)(rest - arg);
   while (*rest == ' ')
      rest++;
   for (i = 0; i < count; i++)
   {
      if (strncmp(arg, choices[i].word, n) || choices[i].word[n])
         continue;
      if (!choices[i].rest && *rest)
      {
         command_reply_error(cmd, family, "nothing after %s",
               choices[i].word);
         return false;
      }
      {
         bool ret;
         command_family_now.family  = family;
         command_family_now.word    = choices[i].word;
         command_family_now.name    = choices[i].name;
         command_family_now.replier = cmd->replier;
         cmd->replier               = command_family_replier;
         ret                        = command_run(cmd, choices[i].name, rest);
         cmd->replier               = command_family_now.replier;
         /* what answers nothing of its own still answers as the tool */
         if (ret && !command_family_now.answered && cmd->structured)
         {
            char   msg[64];
            int    _len = snprintf(msg, sizeof(msg), "%s %s\n", family,
                  choices[i].word);
            if (_len > 0 && (size_t)_len < sizeof(msg))
               cmd->replier(cmd, msg, (size_t)_len);
         }
         memset(&command_family_now, 0, sizeof(command_family_now));
         return ret;
      }
   }
   command_reply_error(cmd, family, "one of %s", values);
   return false;
}

#ifdef HAVE_MENU
/* MENU: the request whose action the next menu frame runs, as the
 * menu's own input would, answered a frame after that with what the
 * menu shows then: a list or a message an action opens is filled in by
 * the frame that follows it. */
static struct
{
   command_deferred_t deferred;
   size_t             index;
   unsigned           from;
   unsigned           action;
   /* menu frames still to run before the answer: the action's, then one */
   unsigned           frames;
   bool               pending;
   bool               has_index;
   bool               has_from;
   bool               lost;
#ifdef HAVE_CORE_SIGNATURES
   bool               refused;
#endif
   /* the list the index was given in: how deep, and its label */
   size_t             depth;
   char               list[64];
} command_menu_st;

/* How deep the list shown is, and its label in @s. */
static size_t command_menu_where(char *s, size_t len)
{
   menu_list_t *list  = menu_state_get_ptr()->entries.list;
   menu_rows_t *stack = list ? MENU_LIST_GET(list, 0) : NULL;
   s[0] = '\0';
   if (!stack || !stack->size)
      return 0;
   if (stack->list[stack->size - 1].label)
      strlcpy(s, stack->list[stack->size - 1].label, len);
   return stack->size;
}

static void command_menu_clean(char *s)
{
   for (; *s; s++)
      if (*s == '\t' || *s == '\n' || *s == '\r')
         *s = ' ';
}

/* The title of the list @i deep in @stack. A playlist's tab is titled
 * "Horizontal Menu" there; its playlist's name says which it is. */
static void command_menu_level_title(const menu_rows_t *stack, size_t i,
      char *s, size_t len)
{
   struct menu_state       *menu_st = menu_state_get_ptr();
   const menu_ctx_driver_t *drv     = menu_st->driver_ctx;
   menu_file_list_cbs_t    *cbs     =
      (menu_file_list_cbs_t*)stack->list[i].actiondata;
   s[0] = '\0';
   if (     stack->list[i].type == MENU_SETTING_HORIZONTAL_MENU
         && drv && drv->list_get_entry && drv->list_get_selection
         && drv->list_get_size)
   {
      size_t sel  = drv->list_get_selection(menu_st->userdata);
      size_t tabs = drv->list_get_size(menu_st->userdata, MENU_LIST_TABS);
      struct menu_row *item = sel > tabs
         ? (struct menu_row*)drv->list_get_entry(menu_st->userdata,
               MENU_LIST_HORIZONTAL, (unsigned)(sel - (tabs + 1)))
         : NULL;
      if (item && item->path && *item->path)
      {
         strlcpy(s, path_basename(item->path), len);
         path_remove_extension(s);
         return;
      }
   }
   if (i + 1 == stack->size)
      menu_entries_get_title(s, len);
   else if (cbs && cbs->action_get_title)
      cbs->action_get_title(stack->list[i].path, stack->list[i].label,
            stack->list[i].type, s, len);
}

/* What the menu shows: its title, a page of entries - number, label
 * and value - holding the selection, or from @from, and which entry is
 * selected of how many. NULL where out of memory; the length in
 * @out_len. */
static char *command_menu_answer(bool has_from, unsigned from,
      size_t *out_len)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_list_t       *list    = menu_st->entries.list;
   menu_rows_t       *buf     = list
      ? MENU_LIST_GET_SELECTION(list, (unsigned)0) : NULL;
   size_t             count   = buf ? buf->size : 0;
   size_t             sel     = menu_st->selection_ptr;
   size_t             size    = 8192 + COMMAND_MENU_PAGE * 560;
   size_t             _len;
   size_t             i;
   size_t             first;
   char              *out;
   struct menu_row_view view;
   struct menu_row_view *entry = &view;
   char row_title[MENU_LABEL_MAX_LENGTH];
   char row_path[NAME_MAX_LENGTH], row_value[NAME_MAX_LENGTH];

   if (!(out = (char*)malloc(size)))
      return NULL;
   if (!(menu_st->flags & MENU_ST_FLAG_ALIVE) || !buf)
   {
      *out_len = strlcpy(out, "CLOSED\n", size);
      return out;
   }
   {
      menu_rows_t *stack = MENU_LIST_GET(list, 0);
      char         title[256];
      title[0] = '\0';
      if (stack && stack->size)
         command_menu_level_title(stack, stack->size - 1, title,
               sizeof(title));
      command_menu_clean(title);
      _len = (size_t)snprintf(out, size, "MENU %s\n", title);
      /* how it got there: the open menu remembers where it was left */
      if (stack && stack->size > 1)
      {
         size_t d;
         _len += strlcpy(out + _len, "PATH ", size - _len);
         for (d = 0; d < stack->size && d < 16; d++)
         {
            command_menu_level_title(stack, d, title, sizeof(title));
            command_menu_clean(title);
            _len += (size_t)snprintf(out + _len, size - _len, "%s%s",
                  d ? " > " : "", title);
         }
         _len += strlcpy(out + _len, "\n", size - _len);
      }
   }
   /* what waits on the user over the list: typing, or a message that a
    * second a confirms - "Press again to quit" */
   if (menu_input_dialog_get_display_kb())
   {
      char label[256];
      strlcpy(label, input_driver_text_entry_label(), sizeof(label));
      command_menu_clean(label);
      _len += (size_t)snprintf(out + _len, size - _len, "KEYBOARD %s\n",
            label);
   }
   else if (menu_st->driver_data && *MENU_STATE_TEXT(menu_st->driver_data))
   {
      char msg[sizeof(menu_st->driver_data->menu_state_msg)];
      strlcpy(msg, MENU_STATE_TEXT(menu_st->driver_data), sizeof(msg));
      command_menu_clean(msg);
      _len += (size_t)snprintf(out + _len, size - _len, "MESSAGE %s\n",
            msg);
   }
   first = has_from ? from : sel - sel % COMMAND_MENU_PAGE;
   for (i = first; i < count && i < first + COMMAND_MENU_PAGE; i++)
   {
      char       *label;
      char       *value;
      const char *shown;
      MENU_ENTRY_INITIALIZE((*entry));
      entry->rich_label = row_title;
      entry->path_buffer = row_path;
      entry->value_buffer = row_value;
      entry->flags |= MENU_ENTRY_FLAG_PATH_ENABLED
                    | MENU_ENTRY_FLAG_VALUE_ENABLED;
      menu_entry_get(entry, 0, i, NULL, true);
      label = *row_title ? row_title : row_path;
      value = row_value;
      command_menu_clean(label);
      command_menu_clean(value);
      /* a choice in a list of them has no value, only whether it is the
       * one chosen */
      shown = !*value && (entry->flags & MENU_ENTRY_FLAG_CHECKED)
         ? "checked" : value;
      _len += (size_t)snprintf(out + _len, size - _len, "%u\t%.255s\t%.255s\n",
            (unsigned)i, label, shown);
   }
   _len += (size_t)snprintf(out + _len, size - _len, "SELECTED %u\nCOUNT %u\n",
         (unsigned)sel, (unsigned)count);
   if (i < count)
      _len += (size_t)snprintf(out + _len, size - _len, "MORE %u\n",
            (unsigned)i);
   *out_len = _len;
   return out;
}

/* The menu's own action for this frame, or the one a MENU request
 * asks for in its place: on the entry it names, where it names one. */
unsigned command_menu_action(unsigned action)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   char               where[sizeof(command_menu_st.list)];
   if (!command_menu_st.pending || command_menu_st.frames < 2)
      return action;
#ifdef HAVE_CORE_SIGNATURES
   if (menu_core_warning_user_only())
   {
      command_menu_st.has_index = false;
      command_menu_st.refused   = true;
      return action;
   }
#endif
   /* a request is input, as a press is: no screensaver comes over it,
    * and one up takes the press that ends it */
   menu_st->input_last_time_us = menu_st->current_time_us;
   if (menu_st->flags & MENU_ST_FLAG_SCREENSAVER_ACTIVE)
   {
      menu_st->flags &= ~MENU_ST_FLAG_SCREENSAVER_ACTIVE;
      if (menu_st->driver_ctx && menu_st->driver_ctx->environ_cb)
         menu_st->driver_ctx->environ_cb(MENU_ENVIRON_DISABLE_SCREENSAVER,
               NULL, menu_st->userdata);
   }
   if (command_menu_st.has_index)
   {
      command_menu_st.has_index = false;
      /* the list may have changed since the request checked it - another
       * list, or this one shorter: then nothing is done to whichever
       * entry took that place */
      if (     !menu_st->entries.list
            || command_menu_where(where, sizeof(where))
               != command_menu_st.depth
            || !string_is_equal(where, command_menu_st.list)
            || command_menu_st.index
               >= MENU_LIST_GET_SELECTION(menu_st->entries.list, 0)->size)
      {
         command_menu_st.lost   = true;
         command_menu_st.action = MENU_ACTION_NOOP;
         return action;
      }
      menu_st->selection_ptr = command_menu_st.index;
      if (menu_st->driver_ctx && menu_st->driver_ctx->navigation_set)
         menu_st->driver_ctx->navigation_set(menu_st->userdata, true);
   }
   return command_menu_st.action;
}

/* Before commands are read: a MENU request whose menu closed before
 * running it - a hotkey, another client - is answered that it is
 * closed, as no menu frame will answer it. */
void command_menu_closed(void)
{
   if (     command_menu_st.pending
         && !(menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE))
      command_menu_iterated();
}

/* After a menu frame: answers the MENU request it ran. */
void command_menu_iterated(void)
{
   char  *out;
   size_t _len = 0;
   if (!command_menu_st.pending)
      return;
   if (     --command_menu_st.frames
         && (menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE))
      return;
   command_menu_st.pending = false;
#ifdef HAVE_CORE_SIGNATURES
   if (command_menu_st.refused)
   {
      command_menu_st.refused = false;
      command_deferred_send(&command_menu_st.deferred,
            "MENU ERROR only the user can answer this screen\n",
            STRLEN_CONST("MENU ERROR only the user can answer this "
               "screen\n"), true);
      return;
   }
#endif
   if (command_menu_st.lost)
   {
      command_menu_st.lost = false;
      command_deferred_send(&command_menu_st.deferred,
            "MENU ERROR the list changed before the entry could be "
            "reached\n", STRLEN_CONST("MENU ERROR the list changed before "
               "the entry could be reached\n"), true);
      return;
   }
   if ((out = command_menu_answer(command_menu_st.has_from,
               command_menu_st.from, &_len)))
      command_deferred_send(&command_menu_st.deferred, out, _len, false);
   else
      command_deferred_send(&command_menu_st.deferred,
            "MENU ERROR out of memory\n",
            STRLEN_CONST("MENU ERROR out of memory\n"), true);
   free(out);
}
#endif

/* MENU <action> [index] [from <entry>] */
bool command_menu(command_t *cmd, const char *arg)
{
#ifdef HAVE_MENU
   static const struct
   {
      const char *word;
      unsigned    action;
      bool        index;
   } actions[] = {
      { "show",   MENU_ACTION_NOOP,   false },
      { "open",   MENU_ACTION_NOOP,   false },
      { "close",  MENU_ACTION_NOOP,   false },
      { "select", MENU_ACTION_NOOP,   true  },
      { "up",     MENU_ACTION_UP,     false },
      { "down",   MENU_ACTION_DOWN,   false },
      { "left",   MENU_ACTION_LEFT,   true  },
      { "right",  MENU_ACTION_RIGHT,  true  },
      { "a",      MENU_ACTION_OK,     true  },
      { "b",      MENU_ACTION_CANCEL, false },
      { "type",   MENU_ACTION_NOOP,   false }
   };
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_list_t       *list    = menu_st->entries.list;
   menu_rows_t       *buf     = list
      ? MENU_LIST_GET_SELECTION(list, (unsigned)0) : NULL;
   bool               alive   = (menu_st->flags & MENU_ST_FLAG_ALIVE) && buf;
   const char        *p       = arg ? arg : "";
   char              *end;
   unsigned long      index   = 0;
   unsigned long      from    = 0;
   bool               has_index = false;
   bool               has_from  = false;
   size_t             n;
   size_t             i;

   while (*p == ' ')
      p++;
   for (n = 0; p[n] && p[n] != ' '; n++)
      ;
   for (i = 0; i < ARRAY_SIZE(actions); i++)
      if (!strncmp(p, actions[i].word, n) && !actions[i].word[n])
         break;
   if (!n || i == ARRAY_SIZE(actions))
   {
      command_reply_error(cmd, "MENU", "one of %s", COMMAND_MENU_ACTIONS);
      return false;
   }
   for (p += n; *p == ' '; p++)
      ;
   /* the rest of the line is the text, spaces and all */
   if (string_is_equal(actions[i].word, "type"))
   {
      if (!alive || !menu_input_dialog_get_display_kb())
      {
         command_reply_error(cmd, "MENU", "no keyboard is open: a on an "
               "entry that asks for text opens one");
         return false;
      }
      for (n = 0; p[n]; n++)
         if ((unsigned char)p[n] < 0x20 || p[n] == 0x7f)
         {
            command_reply_error(cmd, "MENU", "type takes one line of text, "
                  "with no tab or control character");
            return false;
         }
      input_driver_keyboard_line_set(p, n);
      input_keyboard_event(true,  '\n', '\n', 0, RETRO_DEVICE_KEYBOARD);
      input_keyboard_event(false, '\n', 0,    0, RETRO_DEVICE_KEYBOARD);
      p += n;
   }
   else if (*p >= '0' && *p <= '9')
   {
      index     = strtoul(p, &end, 10);
      has_index = true;
      for (p = end; *p == ' '; p++)
         ;
   }
   if (!strncmp(p, "from ", 5))
   {
      for (p += 5; *p == ' '; p++)
         ;
      if (*p < '0' || *p > '9')
      {
         command_reply_error(cmd, "MENU", "an entry number after from");
         return false;
      }
      from     = strtoul(p, &end, 10);
      has_from = true;
      for (p = end; *p == ' '; p++)
         ;
   }
   if (*p)
   {
      command_reply_error(cmd, "MENU", "%s [index] [from <entry>], not %s",
            actions[i].word, p);
      return false;
   }
   if (has_index && !actions[i].index)
   {
      command_reply_error(cmd, "MENU", "%s takes no index", actions[i].word);
      return false;
   }
   if (!has_index && string_is_equal(actions[i].word, "select"))
   {
      command_reply_error(cmd, "MENU", "select needs an index");
      return false;
   }
   if (string_is_equal(actions[i].word, "close"))
   {
      char  *out;
      size_t _len = 0;
      if (menu_st->flags & MENU_ST_FLAG_ALIVE)
         command_event(CMD_EVENT_MENU_TOGGLE, NULL);
      if (menu_st->flags & MENU_ST_FLAG_ALIVE)
      {
         command_reply_error(cmd, "MENU", "the menu stays open with no "
               "content running");
         return false;
      }
      if (!(out = command_menu_answer(false, 0, &_len)))
         return false;
      cmd->replier(cmd, out, _len);
      free(out);
      return true;
   }
   if (string_is_equal(actions[i].word, "open"))
   {
      if (!(menu_st->flags & MENU_ST_FLAG_ALIVE))
         command_event(CMD_EVENT_MENU_TOGGLE, NULL);
      if (!(menu_st->flags & MENU_ST_FLAG_ALIVE))
      {
         command_reply_error(cmd, "MENU", "the menu cannot open now");
         return false;
      }
   }
   else if (!alive && !string_is_equal(actions[i].word, "show"))
   {
      command_reply_error(cmd, "MENU", "the menu is closed: MENU open "
            "opens it");
      return false;
   }
   else if (has_index && index >= buf->size)
   {
      command_reply_error(cmd, "MENU", "no entry %lu: the list has %u",
            index, (unsigned)buf->size);
      return false;
   }
   /* what nothing changes is answered now */
   if (string_is_equal(actions[i].word, "show"))
   {
      char  *out;
      size_t _len = 0;
      if (!(out = command_menu_answer(has_from, (unsigned)from, &_len)))
         return false;
      cmd->replier(cmd, out, _len);
      free(out);
      return true;
   }
   if (command_menu_st.pending)
      command_deferred_send(&command_menu_st.deferred,
            "MENU ERROR replaced by another MENU request\n",
            STRLEN_CONST("MENU ERROR replaced by another MENU request\n"),
            true);
   command_menu_st.action    = actions[i].action;
   command_menu_st.index     = (size_t)index;
   command_menu_st.has_index = has_index;
   command_menu_st.from      = (unsigned)from;
   command_menu_st.has_from  = has_from;
   command_menu_st.depth     = command_menu_where(command_menu_st.list,
         sizeof(command_menu_st.list));
   command_menu_st.lost      = false;
#ifdef HAVE_CORE_SIGNATURES
   command_menu_st.refused   = false;
#endif
   command_menu_st.frames    = 2;
   command_menu_st.pending   = true;
   command_deferred_take(&command_menu_st.deferred, cmd);
   return true;
#else
   command_reply_error(cmd, "MENU", "this build has no menu");
   return false;
#endif
}

/* @arg past its leading spaces into @s, its trailing ones dropped: a
 * word or a name, or "" for none. False where it does not fit. */
static bool command_arg_name(const char *arg, char *s, size_t len)
{
   size_t n;
   while (arg && *arg == ' ')
      arg++;
   if ((n = strlcpy(s, arg ? arg : "", len)) >= len)
      return false;
   for (; n && s[n - 1] == ' '; n--)
      s[n - 1] = '\0';
   return true;
}

/* Changing the disc calls the core, so this runs from the reply's main
 * thread task. The core may have closed since it was asked for. */
static bool command_disk_start(struct command_reply *r)
{
   disk_control_interface_t *disk =
      &runloop_state_get_ptr()->system.disk_control;
   const char *error              = NULL;
   bool        quiet              = false;

   if (!disk_control_enabled(disk))
      error = "this core has no disk control";
   else if (r->event == CMD_EVENT_DISK_EJECT_TOGGLE)
   {
      bool out = disk_control_get_eject_state(disk);
      if (command_event(r->event, &quiet))
         snprintf(r->ok, sizeof(r->ok), "DISK eject %s",
               out ? "inserted" : "ejected");
      else
         error = out ? "the core would not insert the disc"
                     : "the core would not eject the disc";
   }
   else if (command_event(r->event, &quiet))
      snprintf(r->ok, sizeof(r->ok), "DISK %s %u of %u",
            r->event == CMD_EVENT_DISK_NEXT ? "next" : "prev",
            disk_control_get_image_index(disk) + 1,
            disk_control_get_num_images(disk));
   else
      error = "the core would not change the disc";
   command_reply_done(NULL, NULL, r, error);
   return true;
}

/* DISK <eject|next|prev>
 *
 * Answers with where it left the disc, rather than pressing the hotkey
 * for it: a hotkey is read only while the content runs, and a client
 * that steps frames leaves it paused. */
bool command_disk(command_t *cmd, const char *arg)
{
   static const struct { const char *word; enum event_command event; }
   choices[] = {
      { "eject", CMD_EVENT_DISK_EJECT_TOGGLE },
      { "next",  CMD_EVENT_DISK_NEXT },
      { "prev",  CMD_EVENT_DISK_PREV }
   };
   char   word[8];
   size_t i;

   if (command_arg_name(arg, word, sizeof(word)))
      for (i = 0; i < ARRAY_SIZE(choices); i++)
         if (string_is_equal(word, choices[i].word))
         {
            struct command_reply *r = command_reply_new("DISK");
            if (r)
            {
               r->event = choices[i].event;
               r->start = command_disk_start;
            }
            return command_reply_push(cmd, r);
         }
   command_reply_error(cmd, "DISK", "one of %s", COMMAND_DISK_ACTIONS);
   return false;
}

bool command_reinit(command_t *cmd, const char *arg)
{
   static const struct cmd_choice choices[] = {
      { "video", "VIDEO_REINIT",   false },
      { "audio", "AUDIO_REINIT",   false },
      { "all",   "DRIVERS_REINIT", false }
   };
   return command_run_choice(cmd, "REINIT", choices, ARRAY_SIZE(choices),
         COMMAND_REINIT_DRIVERS, arg);
}

bool command_state(command_t *cmd, const char *arg)
{
   static const struct cmd_choice choices[] = {
      { "save",       "SAVE_STATE_SLOT",  true  },
      { "load",       "LOAD_STATE_SLOT",  true  },
      { "checkpoint", "CHECKPOINT_STATE", true  },
      { "rollback",   "ROLLBACK_STATE",   true  },
      { "checkpoints", "LIST_CHECKPOINTS", false },
      { "forget",     "FORGET_CHECKPOINT", true },
      { "rewind",     "REWIND_SECONDS",   true  }
   };
   return command_run_choice(cmd, "STATE", choices, ARRAY_SIZE(choices),
         COMMAND_STATE_ACTIONS, arg);
}

bool command_core(command_t *cmd, const char *arg)
{
   static const struct cmd_choice choices[] = {
      { "load",   "LOAD_CORE",   true  },
      { "start",  "START_CORE",  false },
      { "unload", "UNLOAD_CORE", false }
   };
   return command_run_choice(cmd, "CORE", choices, ARRAY_SIZE(choices),
         COMMAND_CORE_ACTIONS, arg);
}

bool command_replay(command_t *cmd, const char *arg)
{
   static const struct cmd_choice choices[] = {
      { "play",       "PLAY_REPLAY_SLOT",       true  },
      { "seek",       "SEEK_REPLAY",            true  },
      { "record",     "RECORD_REPLAY",          false },
      { "halt",       "HALT_REPLAY",            false },
      { "checkpoint", "SAVE_REPLAY_CHECKPOINT", false }
   };
   return command_run_choice(cmd, "REPLAY", choices, ARRAY_SIZE(choices),
         COMMAND_REPLAY_ACTIONS, arg);
}

bool command_input(command_t *cmd, const char *arg)
{
   static const struct cmd_choice choices[] = {
      { "set",     "SET_INPUT",     true },
      { "release", "RELEASE_INPUT", true },
      { "show",    "GET_INPUT",     true }
   };
   return command_run_choice(cmd, "INPUT", choices, ARRAY_SIZE(choices),
         COMMAND_INPUT_ACTIONS, arg);
}

bool command_option(command_t *cmd, const char *arg)
{
   static const struct cmd_choice choices[] = {
      { "show", "GET_OPTION", true },
      { "set",  "SET_OPTION", true }
   };
   return command_run_choice(cmd, "OPTION", choices, ARRAY_SIZE(choices),
         COMMAND_OPTION_ACTIONS, arg);
}

bool command_core_option(command_t *cmd, const char *arg)
{
   static const struct cmd_choice choices[] = {
      { "show", "GET_CORE_OPTION", true },
      { "set",  "SET_CORE_OPTION", true }
   };
   return command_run_choice(cmd, "CORE_OPTION", choices,
         ARRAY_SIZE(choices), COMMAND_OPTION_ACTIONS, arg);
}

bool command_interfaces_held(void)
{
   return runloop_is_content_switching();
}

const struct cmd_action_map *command_action_list(size_t *count)
{
   *count = ARRAY_SIZE(action_map);
   return action_map;
}

const struct cmd_map *command_hotkey_list(size_t *count)
{
   *count = ARRAY_SIZE(map);
   return map;
}

#ifdef HAVE_NETWORK_CMD
static bool command_verify(const char *cmd)
{
   size_t i;
   if (command_get_arg(cmd, NULL, NULL))
      return true;

   RARCH_ERR("[NetCMD] Command \"%s\" is not recognized by the program.\n", cmd);
   RARCH_ERR("[NetCMD] \tValid commands:\n");
   for (i = 0; i < ARRAY_SIZE(map); i++)
      RARCH_ERR("[NetCMD] \t\t%s\n", map[i].str);

   for (i = 0; i < ARRAY_SIZE(action_map); i++)
      RARCH_ERR("[NetCMD] \t\t%s %s\n", action_map[i].str, action_map[i].arg_desc);

   return false;
}

static bool udp_send_packet(const char *host, uint16_t port, const char *msg)
{
   char port_buf[6];
   const struct addrinfo *tmp_info;
   struct addrinfo *addr = NULL;
   struct addrinfo hints = {0};
   size_t          len   = strlen(msg);
   bool            ret   = false;

   snprintf(port_buf, sizeof(port_buf), "%hu", (unsigned short)port);

   hints.ai_socktype = SOCK_DGRAM;
   hints.ai_flags    = AI_NUMERICSERV;

   if (getaddrinfo_retro(host, port_buf, &hints, &addr))
      return false;
   if (!addr)
      return false;

   /* Send to all possible targets. */
   tmp_info = addr;

   do
   {
      int fd = (int)socket(tmp_info->ai_family,
         tmp_info->ai_socktype, tmp_info->ai_protocol);

      if (fd < 0)
         continue;

      if (sendto(fd, msg, (int)len, 0, tmp_info->ai_addr, (socklen_t)tmp_info->ai_addrlen) ==
            (ssize_t)len)
         ret = true;

      socket_close(fd);
   } while ((tmp_info = tmp_info->ai_next));

   freeaddrinfo_retro(addr);

   return ret;
}

/* Whether @s, after a ";", can be a host or a port rather than a STEPS
 * step: no space, no "|" (a list's "|on"), and not "checkpoint". Empty
 * is the default, as in "CMD;;PORT". */
static bool command_network_host_like(const char *s)
{
   return !strchr(s, ' ') && !strchr(s, '|')
      && !string_is_equal(s, "checkpoint");
}

/* @buf is cut up in place */
static bool command_network_send_buf(char *buf)
{
   char *ptr;
   const char *cmd      = NULL;
   const char *host     = NULL;
   const char *port_str = NULL;
   uint16_t port        = DEFAULT_NETWORK_CMD_PORT;

   /* ";host;port" ends it, the two read from the end and only where they
    * can be no STEPS step: a list separates its steps with ";" too */
   cmd = buf;
   if ((ptr = strrchr(buf, ';')) && command_network_host_like(ptr + 1))
   {
      char *prev;
      *ptr = '\0';
      host = ptr + 1;
      if ((prev = strrchr(buf, ';')) && command_network_host_like(prev + 1))
      {
         *prev    = '\0';
         port_str = host;
         host     = prev + 1;
      }
   }

   if (!cmd || !*cmd)
      return false;

   if (!host || !*host)
   {
#ifdef _WIN32
      host = "127.0.0.1";
#else
      host = "localhost";
#endif
   }

   if (port_str && *port_str)
   {
      char *end;
      unsigned long val = strtoul(port_str, &end, 0);
      if (*end || !val || val > 0xFFFF)
      {
         RARCH_ERR("[NetCMD] Invalid port \"%s\".\n", port_str);
         return false;
      }
      port = (uint16_t)val;
   }

   RARCH_LOG("[NetCMD] %s: \"%s\" to %s:%hu.\n",
         msg_hash_to_str(MSG_SENDING_COMMAND),
         cmd, host, (unsigned short)port);

   if (!command_verify(cmd))
      return false;

   return udp_send_packet(host, port, cmd);
}

bool command_network_send(const char *cmd_)
{
   char *buf;
   bool sent;

   if (!cmd_ || !*cmd_ || strlen(cmd_) >= 4096)
      return false;

   if (!network_init() || !(buf = strdup(cmd_)))
      return false;

   sent = command_network_send_buf(buf);
   free(buf);
   return sent;
}
#endif

bool command_show_osd_msg(command_t *cmd, const char* arg)
{
    runloop_msg_queue_push(arg, strlen(arg), 1, 180, false, NULL,
          MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
    return true;
}


/* A whole number and nothing after it but spaces, into @out. "3xyz" is
 * not one: it used to come out as 3, and a save then overwrote that
 * slot on an argument its sender had got wrong. */
static bool command_arg_uint(const char *arg, unsigned *out)
{
   char         *end = NULL;
   unsigned long v;

   while (arg && *arg == ' ')
      arg++;
   if (!arg || *arg < '0' || *arg > '9')
      return false;
   errno = 0;
   v     = strtoul(arg, &end, 10);
   while (*end == ' ')
      end++;
   if (*end)
      return false;
   *out = (unsigned)v;
   /* range-checked before narrowing, so 4294967297 is not slot 1, and
    * where long is 32 bits strtoul clamps it and says so */
   return errno != ERANGE && (unsigned long)*out == v;
}

/* A state or replay slot: past INT_MAX one turns negative, which is the
 * auto slot's file. */
static bool command_arg_slot(const char *arg, unsigned *out)
{
   return command_arg_uint(arg, out) && *out <= INT_MAX;
}

/* From the first packet no state is saved or loaded; asked again when
 * the task runs, as the link may have started in between */
static bool command_state_linked(struct command_reply *r)
{
   if (!core_session_linked())
      return false;
   r->state_loaded = false;
   command_reply_done(NULL, NULL, r, msg_hash_to_str(MSG_SESSION_LINKED));
   return true;
}

static bool command_load_state_start(struct command_reply *r)
{
   if (command_state_linked(r))
      return true;
   return content_load_state_notify(r->path, false, false,
         command_reply_done, r);
}

/* Serializing re-enters the core, so this must not run from a command's
 * own poll. */
static bool command_save_state_start(struct command_reply *r)
{
   if (command_state_linked(r))
      return true;
   if (!content_save_state_notify(r->path, true, command_reply_done, r))
   {
      /* on the heap: this runs from a task, whose thread may have a
       * small stack */
      const char *what = msg_hash_to_str(MSG_FAILED_TO_SAVE_STATE_TO);
      size_t      len  = strlen(what) + strlen(r->path) + 8;
      char       *msg  = (char*)malloc(len);
      if (msg)
         snprintf(msg, len, "%s \"%s\".", what, r->path);
      command_reply_done(NULL, NULL, r, msg ? msg : what);
      free(msg);
   }
   return true;
}

/* LOAD_STATE_SLOT and SAVE_STATE_SLOT, answered once their task is
 * through. */
static bool command_state_slot(command_t *cmd, const char *arg, bool load)
{
   const char *name             = load ? "LOAD_STATE_SLOT" : "SAVE_STATE_SLOT";
   unsigned int slot            = 0;
   bool savestates_enabled      = core_info_current_supports_savestate();
   struct command_reply *r;

   if (!command_arg_slot(arg, &slot))
   {
      command_reply_error(cmd, name, "a slot number, not %s",
            (arg && *arg) ? arg : "nothing");
      return false;
   }
   if (core_session_linked())
   {
      command_reply_error(cmd, name, "%s",
            msg_hash_to_str(MSG_SESSION_LINKED));
      return false;
   }

   if ((r = command_reply_new(name)))
   {
      runloop_get_savestate_path(r->path, sizeof(r->path), slot);
      /* For LOADING, an existing state file outranks metadata and
       * save-capability probes: core_serialize_size() measures whether
       * the core can SAVE right now (0 at e.g. a game's own main menu),
       * which says nothing about whether it can restore. Let the load
       * task and retro_unserialize() arbitrate. */
      if (load && !savestates_enabled)
         savestates_enabled = path_is_valid(r->path);
      if (savestates_enabled)
      {
         snprintf(r->ok, sizeof(r->ok), "%s %u", name, slot);
         r->state_loaded = load;
         r->start        = load ? command_load_state_start
                                : command_save_state_start;
         return command_reply_push(cmd, r);
      }
      free(r);
      command_reply_error(cmd, name,
            load ? "no state in slot %u, and this core cannot restore one"
                 : "this core cannot save a state to slot %u right now",
            slot);
      return false;
   }

   command_reply_error(cmd, name, "out of memory");
   return false;
}

/* The states STATE checkpoint keeps, in memory rather than a slot's
 * file, for STATE rollback; dropped when the content closes. The
 * first is the unnamed one, the rest those kept by name, in the order
 * their names were first taken. The next state is serialized into
 * @spare and swapped with the one it replaces once it is whole, so a
 * checkpoint reuses the buffer the last one let go of, and a failed
 * one leaves the state it would have replaced as it was. */
struct command_checkpoint
{
   char   name[COMMAND_CHECKPOINT_NAME_MAX + 1]; /* empty: the unnamed one */
   void  *data;
   size_t size;
   size_t cap;       /* what @data holds */
};

/* room for every name, separated by spaces */
#define COMMAND_CHECKPOINT_NAMES_LEN \
   (COMMAND_CHECKPOINTS_MAX * (COMMAND_CHECKPOINT_NAME_MAX + 1))

static struct
{
   struct command_checkpoint kept[1 + COMMAND_CHECKPOINTS_MAX];
   void  *spare;
   size_t spare_cap; /* what @spare holds */
} command_checkpoints;

void command_checkpoint_clear(void)
{
   size_t i;
   for (i = 0; i < ARRAY_SIZE(command_checkpoints.kept); i++)
      free(command_checkpoints.kept[i].data);
   free(command_checkpoints.spare);
   memset(&command_checkpoints, 0, sizeof(command_checkpoints));
}

/* The length of @s where it is all letters, digits, "_", "-" and ".",
 * else 0: a checkpoint's name, or a file's with no directory in it. */
static size_t command_name_len(const char *s)
{
   size_t n;
   for (n = 0; s[n]; n++)
      if (     !ISALNUM((unsigned char)s[n])
            && s[n] != '_' && s[n] != '-' && s[n] != '.')
         return 0;
   return n;
}

/* A checkpoint name: a letter, then letters, digits, "_", "-" and "."
 * - nothing a slot number, a STEPS list or a "|" could be read as, nor
 * "none" or "unnamed", which STATE checkpoints answers with. */
#define COMMAND_CHECKPOINT_NAME_RULE "a name of up to %u letters, " \
   "digits, \"_\", \"-\" and \".\", starting with a letter, other " \
   "than none and unnamed"
static bool command_checkpoint_name_valid(const char *s)
{
   size_t n = command_name_len(s);
   return n && n <= COMMAND_CHECKPOINT_NAME_MAX
         && ISALPHA((unsigned char)*s)
         && !string_is_equal(s, "none")
         && !string_is_equal(s, "unnamed");
}

/* The checkpoint kept as @name, "" being the unnamed one, or NULL; with
 * @make, a free one where it is not kept yet, NULL where all are in use. */
static struct command_checkpoint *command_checkpoint_find(const char *name,
      bool make)
{
   size_t i;
   for (i = *name ? 1 : 0; i < ARRAY_SIZE(command_checkpoints.kept); i++)
   {
      struct command_checkpoint *c = &command_checkpoints.kept[i];
      if (!c->data)
         return make ? c : NULL;
      if (string_is_equal(c->name, name))
         return c;
   }
   return NULL;
}

/* The names kept, oldest first and separated by spaces, or "none". */
static void command_checkpoint_names(char *s, size_t len)
{
   size_t i;
   size_t _len = 0;
   *s = '\0';
   for (i = 1; i < ARRAY_SIZE(command_checkpoints.kept); i++)
   {
      if (!command_checkpoints.kept[i].data)
         break;
      if (_len)
         strlcpy_append(s, len, &_len, " ");
      strlcpy_append(s, len, &_len, command_checkpoints.kept[i].name);
   }
   if (!_len)
      strlcpy(s, "none", len);
}

/* Why @name, "" being the unnamed one, cannot be rolled back to or
 * forgotten: it is not kept, and these are. */
static void command_checkpoint_missing(const char *name, char *s,
      size_t len)
{
   char names[COMMAND_CHECKPOINT_NAMES_LEN];
   command_checkpoint_names(names, sizeof(names));
   snprintf(s, len, "no checkpoint %s%.*s; named: %s",
         *name ? "named " : "without a name",
         (int)COMMAND_CHECKPOINT_NAME_MAX, name, names);
}

/* Keeps the core's state as the checkpoint @name, "" for the unnamed
 * one, replacing what that name kept. Serializing re-enters the core,
 * so only with the core off the stack. False with the reason in @why. */
static bool command_checkpoint_take(const char *name, char *why,
      size_t why_len)
{
   retro_ctx_serialize_info_t info;
   struct command_checkpoint *c;
   size_t len = core_serialize_size();
   void  *buf;
   if (!(c = command_checkpoint_find(name, true)))
   {
      char names[COMMAND_CHECKPOINT_NAMES_LEN];
      command_checkpoint_names(names, sizeof(names));
      snprintf(why, why_len, "%u named checkpoints at most: take one "
            "of %s again", (unsigned)COMMAND_CHECKPOINTS_MAX, names);
      return false;
   }
   strlcpy(why, "this core cannot save a state right now", why_len);
   /* console 0's alone, which a session's load refuses */
   if (!len || core_session_pending())
      return false;
   if (command_checkpoints.spare_cap < len)
   {
      /* nothing in it is kept, so no realloc to copy it */
      free(command_checkpoints.spare);
      command_checkpoints.spare     = malloc(len);
      command_checkpoints.spare_cap = command_checkpoints.spare ? len : 0;
      if (!command_checkpoints.spare)
         return false;
   }
   info.data_const = NULL;
   info.data       = command_checkpoints.spare;
   info.size       = len;
   if (!core_serialize(&info))
      return false;
   buf                           = c->data;
   c->data                       = command_checkpoints.spare;
   command_checkpoints.spare     = buf;
   c->size                       = len;
   len                           = c->cap;
   c->cap                        = command_checkpoints.spare_cap;
   command_checkpoints.spare_cap = len;
   strlcpy(c->name, name, sizeof(c->name));
   return true;
}

/* Serializing re-enters the core, so this runs from the reply's main
 * thread task, as a save to a slot does. The checkpoint's name is in
 * @path, empty for the unnamed one. */
static bool command_checkpoint_start(struct command_reply *r)
{
   char        why[COMMAND_CHECKPOINT_NAMES_LEN + 128];
   const char *error = NULL;
   if (r->state_loaded)
   {
      struct command_checkpoint *c = command_checkpoint_find(r->path, false);
      bool ramped;
      if (!c)
      {
         command_checkpoint_missing(r->path, why, sizeof(why));
         error = why;
      }
      /* as a load from a slot is refused: the recording would go on
       * from a state it never saw */
      else if (input_driver_replay_recording())
         error = "a replay is recording, which a rollback would break";
      else
      {
         /* through the loader of states without RetroArch's wrapper,
          * which resets the achievements and stops a replay playing,
          * as a load does */
         ramped = audio_driver_jump_fade_begin();
         if (!content_deserialize_state(c->data, c->size))
            error = "the core could not restore the checkpoint";
         audio_driver_jump_fade_end(ramped);
      }
   }
   else if (!command_checkpoint_take(r->path, why, sizeof(why)))
      error = why;
   command_reply_done(NULL, NULL, r, error);
   return true;
}

/* Runs @start for the checkpoint named in @arg, or the unnamed one, and
 * answers as @name. From the reply's main thread task, so each answers
 * after the checkpoints asked before it. */
static bool command_checkpoint_push(command_t *cmd, const char *name,
      const char *arg, bool (*start)(struct command_reply *r), bool load)
{
   char cp[COMMAND_CHECKPOINT_NAME_MAX + 2];
   struct command_reply *r;
   if (     !command_arg_name(arg, cp, sizeof(cp))
         || (*cp && !command_checkpoint_name_valid(cp)))
   {
      command_reply_error(cmd, name, COMMAND_CHECKPOINT_NAME_RULE
            ", or no name", (unsigned)COMMAND_CHECKPOINT_NAME_MAX);
      return false;
   }
   if (!(r = command_reply_new(name)))
   {
      command_reply_error(cmd, name, "out of memory");
      return false;
   }
   strlcpy(r->path, cp, sizeof(r->path));
   if (*cp)
      snprintf(r->ok, sizeof(r->ok), "%s %s", name, cp);
   r->state_loaded = load;
   r->start        = start;
   return command_reply_push(cmd, r);
}

static bool command_checkpoint_state(command_t *cmd, const char *arg,
      bool rollback)
{
   const char *name = rollback ? "ROLLBACK_STATE" : "CHECKPOINT_STATE";
   if (core_session_pending())
   {
      command_reply_error(cmd, name, "%s", core_session_linked()
            ? msg_hash_to_str(MSG_SESSION_LINKED)
            : "a session of several consoles keeps no checkpoint");
      return false;
   }
   if (!core_info_current_supports_savestate())
   {
      command_reply_error(cmd, name, "this core cannot save a state");
      return false;
   }
#ifdef HAVE_CHEEVOS
   if (rcheevos_hardcore_active())
   {
      command_reply_error(cmd, name,
            "achievements hardcore mode forbids states");
      return false;
   }
#endif
   return command_checkpoint_push(cmd, name, arg, command_checkpoint_start,
         rollback);
}

/* The names kept, oldest first, then whether the unnamed one is. */
static bool command_checkpoint_list_start(struct command_reply *r)
{
   char names[COMMAND_CHECKPOINT_NAMES_LEN + 16];
   bool unnamed = command_checkpoints.kept[0].data != NULL;
   if (unnamed && !command_checkpoints.kept[1].data)
      strlcpy(names, "unnamed", sizeof(names));
   else
   {
      command_checkpoint_names(names, sizeof(names));
      if (unnamed)
         strlcat(names, ", unnamed", sizeof(names));
   }
   command_reply_done(NULL, names, r, NULL);
   return true;
}

bool command_checkpoint_list(command_t *cmd, const char *arg)
{
   while (arg && *arg == ' ')
      arg++;
   if (arg && *arg)
   {
      command_reply_error(cmd, "LIST_CHECKPOINTS", "nothing after it");
      return false;
   }
   return command_checkpoint_push(cmd, "LIST_CHECKPOINTS", NULL,
         command_checkpoint_list_start, false);
}

/* Frees the state kept under the name in @path, or the unnamed one.
 * The names after it move up, so those kept stay in the order they
 * were first taken. */
static bool command_checkpoint_forget_start(struct command_reply *r)
{
   char   why[COMMAND_CHECKPOINT_NAMES_LEN + 64];
   size_t i;
   struct command_checkpoint *c = command_checkpoint_find(r->path, false);
   if (!c)
   {
      command_checkpoint_missing(r->path, why, sizeof(why));
      command_reply_done(NULL, NULL, r, why);
      return true;
   }
   free(c->data);
   i = (size_t)(c - command_checkpoints.kept);
   if (i)
   {
      size_t last = ARRAY_SIZE(command_checkpoints.kept) - 1;
      memmove(c, c + 1, (last - i) * sizeof(*c));
      c = &command_checkpoints.kept[last];
   }
   memset(c, 0, sizeof(*c));
   command_reply_done(NULL, NULL, r, NULL);
   return true;
}

/* FORGET_CHECKPOINT [name]: for a core whose states are too large to
 * keep them all until the content closes. */
bool command_checkpoint_forget(command_t *cmd, const char *arg)
{
   return command_checkpoint_push(cmd, "FORGET_CHECKPOINT", arg,
         command_checkpoint_forget_start, false);
}

bool command_checkpoint_save(command_t *cmd, const char *arg)
{
   return command_checkpoint_state(cmd, arg, false);
}

#ifdef HAVE_REWIND
/* What stands in the way of a rewind now, or NULL. Asked when the
 * command arrives and again when its task runs: a command queued
 * before it in the same batch, a replay played or content closed, has
 * run in between. */
static const char *command_rewind_refusal(void)
{
   if (!(runloop_get_flags() & RUNLOOP_FLAG_CORE_RUNNING))
      return "no content is running";
#ifdef HAVE_CHEEVOS
   if (rcheevos_hardcore_active())
      return "achievements hardcore mode forbids rewind";
#endif
#ifdef HAVE_NETWORKING
   if (netplay_driver_ctl(RARCH_NETPLAY_CTL_IS_ENABLED, NULL))
      return "netplay is on, which a rewind would put out of step";
#endif
   /* as a rollback is refused: the replay would go on from a state it
    * never saw */
   if (retroarch_ctl(RARCH_CTL_BSV_MOVIE_IS_INITED, NULL))
      return "a replay is open, which a rewind would break";
   if (core_session_linked())
      return msg_hash_to_str(MSG_SESSION_LINKED);
   if (!runloop_state_get_ptr()->rewind_st.state)
      return "rewind is off: OPTION set rewind on turns it on, and the "
             "buffer fills as the content runs";
   return NULL;
}

/* Restoring a state re-enters the core, so this runs from the reply's
 * main thread task, as a rollback does. */
static bool command_rewind_start(struct command_reply *r)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   unsigned granularity        = config_get_ptr()->uints.rewind_granularity;
   double   fps                = video_state_get_ptr()->av_info.timing.fps;
   const char *error           = command_rewind_refusal();
   unsigned states;
   int      stepped;
   bool     ramped;

   if (error)
   {
      r->state_loaded = false;
      command_reply_done(NULL, NULL, r, error);
      return true;
   }
   if (!granularity)
      granularity = 1;
   if (fps <= 0.0)
      fps = 60.0;
   /* the buffer keeps a state every @granularity frames */
   states = (unsigned)((r->count * fps) / granularity + 0.5);
   if (!states)
      states = 1;

   ramped  = audio_driver_jump_fade_begin();
   stepped = state_manager_rewind_steps(&runloop_st->rewind_st, states);
   audio_driver_jump_fade_end(ramped);

   if (stepped <= 0)
   {
      /* nothing was restored, so nothing a load is followed by */
      r->state_loaded = false;
      error = stepped
         ? "the core could not restore the state the rewind reached"
         : "the rewind buffer holds nothing to go back to yet";
   }
   else
      snprintf(r->ok, sizeof(r->ok), "%s %.1f seconds, %u frames",
            r->name, ((unsigned)stepped * granularity) / fps,
            (unsigned)stepped * granularity);
   command_reply_done(NULL, NULL, r, error);
   return true;
}
#endif

/* REWIND_SECONDS <seconds>
 *
 * Steps the content back through the rewind buffer in one request,
 * where the REWIND hotkey goes back one state for each frame it is
 * held. The buffer fills as the content runs with rewind on, and holds
 * what its size setting has room for: asked for more than that, this
 * goes back to the oldest state and answers with how far that was. */
bool command_rewind_seconds(command_t *cmd, const char *arg)
{
#ifdef HAVE_REWIND
   struct command_reply *r;
   const char *error;
   unsigned seconds = 0;
   if (     !command_arg_uint(arg, &seconds)
         || !seconds || seconds > COMMAND_REWIND_SECONDS_MAX)
   {
      command_reply_error(cmd, "REWIND_SECONDS",
            "seconds from 1 to %u, not %s", COMMAND_REWIND_SECONDS_MAX,
            (arg && *arg) ? arg : "nothing");
      return false;
   }
   if ((error = command_rewind_refusal()))
   {
      command_reply_error(cmd, "REWIND_SECONDS", "%s", error);
      return false;
   }
   if (!(r = command_reply_new("REWIND_SECONDS")))
   {
      command_reply_error(cmd, "REWIND_SECONDS", "out of memory");
      return false;
   }
   r->count        = seconds;
   r->state_loaded = true;
   r->start        = command_rewind_start;
   return command_reply_push(cmd, r);
#else
   command_reply_error(cmd, "REWIND_SECONDS", "this build has no rewind");
   return false;
#endif
}

bool command_checkpoint_rollback(command_t *cmd, const char *arg)
{
   return command_checkpoint_state(cmd, arg, true);
}

/* RESET [on|off]: from the reply's main thread task, since a reset
 * re-enters the core; with on, paused after it, as LOAD_CONTENT ...
 * paused is, so nothing runs before the first step. */
static bool command_reset_start(struct command_reply *r)
{
   command_event(CMD_EVENT_RESET, NULL);
   command_reply_done(NULL, NULL, r, NULL);
   return true;
}

bool command_reset(command_t *cmd, const char *arg)
{
   struct command_reply *r;
   bool                  pause = false;
   while (arg && *arg == ' ')
      arg++;
   if (arg && *arg)
   {
      if (string_is_equal(arg, "on"))
         pause = true;
      else if (!string_is_equal(arg, "off"))
      {
         command_reply_error(cmd, "RESET", "on or off, not %s", arg);
         return false;
      }
   }
   if (!(runloop_get_flags() & RUNLOOP_FLAG_CORE_RUNNING))
   {
      command_reply_error(cmd, "RESET", "no content is running");
      return false;
   }
   if (!(r = command_reply_new("RESET")))
   {
      command_reply_error(cmd, "RESET", "out of memory");
      return false;
   }
   r->pause = pause;
   r->reset = true;
   r->start = command_reset_start;
   return command_reply_push(cmd, r);
}

bool command_load_state_slot(command_t *cmd, const char *arg)
{
   return command_state_slot(cmd, arg, true);
}

bool command_save_state_slot(command_t *cmd, const char *arg)
{
   return command_state_slot(cmd, arg, false);
}

bool command_play_replay_slot(command_t *cmd, const char *arg)
{
#ifdef HAVE_BSV_MOVIE
   unsigned int slot            = 0;
   struct command_reply *r      = NULL;
   if (!command_arg_slot(arg, &slot))
   {
      command_reply_error(cmd, "PLAY_REPLAY_SLOT", "a slot number, not %s",
            (arg && *arg) ? arg : "nothing");
      return false;
   }
   if (     core_info_current_supports_savestate()
         && (r = command_reply_new("PLAY_REPLAY_SLOT")))
   {
      runloop_get_replay_path(r->path, sizeof(r->path), slot);
      r->state_loaded = true;
      /* answered from the movie task's callback, on a later frame */
      if (movie_start_playback_notify(input_state_get_ptr(), r->path,
               command_reply_done, r))
      {
         command_deferred_take(&r->deferred, cmd);
         return true;
      }
      free(r);
      command_reply_error(cmd, "PLAY_REPLAY_SLOT",
            "no replay in slot %u", slot);
      return false;
   }
   command_reply_error(cmd, "PLAY_REPLAY_SLOT",
         "this core cannot play a replay");
   return false;
#else
   command_reply_error(cmd, "PLAY_REPLAY_SLOT",
         "this build has no replay support");
   return false;
#endif
}

bool command_seek_replay(command_t *cmd, const char *arg)
{
#ifdef HAVE_BSV_MOVIE
   char reply[32];
   char *endptr  = NULL;
   size_t _len;
   int64_t frame = arg ? (int64_t)strtoll(arg, &endptr, 10) : 0;
   input_driver_state_t *input_st = input_state_get_ptr();
   struct command_reply *r;
   /* strtoll always writes a valid pointer, so an empty or non-numeric
    * argument shows up as no characters consumed; anything but spaces
    * after the number means it was not one. */
   if (arg && endptr != arg)
      while (*endptr == ' ')
         endptr++;
   if (!arg || endptr == arg || *endptr)
   {
      command_reply_error(cmd, "SEEK_REPLAY", "a frame number, not %s",
            (arg && *arg) ? arg : "nothing");
      return false;
   }
   if (!(input_st->bsv_movie_state.flags & (BSV_FLAG_MOVIE_PLAYBACK | BSV_FLAG_MOVIE_RECORDING)))
   {
      command_reply_error(cmd, "SEEK_REPLAY",
            "no replay is playing or recording");
      return false;
   }
#ifdef HAVE_CHEEVOS
   if (rcheevos_hardcore_active())
   {
      command_reply_error(cmd, "SEEK_REPLAY",
            "achievements hardcore mode forbids seeking");
      return false;
   }
#endif
   if (!movie_seek_to_frame(input_st, frame))
   {
      command_reply_error(cmd, "SEEK_REPLAY",
            "the replay could not be seeked to frame %" PRId64, frame);
      return false;
   }
   /* A structured request is answered once the seek has run, on a
    * later frame; a line-based one at once, as it always was. */
   if (cmd->structured && (r = command_reply_new("SEEK_REPLAY")))
   {
      snprintf(r->ok, sizeof(r->ok), "OK %" PRId64,
            input_st->bsv_movie_state.seek_target_frame);
      task_notify_set(&input_st->bsv_movie_op, command_reply_done, r);
      command_deferred_take(&r->deferred, cmd);
      return true;
   }
   _len = (size_t)snprintf(reply, sizeof(reply), "OK %" PRId64 "\n",
         input_st->bsv_movie_state.seek_target_frame);
   cmd->replier(cmd, reply, _len);
   return true;
#else
   command_reply_error(cmd, "SEEK_REPLAY",
         "this build has no replay support");
   return false;
#endif
}

bool command_save_savefiles(command_t *cmd, const char* arg)
{
   /* In the future, this should probably send each saved file path
      to the replier. */
   if (!command_event(CMD_EVENT_SAVE_FILES, NULL))
   {
      command_reply_error(cmd, "SAVE_FILES",
            "nothing to save: no content is loaded, or the core has no "
            "save files");
      return false;
   }
   cmd->replier(cmd, "OK\n", 3);
   return true;
}

bool command_load_savefiles(command_t *cmd, const char* arg)
{
   if (!command_event(CMD_EVENT_LOAD_FILES, NULL))
   {
      command_reply_error(cmd, "LOAD_FILES",
            "nothing to load: no content is loaded, or the core has no "
            "save files");
      return false;
   }
   cmd->replier(cmd, "OK\n", 3);
   return true;
}

/* Largest byte count READ_CORE_RAM / READ_CORE_MEMORY will serve. The
 * reply carries 3 characters per byte and goes out as one UDP datagram,
 * so anything much bigger could not be delivered anyway; the cap also
 * keeps `nbytes * 3` far from wrapping in unsigned int, which a request
 * of ~1431655766 bytes did, allocating a few bytes and writing 4 GiB. */
#define COMMAND_READ_NBYTES_MAX 16384u
/* DUMP_CORE_MEMORY: nothing goes back in the reply, so all of a 64K
 * bank, or a megabyte of a core's RAM, in one request */
#define COMMAND_DUMP_NBYTES_MAX 0x100000u
#define COMMAND_DUMP_NAME_MAX   128u

/* A system or achievement address in hexadecimal, range-checked before
 * it is narrowed, so 100001001 is refused rather than read as 1001. */
static bool command_parse_address(const char *s, unsigned *address,
      char **end)
{
   unsigned long num;
   while (s && *s == ' ')
      s++;
   if (!s || (unsigned char)*s <= ' ' || *s == '-' || *s == '+')
      return false;
   errno    = 0;
   num      = strtoul(s, end, 16);
   *address = (unsigned)num;
   return *end != s && errno != ERANGE && (unsigned long)*address == num;
}

/* The next of a run of hexadecimal bytes separated by spaces: 1 with
 * it in @out, 0 at the end, -1 at anything that is not a byte. A
 * write checks every byte before it makes the first. */
static int command_next_byte(const char **s, uint8_t *out)
{
   char         *end = NULL;
   unsigned long num;
   while (**s == ' ')
      (*s)++;
   if (!**s)
      return 0;
   if (**s == '-' || **s == '+')
      return -1;
   num = strtoul(*s, &end, 16);
   if (end == *s || num > 0xff || (*end && *end != ' '))
      return -1;
   *s   = end;
   *out = (uint8_t)num;
   return 1;
}

static bool command_bytes_valid(const char *s)
{
   uint8_t b;
   int     r;
   while ((r = command_next_byte(&s, &b)) > 0)
      ;
   return r == 0;
}

/* @n bytes of @data as " XX" apiece; gives back the end of what it
 * wrote. */
static char *command_hex_bytes(char *at, const uint8_t *data, size_t n)
{
   static const char hex[] = "0123456789ABCDEF";
   size_t i;
   for (i = 0; i < n; i++)
   {
      *at++ = ' ';
      *at++ = hex[data[i] >> 4];
      *at++ = hex[data[i] & 0x0f];
   }
   return at;
}

#if defined(HAVE_CHEEVOS)
bool command_read_ram(command_t *cmd, const char *arg)
{
   unsigned long num          = 0;
   unsigned int nbytes        = 0;
   unsigned int addr          = 0;
   char *end                  = NULL;

   if (command_parse_address(arg, &addr, &end) && *end == ' ')
      num             = strtoul(end + 1, NULL, 10);
   nbytes             = num <= COMMAND_READ_NBYTES_MAX ? (unsigned)num : 0;

   if (!nbytes)
   {
      command_reply_error(cmd, "READ_CORE_RAM",
            "an achievement address in hexadecimal, a space, and a byte "
            "count from 1 to %u", COMMAND_READ_NBYTES_MAX);
      return false;
   }
   {
      size_t _len             = 0;
      char *reply_at          = NULL;
      unsigned int avail      = 0;
      const uint8_t *data     = rcheevos_patch_address_avail(addr, &avail);
      unsigned int alloc_size;
      char *reply;

      /* Never read past the end of the region the address lives in. */
      if (data && nbytes > avail)
         nbytes = avail;

      /* We allocate more than needed, saving 20 bytes is not really relevant */
      alloc_size = 40 + nbytes * 3;
      reply      = (char*)malloc(alloc_size);
      
      if (!reply)
      {
         command_reply_error(cmd, "READ_CORE_RAM", "out of memory");
         return false;
      }
      
      reply[0]                = '\0';
      reply_at                = reply + snprintf(
            reply, alloc_size - 1, "READ_CORE_RAM" " %x", addr);

      if (data && nbytes > 0)
      {
         char *end = command_hex_bytes(reply_at, data, nbytes);
         *end++    = '\n';
         _len      = (size_t)(end - reply);
      }
      else
      {
         /* no achievement memory at this address; " -1" is what line
          * clients have always read */
         strlcpy_lit(reply_at, " -1\n", alloc_size - (size_t)(reply_at - reply));
         _len = reply_at + STRLEN_CONST(" -1\n") - reply;
         cmd->error = true;
      }
      cmd->replier(cmd, reply, _len);
      free(reply);
   }
   return !cmd->error;
}

bool command_write_ram(command_t *cmd, const char *arg)
{
   unsigned int addr    = 0;
   unsigned int avail   = 0;
   char *end            = NULL;
   uint8_t *data        = NULL;
   uint8_t more;
   const uint8_t *start;

   if (!command_parse_address(arg, &addr, &end) || !command_bytes_valid(end))
   {
      command_reply_error(cmd, "WRITE_CORE_RAM", "an achievement address "
            "in hexadecimal, then bytes from 00 to ff separated by "
            "spaces");
      return false;
   }
   arg   = end;
   data  = (uint8_t *)rcheevos_patch_address_avail(addr, &avail);
   start = data;

   if (!data)
   {
      command_reply_error(cmd, "WRITE_CORE_RAM",
            "no achievement memory at %x; a game with achievements must "
            "be running", addr);
      return false;
   }

   if (rcheevos_hardcore_active())
   {
      RARCH_LOG("[Command] Achievements hardcore mode disabled by WRITE_CORE_RAM.\n");
      rcheevos_pause_hardcore();
   }

   core_state_changed();

   /* Stop at the end of the region: the payload length is whatever the
    * sender put in the datagram. */
   while (avail && command_next_byte(&arg, data) > 0)
   {
      data++;
      avail--;
   }
   /* read into a byte of its own: @data is past the region here */
   if (command_next_byte(&arg, &more) > 0)
      RARCH_WARN("[Command] WRITE_CORE_RAM at %x reached the end of the "
            "memory region; remainder of the payload ignored.\n", addr);
   {
      char   reply[64];
      size_t _len = (size_t)snprintf(reply, sizeof(reply),
            "WRITE_CORE_RAM %x %u\n", addr, (unsigned)(data - start));
      cmd->replier(cmd, reply, _len);
   }
   return true;
}
#endif

/* ---- Queries for clients that browse and launch content --------- */

/* A reply larger than one UDP datagram cannot go back over the network
 * command port; lists stop short of it and say where to go on. */
#define COMMAND_LIST_REPLY_MAX 60000
#define COMMAND_PLAYLIST_PAGE  200

/* ------------------------------------------------------------------ */
/* Options: what GET_OPTION reports and SET_OPTION writes              */

/* Which option a row of the table below is. Every one has a case in
 * command_option_read(), and no default, so that one added here without
 * a case is a warning rather than an option that reports nothing. */
enum cmd_option_id
{
   /* on or off */
   CMD_OPT_PAUSE = 0,
   CMD_OPT_FAST_FORWARD,
   CMD_OPT_SLOW_MOTION,
   CMD_OPT_MUTE,
   CMD_OPT_FPS,
   CMD_OPT_STATISTICS,
   CMD_OPT_FULLSCREEN,
   CMD_OPT_SHADER,
   CMD_OPT_VIDEO_FILTER,
   CMD_OPT_REWIND,
   CMD_OPT_RUNAHEAD,
   CMD_OPT_PREEMPT,
   CMD_OPT_VRR_RUNLOOP,
   CMD_OPT_TURBO_FIRE,
   CMD_OPT_GRAB_MOUSE,
   CMD_OPT_GAME_FOCUS,
   CMD_OPT_RECORDING,
   CMD_OPT_STREAMING,
   CMD_OPT_CHEEVOS_HARDCORE,
   CMD_OPT_CHEEVOS_ENABLE,
   CMD_OPT_LOADING,
   /* a value they report */
   CMD_OPT_FRAME_COUNT,
   CMD_OPT_STATE_SLOT,
   CMD_OPT_REPLAY_SLOT,
   CMD_OPT_ACTIVE_REPLAY,
   CMD_OPT_SYSTEM,
   CMD_OPT_CORE,
   CMD_OPT_CONTENT,
   CMD_OPT_DIR_SAVEFILE,
   CMD_OPT_DIR_SAVESTATE,
   CMD_OPT_DIR_RUNTIME_LOG,
   CMD_OPT_DIR_LOG,
   CMD_OPT_DIR_CACHE,
   CMD_OPT_DIR_SYSTEM,
   CMD_OPT_DIR_SCREENSHOT,
   CMD_OPT_DIR_PLAYLIST,
   CMD_OPT_DIR_LIBRETRO,
   CMD_OPT_PATH_CHEATS,
   CMD_OPT_NICKNAME,
   /* a number they take */
   CMD_OPT_VOLUME
};

/* An option GET_OPTION reports and SET_OPTION writes.
 *
 * @alias is the name GET_CONFIG_PARAM knew the option by, kept so that
 * interface answers what it always did; NULL where there was none.
 *
 * SET_OPTION is asked for a state, not a change, and writes only when
 * the option is not already in it, so sending the same value twice is
 * one change and then nothing. That is why @event, the single event the
 * hotkey toggles the option with, is enough for most of them; the few
 * the frontend does differently are @settable with no event, and
 * command_option_set() has them by @id. */
struct cmd_option_map
{
   const char        *str;
   const char        *alias;
   enum cmd_option_id id;
   bool               settable;
   enum event_command event;
   const char        *desc;
};

/* Whether @o is on, and its value into @s - @yes or @no for one that is
 * on or off, else what it reports - unless @s is NULL.
 *
 * Every option is read where its state lives rather than from the
 * setting behind it: a setting says what was configured, and this says
 * what is true now. An option a build does not have never reaches here,
 * having no row in the table, but its case is still compiled: what the
 * state would be read from may not exist. */
static bool command_option_read(const struct cmd_option_map *o,
      char *s, size_t len, const char *yes, const char *no)
{
   settings_t *settings = config_get_ptr();
   const char *text     = NULL;
   bool        on       = false;
   char        num[64];

   switch (o->id)
   {
      case CMD_OPT_PAUSE:
         on   = (runloop_get_flags() & RUNLOOP_FLAG_PAUSED) != 0;
         break;
      case CMD_OPT_FAST_FORWARD:
         on   = (runloop_get_flags() & RUNLOOP_FLAG_FASTMOTION) != 0;
         break;
      case CMD_OPT_SLOW_MOTION:
         on   = (runloop_get_flags() & RUNLOOP_FLAG_SLOWMOTION) != 0;
         break;
      case CMD_OPT_MUTE:
         on   = audio_state_get_ptr()->mute_enable;
         break;
      case CMD_OPT_FPS:
         on   = settings->bools.video_fps_show;
         break;
      case CMD_OPT_STATISTICS:
         on   = settings->bools.video_statistics_show;
         break;
      case CMD_OPT_FULLSCREEN:
         on   = settings->bools.video_fullscreen;
         break;
      case CMD_OPT_SHADER:
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
         on   = settings->bools.video_shader_enable;
#endif
         break;
      case CMD_OPT_VIDEO_FILTER:
#ifdef HAVE_VIDEO_FILTER
         on   = settings->bools.video_filter_enable;
#endif
         break;
      case CMD_OPT_REWIND:
#ifdef HAVE_REWIND
         on   = settings->bools.rewind_enable;
#endif
         break;
      case CMD_OPT_RUNAHEAD:
#ifdef HAVE_RUNAHEAD
         on   = settings->bools.run_ahead_enabled;
#endif
         break;
      case CMD_OPT_PREEMPT:
#ifdef HAVE_RUNAHEAD
         on   = settings->bools.preemptive_frames_enable;
#endif
         break;
      case CMD_OPT_VRR_RUNLOOP:
         on   = settings->bools.vrr_runloop_enable;
         break;
      case CMD_OPT_TURBO_FIRE:
         on   = settings->bools.input_turbo_enable;
         break;
      case CMD_OPT_GRAB_MOUSE:
         on   = input_driver_mouse_grabbed();
         break;
      case CMD_OPT_GAME_FOCUS:
         on   = input_driver_game_focus_enabled();
         break;
      /* Both are the recorder running; the stream is the one that has
       * somewhere to send it. */
      case CMD_OPT_RECORDING:
      case CMD_OPT_STREAMING:
         {
            const recording_state_t *rec_st = recording_state_get_ptr();
            on = rec_st && rec_st->enable
               && (rec_st->streaming_enable == (o->id == CMD_OPT_STREAMING));
         }
         break;
      case CMD_OPT_CHEEVOS_HARDCORE:
#ifdef HAVE_CHEEVOS
         on   = rcheevos_hardcore_active();
#endif
         break;
      case CMD_OPT_CHEEVOS_ENABLE:
#ifdef HAVE_CHEEVOS
         on   = settings->bools.cheevos_enable;
#endif
         break;
      case CMD_OPT_LOADING:
         on   = command_interfaces_held();
         break;

      case CMD_OPT_FRAME_COUNT:
         snprintf(num, sizeof(num), "%" PRIu64,
               video_driver_get_frame_count());
         text = num;
         break;
      case CMD_OPT_STATE_SLOT:
         snprintf(num, sizeof(num), "%d", settings->ints.state_slot);
         text = num;
         break;
      case CMD_OPT_REPLAY_SLOT:
         snprintf(num, sizeof(num), "%d", settings->ints.replay_slot);
         text = num;
         break;
      /* the replay's identifier, its state flags and the frame it is
       * on, as GET_CONFIG_PARAM has always given them */
      case CMD_OPT_ACTIVE_REPLAY:
         text = "0 0 0";
#ifdef HAVE_BSV_MOVIE
         {
            input_driver_state_t *input_st = input_state_get_ptr();
            if (input_st->bsv_movie_state_handle)
            {
               bsv_movie_t *movie = input_st->bsv_movie_state_handle;
               snprintf(num, sizeof(num), "%lld %u %lld",
                     (long long)movie->identifier,
                     input_st->bsv_movie_state.flags,
                     (long long)movie->frame_counter);
               text = num;
            }
         }
#endif
         break;
      case CMD_OPT_SYSTEM:
         {
            core_info_t     *core_info  = NULL;
            runloop_state_t *runloop_st = runloop_state_get_ptr();
            core_info_get_current_core(&core_info);
            if (core_info && core_info->system_id)
               text = core_info->system_id;
            else
               text = runloop_st->system.info.library_name;
         }
         break;
      case CMD_OPT_CORE:
         /* nothing a client loaded, where only the dummy core runs */
         if (runloop_state_get_ptr()->current_core_type != CORE_TYPE_DUMMY)
            text = path_get(RARCH_PATH_CORE);
         break;
      case CMD_OPT_CONTENT:
         text = path_get(RARCH_PATH_BASENAME);
         break;
      case CMD_OPT_DIR_SAVEFILE:
         text = dir_get_ptr(RARCH_DIR_SAVEFILE);
         break;
      case CMD_OPT_DIR_SAVESTATE:
         text = dir_get_ptr(RARCH_DIR_SAVESTATE);
         break;
      case CMD_OPT_DIR_RUNTIME_LOG:
         text = settings->paths.directory_runtime_log;
         break;
      case CMD_OPT_DIR_LOG:
         text = settings->paths.log_dir;
         break;
      case CMD_OPT_DIR_CACHE:
         text = settings->paths.directory_cache;
         break;
      case CMD_OPT_DIR_SYSTEM:
         text = settings->paths.directory_system;
         break;
      case CMD_OPT_DIR_SCREENSHOT:
         text = settings->paths.directory_screenshot;
         break;
      case CMD_OPT_DIR_PLAYLIST:
         text = settings->paths.directory_playlist;
         break;
      case CMD_OPT_DIR_LIBRETRO:
         text = settings->paths.directory_libretro;
         break;
      case CMD_OPT_PATH_CHEATS:
         text = settings->paths.path_cheat_database;
         break;
      case CMD_OPT_NICKNAME:
         text = settings->paths.username;
         break;
      case CMD_OPT_VOLUME:
         snprintf(num, sizeof(num), "%.1f", settings->floats.audio_volume);
         text = num;
         break;
   }

   if (s)
      strlcpy(s, text ? text : (on ? yes : no), len);
   return on;
}

/* Puts @o in state @on, which it is not already in. */
static bool command_option_set(const struct cmd_option_map *o,
      command_t *cmd, bool on)
{
   switch (o->id)
   {
      case CMD_OPT_PAUSE:
         command_event(on ? CMD_EVENT_PAUSE : CMD_EVENT_UNPAUSE, NULL);
         break;
      case CMD_OPT_RECORDING:
      case CMD_OPT_STREAMING:
         if (on && recording_state_get_ptr()->enable)
         {
            command_reply_error(cmd, "SET_OPTION",
                  "stop the active recording or stream before starting %s",
                  o->str);
            return false;
         }
         if (o->id == CMD_OPT_STREAMING)
            command_event(CMD_EVENT_STREAMING_TOGGLE, NULL);
         else
            command_event(on ? CMD_EVENT_RECORD_INIT
                             : CMD_EVENT_RECORD_DEINIT, NULL);
         break;
      case CMD_OPT_GAME_FOCUS:
         {
            enum input_game_focus_cmd_type type = on
               ? GAME_FOCUS_CMD_ON : GAME_FOCUS_CMD_OFF;
            command_event(CMD_EVENT_GAME_FOCUS_TOGGLE, &type);
         }
         break;
#ifdef HAVE_REWIND
      case CMD_OPT_REWIND:
         /* the event applies the setting rather than flipping it, as
          * the menu sets it first */
         configuration_set_bool(config_get_ptr(),
               config_get_ptr()->bools.rewind_enable, on);
         command_event(CMD_EVENT_REWIND_TOGGLE, NULL);
         break;
#endif
      case CMD_OPT_FAST_FORWARD:
         return runloop_set_fastmotion(on);
      case CMD_OPT_SLOW_MOTION:
         return runloop_set_slowmotion(on);
      default:
         command_event(o->event, NULL);
         break;
   }
   /* An event that cannot act now - pausing with no core running, the
    * video filter likewise - does nothing and reports success all the
    * same, so what it reached is read back. */
   return command_option_read(o, NULL, 0, NULL, NULL) == on;
}

static const struct cmd_option_map option_map[] = {
   { "pause", NULL, CMD_OPT_PAUSE, true, CMD_EVENT_NONE,
      "The content is paused." },
   { "fast_forward", NULL, CMD_OPT_FAST_FORWARD, true, CMD_EVENT_NONE,
      "Fast-forward is running." },
   { "slow_motion", NULL, CMD_OPT_SLOW_MOTION, true, CMD_EVENT_NONE,
      "Slow motion is running." },
   { "mute", NULL, CMD_OPT_MUTE, true, CMD_EVENT_AUDIO_MUTE_TOGGLE,
      "Audio is muted." },
   { "volume", NULL, CMD_OPT_VOLUME, true, CMD_EVENT_NONE,
      "The volume, as a gain in decibels from -80 to 12: 0 leaves the "
      "content as loud as it is." },
   { "fps", NULL, CMD_OPT_FPS, true, CMD_EVENT_FPS_TOGGLE,
      "The framerate is shown on screen." },
   { "statistics", NULL, CMD_OPT_STATISTICS, true,
      CMD_EVENT_STATISTICS_TOGGLE,
      "The technical statistics are shown on screen." },
   { "fullscreen", "video_fullscreen", CMD_OPT_FULLSCREEN, true,
      CMD_EVENT_FULLSCREEN_TOGGLE, "The window is fullscreen." },
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
   { "shader", NULL, CMD_OPT_SHADER, true, CMD_EVENT_SHADER_TOGGLE,
      "The shader preset is applied." },
#endif
#ifdef HAVE_VIDEO_FILTER
   { "video_filter", NULL, CMD_OPT_VIDEO_FILTER, true,
      CMD_VIDEO_FILTER_TOGGLE, "The video filter is applied." },
#endif
#ifdef HAVE_REWIND
   { "rewind", NULL, CMD_OPT_REWIND, true, CMD_EVENT_REWIND_TOGGLE,
      "Rewind is available." },
#endif
#ifdef HAVE_RUNAHEAD
   { "runahead", NULL, CMD_OPT_RUNAHEAD, true, CMD_EVENT_RUNAHEAD_TOGGLE,
      "Run-ahead is on." },
   { "preempt", NULL, CMD_OPT_PREEMPT, true, CMD_EVENT_PREEMPT_TOGGLE,
      "Preemptive frames are on." },
#endif
   { "vrr_runloop", NULL, CMD_OPT_VRR_RUNLOOP, true,
      CMD_EVENT_VRR_RUNLOOP_TOGGLE,
      "The runloop syncs to the exact content framerate." },
   { "turbo_fire", NULL, CMD_OPT_TURBO_FIRE, true,
      CMD_EVENT_TURBO_FIRE_TOGGLE, "Turbo fire is on." },
   { "grab_mouse", NULL, CMD_OPT_GRAB_MOUSE, true,
      CMD_EVENT_GRAB_MOUSE_TOGGLE, "The mouse is grabbed." },
   { "game_focus", NULL, CMD_OPT_GAME_FOCUS, true, CMD_EVENT_NONE,
      "The game has all keyboard input, rather than the hotkeys." },
   { "recording", NULL, CMD_OPT_RECORDING, true, CMD_EVENT_NONE,
      "Video is being recorded to a file." },
   { "streaming", NULL, CMD_OPT_STREAMING, true, CMD_EVENT_NONE,
      "The session is being streamed." },
#ifdef HAVE_CHEEVOS
   { "cheevos_hardcore", NULL, CMD_OPT_CHEEVOS_HARDCORE, true,
      CMD_EVENT_CHEEVOS_HARDCORE_MODE_TOGGLE,
      "Achievements hardcore mode is on: it forbids states, rewind and "
      "frame advance." },
   { "cheevos_enable", "cheevos_enable", CMD_OPT_CHEEVOS_ENABLE, false,
      CMD_EVENT_NONE, "Achievements are enabled." },
#endif
   /* Reported, never set. */
   { "loading", NULL, CMD_OPT_LOADING, false, CMD_EVENT_NONE,
      "Content is loading: a command that needs the core waits for it." },
   { "frame_count", NULL, CMD_OPT_FRAME_COUNT, false, CMD_EVENT_NONE,
      "Frames shown since the video driver started." },
   { "state_slot", NULL, CMD_OPT_STATE_SLOT, false, CMD_EVENT_NONE,
      "The save state slot LOAD_STATE and SAVE_STATE use." },
   { "replay_slot", NULL, CMD_OPT_REPLAY_SLOT, false, CMD_EVENT_NONE,
      "The replay slot PLAY_REPLAY and RECORD_REPLAY use." },
   { "active_replay", "active_replay", CMD_OPT_ACTIVE_REPLAY, false,
      CMD_EVENT_NONE,
      "The open replay: its identifier, state flags and frame, or zeroes." },
   { "system", NULL, CMD_OPT_SYSTEM, false, CMD_EVENT_NONE,
      "The running core's system, or empty when none is loaded." },
   { "core", NULL, CMD_OPT_CORE, false, CMD_EVENT_NONE,
      "The running core's path, as LOAD_CONTENT takes it, or empty when "
      "none is loaded." },
   { "content", NULL, CMD_OPT_CONTENT, false, CMD_EVENT_NONE,
      "The running content's path, or empty when none is loaded." },
   { "savefile_directory", "savefile_directory", CMD_OPT_DIR_SAVEFILE,
      false, CMD_EVENT_NONE, "Where save files are written." },
   { "savestate_directory", "savestate_directory", CMD_OPT_DIR_SAVESTATE,
      false, CMD_EVENT_NONE, "Where save states are written." },
   { "runtime_log_directory", "runtime_log_directory",
      CMD_OPT_DIR_RUNTIME_LOG, false, CMD_EVENT_NONE,
      "Where runtime logs are written." },
   { "log_dir", "log_dir", CMD_OPT_DIR_LOG, false, CMD_EVENT_NONE,
      "Where the log is written." },
   { "cache_directory", "cache_directory", CMD_OPT_DIR_CACHE, false,
      CMD_EVENT_NONE, "Where extracted content is cached." },
   { "system_directory", "system_directory", CMD_OPT_DIR_SYSTEM, false,
      CMD_EVENT_NONE, "Where cores look for system files." },
   { "screenshot_directory", "screenshot_directory",
      CMD_OPT_DIR_SCREENSHOT, false, CMD_EVENT_NONE,
      "Where screenshots and DUMP_CORE_MEMORY's files are written." },
   { "playlist_directory", "playlist_directory", CMD_OPT_DIR_PLAYLIST,
      false, CMD_EVENT_NONE, "Where playlists are kept." },
   { "libretro_directory", "libretro_directory", CMD_OPT_DIR_LIBRETRO,
      false, CMD_EVENT_NONE, "Where cores are installed." },
   { "cheat_database_path", "cheat_database_path", CMD_OPT_PATH_CHEATS,
      false, CMD_EVENT_NONE, "Where cheat files are kept, by system." },
   { "netplay_nickname", "netplay_nickname", CMD_OPT_NICKNAME, false,
      CMD_EVENT_NONE, "The name shown to netplay peers." }
};

/* The option @name, by its own name or the one GET_CONFIG_PARAM knows
 * it by when @alias, or NULL. */
static const struct cmd_option_map *command_option_find(const char *name,
      bool alias)
{
   size_t i;
   for (i = 0; i < ARRAY_SIZE(option_map); i++)
   {
      if (string_is_equal(name, option_map[i].str))
         return &option_map[i];
      if (     alias && option_map[i].alias
            && string_is_equal(name, option_map[i].alias))
         return &option_map[i];
   }
   return NULL;
}

/* GET_OPTION [option]
 *
 * Every option and its value, name and value tab separated, one per
 * line; with a name, that option's line alone. */
bool command_get_option(command_t *cmd, const char *arg)
{
   char   value[PATH_MAX_LENGTH];
   size_t i;
   size_t _len  = 0;
   bool   found = false;
   bool   one;
   size_t cap;
   char  *reply;
   bool   lent;

   while (arg && *arg == ' ')
      arg++;
   one = arg && *arg;
   /* one line needs room for one; the whole table stops short of what a
    * reply can carry, as the other lists do */
   cap = one ? NAME_MAX_LENGTH + PATH_MAX_LENGTH + 2
             : COMMAND_LIST_REPLY_MAX;

   if (!(reply = command_reply_alloc(cmd, cap + 1, &lent)))
   {
      command_reply_error(cmd, "GET_OPTION", "out of memory");
      return false;
   }
   reply[0] = '\0';

   for (i = 0; i < ARRAY_SIZE(option_map); i++)
   {
      int n;
      if (one && !string_is_equal(arg, option_map[i].str))
         continue;
      found = true;
      command_option_read(&option_map[i], value, sizeof(value), "on", "off");
      n = snprintf(reply + _len, cap - _len, "%s\t%s\n",
            option_map[i].str, value);
      /* Short of a reply holding every option, half the list would be
       * read as the whole of it, so say so instead. */
      if (n < 0 || (size_t)n >= cap - _len)
      {
         if (!lent)
            free(reply);
         command_reply_error(cmd, "GET_OPTION",
               "the options did not fit one reply, stopping at %s",
               option_map[i].str);
         return false;
      }
      _len += (size_t)n;
   }

   if (!found)
   {
      if (!lent)
         free(reply);
      command_reply_error(cmd, "GET_OPTION",
            "no such option %s; OPTION show lists them", arg);
      return false;
   }

   cmd->replier(cmd, reply, _len);
   if (!lent)
      free(reply);
   return true;
}

/* SET_OPTION volume <decibels>: the one option that takes a number
 * rather than a state, set outright where the VOLUME_UP and VOLUME_DOWN
 * hotkeys step it half a decibel at a time. */
static bool command_option_set_volume(command_t *cmd, const char *arg)
{
   char       *reply;
   bool        lent;
   size_t      _len;
   size_t      used     = 0;
   settings_t *settings = config_get_ptr();
   /* the decimal point is '.' whatever the locale, as in the config */
   size_t      len      = strlen(arg);
   float       db       = rstrtof_len(arg, len, &used);

   /* written so that what is not a number at all fails it too */
   if (!used || used != len || !(db >= -80.0f && db <= 12.0f))
   {
      command_reply_error(cmd, "SET_OPTION",
            "volume takes decibels from -80 to 12, not %s", arg);
      return false;
   }
   /* stored as asked, then the hotkeys' own setter with no change on
    * top: it keeps the driver and what the screen shows in step, and
    * the value is the one sent rather than a sum that rounds */
   if (db != settings->floats.audio_volume)
   {
      configuration_set_float(settings, settings->floats.audio_volume, db);
      command_event_set_volume(settings, 0.0f,
#if defined(HAVE_GFX_WIDGETS)
            dispwidget_get_ptr()->active,
#else
            false,
#endif
            audio_state_get_ptr()->mute_enable);
   }

   /* "volume\t" and up to "-80.0\n": written where the interface lends
    * room, so the reply goes out where it lies */
   if (!(reply = command_reply_alloc(cmd, 32, &lent)))
   {
      command_reply_error(cmd, "SET_OPTION", "out of memory");
      return false;
   }
   _len = (size_t)snprintf(reply, 32, "volume\t%.1f\n",
         settings->floats.audio_volume);
   cmd->replier(cmd, reply, _len);
   if (!lent)
      free(reply);
   return true;
}

/* SET_OPTION <option> on|off
 *
 * Asking for the state the option is already in changes nothing and
 * succeeds, so the same request twice is one change. */
bool command_set_option(command_t *cmd, const char *arg)
{
   char   reply[NAME_MAX_LENGTH + 32];
   size_t _len;
   const struct cmd_option_map *o;
   const char *sp;
   char   name[NAME_MAX_LENGTH];
   bool   on;

   while (arg && *arg == ' ')
      arg++;
   if (!arg || !*arg || !(sp = strchr(arg, ' ')))
   {
      command_reply_error(cmd, "SET_OPTION",
            "an option and on or off, as in OPTION set pause on");
      return false;
   }
   if ((size_t)(sp - arg) >= sizeof(name))
   {
      command_reply_error(cmd, "SET_OPTION", "no such option");
      return false;
   }
   memcpy(name, arg, (size_t)(sp - arg));
   name[sp - arg] = '\0';
   while (*sp == ' ')
      sp++;

   if ((o = command_option_find(name, false)) && o->id == CMD_OPT_VOLUME)
      return command_option_set_volume(cmd, sp);

   if (string_is_equal(sp, "on"))
      on = true;
   else if (string_is_equal(sp, "off"))
      on = false;
   else
   {
      command_reply_error(cmd, "SET_OPTION",
            "%s takes on or off, not %s", name, sp);
      return false;
   }

   if (!(o = command_option_find(name, false)))
   {
      command_reply_error(cmd, "SET_OPTION",
            "no such option %s; OPTION show lists them",
            name);
      return false;
   }
   if (!o->settable)
   {
      command_reply_error(cmd, "SET_OPTION", "%s only reports", o->str);
      return false;
   }
   if (     command_option_read(o, NULL, 0, NULL, NULL) != on
         && !command_option_set(o, cmd, on))
   {
      if (!cmd->error)
         command_reply_error(cmd, "SET_OPTION", "%s could not be turned %s",
               o->str, on ? "on" : "off");
      return false;
   }

   /* the shape GET_OPTION gives, so one reading serves both */
   _len = (size_t)snprintf(reply, sizeof(reply), "%s\t%s\n", o->str,
         on ? "on" : "off");
   cmd->replier(cmd, reply, _len);
   return true;
}

#ifdef HAVE_MCP
/* GET_LOG [since]
 *
 * The lines logged since line @since (0 when left out), as many as one
 * reply holds, then NEXT and the number to ask from next time. Lines
 * logged before the first GET_LOG, or the MCP server started, are not
 * kept; SKIPPED and a count says lines were overwritten before they
 * were read. */
bool command_get_log(command_t *cmd, const char *arg)
{
   size_t first, next, _len;
   unsigned since = 0;
   char  *reply;
   bool   lent;

   while (arg && *arg == ' ')
      arg++;
   if (arg && *arg && !command_arg_uint(arg, &since))
   {
      command_reply_error(cmd, "GET_LOG", "a line number, not %s", arg);
      return false;
   }
   verbosity_ring_arm();
   if (!(reply = command_reply_alloc(cmd, COMMAND_LIST_REPLY_MAX + 1,
               &lent)))
   {
      command_reply_error(cmd, "GET_LOG", "out of memory");
      return false;
   }
   /* room kept for the SKIPPED and NEXT lines; the lines move for
    * SKIPPED only where some were gone, which is seldom */
   _len = verbosity_ring_read(since, reply, COMMAND_LIST_REPLY_MAX - 64,
         &first, &next);
   if (first > since)
   {
      char skipped[32];
      int  n = snprintf(skipped, sizeof(skipped), "SKIPPED %u\n",
            (unsigned)(first - since));
      memmove(reply + n, reply, _len);
      memcpy(reply, skipped, (size_t)n);
      _len += (size_t)n;
   }
   _len += (size_t)snprintf(reply + _len, 32, "NEXT %u\n", (unsigned)next);
   cmd->replier(cmd, reply, _len);
   if (!lent)
      free(reply);
   return true;
}
#endif

/* Where a system address lands, defined with the memory commands. */
struct command_ram_block
{
   uint8_t *data;
   size_t   start;
   size_t   size;
};

/* What memory lookups read through: the system's map, or, for a core
 * that maps none, the RAM it hands over, asked of the core once for a
 * whole request or frame rather than at every address. */
struct command_mem
{
   const rarch_system_info_t *sys;
   struct command_ram_block   blocks[2];
   bool                       asked;
   bool                       any;
   /* The region the last lookup to find one read: its first address,
    * and its address space, "" where the core names none. */
   size_t                     start;
   const char                *space;
};

#define COMMAND_MEM_INIT(m) \
   ((m)->sys = &runloop_state_get_ptr()->system, (m)->asked = false)

static uint8_t *command_memory_get_pointer(struct command_mem *m,
      unsigned address, unsigned int* max_bytes,
      int for_write, char *s, size_t len);

/* What RUN_UNTIL, a PRESS that waits after it and a STEPS list wait on:
 * the byte at @lo, or with @wide the value @hi * 256 + @lo, from two
 * bytes that need not be adjacent. With @diff, that less the value at
 * @sub_lo, or @sub_hi:@sub_lo: how far apart two things are, signed. */
struct command_cond
{
   /* The bytes at @lo, @hi, @sub_lo and @sub_hi, lent from the core's
    * memory map of generation @gen, so a condition read every frame
    * finds its bytes once rather than walking the map each time; NULL
    * until found, and only kept while the core has a map */
   const uint8_t *at[4];
   unsigned gen;
   unsigned hi;
   unsigned lo;
   unsigned sub_hi;
   unsigned sub_lo;
   unsigned mask;   /* "& <mask>": the bits compared; 0 for all */
   int      want;
   uint8_t  op;     /* enum cmd_until_op */
   bool     wide;
   bool     sub_wide;
   bool     diff;
   /* a stop: fires only on a frame it holds after one it did not */
   bool     edge;
};

/* "<address>[:<address>]" into @c, @end after it: 0, or 1 where the
 * first address is not one and 2 where the second is not. */
static int command_cond_address(const char *s, struct command_cond *c,
      char **end)
{
   unsigned address = 0;
   if (!command_parse_address(s, &address, end))
      return 1;
   c->lo = address;
   if (**end != ':')
      return 0;
   if (     !command_parse_address(*end + 1, &address, end)
         || (**end && **end != ' '))
      return 2;
   c->hi   = c->lo;
   c->lo   = address;
   c->wide = true;
   return 0;
}

/* The byte at @address, slot @slot of @c's lent bytes: found in the
 * map once and kept while the map stays the same one. */
static const uint8_t *command_cond_byte(struct command_mem *m,
      struct command_cond *c, unsigned slot, unsigned address,
      char *why, size_t why_len)
{
   const rarch_memory_map_t *mmap = &m->sys->mmaps;
   unsigned       avail           = 0;
   const uint8_t *p;
   if (mmap->num_descriptors)
   {
      if (c->gen != mmap->generation)
      {
         c->at[0] = c->at[1] = c->at[2] = c->at[3] = NULL;
         c->gen   = mmap->generation;
      }
      else if (c->at[slot])
         return c->at[slot];
   }
   p = command_memory_get_pointer(m, address, &avail, 0, why, why_len);
   if (p && mmap->num_descriptors)
      c->at[slot] = p;
   return p;
}

/* The byte at @lo, or with @wide the value @hi * 256 + @lo, from
 * slots @slot (low) and @slot + 1 (high). */
static bool command_cond_value(struct command_mem *m,
      struct command_cond *c, unsigned slot, unsigned hi, unsigned lo,
      bool wide, unsigned *out, char *why, size_t why_len)
{
   const uint8_t *l = command_cond_byte(m, c, slot, lo, why, why_len);
   const uint8_t *h = NULL;
   if (!l || (wide && !(h = command_cond_byte(m, c, slot + 1, hi,
                  why, why_len))))
      return false;
   *out = h ? ((unsigned)*h << 8) | *l : *l;
   return true;
}

/* What @c's memory holds now; false where nothing maps it, with the
 * reason as line clients read it in @why. A new map, or none, finds
 * the bytes again; the RAM a core without a map hands over is asked for
 * on every read, since a core may move it while the content runs. */
static bool command_cond_read(struct command_mem *m,
      struct command_cond *c, int *out, char *why, size_t why_len)
{
   unsigned a = 0;
   unsigned b = 0;
   if (     !command_cond_value(m, c, 0, c->hi, c->lo, c->wide, &a,
               why, why_len)
         || (c->diff && !command_cond_value(m, c, 2, c->sub_hi, c->sub_lo,
               c->sub_wide, &b, why, why_len)))
      return false;
   if (c->mask)
      a &= c->mask;
   *out = (int)a - (int)b;
   return true;
}

/* The reason command_memory_get_pointer() wrote, as line clients read
 * it - " -1 ", why, a newline - trimmed to the why. */
static const char *command_memory_why(char *reason)
{
   char *why = !strncmp(reason, " -1 ", STRLEN_CONST(" -1 "))
      ? reason + STRLEN_CONST(" -1 ") : reason;
   char *nl  = strchr(why, '\n');
   if (nl)
      *nl = '\0';
   return *why ? why : "no memory at that address";
}

/* The bytes a client asked to be told about, by the labels it gave
 * them. A step is a request and a look - press, then read where the
 * player is, then read the enemies, then read the game mode - so the
 * look rides along with the step instead of being three more requests.
 *
 * Each is read as a condition is: through a pointer kept while the
 * core's memory map stands, and afresh from the RAM a core without a
 * map hands over, which it may move without closing the content. */
#define COMMAND_WATCH_MAX 16
/* the most one watch's line takes: label, address and value */
#define COMMAND_WATCH_LINE 48

struct command_watch_entry
{
   struct command_cond where; /* its address or two, read as a condition is */
   char                label[16];
};
static struct command_watch_entry command_watches[COMMAND_WATCH_MAX];
static unsigned command_watch_count;

void command_watch_clear(void)
{
   command_watch_count = 0;
}

/* The watches as lines of label, address and value, which is what a
 * line client reads and what the rows of a structured reply are. */
static size_t command_watch_lines(char *s, size_t len)
{
   char      value[8];
   char      where[24];
   char      reason[128];
   struct command_mem mem;
   size_t    _len = 0;
   unsigned  i;
   COMMAND_MEM_INIT(&mem);
   for (i = 0; i < command_watch_count && _len + COMMAND_WATCH_LINE < len;
         i++)
   {
      struct command_watch_entry *e = &command_watches[i];
      int now = 0;
      if (command_cond_read(&mem, &e->where, &now, reason, sizeof(reason)))
         snprintf(value, sizeof(value), "%d", now);
      else
         strlcpy(value, "none", sizeof(value));
      if (e->where.wide)
         snprintf(where, sizeof(where), "%x:%x", e->where.hi, e->where.lo);
      else
         snprintf(where, sizeof(where), "%x", e->where.lo);
      _len += (size_t)snprintf(s + _len, len - _len, "%s\t%s\t%s\n",
            e->label, where, value);
   }
   return _len;
}

/* How a condition compares, in the order the words below name them. */
enum cmd_until_op
{
   CMD_UNTIL_EQ = 0,
   CMD_UNTIL_NE,
   CMD_UNTIL_LT,
   CMD_UNTIL_GT,
   CMD_UNTIL_LE,
   CMD_UNTIL_GE
};
#define COMMAND_UNTIL_OPS "==, !=, <, >, <= or >="
static const char *const command_until_ops[] = {
   "==", "!=", "<", ">", "<=", ">="
};

/* A number in a condition: "0x" and hexadecimal digits, or decimal.
 * False where @s starts with neither; @end after it. */
static bool command_cond_number(const char *s, char **end,
      unsigned long *out)
{
   errno = 0;
   if (     s[0] == '0' && (s[1] == 'x' || s[1] == 'X')
         && ((s[2] >= '0' && s[2] <= '9') || (s[2] >= 'a' && s[2] <= 'f')
            || (s[2] >= 'A' && s[2] <= 'F')))
      *out = strtoul(s + 2, end, 16);
   else if (*s >= '0' && *s <= '9' && s[1] != 'x' && s[1] != 'X')
      *out = strtoul(s, end, 10);
   else
      return false;
   return errno != ERANGE;
}

/* "<address>[:<address>] [- <address>[:<address>]] <condition>
 * <value>", @end after the value; false with what was wrong in @why. */
static bool command_cond_parse(const char *s, struct command_cond *c,
      char **end, char *why, size_t why_len)
{
   unsigned      i;
   unsigned long num;
   unsigned long max;
   const char   *sp;
   int           bad;
   bool          neg = false;

   memset(c, 0, sizeof(*c));
   if ((bad = command_cond_address(s, c, end)))
   {
      strlcpy(why, bad == 1
            ? "a hexadecimal address, or two as high:low, then a "
              "condition and a value"
            : "a second hexadecimal address after the \":\"", why_len);
      return false;
   }
   while (**end == ' ')
      (*end)++;
   /* "485 - 47e": the second's value taken from the first's, signed,
    * so how far an enemy is from the player is one condition */
   if (**end == '-')
   {
      struct command_cond sub;
      memset(&sub, 0, sizeof(sub));
      if (command_cond_address(*end + 1, &sub, end))
      {
         strlcpy(why, "a hexadecimal address, or two as high:low, after "
               "the \"-\"", why_len);
         return false;
      }
      c->sub_hi   = sub.hi;
      c->sub_lo   = sub.lo;
      c->sub_wide = sub.wide;
      c->diff     = true;
      while (**end == ' ')
         (*end)++;
   }
   max = (c->wide || c->sub_wide) ? 65535UL : 255UL;
   if (**end == '&' && c->diff)
   {
      strlcpy(why, "a mask compares one address's bits, not a difference",
            why_len);
      return false;
   }
   /* "& 0x40" or "& 64": only those bits, as a game keeps its flags */
   if (**end == '&')
   {
      const char *m = *end + 1;
      while (*m == ' ')
         m++;
      if (     !command_cond_number(m, end, &num) || !num
            || num > (c->wide ? 65535UL : 255UL))
      {
         strlcpy(why, "a mask after \"&\", such as 0x40 or 64", why_len);
         return false;
      }
      c->mask = (unsigned)num;
      while (**end == ' ')
         (*end)++;
   }
   if (!**end)
   {
      strlcpy(why, "a condition and a value after the address", why_len);
      return false;
   }
   if (!(sp = strchr(*end, ' ')))
   {
      strlcpy(why, "a condition and a value after the address", why_len);
      return false;
   }
   for (i = 0; i < ARRAY_SIZE(command_until_ops); i++)
      if (     !strncmp(*end, command_until_ops[i], (size_t)(sp - *end))
            && !command_until_ops[i][sp - *end])
         break;
   if (i == ARRAY_SIZE(command_until_ops))
   {
      snprintf(why, why_len, "a condition of %s, not %.*s",
            COMMAND_UNTIL_OPS, (int)(sp - *end), *end);
      return false;
   }
   while (*sp == ' ')
      sp++;
   /* a difference may be below zero: "<= -16" */
   if (c->diff && *sp == '-')
   {
      neg = true;
      sp++;
   }
   /* "== 112" or "== 0x70", as a mask is given */
   if (!command_cond_number(sp, end, &num) || num > max)
   {
      if (c->diff)
         strlcpy(why, max > 255UL
               ? "a value from -65535 to 65535, which is what two values "
                 "of two bytes differ by"
               : "a value from -255 to 255, which is what two bytes "
                 "differ by", why_len);
      else
         strlcpy(why, c->wide
               ? "a value from 0 to 65535 (0xFFFF), which is what two bytes hold"
               : "a value from 0 to 255 (0xFF), which is what a byte holds",
               why_len);
      return false;
   }
   c->want = neg ? -(int)num : (int)num;
   c->op   = (uint8_t)i;
   return true;
}

static bool command_cond_met(const struct command_cond *c, int now)
{
   switch (c->op)
   {
      case CMD_UNTIL_EQ: return now == c->want;
      case CMD_UNTIL_NE: return now != c->want;
      case CMD_UNTIL_LT: return now <  c->want;
      case CMD_UNTIL_GT: return now >  c->want;
      case CMD_UNTIL_LE: return now <= c->want;
      case CMD_UNTIL_GE: return now >= c->want;
      default:           break;
   }
   return true;
}

/* Whether @c's memory is mapped now: answered to @cmd as @name's error
 * where it is not, so a wait that could not end is refused before any
 * frame runs. */
static bool command_cond_mapped(command_t *cmd, const char *name,
      struct command_cond *c)
{
   char     reason[128];
   struct command_mem mem;
   int      now = 0;
   COMMAND_MEM_INIT(&mem);
   if (command_cond_read(&mem, c, &now, reason, sizeof(reason)))
      return true;
   command_reply_error(cmd, name, "%s", command_memory_why(reason));
   return false;
}

static unsigned command_frames_default(void);

/* A frame job is a list of steps run in order, one frame at a time:
 * run some frames, press buttons for some, or run until a condition
 * holds. RUN_FRAMES and PRESS are one step, RUN_UNTIL is one, a PRESS
 * that waits after it is two, and STEPS is whatever the client lists -
 * approach, jump, land - so a stretch of play that took three requests
 * takes one. STOP and CHECKPOINT take no frame: a list's stops go
 * ahead of its steps, so a list queued behind another brings its own. */
enum cmd_step_kind
{
   CMD_STEP_RUN = 0,
   CMD_STEP_PRESS,
   CMD_STEP_UNTIL,
   CMD_STEP_STOP,
   CMD_STEP_CHECKPOINT
};

struct command_step
{
   struct command_cond cond;   /* UNTIL and STOP */
   unsigned            frames; /* RUN and PRESS */
   unsigned            port;   /* PRESS: the player, from 0 */
   uint16_t            mask;   /* PRESS: the buttons, by bit */
   uint8_t             kind;   /* enum cmd_step_kind */
   uint8_t             idx;    /* its number in its list, from 1; a
                                  STOP's among the stops */
   /* CHECKPOINT: the name it is kept as, empty for the unnamed one */
   char                name[COMMAND_CHECKPOINT_NAME_MAX + 1];
};

#define COMMAND_STEPS_MAX 32
#define COMMAND_STOPS_MAX 4
/* steps queued and running, their stops among them; each queued list
 * also has a marker, which does not count */
#define COMMAND_QUEUE_MAX 64

/* How the job answers: the command's own line (RUN_FRAMES, PRESS), how
 * the wait ended and the value (RUN_UNTIL, a PRESS that waits), or how
 * the list ended and on which step (STEPS). */
enum cmd_job_answer
{
   CMD_ANSWER_LINE = 0,
   CMD_ANSWER_UNTIL,
   CMD_ANSWER_STEPS
};

/* The job in progress. One at a time: a second replaces the first,
 * which is answered with an error. A queued one has no request waiting
 * on it: how it stopped or failed is kept for the next queued STEPS. */
static struct
{
   command_deferred_t  deferred;
   struct command_step steps[2 * COMMAND_QUEUE_MAX];
   /* STEPS: end the list where any of them holds - a death, the level's
    * end */
   struct command_cond stops[COMMAND_STOPS_MAX];
   const char         *name;    /* whichever command owes the reply */
   unsigned            count;   /* steps; 0 when no job runs */
   unsigned            cur;     /* the step running */
   unsigned            left;    /* frames left in a RUN or PRESS step */
   unsigned            budget;  /* frames left for the whole job */
   unsigned            ran;     /* frames run so far */
   int                 value;   /* what the last condition read held */
   unsigned            port;    /* the player whose buttons are held */
   uint16_t            held;    /* the buttons the job let go of, by bit */
   uint8_t             answer;  /* enum cmd_job_answer */
   unsigned            nstops;
   unsigned            stopped; /* which stop held, from 1 */
   /* whether each stop held on the frame before: one that becomes
    * fires only where it did not */
   bool                stop_was[COMMAND_STOPS_MAX];
   /* a frame with the buttons let go between two presses of the same
    * one, so the game sees two taps rather than one long press */
   bool                gap;
   /* what a press let go of on the frame boundary being crossed, and
    * whose: a press starting on the same boundary waits a frame, in
    * this job or the next request's, until a frame has run */
   uint16_t            let_go;
   unsigned            let_go_port;
   char                reply[256]; /* CMD_ANSWER_LINE: the line */
   bool                queued;
   /* how a queued list stopped, gave up or failed, as one PREVIOUS
    * line, until the next call that runs frames carries it */
   char                prev[256];
   /* the PREVIOUS line this job's answer carries */
   char                carry[256];
   /* queued: when it ran dry, and the content paused waiting for more */
   retro_time_t        dry_since;
} command_run_frames_st;

/* A PRESS step lets go of what it held, on its last frame or on
 * whatever ended it early; what SET_INPUT held stays held. */
static void command_run_frames_release(void)
{
   unsigned i;
   for (i = 0; i < 16; i++)
      if (command_run_frames_st.held & (1u << i))
         input_driver_command_hold(command_run_frames_st.port, i, 0);
   command_run_frames_st.held = 0;
}

/* Ends the job, answering no one. */
static void command_run_frames_finish(void)
{
   runloop_frame_work_set(RUNLOOP_WORK_RUN_FRAMES, false);
   command_run_frames_st.count = 0;
   command_run_frames_st.left  = 0;
   command_run_frames_release();
   /* a frame run without a job ends what the next one would carry */
   runloop_frame_work_set(RUNLOOP_WORK_FREE_FRAME,
         command_run_frames_st.let_go != 0);
}

/* Ends the job a request waits on: @first, the PREVIOUS line it
 * carries, the watches and @last, or where it failed @first, the
 * reason, and that line. */
static void command_run_frames_answer(const char *first, const char *last,
      bool is_error)
{
   /* the step's own line, then a line for each byte watched: room for
    * the longest reply and every watch */
   char   out[256 + sizeof(command_run_frames_st.carry)
      + COMMAND_WATCH_MAX * COMMAND_WATCH_LINE + 32];
   size_t _len = strlcpy(out, first, sizeof(out));

   if (_len >= sizeof(out))
      _len = sizeof(out) - 1;
   command_run_frames_finish();
   /* how the queued list before it ended, after its own first line */
   if (_len < sizeof(out))
      _len += strlcpy(out + _len, command_run_frames_st.carry,
            sizeof(out) - _len);
   command_run_frames_st.carry[0] = '\0';
   if (!is_error && _len < sizeof(out))
   {
      _len += command_watch_lines(out + _len, sizeof(out) - _len);
      if (last && _len < sizeof(out))
         _len += strlcpy(out + _len, last, sizeof(out) - _len);
   }
   if (_len >= sizeof(out))
      _len = sizeof(out) - 1;
   command_deferred_send(&command_run_frames_st.deferred, out, _len,
         is_error);
}

/* The step the job is on, from 1, as its list numbers it: the last
 * where all have run. */
static unsigned command_run_frames_step(void)
{
   return command_run_frames_st.steps[
      command_run_frames_st.cur < command_run_frames_st.count
      ? command_run_frames_st.cur : command_run_frames_st.count - 1].idx;
}

/* @how ("MET", "WAITING", "DONE", "STOPPED") and the frames run, as the
 * job's kind of answer gives it. */
static void command_run_frames_end(const char *how)
{
   char   first[48];
   char   last[48];
   size_t _len;
   /* a queue run dry pauses, with nothing to tell */
   if (command_run_frames_st.queued && !strcmp(how, "DONE"))
   {
      command_run_frames_finish();
      command_run_frames_st.dry_since = cpu_features_get_time_usec();
      runloop_frame_work_set(RUNLOOP_WORK_FREE_FRAME, true);
      return;
   }
   /* nothing waits on a queued list: how it ended goes to the next call
    * that runs frames */
   if (command_run_frames_st.queued)
   {
      size_t n = (size_t)snprintf(command_run_frames_st.prev,
            sizeof(command_run_frames_st.prev), "PREVIOUS %s %u", how,
            command_run_frames_st.ran);
      if (!strcmp(how, "STOPPED") && n < sizeof(command_run_frames_st.prev))
         n += (size_t)snprintf(command_run_frames_st.prev + n,
               sizeof(command_run_frames_st.prev) - n, " STOP %u",
               command_run_frames_st.stopped);
      if (n < sizeof(command_run_frames_st.prev))
         snprintf(command_run_frames_st.prev + n,
               sizeof(command_run_frames_st.prev) - n, " STEP %u\n",
               command_run_frames_step());
      command_run_frames_finish();
      return;
   }
   switch (command_run_frames_st.answer)
   {
      case CMD_ANSWER_UNTIL:
         snprintf(first, sizeof(first), "%s %u\n", how,
               command_run_frames_st.ran);
         snprintf(last, sizeof(last), "VALUE %d\n",
               command_run_frames_st.value);
         command_run_frames_answer(first, last, false);
         break;
      case CMD_ANSWER_STEPS:
         snprintf(first, sizeof(first), "%s %u\n", how,
               command_run_frames_st.ran);
         /* which stop held, where one did, then the step it ended on,
          * from 1: the last when all ran */
         _len = 0;
         if (!strcmp(how, "STOPPED"))
            _len = (size_t)snprintf(last, sizeof(last), "STOP %u\n",
                  command_run_frames_st.stopped);
         snprintf(last + _len, sizeof(last) - _len, "STEP %u\n",
               command_run_frames_step());
         command_run_frames_answer(first, last, false);
         break;
      default:
         command_run_frames_answer(command_run_frames_st.reply, NULL,
               false);
         break;
   }
}

/* Ends the job on a failure, answered as the job answers; a queued
 * one's goes to the next call as a PREVIOUS ERROR line. */
void command_run_frames_cancel(const char *why)
{
   char msg[256];
   if (command_run_frames_st.queued)
   {
      snprintf(command_run_frames_st.prev,
            sizeof(command_run_frames_st.prev), "PREVIOUS ERROR %s\n", why);
      command_run_frames_finish();
      return;
   }
   snprintf(msg, sizeof(msg), "%s ERROR %s",
         command_run_frames_st.name ? command_run_frames_st.name
                                    : "RUN_FRAMES", why);
   command_run_frames_answer(msg, NULL, true);
}

/* A frame has run with no job: a press now is a fresh tap, and the
 * content is no longer sitting idle where a queue ran dry. */
void command_run_frames_free_frame(void)
{
   command_run_frames_st.let_go    = 0;
   command_run_frames_st.dry_since = 0;
   runloop_frame_work_set(RUNLOOP_WORK_FREE_FRAME, false);
}

const char *command_tools_refused(void)
{
#ifdef HAVE_CHEEVOS
   if (rcheevos_hardcore_in_game())
      return "achievements hardcore mode is on; the player can turn it off";
#endif
   return NULL;
}

#ifdef HAVE_THREADS
/* hardcore mode took effect on a task thread, as a game's achievements
 * finish loading: what it stops waits for the main thread's next frame */
static retro_atomic_int_t command_hardcore_due;
#endif

void command_hardcore_entered(void)
{
#ifdef HAVE_THREADS
   if (!task_is_on_main_thread())
   {
      retro_atomic_store_release_int(&command_hardcore_due, 1);
      return;
   }
#endif
   /* a queued job keeps why it ended, told once hardcore mode is off */
   if (runloop_state_get_ptr()->frame_work & RUNLOOP_WORK_RUN_FRAMES)
      command_run_frames_cancel("achievements hardcore mode is on");
   else
      command_run_frames_forget();
   input_driver_command_release(MAX_USERS);
}

void command_frame_start(void)
{
#ifdef HAVE_THREADS
   if (retro_atomic_exchange_int(&command_hardcore_due, 0))
      command_hardcore_entered();
#endif
#ifdef HAVE_MENU
   command_menu_closed();
#endif
}

void command_run_frames_forget(void)
{
   if (command_run_frames_st.prev[0])
      command_queue_ended = true;
   if (     command_run_frames_st.queued
         && (runloop_state_get_ptr()->frame_work & RUNLOOP_WORK_RUN_FRAMES))
   {
      command_run_frames_finish();
      command_queue_ended = true;
   }
   command_run_frames_st.prev[0] = '\0';
   command_run_frames_free_frame();
}

/* A PRESS step holds its buttons; what SET_INPUT already holds stays
 * held after it. */
static void command_run_frames_hold(const struct command_step *s)
{
   unsigned i;
   int16_t  analog[4];
   command_run_frames_st.port = s->port;
   command_run_frames_st.held = s->mask
      & (uint16_t)~input_driver_command_held(s->port, analog);
   for (i = 0; i < 16; i++)
      if (s->mask & (1u << i))
         input_driver_command_hold(s->port, i, 1);
}

/* Starts the step at cur and any after it that need no frame: a PRESS
 * holds its buttons, a condition that already holds is passed, stops
 * take over, and a checkpoint is kept where @safe says the core is off
 * the stack; otherwise it waits for command_run_frames_between().
 * Answers where that ends the job. */
static void command_run_frames_enter(bool safe)
{
   char     why[128];
   /* no frame runs here, so what the core hands over stays put */
   struct command_mem mem;
   COMMAND_MEM_INIT(&mem);
   while (command_run_frames_st.cur < command_run_frames_st.count)
   {
      struct command_step *s =
         &command_run_frames_st.steps[command_run_frames_st.cur];
      if (s->kind == CMD_STEP_STOP)
      {
         /* stop 0 starts a queued list: none of the last one's stops,
          * and its own count of frames */
         if (!s->idx)
         {
            command_run_frames_st.nstops = 0;
            command_run_frames_st.ran    = 0;
         }
         else
         {
            int now = 0;
            command_run_frames_st.stops[s->idx - 1] = s->cond;
            command_run_frames_st.nstops            = s->idx;
            /* what it holds as it takes over, so one already true when
             * the list starts waits for it to stop holding first */
            command_run_frames_st.stop_was[s->idx - 1] =
                  command_cond_read(&mem, &s->cond, &now, why, sizeof(why))
               && command_cond_met(&s->cond, now);
         }
         command_run_frames_st.cur++;
         continue;
      }
      if (s->kind == CMD_STEP_CHECKPOINT)
      {
         char lost[COMMAND_CHECKPOINT_NAMES_LEN + 96];
         if (!safe)
            return;
         if (!command_checkpoint_take(s->name, lost, sizeof(lost)))
         {
            command_run_frames_cancel(lost);
            return;
         }
         command_run_frames_st.cur++;
         continue;
      }
      if (s->kind == CMD_STEP_UNTIL)
      {
         if (!command_cond_read(&mem, &s->cond,
                  &command_run_frames_st.value, why, sizeof(why)))
         {
            command_run_frames_cancel("nothing maps the address waited "
                  "on now");
            return;
         }
         if (!command_cond_met(&s->cond, command_run_frames_st.value))
         {
            /* a queued list has no request's limit, so each wait has
             * one of its own */
            command_run_frames_st.left = command_frames_default();
            return;
         }
         command_run_frames_st.cur++;
         continue;
      }
      command_run_frames_st.left = s->frames;
      if (s->kind == CMD_STEP_PRESS)
      {
         /* the same buttons let go on this boundary: a frame let go
          * first, whatever passed in between without one */
         if (     (s->mask & command_run_frames_st.let_go)
               && s->port == command_run_frames_st.let_go_port)
         {
            command_run_frames_st.gap = true;
            /* that frame is not the press's own */
            if (command_run_frames_st.budget)
               command_run_frames_st.budget++;
            return;
         }
         command_run_frames_hold(s);
      }
      return;
   }
   command_run_frames_end(command_run_frames_st.answer == CMD_ANSWER_STEPS
         ? "DONE" : "MET");
}

/* Replaces any job running with @steps, which @cmd asked for as @name,
 * and starts it: a condition that already holds is answered at once,
 * without a frame. @line is the answer of a CMD_ANSWER_LINE job. With
 * no @cmd it is queued: nothing waits on it. */
static void command_run_frames_start(command_t *cmd, const char *name,
      const struct command_step *steps, unsigned count, unsigned budget,
      uint8_t answer, const char *line)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   command_run_frames_st.carry[0] = '\0';
   if (     (runloop_st->frame_work & RUNLOOP_WORK_RUN_FRAMES)
         && command_run_frames_st.queued)
   {
      /* a queue still playing, which this request ends */
      snprintf(command_run_frames_st.carry,
            sizeof(command_run_frames_st.carry),
            "PREVIOUS REPLACED %u STEP %u\n", command_run_frames_st.ran,
            command_run_frames_step());
      command_run_frames_finish();
   }
   else if (runloop_st->frame_work & RUNLOOP_WORK_RUN_FRAMES)
   {
      char why[48];
      snprintf(why, sizeof(why), "replaced by %s%s",
            string_is_equal(name, "RUN_FRAMES") ? "another " : "", name);
      command_run_frames_cancel(why);
   }
   else if (cmd && command_run_frames_st.prev[0])
      /* how the last queued list ended, not yet told */
      strlcpy(command_run_frames_st.carry, command_run_frames_st.prev,
            sizeof(command_run_frames_st.carry));
   command_run_frames_st.prev[0] = '\0';
   memcpy(command_run_frames_st.steps, steps, count * sizeof(*steps));
   command_run_frames_st.nstops     = 0;
   command_run_frames_st.queued     = !cmd;
   command_run_frames_st.dry_since  = 0;
   strlcpy(command_run_frames_st.reply, line ? line : "",
         sizeof(command_run_frames_st.reply));
   command_run_frames_st.name   = name;
   command_run_frames_st.count  = count;
   command_run_frames_st.cur    = 0;
   command_run_frames_st.ran    = 0;
   command_run_frames_st.budget = budget;
   command_run_frames_st.answer = answer;
   command_run_frames_st.held   = 0;
   command_run_frames_st.gap    = false;
   if (cmd)
      command_deferred_take(&command_run_frames_st.deferred, cmd);
   runloop_frame_work_set(RUNLOOP_WORK_RUN_FRAMES, true);
   command_run_frames_enter(false);
}

/* Puts @steps behind those the queued job has left, or starts one with
 * them, which nothing waits on: the content plays on through them and
 * pauses once they have run. Room is the caller's to check. */
static void command_run_frames_queue(const struct command_step *steps,
      unsigned count)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   if (runloop_st->frame_work & RUNLOOP_WORK_RUN_FRAMES)
   {
      /* the steps already run make room */
      unsigned cur = command_run_frames_st.cur;
      memmove(command_run_frames_st.steps, command_run_frames_st.steps + cur,
            (command_run_frames_st.count - cur) * sizeof(*steps));
      command_run_frames_st.count -= cur;
      command_run_frames_st.cur    = 0;
      memcpy(command_run_frames_st.steps + command_run_frames_st.count,
            steps, count * sizeof(*steps));
      command_run_frames_st.count += count;
      return;
   }
   command_run_frames_start(NULL, "STEPS", steps, count, 0,
         CMD_ANSWER_STEPS, NULL);
}

bool command_run_frames_queued(void)
{
   return command_run_frames_st.queued;
}

void command_run_frames_between(void)
{
   if (     command_run_frames_st.cur < command_run_frames_st.count
         && command_run_frames_st.steps[command_run_frames_st.cur].kind
            == CMD_STEP_CHECKPOINT)
      command_run_frames_enter(true);
}

/* A frame has run: the step it belonged to goes on or ends, and the
 * reply goes once the last has, the list is stopped, or the frames
 * allowed have all run. */
void command_run_frames_tick(void)
{
   char                 why[128];
   struct command_mem   mem;
   int                  now = 0;
   unsigned             i;
   struct command_step *s;

   if (command_run_frames_st.cur >= command_run_frames_st.count)
      return;
   /* a frame has crossed the boundary a press let go on */
   command_run_frames_st.let_go = 0;
   command_run_frames_st.ran++;
   if (command_run_frames_st.budget)
      command_run_frames_st.budget--;
   COMMAND_MEM_INIT(&mem);
   for (i = 0; i < command_run_frames_st.nstops; i++)
   {
      if (!command_cond_read(&mem, &command_run_frames_st.stops[i], &now, why,
               sizeof(why)))
      {
         command_run_frames_cancel("nothing maps the stop address now");
         return;
      }
      if (command_cond_met(&command_run_frames_st.stops[i], now))
      {
         bool was = command_run_frames_st.stop_was[i];
         command_run_frames_st.stop_was[i] = true;
         if (!command_run_frames_st.stops[i].edge || !was)
         {
            command_run_frames_st.stopped = i + 1;
            command_run_frames_end("STOPPED");
            return;
         }
      }
      else
         command_run_frames_st.stop_was[i] = false;
   }
   s = &command_run_frames_st.steps[command_run_frames_st.cur];
   if (command_run_frames_st.gap)
   {
      /* that was the frame let go: the press starts now */
      command_run_frames_st.gap = false;
      command_run_frames_hold(s);
   }
   else if (s->kind == CMD_STEP_CHECKPOINT)
      /* a job started while that frame ran */
      command_run_frames_enter(true);
   else if (s->kind == CMD_STEP_UNTIL)
   {
      if (!command_cond_read(&mem, &s->cond, &command_run_frames_st.value,
               why, sizeof(why)))
      {
         command_run_frames_cancel("nothing maps the address waited on "
               "now");
         return;
      }
      if (command_cond_met(&s->cond, command_run_frames_st.value))
      {
         command_run_frames_st.cur++;
         command_run_frames_enter(true);
      }
      else if (command_run_frames_st.queued && !--command_run_frames_st.left)
      {
         command_run_frames_end("WAITING");
         return;
      }
   }
   else if (!--command_run_frames_st.left)
   {
      /* only what it let go: a button SET_INPUT holds stays down, and
       * a press of it needs no frame between */
      if (s->kind == CMD_STEP_PRESS)
      {
         command_run_frames_st.let_go      = command_run_frames_st.held;
         command_run_frames_st.let_go_port = s->port;
      }
      command_run_frames_release();
      command_run_frames_st.cur++;
      command_run_frames_enter(true);
   }
   /* the frames allowed have run with a step still going: how far it
    * got, so the next request carries on from there */
   if (     command_run_frames_st.count && !command_run_frames_st.budget
         && !command_run_frames_st.queued)
      command_run_frames_end("WAITING");
}

/* What a command needs before it can run a frame of content: content
 * to run, no menu over it, and achievements not in hardcore mode.
 * False with the reason answered to @cmd. */
static bool command_frames_ready(command_t *cmd, const char *name)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();
#ifdef HAVE_MENU
   struct menu_state *menu_st  = menu_state_get_ptr();
#endif

   if (!(runloop_st->flags & RUNLOOP_FLAG_CORE_RUNNING))
   {
      command_reply_error(cmd, name, "no content is running");
      return false;
   }
#ifdef HAVE_MENU
   if (menu_st && (menu_st->flags & MENU_ST_FLAG_ALIVE))
   {
      command_reply_error(cmd, name, "the menu is open");
      return false;
   }
#endif
#ifdef HAVE_CHEEVOS
   if (rcheevos_hardcore_active())
   {
      command_reply_error(cmd, name,
            "achievements hardcore mode forbids frame advance");
      return false;
   }
#endif
   return true;
}

/* About nine seconds of the content's own frames, at most
 * COMMAND_FRAMES_REPLY_MAX: a structured reply comes inside its
 * ten-second deadline at any frame rate, and a wait runs this long when
 * not told. */
static unsigned command_frames_default(void)
{
   double fps = video_state_get_ptr()->av_info.timing.fps;
   if (fps > 0.0 && fps * 9.0 < (double)COMMAND_FRAMES_REPLY_MAX)
      return fps * 9.0 >= 1.0 ? (unsigned)(fps * 9.0) : 1;
   return COMMAND_FRAMES_REPLY_MAX;
}

/* The most frames one request runs for @cmd */
static unsigned command_frames_reply_max(const command_t *cmd)
{
   return cmd->structured ? command_frames_default()
                          : COMMAND_FRAMES_REPLY_MAX;
}

/* RUN_FRAMES <count>
 *
 * Pauses, if the content is running, and runs it @count frames,
 * answered once the last has run; it stays paused. Another RUN_FRAMES
 * replaces one still running, which is answered with an error. */
bool command_run_frames(command_t *cmd, const char *arg)
{
   char                line[48];
   struct command_step step;
   unsigned            n   = 0;
   /* over MCP no more than the reply is waited for, refused now rather
    * than failed with the frames already running */
   unsigned            max = cmd->structured
      ? command_frames_reply_max(cmd) : COMMAND_RUN_FRAMES_MAX;

   if (!command_arg_uint(arg, &n) || n < 1 || n > max)
   {
      command_reply_error(cmd, "RUN_FRAMES", "a frame count from 1 to %u%s",
            max, cmd->structured ? "; ask again to run more" : "");
      return false;
   }
   if (!command_frames_ready(cmd, "RUN_FRAMES"))
      return false;

   memset(&step, 0, sizeof(step));
   step.kind   = CMD_STEP_RUN;
   step.frames = n;
   snprintf(line, sizeof(line), "RUN_FRAMES %u\n", n);
   command_run_frames_start(cmd, "RUN_FRAMES", &step, 1, n,
         CMD_ANSWER_LINE, line);
   return true;
}

/* RetroPad controls by the names SET_INPUT takes them by: the sixteen
 * buttons in RETRO_DEVICE_ID_JOYPAD order, then the four stick axes. */
static const char *const command_input_names[] = {
   "b", "y", "select", "start", "up", "down", "left", "right",
   "a", "x", "l", "r", "l2", "r2", "l3", "r3",
   "left_x", "left_y", "right_x", "right_y"
};

/* @port's held controls, the shape SET_INPUT and RELEASE_INPUT answer
 * with: the player, then the buttons and the axes held, tab separated,
 * "none" for either when there are none. */
static size_t command_input_line(unsigned port, char *s, size_t len)
{
   unsigned i;
   int16_t  analog[4];
   uint16_t buttons = input_driver_command_held(port, analog);
   size_t   _len  = (size_t)snprintf(s, len, "%u\t", port + 1);
   bool     any   = false;

   for (i = 0; i < 16 && _len < len; i++)
      if (buttons & (1u << i))
      {
         _len += (size_t)snprintf(s + _len, len - _len, "%s%s",
               any ? " " : "", command_input_names[i]);
         any   = true;
      }
   if (!any && _len < len)
      _len += strlcpy(s + _len, "none", len - _len);
   if (_len < len)
      s[_len++] = '\t';
   any = false;
   for (i = 0; i < 4 && _len < len; i++)
      if (analog[i])
      {
         _len += (size_t)snprintf(s + _len, len - _len, "%s%s=%d",
               any ? " " : "", command_input_names[16 + i],
               (int)analog[i]);
         any   = true;
      }
   if (!any && _len < len)
      _len += strlcpy(s + _len, "none", len - _len);
   if (_len + 1 >= len)
      _len = len - 2;
   s[_len++] = '\n';
   s[_len]   = '\0';
   return _len;
}

/* SET_INPUT <player> <control> <value>
 *
 * Holds a RetroPad button (1, or 0 to let it go) or a stick axis
 * (-32768 to 32767, 0 to let it go) for the core, over the player's own
 * input, until it is set again or RELEASE_INPUT lets it go.
 *
 * Held as the game is to see it: SOCD cleaning and D-Pad rotation are
 * for a person's hands on a pad and are not applied. Under netplay the
 * player is this machine's local device, sampled with its input and
 * sent to the others, so every peer runs the same frames. */
/* "<player> <control>[+<control>...] <number>", the request SET_INPUT
 * and PRESS both take: the player in @player, the controls in @ids and
 * how many of them in @count, and the number in @number. False with the
 * reason answered to @cmd, naming @what - what that command's own
 * number is - and @name.
 *
 * Several controls at once, joined by "+", so a combination a game
 * wants together - right+a to run and jump - is one request and one
 * frame rather than two of each. Every one is resolved before the
 * caller acts on any, so a combination with something wrong in it does
 * nothing at all. */
static bool command_input_args(command_t *cmd, const char *name,
      const char *what, const char *arg, unsigned *player,
      unsigned *ids, unsigned *count, long *number)
{
   char   control[160];
   unsigned i;
   char  *end                     = NULL;
   char  *tok;
   const char *sp;
   unsigned long v                = 0;

   *count = 0;
   while (arg && *arg == ' ')
      arg++;
   /* range-checked before narrowing: 4294967297 is not player 1 */
   if (arg && *arg >= '0' && *arg <= '9')
      v = strtoul(arg, &end, 10);
   *player = v <= MAX_USERS ? (unsigned)v : 0;
   if (!end || end == arg || *end != ' ' || *player < 1)
   {
      command_reply_error(cmd, name,
            "a player from 1 to %u, a control and %s",
            (unsigned)MAX_USERS, what);
      return false;
   }
   while (*end == ' ')
      end++;
   if (!(sp = strchr(end, ' ')) || (size_t)(sp - end) >= sizeof(control))
   {
      command_reply_error(cmd, name, "a control and %s", what);
      return false;
   }
   memcpy(control, end, (size_t)(sp - end));
   control[sp - end] = '\0';
   *number = strtol(sp + 1, &end, 10);
   if (end == sp + 1 || *end)
   {
      command_reply_error(cmd, name, "%s after the control", what);
      return false;
   }
   for (tok = control; *tok; )
   {
      char *plus = strchr(tok, '+');
      if (plus)
         *plus = '\0';
      if (!*tok)
      {
         /* "a++b", and a "+" at either end: nothing between them */
         tok = plus + 1;
         continue;
      }
      for (i = 0; i < ARRAY_SIZE(command_input_names); i++)
         if (string_is_equal(tok, command_input_names[i]))
            break;
      if (i == ARRAY_SIZE(command_input_names))
      {
         command_reply_error(cmd, name, "no control named %s", tok);
         return false;
      }
      /* a control named over and over would run past the array */
      if (*count >= ARRAY_SIZE(command_input_names))
      {
         command_reply_error(cmd, name, "at most %u controls at once",
               (unsigned)ARRAY_SIZE(command_input_names));
         return false;
      }
      ids[(*count)++] = i;
      if (!plus)
         break;
      tok = plus + 1;
   }
   if (!*count)
   {
      command_reply_error(cmd, name, "a control, or several "
            "joined by \"+\"");
      return false;
   }
   return true;
}

bool command_set_input(command_t *cmd, const char *arg)
{
   char   reply[192];
   unsigned ids[ARRAY_SIZE(command_input_names)];
   unsigned count                 = 0;
   unsigned player;
   unsigned i;
   long   value;

   if (!command_input_args(cmd, "SET_INPUT", "a value", arg, &player,
            ids, &count, &value))
      return false;
   for (i = 0; i < count; i++)
   {
      unsigned id = ids[i];
      if (     (id <  16 && value != 0 && value != 1)
            || (id >= 16 && (value < -32768 || value > 32767)))
      {
         command_reply_error(cmd, "SET_INPUT", id < 16
               ? "%s takes 1 to hold it or 0 to let it go"
               : "%s takes -32768 to 32767", command_input_names[id]);
         return false;
      }
   }
#ifdef HAVE_CHEEVOS
   if (rcheevos_hardcore_active())
   {
      command_reply_error(cmd, "SET_INPUT",
            "achievements hardcore mode forbids input from a command");
      return false;
   }
#endif

   for (i = 0; i < count; i++)
      input_driver_command_hold(player - 1, ids[i], (int16_t)value);

   cmd->replier(cmd, reply,
         command_input_line(player - 1, reply, sizeof(reply)));
   return true;
}


/* WATCH [<label> <address|off>]...
 *
 * With nothing, what is watched now. Each label and address watches the
 * byte there under that label, carried by RUN_FRAMES, PRESS and
 * RUN_UNTIL; a label and "off" stops watching it. Every pair is taken
 * or none is, so a refusal leaves the list as it was. The limit is on
 * the list they leave, so an off later in the request makes room.
 *
 * Answers with the list either way, so a client sees what it has. */
bool command_watch(command_t *cmd, const char *arg)
{
   /* room past the limit for those an off further on takes back out */
   struct command_watch_entry next[2 * COMMAND_WATCH_MAX];
   char      reply[64 + COMMAND_WATCH_MAX * COMMAND_WATCH_LINE];
   char      label[sizeof(next[0].label)];
   char      reason[128];
   struct command_mem mem;
   size_t    _len  = 0;
   size_t    n;
   unsigned  count = command_watch_count;
   unsigned  i;
   const char *sp;

   COMMAND_MEM_INIT(&mem);
   memcpy(next, command_watches, sizeof(command_watches));
   while (arg && *arg)
   {
      while (*arg == ' ')
         arg++;
      if (!*arg)
         break;
      /* a tab or a newline would split the label's row */
      for (sp = arg; (unsigned char)*sp > ' '; sp++)
         ;
      if ((*sp && *sp != ' ') || (size_t)(sp - arg) >= sizeof(label))
      {
         command_reply_error(cmd, "WATCH", "a label of up to %u "
               "characters, then an address or \"off\"",
               (unsigned)(sizeof(label) - 1));
         return false;
      }
      memcpy(label, arg, (size_t)(sp - arg));
      label[sp - arg] = '\0';
      while (*sp == ' ')
         sp++;
      if (!*sp)
      {
         command_reply_error(cmd, "WATCH", "%s needs an address or "
               "\"off\" after it", label);
         return false;
      }
      for (arg = sp; (unsigned char)*arg > ' '; arg++)
         ;
      n = (size_t)(arg - sp);
      /* a label already watched keeps its place in the list, so the
       * rows a client reads stay where they were */
      for (i = 0; i < count; i++)
         if (string_is_equal(next[i].label, label))
            break;
      if (n == STRLEN_CONST("off") && !strncmp(sp, "off", n))
      {
         if (i < count)
         {
            memmove(&next[i], &next[i + 1],
                  (count - i - 1) * sizeof(*next));
            count--;
         }
      }
      else
      {
         struct command_cond where;
         int       now = 0;
         char     *end = NULL;
         memset(&where, 0, sizeof(where));
         /* high:low, two bytes as one value, as conditions take them */
         if (     command_cond_address(sp, &where, &end) || end != arg
               || (*arg && *arg != ' '))
         {
            command_reply_error(cmd, "WATCH", "a hexadecimal address, or "
                  "\"off\" to stop watching %s", label);
            return false;
         }
         /* only a label that is not watched yet needs room */
         if (i == count && count >= ARRAY_SIZE(next))
         {
            command_reply_error(cmd, "WATCH", "at most %u bytes watched "
                  "at once", (unsigned)COMMAND_WATCH_MAX);
            return false;
         }
         /* found now, as RUN_UNTIL finds the byte it waits on, so an
          * address nothing maps is refused rather than read later */
         if (!command_cond_read(&mem, &where, &now, reason, sizeof(reason)))
         {
            command_reply_error(cmd, "WATCH", "%s: %s", label,
                  command_memory_why(reason));
            return false;
         }
         if (i == count)
            count++;
         next[i].where = where;
         strlcpy(next[i].label, label, sizeof(next[i].label));
      }
   }
   if (count > COMMAND_WATCH_MAX)
   {
      command_reply_error(cmd, "WATCH", "at most %u bytes watched "
            "at once", (unsigned)COMMAND_WATCH_MAX);
      return false;
   }
   memcpy(command_watches, next, sizeof(command_watches));
   command_watch_count = count;

   _len = command_watch_lines(reply, sizeof(reply));
   if (!_len)
      _len = strlcpy_lit(reply, "WATCH none\n", sizeof(reply));
   cmd->replier(cmd, reply, _len);
   return true;
}

/* RUN_UNTIL <address> [- <address>] <condition> <value> [max frames]
 *
 * Runs the content until the byte at a system address meets what was
 * asked, then answers with how many frames that took and the value it
 * found. With "- <address>" it is that byte less the other, signed:
 * how far apart two things are. Where a client would otherwise run a few frames, read the
 * byte, and go round again - which is where a field run spent most of
 * its calls - this is one request.
 *
 * It waits no longer than a reply is waited for. At the cap it answers
 * WAITING with the frames it ran, so the next request carries on from
 * there rather than the client being told it failed. */
bool command_run_until(command_t *cmd, const char *arg)
{
   char                why[160];
   struct command_step step;
   unsigned            frames = 0;
   char               *end    = NULL;
   unsigned long       num;

   memset(&step, 0, sizeof(step));
   if (!command_cond_parse(arg, &step.cond, &end, why, sizeof(why)))
   {
      command_reply_error(cmd, "RUN_UNTIL", "%s", why);
      return false;
   }
   if (*end == ' ')
   {
      while (*end == ' ')
         end++;
      if (*end)
      {
         num = strtoul(end, &end, 10);
         if (num < 1 || num > command_frames_reply_max(cmd))
         {
            command_reply_error(cmd, "RUN_UNTIL", "at most %u frames "
                  "to wait, which is as long as a reply is waited for",
                  command_frames_reply_max(cmd));
            return false;
         }
         frames = (unsigned)num;
      }
   }
   if (*end)
   {
      command_reply_error(cmd, "RUN_UNTIL", "nothing after the frames "
            "to wait");
      return false;
   }
   if (!command_frames_ready(cmd, "RUN_UNTIL"))
      return false;
   /* the memory is found before any frame runs, so an address nothing
    * maps is answered now rather than after a wait that could not have
    * ended */
   if (!command_cond_mapped(cmd, "RUN_UNTIL", &step.cond))
      return false;
   step.kind = CMD_STEP_UNTIL;
   command_run_frames_start(cmd, "RUN_UNTIL", &step, 1,
         frames ? frames : command_frames_default(), CMD_ANSWER_UNTIL,
         NULL);
   return true;
}

/* PRESS <player> <control>[+<control>...] <frames>
 *
 * Holds the buttons, runs that many frames and lets them go, answered
 * once the last of them has run. One request where a tap took four:
 * SET_INPUT, RUN_FRAMES, SET_INPUT to release and RUN_FRAMES again.
 * Axes are SET_INPUT's: they are held at a value, not pressed. */
bool command_press(command_t *cmd, const char *arg)
{
   char     line[256];
   char     reply[256];
   char     why[160];
   unsigned ids[ARRAY_SIZE(command_input_names)];
   unsigned count              = 0;
   unsigned player;
   unsigned i;
   unsigned budget;
   size_t   _len;
   long     frames;
   char    *until;
   struct command_step steps[2];

   if (strlcpy(line, arg ? arg : "", sizeof(line)) >= sizeof(line))
   {
      command_reply_error(cmd, "PRESS", "at most %u characters",
            (unsigned)sizeof(line) - 1);
      return false;
   }
   memset(steps, 0, sizeof(steps));
   /* "<frames> until <condition>": run on after the press until the
    * condition holds - jump, then land - in the same request */
   if ((until = strstr(line, " until ")))
   {
      char *end = NULL;
      *until    = '\0';
      until    += STRLEN_CONST(" until ");
      if (!command_cond_parse(until, &steps[1].cond, &end, why,
               sizeof(why)))
      {
         command_reply_error(cmd, "PRESS", "%s after until", why);
         return false;
      }
      while (*end == ' ')
         end++;
      if (*end)
      {
         command_reply_error(cmd, "PRESS", "nothing after the condition");
         return false;
      }
   }
   if (!command_input_args(cmd, "PRESS", "a frame count", line, &player,
            ids, &count, &frames))
      return false;
   if (frames < 1 || frames > (long)command_frames_reply_max(cmd))
   {
      command_reply_error(cmd, "PRESS", "a frame count from 1 to %u; a "
            "longer hold is INPUT set with RUN_FRAMES",
            command_frames_reply_max(cmd));
      return false;
   }
   for (i = 0; i < count; i++)
      if (ids[i] >= 16)
      {
         command_reply_error(cmd, "PRESS",
               "%s is an axis, which INPUT set holds at a value",
               command_input_names[ids[i]]);
         return false;
      }
   if (!command_frames_ready(cmd, "PRESS"))
      return false;
   if (until && !command_cond_mapped(cmd, "PRESS", &steps[1].cond))
      return false;

   steps[0].kind   = CMD_STEP_PRESS;
   steps[0].frames = (unsigned)frames;
   steps[0].port   = player - 1;
   for (i = 0; i < count; i++)
      steps[0].mask |= (uint16_t)(1u << ids[i]);
   steps[1].kind   = CMD_STEP_UNTIL;
   /* the controls as they were resolved, so "a++b" comes back "a+b" */
   _len = (size_t)snprintf(reply, sizeof(reply), "PRESS %u ", player);
   for (i = 0; i < count && _len < sizeof(reply); i++)
      _len += (size_t)snprintf(reply + _len, sizeof(reply) - _len, "%s%s",
            i ? "+" : "", command_input_names[ids[i]]);
   if (_len < sizeof(reply))
      snprintf(reply + _len, sizeof(reply) - _len, " %u\n",
            (unsigned)frames);
   /* the wait gets what a wait gets, and the press at least its own */
   budget = command_frames_default();
   if (budget < (unsigned)frames)
      budget = (unsigned)frames;
   command_run_frames_start(cmd, "PRESS", steps, until ? 2 : 1,
         until ? budget : (unsigned)frames,
         until ? CMD_ANSWER_UNTIL : CMD_ANSWER_LINE, reply);
   return true;
}

/* How long, in milliseconds, the content has sat paused since a queue
 * ran dry; -1 while it runs, or when it stopped for another reason. */
static long command_steps_idle(void)
{
   if (     !command_run_frames_st.dry_since
         || (runloop_state_get_ptr()->frame_work & RUNLOOP_WORK_RUN_FRAMES))
      return -1;
   return (long)((cpu_features_get_time_usec()
            - command_run_frames_st.dry_since) / 1000);
}

/* The answer of a queued STEPS: how many steps are left to run, or,
 * where the last queued list stopped, gave up or failed, how many of
 * this call's @discarded steps were dropped rather than played on from
 * that, and its PREVIOUS line; what WATCH watches; and how long the
 * content sat idle, run dry, before @idle says these came. */
static void command_steps_report(command_t *cmd, long idle,
      unsigned discarded)
{
   char     out[64 + sizeof(command_run_frames_st.prev)
      + COMMAND_WATCH_MAX * COMMAND_WATCH_LINE];
   size_t   _len;
   unsigned i;
   unsigned left = 0;
   if (command_run_frames_st.prev[0])
   {
      _len = discarded
         ? (size_t)snprintf(out, sizeof(out), "DISCARDED %u\n", discarded)
         : strlcpy(out, "QUEUED 0\n", sizeof(out));
      _len += strlcpy(out + _len, command_run_frames_st.prev,
            sizeof(out) - _len);
      command_run_frames_st.prev[0] = '\0';
      idle = -1;
   }
   else
   {
      for (i = command_run_frames_st.cur; i < command_run_frames_st.count;
            i++)
         if (command_run_frames_st.steps[i].kind != CMD_STEP_STOP)
            left++;
      _len = (size_t)snprintf(out, sizeof(out), "QUEUED %u\n", left);
   }
   if (_len < sizeof(out))
      _len += command_watch_lines(out + _len, sizeof(out) - _len);
   if (idle >= 0 && _len < sizeof(out))
      _len += (size_t)snprintf(out + _len, sizeof(out) - _len,
            "IDLE %ld\n", idle);
   if (_len >= sizeof(out))
      _len = sizeof(out) - 1;
   cmd->replier(cmd, out, _len);
}

struct command_steps_work
{
   /* the stops go ahead of the steps, in the slots left before them,
    * and a queued list's marker ahead of those */
   struct command_step steps[1 + COMMAND_STOPS_MAX + COMMAND_STEPS_MAX];
   struct command_cond stops[COMMAND_STOPS_MAX];
   char                list[1024];
};

/* command_steps() with room to work in, zeroed */
static bool command_steps_parse(command_t *cmd, const char *arg,
      struct command_steps_work *work)
{
   char                why[160];
   char                *list  = work->list;
   struct command_cond *stops = work->stops;
   struct command_step *first = work->steps + 1 + COMMAND_STOPS_MAX;
   unsigned            ids[ARRAY_SIZE(command_input_names)];
   unsigned            count    = 0;
   unsigned            frames   = 0;
   unsigned            fixed    = 0;
   unsigned            budget;
   unsigned            i;
   unsigned            nstops   = 0;
   long                idle;
   bool                queue    = false;
   char               *entry;
   char               *next;
   char               *bar;

   if (!arg || strlcpy(list, arg, sizeof(work->list)) >= sizeof(work->list))
   {
      command_reply_error(cmd, "STEPS", "steps separated by \";\", in at "
            "most %u characters", (unsigned)sizeof(work->list) - 1);
      return false;
   }
   if ((bar = strrchr(list, '|')))
   {
      char *v = bar + 1;
      *bar    = '\0';
      while (*v == ' ')
         v++;
      if (string_is_equal(v, "on"))
         queue = true;
      else if (!string_is_equal(v, "off"))
      {
         command_reply_error(cmd, "STEPS", "on or off after the \"|\"");
         return false;
      }
   }
   budget = command_frames_default();
   for (entry = list; entry; entry = next)
   {
      struct command_step *s;
      struct command_cond *c    = NULL;
      char                *end  = NULL;
      size_t               n;
      bool                 edge = false;
      if ((next = strchr(entry, ';')))
         *next++ = '\0';
      while (*entry == ' ')
         entry++;
      for (n = strlen(entry); n && entry[n - 1] == ' '; n--)
         entry[n - 1] = '\0';
      if (!*entry)
         continue;
      /* a queued list is not one request's wait: only each step is */
      if (queue)
         fixed = 0;
      if (!strncmp(entry, "stop ", 5))
      {
         if (nstops >= COMMAND_STOPS_MAX)
         {
            command_reply_error(cmd, "STEPS", "at most %u stops",
                  (unsigned)COMMAND_STOPS_MAX);
            return false;
         }
         c      = &stops[nstops++];
         entry += 5;
         while (*entry == ' ')
            entry++;
         /* "stop becomes <condition>": only once it starts to hold, so
          * one true as the list starts does not end it at once */
         if (!strncmp(entry, "becomes ", 8))
         {
            entry += 8;
            edge   = true;
            while (*entry == ' ')
               entry++;
         }
      }
      else if (count >= COMMAND_STEPS_MAX)
      {
         command_reply_error(cmd, "STEPS", "at most %u steps",
               (unsigned)COMMAND_STEPS_MAX);
         return false;
      }
      else
      {
         s      = &first[count++];
         s->idx = (uint8_t)count;
         if (     string_is_equal(entry, "checkpoint")
               || !strncmp(entry, "checkpoint ", 11))
         {
            if (!core_info_current_supports_savestate())
            {
               command_reply_error(cmd, "STEPS", "step %u: this core "
                     "cannot save a state", count);
               return false;
            }
            /* "checkpoint <name>" keeps it as STATE checkpoint <name>
             * does, bare "checkpoint" as the unnamed one */
            for (entry += 10; *entry == ' '; entry++)
               ;
            if (*entry && !command_checkpoint_name_valid(entry))
            {
               command_reply_error(cmd, "STEPS", "step %u: checkpoint "
                     "takes " COMMAND_CHECKPOINT_NAME_RULE, count,
                     (unsigned)COMMAND_CHECKPOINT_NAME_MAX);
               return false;
            }
            strlcpy(s->name, entry, sizeof(s->name));
            s->kind = CMD_STEP_CHECKPOINT;
         }
         else if (!strncmp(entry, "until ", 6))
         {
            s->kind = CMD_STEP_UNTIL;
            c       = &s->cond;
            entry  += 6;
            frames++;
         }
         else if (!strncmp(entry, "run ", 4))
         {
            s->kind = CMD_STEP_RUN;
            if (     !command_arg_uint(entry + 4, &s->frames)
                  || s->frames < 1 || s->frames > budget - fixed)
            {
               command_reply_error(cmd, "STEPS", "step %u: run a frame "
                     "count from 1, within the %u frames one request runs",
                     count, budget);
               return false;
            }
            fixed += s->frames;
            frames++;
         }
         else if (!strncmp(entry, "press ", 6))
         {
            const struct command_step *prev = s;
            unsigned player;
            unsigned nids;
            long     held;
            if (!command_input_args(cmd, "STEPS", "a frame count",
                     entry + 6, &player, ids, &nids, &held))
               return false;
            for (i = 0; i < nids; i++)
            {
               if (ids[i] >= 16)
               {
                  command_reply_error(cmd, "STEPS", "step %u: %s is an "
                        "axis, which INPUT set holds at a value", count,
                        command_input_names[ids[i]]);
                  return false;
               }
               s->mask |= (uint16_t)(1u << ids[i]);
            }
            /* a tap of what the press before it held runs a frame let go
             * first, as command_run_frames_tick does, a checkpoint
             * between them or not */
            while (prev > first && (prev - 1)->kind == CMD_STEP_CHECKPOINT)
               prev--;
            if (     prev > first && (prev - 1)->kind == CMD_STEP_PRESS
                  && (prev - 1)->port == player - 1
                  && ((prev - 1)->mask & s->mask))
               fixed++;
            if (     fixed > budget || held < 1
                  || (unsigned long)held > budget - fixed)
            {
               command_reply_error(cmd, "STEPS", "step %u: press for a "
                     "frame count from 1, within the %u frames one request "
                     "runs", count, budget);
               return false;
            }
            s->kind   = CMD_STEP_PRESS;
            s->port   = player - 1;
            s->frames = (unsigned)held;
            fixed    += s->frames;
            frames++;
         }
         else
         {
            command_reply_error(cmd, "STEPS", "step %u: run, press, until, "
                  "checkpoint or stop, not %s", count, entry);
            return false;
         }
      }
      if (c)
      {
         if (!command_cond_parse(entry, c, &end, why, sizeof(why)))
         {
            command_reply_error(cmd, "STEPS", "%s", why);
            return false;
         }
         c->edge = edge;
         while (*end == ' ')
            end++;
         if (*end)
         {
            command_reply_error(cmd, "STEPS", "nothing after a condition "
                  "but \";\"");
            return false;
         }
      }
   }
   /* the stops, numbered, just ahead of the steps */
   for (i = 0; i < nstops; i++)
   {
      struct command_step *s = first - nstops + i;
      s->cond = stops[i];
      s->kind = CMD_STEP_STOP;
      s->idx  = (uint8_t)(i + 1);
   }
   if (queue && !count && !nstops)
   {
      command_steps_report(cmd, command_steps_idle(), 0);
      return true;
   }
   if (!frames)
   {
      command_reply_error(cmd, "STEPS", "a step at least: run, press or "
            "until");
      return false;
   }
   if (!command_frames_ready(cmd, "STEPS"))
      return false;
   for (i = 0; i < count; i++)
      if (     first[i].kind == CMD_STEP_UNTIL
            && !command_cond_mapped(cmd, "STEPS", &first[i].cond))
         return false;
   for (i = 0; i < nstops; i++)
      if (!command_cond_mapped(cmd, "STEPS", &stops[i]))
         return false;
   if (!queue)
   {
      command_run_frames_start(cmd, "STEPS", first - nstops,
            nstops + count, budget, CMD_ANSWER_STEPS, NULL);
      return true;
   }
   if (runloop_state_get_ptr()->frame_work & RUNLOOP_WORK_RUN_FRAMES)
   {
      unsigned queued = nstops + count;
      if (!command_run_frames_st.queued)
      {
         command_reply_error(cmd, "STEPS", "a request waits on the steps "
               "running; queue once it is answered");
         return false;
      }
      for (i = command_run_frames_st.cur; i < command_run_frames_st.count; i++)
         if (     command_run_frames_st.steps[i].kind != CMD_STEP_STOP
               || command_run_frames_st.steps[i].idx)
            queued++;
      if (queued > COMMAND_QUEUE_MAX)
      {
         command_reply_error(cmd, "STEPS", "the queue is full: %u steps "
               "and stops at most, queued and running",
               (unsigned)COMMAND_QUEUE_MAX);
         return false;
      }
   }
   /* a stop the client has not heard about: told now, and these not
    * played on from a death */
   idle = command_steps_idle();
   /* stop 0 marks where the list starts, so it runs with its own stops
    * and counts its own frames (memset left its kind and idx) */
   first[-(int)nstops - 1].kind = CMD_STEP_STOP;
   if (!command_run_frames_st.prev[0])
      command_run_frames_queue(first - nstops - 1, 1 + nstops + count);
   command_steps_report(cmd, idle, count);
   return true;
}

/* STEPS <step>[; <step>...][|on]
 *
 * Runs a stretch of play as one request: "run <frames>", "press
 * <player> <controls> <frames>" and "until <condition>", in order, then
 * answers with how it ended and what WATCH watches. A "stop
 * <condition>" entry ends the list after any frame where it holds, so a
 * death does not play out the rest; "stop becomes <condition>" only
 * after one where it starts to, so one already true does not end the
 * list at its first frame. "checkpoint" keeps the state
 * STATE rollback returns to. The whole list runs no longer than a wait
 * does; past that it answers WAITING and the step it was on, and the
 * next request carries on from there.
 *
 * With on, it answers at once and the steps go behind those still
 * queued, so the content plays on while the next stretch is planned,
 * and pauses once they have all run. A stop or a failure since the last
 * queued STEPS is answered instead, and its steps are dropped; with no
 * steps it only asks. */
bool command_steps(command_t *cmd, const char *arg)
{
   bool ret;
   struct command_steps_work *work = (struct command_steps_work*)
      calloc(1, sizeof(*work));
   if (!work)
   {
      command_reply_error(cmd, "STEPS", "out of memory");
      return false;
   }
   ret = command_steps_parse(cmd, arg, work);
   free(work);
   return ret;
}

/* GET_INPUT [player]
 *
 * What the player holds, without changing it. SET_INPUT answers in the
 * same shape but has to set something first, and RELEASE_INPUT lets go
 * before it answers, so neither can be used to look. */
bool command_get_input(command_t *cmd, const char *arg)
{
   char     reply[192];
   unsigned player = 1;

   while (arg && *arg == ' ')
      arg++;
   if (arg && *arg && (!command_arg_uint(arg, &player)
            || player < 1 || player > MAX_USERS))
   {
      command_reply_error(cmd, "GET_INPUT",
            "a player from 1 to %u, or nothing for the first",
            (unsigned)MAX_USERS);
      return false;
   }
   cmd->replier(cmd, reply,
         command_input_line(player - 1, reply, sizeof(reply)));
   return true;
}

/* RELEASE_INPUT [player]
 *
 * Lets go of everything SET_INPUT holds for the player, or for every
 * player. */
bool command_release_input(command_t *cmd, const char *arg)
{
   char   reply[192];
   unsigned player                = 0;

   while (arg && *arg == ' ')
      arg++;
   if (arg && *arg)
   {
      if (!command_arg_uint(arg, &player) || player < 1 || player > MAX_USERS)
      {
         command_reply_error(cmd, "RELEASE_INPUT",
               "a player from 1 to %u, or nothing for every player",
               (unsigned)MAX_USERS);
         return false;
      }
   }
   input_driver_command_release(player ? player - 1 : MAX_USERS);

   cmd->replier(cmd, reply,
         command_input_line(player ? player - 1 : 0, reply, sizeof(reply)));
   return true;
}

/* The core option @key, or false with the reason replied. */
static bool command_core_option_find(command_t *cmd, const char *name,
      const char *key, core_option_manager_t **opt, size_t *idx)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();

   if (!(runloop_get_flags() & RUNLOOP_FLAG_CORE_RUNNING))
   {
      command_reply_error(cmd, name, "no core is running: LOAD_CONTENT or "
            "CORE start starts one");
      return false;
   }
   if (!(*opt = runloop_st ? runloop_st->core_options : NULL) || !(*opt)->size)
   {
      command_reply_error(cmd, name, "the running core has no options");
      return false;
   }
   if (key && !core_option_manager_get_idx(*opt, key, idx))
   {
      command_reply_error(cmd, name,
            "no such core option %s; CORE_OPTION show lists them", key);
      return false;
   }
   return true;
}

/* @opt's line: key, value and description, tab separated, and its
 * values after a tab when @values. Returns what it wrote, or 0 when
 * that did not fit @len. */
static size_t command_core_option_line(const struct core_option *opt,
      char *s, size_t len, bool values)
{
   size_t i;
   size_t _len;
   int    n = snprintf(s, len, "%s\t%s\t%s", opt->key,
         opt->vals && opt->index < opt->num_values
         ? opt->vals[opt->index].value : "",
         opt->desc ? opt->desc : "");

   if (n < 0 || (size_t)n >= len)
      return 0;
   _len = (size_t)n;
   if (values && opt->vals)
      for (i = 0; i < opt->num_values; i++)
      {
         n = snprintf(s + _len, len - _len, "%s%s", i ? "|" : "\t",
               opt->vals[i].value);
         if (n < 0 || (size_t)n >= len - _len)
            return 0;
         _len += (size_t)n;
      }
   if (_len + 1 >= len)
      return 0;
   s[_len++] = '\n';
   s[_len]   = '\0';
   return _len;
}

/* GET_CORE_OPTION [key]
 *
 * Every option of the running core, one per line: key, value and
 * description, tab separated. With a key, that option's line alone,
 * with the values it takes after a further tab, separated by |. */
bool command_get_core_option(command_t *cmd, const char *arg)
{
   core_option_manager_t *opt = NULL;
   size_t idx                 = 0;
   size_t _len                = 0;
   size_t i;
   char  *reply;
   bool   lent;

   while (arg && *arg == ' ')
      arg++;
   if (!command_core_option_find(cmd, "GET_CORE_OPTION",
            arg && *arg ? arg : NULL, &opt, &idx))
      return false;
   if (!(reply = command_reply_alloc(cmd, COMMAND_LIST_REPLY_MAX + 1,
               &lent)))
   {
      command_reply_error(cmd, "GET_CORE_OPTION", "out of memory");
      return false;
   }

   for (i = (arg && *arg) ? idx : 0; i < opt->size; i++)
   {
      size_t n = command_core_option_line(&opt->opts[i], reply + _len,
            COMMAND_LIST_REPLY_MAX + 1 - _len, arg && *arg);
      if (!n)
      {
         if (!lent)
            free(reply);
         command_reply_error(cmd, "GET_CORE_OPTION",
               "the options did not fit one reply, stopping at %s",
               opt->opts[i].key);
         return false;
      }
      _len += n;
      if (arg && *arg)
         break;
   }

   cmd->replier(cmd, reply, _len);
   if (!lent)
      free(reply);
   return true;
}

/* SET_CORE_OPTION <key> <value>
 *
 * The value is one GET_CORE_OPTION <key> lists. Asking for the value
 * the option already has changes nothing and succeeds. */
bool command_set_core_option(command_t *cmd, const char *arg)
{
   char   key[NAME_MAX_LENGTH];
   char   reply[NAME_MAX_LENGTH + PATH_MAX_LENGTH];
   core_option_manager_t *opt = NULL;
   const char *sp;
   size_t idx                 = 0;
   size_t val_idx             = 0;
   size_t _len;

   while (arg && *arg == ' ')
      arg++;
   if (!arg || !*arg || !(sp = strchr(arg, ' ')))
   {
      command_reply_error(cmd, "SET_CORE_OPTION",
            "a core option key and a value");
      return false;
   }
   if ((size_t)(sp - arg) >= sizeof(key))
   {
      command_reply_error(cmd, "SET_CORE_OPTION", "no such core option");
      return false;
   }
   memcpy(key, arg, (size_t)(sp - arg));
   key[sp - arg] = '\0';
   while (*sp == ' ')
      sp++;

   if (!command_core_option_find(cmd, "SET_CORE_OPTION", key, &opt, &idx))
      return false;
   if (!core_option_manager_get_val_idx(opt, idx, sp, &val_idx))
   {
      command_reply_error(cmd, "SET_CORE_OPTION",
            "%s does not take %s; GET_CORE_OPTION %s lists what it takes",
            key, sp, key);
      return false;
   }
   if (opt->opts[idx].index != val_idx)
      core_option_manager_set_val(opt, idx, val_idx, true);

   /* the shape GET_CORE_OPTION gives, so one reading serves both */
   if (!(_len = command_core_option_line(&opt->opts[idx], reply,
               sizeof(reply), false)))
      _len = (size_t)snprintf(reply, sizeof(reply), "%s\t%s\n", key, sp);
   cmd->replier(cmd, reply, _len);
   return true;
}

#ifdef HAVE_CHEATS
/* CHEAT's actions, in the order of COMMAND_CHEAT_ACTIONS */
enum cmd_cheat_action
{
   CMD_CHEAT_SHOW = 0,
   CMD_CHEAT_LOAD,
   CMD_CHEAT_APPEND,
   CMD_CHEAT_SET,
   CMD_CHEAT_ADD,
   CMD_CHEAT_APPLY,
   CMD_CHEAT_CLEAR,
   CMD_CHEAT_ACTIONS
};

/* @src onto @s at *@len, a tab or line end in it as a space: either
 * would split the row. False where @s has no room. */
static bool command_cheat_field(char *s, size_t size, size_t *len,
      const char *src)
{
   for (; src && *src; src++)
   {
      if (*len + 1 >= size)
         return false;
      s[(*len)++] = (unsigned char)*src < ' ' ? ' ' : *src;
   }
   return true;
}

/* Cheat @i's row onto @s at *@len, its code left empty without @code.
 * False, with nothing added, where it did not fit. */
static bool command_cheat_row(char *s, size_t size, size_t *len,
      unsigned i, bool code)
{
   const struct item_cheat *c = &cheat_manager_state.cheats[i];
   size_t at                  = *len;
   int    n                   = snprintf(s + at, size - at, "%u\t%s\t", i,
         c->state ? "on" : "off");

   if (n > 0 && (size_t)n < size - at)
   {
      *len += (size_t)n;
      if (     command_cheat_field(s, size, len, c->desc)
            && *len + 1 < size)
      {
         s[(*len)++] = '\t';
         if (     command_cheat_field(s, size, len, code ? c->code : NULL)
               && *len + 1 < size)
         {
            s[(*len)++] = '\n';
            s[*len]     = '\0';
            return true;
         }
      }
   }
   *len  = at;
   s[at] = '\0';
   return false;
}

/* Gives the core the list from a main-thread task, outside the core's
 * run: a command can arrive from the core's own input poll. */
static void command_cheat_apply_handler(retro_task_t *task)
{
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
   if (!(runloop_get_flags() & RUNLOOP_FLAG_CORE_RUNNING))
      return;
   /* cheat_manager_apply_cheats() does nothing without a list */
   if (cheat_manager_state.cheats)
      cheat_manager_apply_cheats(
            config_get_ptr()->bools.notification_show_cheats_applied);
   else
      core_reset_cheat();
}

static bool command_cheat_apply_push(void)
{
   retro_task_t *task = task_init();
   if (!task)
      return false;
   task->handler = command_cheat_apply_handler;
   task->flags  |= RETRO_TASK_FLG_MAIN_THREAD | RETRO_TASK_FLG_MUTE;
   if (!task_queue_push(task))
   {
      free(task);
      return false;
   }
   return true;
}

/* CHEAT <show|load|append|set|add|apply|clear> ...
 *
 * A cheat is a row: index, on or off, description, code, tab separated.
 * Every reply ends "COUNT <cheats>" and "ON <those on>"; show adds
 * "FILE <path>" and "MORE <next>".
 *
 * All but show give the core the list as it then is, once the frame the
 * command came in has run: the menu leaves that to Apply Changes, which
 * a client would have to know to ask for. */
bool command_cheat(command_t *cmd, const char *arg)
{
   static const char *const words[CMD_CHEAT_ACTIONS] = {
      "show", "load", "append", "set", "add", "apply", "clear"
   };
   char             path[PATH_MAX_LENGTH];
   cheat_manager_t *cheat_st = &cheat_manager_state;
   settings_t      *settings = config_get_ptr();
   bool             notify   = settings->bools.notification_show_cheats_applied;
   const char      *search   = NULL;
   const char      *rest;
   char            *reply;
   char            *end      = NULL;
   size_t           size     = COMMAND_LIST_REPLY_MAX + PATH_MAX_LENGTH + 64;
   size_t           _len     = 0;
   size_t           n;
   unsigned         w;
   unsigned         i;
   unsigned         index    = 0;
   unsigned         rows     = 0;
   unsigned         on       = 0;
   unsigned         next     = 0;
   bool             more     = false;
   bool             lent;
   int              tail;

   while (arg && *arg == ' ')
      arg++;
   if (!arg)
      arg = "";
   /* "show|lives": a search follows the word with no space */
   for (rest = arg; *rest && *rest != ' ' && *rest != '|'; rest++)
      ;
   n = (size_t)(rest - arg);
   for (w = 0; w < CMD_CHEAT_ACTIONS; w++)
      if (!strncmp(arg, words[w], n) && !words[w][n])
         break;
   if (w == CMD_CHEAT_ACTIONS)
   {
      command_reply_error(cmd, "CHEAT", "one of %s", COMMAND_CHEAT_ACTIONS);
      return false;
   }
   if (!(runloop_get_flags() & RUNLOOP_FLAG_CORE_RUNNING))
   {
      command_reply_error(cmd, "CHEAT", "no core is running: LOAD_CONTENT "
            "starts one");
      return false;
   }
   while (*rest == ' ')
      rest++;

   switch (w)
   {
      case CMD_CHEAT_SHOW:
         if (*rest >= '0' && *rest <= '9')
         {
            unsigned long v;
            errno = 0;
            v     = strtoul(rest, &end, 10);
            /* past any list there is: no cheats, rather than the first */
            index = (errno == ERANGE || v > UINT_MAX) ? UINT_MAX : (unsigned)v;
            for (rest = end; *rest == ' '; rest++)
               ;
         }
         if (*rest == '|')
            search = rest + 1;
         else if (*rest)
         {
            command_reply_error(cmd, "CHEAT", "show [first][|<search>], "
                  "not %s", rest);
            return false;
         }
         break;
      case CMD_CHEAT_LOAD:
      case CMD_CHEAT_APPEND:
         if (!*rest)
         {
            command_reply_error(cmd, "CHEAT", "%s takes a cheat file's path, "
                  "absolute or under the cheat directory", words[w]);
            return false;
         }
         if (path_is_absolute(rest))
            strlcpy(path, rest, sizeof(path));
         else
            fill_pathname_join_special(path,
                  settings->paths.path_cheat_database, rest, sizeof(path));
         /* blanks ending the line are not the file's name, unless a
          * file is named so */
         if (!path_is_valid(path))
            path[command_path_unblanked(path)] = '\0';
         if (!path_is_valid(path))
         {
            command_reply_error(cmd, "CHEAT", "no cheat file at %s", path);
            return false;
         }
         /* a file with no cheats to give leaves the list as it was */
         if (!cheat_manager_load(path, w == CMD_CHEAT_APPEND))
         {
            command_reply_error(cmd, "CHEAT", "%s holds no cheats", path);
            return false;
         }
         break;
      case CMD_CHEAT_SET:
      {
         bool state = false;
         bool valid = *rest >= '0' && *rest <= '9';
         if (valid)
         {
            unsigned long v;
            errno = 0;
            v     = strtoul(rest, &end, 10);
            index = (unsigned)v;
            valid = errno != ERANGE && v <= UINT_MAX && *end == ' ';
            while (*end == ' ')
               end++;
            n     = command_path_unblanked(end);
            state = n == 2 && !strncmp(end, "on", 2);
            valid = valid && (state || (n == 3 && !strncmp(end, "off", 3)));
         }
         if (!valid)
         {
            command_reply_error(cmd, "CHEAT", "set takes a cheat's index, "
                  "as show numbers it, then on or off");
            return false;
         }
         if (!cheat_st->cheats || index >= cheat_st->size)
         {
            command_reply_error(cmd, "CHEAT", "no cheat %u: the list has %u",
                  index, cheat_st->cheats ? cheat_st->size : 0);
            return false;
         }
         /* one already as asked is still given to the core: a file's
          * cheat may be on in the list and never have been applied */
         if (cheat_st->cheats[index].state != state)
            cheat_manager_toggle_index(false, notify, index);
         break;
      }
      case CMD_CHEAT_ADD:
      {
         const char *bar  = strchr(rest, '|');
         const char *desc = bar ? bar + 1 : NULL;
         char       *code;
         char       *name;
         n = bar ? (size_t)(bar - rest) : strlen(rest);
         while (n && (rest[n - 1] == ' ' || rest[n - 1] == '\t'))
            n--;
         if (!n || n >= CHEAT_CODE_SCRATCH_SIZE)
         {
            command_reply_error(cmd, "CHEAT", "add takes a code, as the "
                  "core reads it, of under %u characters",
                  (unsigned)CHEAT_CODE_SCRATCH_SIZE);
            return false;
         }
         while (desc && *desc == ' ')
            desc++;
         if (!(code = (char*)malloc(n + 1)))
         {
            command_reply_error(cmd, "CHEAT", "out of memory");
            return false;
         }
         memcpy(code, rest, n);
         code[n] = '\0';
         /* a description is one line, in the list and in a cheat file */
         if ((name = strdup(desc && *desc ? desc : code)))
         {
            char *p;
            for (p = name; *p; p++)
               if ((unsigned char)*p < ' ')
                  *p = ' ';
         }
         index = cheat_st->cheats ? cheat_st->size : 0;
         if (!name || !cheat_manager_insert(index, (unsigned)-1,
                  CHEAT_HANDLER_TYPE_EMU))
         {
            free(code);
            free(name);
            command_reply_error(cmd, "CHEAT", "out of memory");
            return false;
         }
         cheat_st->cheats[index].code  = code;
         cheat_st->cheats[index].desc  = name;
         cheat_st->cheats[index].state = true;
         cheat_st->gen++;
         break;
      }
      default:
         if (*rest)
         {
            command_reply_error(cmd, "CHEAT", "nothing after %s", words[w]);
            return false;
         }
         if (w == CMD_CHEAT_CLEAR && cheat_manager_get_size())
            cheat_manager_realloc(0, CHEAT_HANDLER_TYPE_EMU);
         break;
   }

   if (w != CMD_CHEAT_SHOW && !command_cheat_apply_push())
   {
      command_reply_error(cmd, "CHEAT", "out of memory");
      return false;
   }

   if (!(reply = command_reply_alloc(cmd, size, &lent)))
   {
      command_reply_error(cmd, "CHEAT", "out of memory");
      return false;
   }
   reply[0] = '\0';

   switch (w)
   {
      case CMD_CHEAT_SHOW:
         for (i = index; cheat_st->cheats && i < cheat_st->size; i++)
         {
            const char *desc = cheat_st->cheats[i].desc;
            if (     search && *search
                  && !(desc && compat_strcasestr(desc, search)))
               continue;
            if (     rows == COMMAND_CHEAT_PAGE
                  || !command_cheat_row(reply, COMMAND_LIST_REPLY_MAX,
                     &_len, i, true))
            {
               if (rows)
               {
                  more = true;
                  next = i;
                  break;
               }
               /* a code no reply holds: the cheat is listed without it
                * rather than ending every page at it */
               command_cheat_row(reply, COMMAND_LIST_REPLY_MAX, &_len, i,
                     false);
            }
            rows++;
         }
         break;
      case CMD_CHEAT_SET:
      case CMD_CHEAT_ADD:
         if (!command_cheat_row(reply, COMMAND_LIST_REPLY_MAX, &_len, index,
                  true))
            command_cheat_row(reply, COMMAND_LIST_REPLY_MAX, &_len, index,
                  false);
         break;
      default:
         break;
   }

   for (i = 0; cheat_st->cheats && i < cheat_st->size; i++)
      if (cheat_st->cheats[i].state)
         on++;
   if (w <= CMD_CHEAT_APPEND && cheat_st->current_file[0])
   {
      tail = snprintf(reply + _len, size - _len, "FILE %s\n",
            cheat_st->current_file);
      if (tail > 0 && (size_t)tail < size - _len)
         _len += (size_t)tail;
   }
   tail = snprintf(reply + _len, size - _len, "COUNT %u\nON %u\n",
         cheat_st->cheats ? cheat_st->size : 0, on);
   if (tail > 0 && (size_t)tail < size - _len)
      _len += (size_t)tail;
   if (more)
   {
      tail = snprintf(reply + _len, size - _len, "MORE %u\n", next);
      if (tail > 0 && (size_t)tail < size - _len)
         _len += (size_t)tail;
   }

   cmd->replier(cmd, reply, _len);
   if (!lent)
      free(reply);
   return true;
}
#endif

/* GET_CONFIG_PARAM <param name>
 *
 * The option that goes by this name, which GET_OPTION also reports;
 * "unsupported" for one this build does not have, as it always was.
 * Booleans are true and false here, the words this interface has always
 * answered, where GET_OPTION says on and off. */
bool command_get_config_param(command_t *cmd, const char* arg)
{
   char   value[PATH_MAX_LENGTH];
   char   reply[PATH_MAX_LENGTH + NAME_MAX_LENGTH];
   size_t _len;
   const struct cmd_option_map *o;

   while (arg && *arg == ' ')
      arg++;
   if (!arg)
      arg = "";
   if ((o = command_option_find(arg, true)))
      command_option_read(o, value, sizeof(value), "true", "false");
   else
      strlcpy(value, "unsupported", sizeof(value));

   _len = (size_t)snprintf(reply, sizeof(reply), "GET_CONFIG_PARAM %s %s",
         arg, value);
   cmd->replier(cmd, reply, _len);
   return true;
}


/* LIST_CORES [content path]
 *
 * The installed cores, one per line: display name, a tab, the path
 * LOAD_CONTENT takes. With a content path, only the cores that support
 * it - the candidates LOAD_CONTENT names when it is handed content and
 * no core to load it with. Filtering sorts the shared list, as the
 * menu does, so the unfiltered order can change afterwards. */
bool command_list_cores(command_t *cmd, const char *arg)
{
   core_info_list_t  *list  = NULL;
   const core_info_t *infos = NULL;
   size_t             count = 0;
   size_t i, len = 0;
   char  *reply;
   bool   lent;

   while (arg && *arg == ' ')
      arg++;

   if (!(reply = command_reply_alloc(cmd, COMMAND_LIST_REPLY_MAX + 64,
               &lent)))
   {
      command_reply_error(cmd, "LIST_CORES", "out of memory");
      return false;
   }
   reply[0] = '\0';
   if (core_info_get_list(&list) && list)
   {
      if (arg && *arg)
         core_info_list_get_supported_cores(list, arg, &infos, &count);
      else
      {
         infos = list->list;
         count = list->count;
      }
      for (i = 0; i < count; i++)
      {
         const core_info_t *ci = &infos[i];
         int n;
         if (!ci->path)
            continue;
         n = snprintf(reply + len, COMMAND_LIST_REPLY_MAX - len, "%s\t%s\n",
               ci->display_name ? ci->display_name : "", ci->path);
         if (n < 0 || (size_t)n >= COMMAND_LIST_REPLY_MAX - len)
         {
            len += (size_t)snprintf(reply + len, 64, "MORE\n");
            break;
         }
         len += (size_t)n;
      }
   }
   if (!len)
      len = strlcpy(reply, "LIST_CORES none\n", COMMAND_LIST_REPLY_MAX);
   cmd->replier(cmd, reply, len);
   if (!lent)
      free(reply);
   return true;
}

/* LIST_PLAYLISTS and GET_PLAYLIST read files, which may be slow, so
 * they answer from a task: the text is made on the task thread and sent
 * from the callback. */
struct command_query
{
   command_deferred_t deferred;
   size_t     first;           /* GET_PLAYLIST: first entry */
   /* GET_PLAYLIST: only the entries whose label holds this, if any */
   char       search[NAME_MAX_LENGTH];
   /* the history and the favourites, which are playlists kept beside
    * the configuration rather than in the playlist directory */
   char       history[PATH_MAX_LENGTH];
   char       favorites[PATH_MAX_LENGTH];
   char      *reply;           /* made by the handler */
   size_t     reply_len;
   char       dir[PATH_MAX_LENGTH];
   char       name[NAME_MAX_LENGTH];
   bool       list_playlists;
   /* the reply reports a failure: no such playlist */
   bool       error;
   /* the playlist format settings, taken on the main thread */
   bool       old_format;
   bool       compress;
   bool       fuzzy_archive_match;
   bool       portable_paths;
   char       content_dir[DIR_MAX_LENGTH];
};

static void command_query_append(struct command_query *q, size_t *cap,
      const char *s)
{
   size_t n = strlen(s);
   if (!q->reply || q->reply_len + n + 1 > *cap)
      return;
   memcpy(q->reply + q->reply_len, s, n + 1);
   q->reply_len += n;
}

/* One LIST_PLAYLISTS row, written into the reply where it lies, or the
 * MORE that says the reply is full; false when it was that. */
static bool command_query_list_row(struct command_query *q, size_t *cap,
      const char *base)
{
   size_t n = strlen(base);
   if (!q->reply)
      return false;
   /* room kept for the MORE */
   if (q->reply_len + n + 1 + 6 > *cap)
   {
      command_query_append(q, cap, "MORE\n");
      return false;
   }
   memcpy(q->reply + q->reply_len, base, n);
   q->reply_len             += n;
   q->reply[q->reply_len++]  = '\n';
   q->reply[q->reply_len]    = '\0';
   return true;
}

static void command_query_handler(retro_task_t *task)
{
   struct command_query *q = (struct command_query*)task->state;
   size_t cap              = COMMAND_LIST_REPLY_MAX;

   if ((q->reply = (char*)malloc(cap + 1)))
      q->reply[0] = '\0';

   if (q->list_playlists)
   {
      /* the names go from the directory straight into the reply, as
       * dir_list would list them: files, not hidden, ending in .lpl */
      struct RDIR *dir   = retro_opendir_include_hidden(q->dir, false);
      const char  *own[2];
      bool         seen[2];
      size_t       i;
      bool         cut   = false;
      own[0]  = *q->history   ? path_basename(q->history)   : NULL;
      own[1]  = *q->favorites ? path_basename(q->favorites) : NULL;
      seen[0] = seen[1] = false;
      if (dir && !retro_dirent_error(dir))
      {
         while (!cut && retro_readdir(dir))
         {
            const char *name = retro_dirent_get_name(dir);
            if (     !name || name[0] == '.' || name[0] == '$'
                  || retro_dirent_is_dir(dir, NULL)
                  || !string_is_equal_noncase(path_get_extension(name),
                     "lpl"))
               continue;
            for (i = 0; i < 2; i++)
               if (own[i] && string_is_equal(name, own[i]))
                  seen[i] = true;
            cut = !command_query_list_row(q, &cap, name);
         }
      }
      if (dir)
         retro_closedir(dir);
      /* then the history and the favourites, by their file names: a
       * playlist directory holding a file of the same name has listed
       * it already, and GET_PLAYLIST would read that one */
      for (i = 0; i < 2 && !cut; i++)
         if (own[i] && !seen[i] && path_is_valid(i ? q->favorites
                  : q->history))
            cut = !command_query_list_row(q, &cap, own[i]);
      if (!q->reply_len)
         command_query_append(q, &cap, "LIST_PLAYLISTS none\n");
   }
   else
   {
      /* the config holds two paths: on the heap, as this runs on a task
       * thread when the queue is threaded */
      playlist_config_t *config = (playlist_config_t*)calloc(1,
            sizeof(*config));
      playlist_t *pl            = NULL;

      if (config)
      {
         fill_pathname_join_special(config->path, q->dir, q->name,
               sizeof(config->path));
         if (!string_ends_with_size(config->path, ".lpl",
                  strlen(config->path), 4))
            strlcat(config->path, ".lpl", sizeof(config->path));
         /* not among the playlists: the history or the favourites, by
          * the name LIST_PLAYLISTS gave */
         if (!path_is_valid(config->path))
         {
            const char *base = path_basename(config->path);
            if (     *q->history
                  && string_is_equal(base, path_basename(q->history)))
               strlcpy(config->path, q->history, sizeof(config->path));
            else if (*q->favorites
                  && string_is_equal(base, path_basename(q->favorites)))
               strlcpy(config->path, q->favorites, sizeof(config->path));
         }
         config->capacity            = COLLECTION_SIZE;
         config->old_format          = q->old_format;
         config->compress            = q->compress;
         config->fuzzy_archive_match = q->fuzzy_archive_match;
         playlist_config_set_base_content_directory(config,
               q->portable_paths ? q->content_dir : NULL);
      }

      if (     !config || !path_is_valid(config->path)
            || !(pl = playlist_init(config)))
      {
         q->error = true;
         command_query_append(q, &cap, "GET_PLAYLIST ERROR no such playlist\n");
      }
      else
      {
         size_t i, n = playlist_size(pl);
         size_t rows = 0;
         for (i = q->first; q->reply && i < n; i++)
         {
            const struct playlist_entry *e = NULL;
            char   more[32];
            size_t room = cap - q->reply_len;
            int    len;
            /* a page is the rows given, not the entries passed: a
             * search reads on past what it does not match */
            if (rows >= COMMAND_PLAYLIST_PAGE)
            {
               snprintf(more, sizeof(more), "MORE %u\n", (unsigned)i);
               command_query_append(q, &cap, more);
               break;
            }
            playlist_get_index(pl, i, &e);
            if (!e)
               continue;
            if (*q->search)
            {
               /* an entry with no label goes by its file's name, as
                * the menu shows it */
               const char *label = (e->label && *e->label) ? e->label
                  : e->path ? path_basename(e->path) : "";
               if (!compat_strcasestr(label, q->search))
                  continue;
            }
            /* the row goes straight into the reply, room kept for the
             * MORE that says where to go on from */
            len = room > 16 ? snprintf(q->reply + q->reply_len, room - 16,
                  "%u\t%s\t%s\t%s\n", (unsigned)i,
                  e->label     ? e->label     : "",
                  e->path      ? e->path      : "",
                  e->core_path ? e->core_path : "") : -1;
            if (len < 0 || (size_t)len >= room - 16)
            {
               q->reply[q->reply_len] = '\0';
               snprintf(more, sizeof(more), "MORE %u\n", (unsigned)i);
               command_query_append(q, &cap, more);
               break;
            }
            q->reply_len += (size_t)len;
            rows++;
         }
         if (!q->reply_len)
            command_query_append(q, &cap, "GET_PLAYLIST empty\n");
         playlist_free(pl);
      }
      free(config);
   }
   task_set_progress(task, 100);
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

static void command_query_callback(retro_task_t *task, void *task_data,
      void *user_data, const char *error)
{
   struct command_query *q = (struct command_query*)task->state;
   if (q)
      command_deferred_send(&q->deferred, q->reply, q->reply_len, q->error);
}

static void command_query_cleanup(retro_task_t *task)
{
   struct command_query *q = (struct command_query*)task->state;
   if (!q)
      return;
   free(q->reply);
   free(q->deferred.dest);
   free(q);
   task->state = NULL;
}

static bool command_query_push(command_t *cmd, bool list_playlists,
      const char *arg)
{
   settings_t           *settings = config_get_ptr();
   struct command_query *q;
   retro_task_t         *task;

   if (!(q = (struct command_query*)calloc(1, sizeof(*q))))
      return false;
   q->list_playlists = list_playlists;
   strlcpy(q->dir, settings->paths.directory_playlist, sizeof(q->dir));
   q->old_format          = settings->bools.playlist_use_old_format;
   q->compress            = settings->bools.playlist_compression;
   q->fuzzy_archive_match = settings->bools.playlist_fuzzy_archive_match;
   q->portable_paths      = settings->bools.playlist_portable_paths;
   strlcpy(q->content_dir, settings->paths.directory_menu_content,
         sizeof(q->content_dir));
   strlcpy(q->history, settings->paths.path_content_history,
         sizeof(q->history));
   strlcpy(q->favorites, settings->paths.path_content_favorites,
         sizeof(q->favorites));
   if (!list_playlists)
   {
      /* "<name> [first]": the name may hold spaces, so a last word that
       * is a number and nothing else is the first entry wanted. It has
       * to be the whole word: a playlist whose name ends in one, as
       * "Atari - 2600" and "Sony - PlayStation 2" do, was read as a
       * name without it and an entry to start at. */
      const char *sp;
      char       *bar;
      while (*arg == ' ')
         arg++;
      strlcpy(q->name, arg, sizeof(q->name));
      /* "|<search>" ends the line, as LOAD_CONTENT's "|" parts its own:
       * no playlist is named with one, and the text may hold spaces */
      if ((bar = strchr(q->name, '|')))
      {
         const char *text = bar + 1;
         while (*text == ' ')
            text++;
         strlcpy(q->search, text, sizeof(q->search));
         string_trim_whitespace_right(q->search);
         *bar = '\0';
         string_trim_whitespace_right(q->name);
      }
      if ((sp = strrchr(q->name, ' ')) && sp[1] >= '0' && sp[1] <= '9')
      {
         char         *end   = NULL;
         unsigned long first = strtoul(sp + 1, &end, 10);
         /* the whole word, or it belongs to the name */
         if (end && !*end)
         {
            q->first              = (size_t)first;
            q->name[sp - q->name] = '\0';
         }
      }
      if (!*q->name || strchr(q->name, '/') || strchr(q->name, '\\'))
      {
         command_reply_error(cmd, "GET_PLAYLIST",
               "a playlist name, as LIST_PLAYLISTS gives");
         free(q);
         return false;
      }
   }
   if (!(task = task_init()))
   {
      free(q);
      return false;
   }
   command_deferred_take(&q->deferred, cmd);
   task->state    = q;
   task->handler  = command_query_handler;
   task->callback = command_query_callback;
   task->cleanup  = command_query_cleanup;
   task->flags   |= RETRO_TASK_FLG_MUTE;
   task_queue_push(task);
   return true;
}

/* LIST_PLAYLISTS: the playlist files, one per line, as GET_PLAYLIST
 * takes them, the history and the favourites after them. */
bool command_list_playlists(command_t *cmd, const char *arg)
{
   return command_query_push(cmd, true, arg);
}

/* GET_PLAYLIST <playlist> [first][|<search>]: a playlist's entries, one
 * per line: index, label, content path, core path, tab separated;
 * COMMAND_PLAYLIST_PAGE at a time, "MORE <next>" when there are more.
 * With a search, only the entries whose label holds it, in any case;
 * first is still the entry the reading starts at. */
bool command_get_playlist(command_t *cmd, const char *arg)
{
   return command_query_push(cmd, false, arg);
}

/* One HELP line: name, argument, description, and what it does to
 * RetroArch, appended to @s at *@len; false when it would not fit. */
static bool command_help_line(char *s, size_t size, size_t *len,
      const char *name, const char *arg_desc, const char *desc,
      unsigned flags)
{
   int n = snprintf(s + *len, size - *len, "%s%s%s\t%s%s\n",
         name,
         arg_desc ? " " : "", arg_desc ? arg_desc : "",
         desc ? desc : "",
           (flags & CMD_INFO_READ_ONLY)   ? " [read-only]"
         : (flags & CMD_INFO_DESTRUCTIVE) ? " [destructive]"
         : "");
   if (n < 0 || (size_t)n >= size - *len)
      return false;
   *len += (size_t)n;
   return true;
}

/* HELP [command]
 *
 * With no argument, every command, one per line: the name, its
 * argument, a tab, what it does, and [read-only] or [destructive].
 * Hotkey commands take no argument and press the hotkey for one
 * frame. With a command name, that command's line alone. */
bool command_help(command_t *cmd, const char* arg)
{
   size_t   i;
   size_t   _len  = 0;
   size_t   size  = 256
      + (ARRAY_SIZE(map) + ARRAY_SIZE(action_map)) * 160;
   bool     found = false;
   char    *reply;

   while (arg && *arg == ' ')
      arg++;
   if (!(reply = (char*)malloc(size)))
      return false;
   reply[0] = '\0';

   for (i = 0; i < ARRAY_SIZE(action_map); i++)
   {
      bool noarg = string_is_equal(action_map[i].arg_desc, "No argument");
      if (arg && *arg && !string_is_equal(arg, action_map[i].str))
         continue;
      found = true;
      if (!command_help_line(reply, size, &_len, action_map[i].str,
               noarg ? NULL : action_map[i].arg_desc,
               action_map[i].desc, action_map[i].flags))
         break;
   }
   for (i = 0; i < ARRAY_SIZE(map); i++)
   {
      size_t j;
      /* RESET is an action too, whose line says it */
      for (j = 0; j < ARRAY_SIZE(action_map); j++)
         if (string_is_equal(map[i].str, action_map[j].str))
            break;
      if (j < ARRAY_SIZE(action_map))
         continue;
      if (arg && *arg && !string_is_equal(arg, map[i].str))
         continue;
      found = true;
      if (!command_help_line(reply, size, &_len, map[i].str, NULL,
               map[i].desc, map[i].flags))
         break;
   }
   if (!found)
      _len = (size_t)snprintf(reply, size, "HELP ERROR unknown command %s\n",
            arg);

   cmd->replier(cmd, reply, _len);
   free(reply);
   return found;
}

bool command_version(command_t *cmd, const char* arg)
{
   char reply[256];
   size_t  _len  = strlcpy(reply, PACKAGE_VERSION, sizeof(reply));
   reply[  _len] = '\n';
   reply[++_len] = '\0';
   cmd->replier(cmd, reply, _len);
   return true;
}

/* Whether @path is a core that can be loaded, answered to @cmd with
 * why when it is not.
 *
 * Asked before anything is torn down for it: a path that exists and is
 * not a core - a stale library, something renamed - would otherwise
 * unload the running core and then fail, costing the game that was
 * running. libretro_get_system_info() is the probe core scanning
 * already uses. A built-in core is not a file on disk and has nothing
 * to probe. */
static bool command_core_at(command_t *cmd, const char *name,
      const char *path)
{
   struct retro_system_info info;

   if (string_ends_with_size(path, "builtin",
            strlen(path), STRLEN_CONST("builtin")))
      return true;
   if (!path_is_valid(path))
   {
      command_reply_error(cmd, name, "no core at %s", path);
      return false;
   }
   if (!libretro_get_system_info(path, &info, NULL))
   {
#ifdef HAVE_CORE_LOAD_CHECK
      /* A core its check holds back: the load after this parks it */
      if (core_load_check_refused(path))
         return true;
#endif
      command_reply_error(cmd, name, "%s is not a libretro core", path);
      return false;
   }
   return true;
}

/* LOAD_CORE <core path>
 *
 * Mirrors selecting a core in the menu's core list / file browser,
 * action_ok_load_core() -> generic_action_ok()'s ACTION_OK_LOAD_CORE
 * branch, with the same task_push_load_new_core() call. */
bool command_load_core(command_t *cmd, const char* arg)
{
   content_ctx_info_t content_info = {0};
   char path[PATH_MAX_LENGTH];

   while (arg && *arg == ' ')
      arg++;
   if (!arg || !*arg)
   {
      command_reply_error(cmd, "LOAD_CORE", "a core path");
      return false;
   }
#if TARGET_OS_IPHONE
   fill_pathname_expand_special(path, arg, sizeof(path));
#else
   strlcpy(path, arg, sizeof(path));
#endif
   /* unless a file is named with them */
   if (!path_is_valid(path))
      path[command_path_unblanked(path)] = '\0';
#ifdef HAVE_CORE_LOAD_CHECK
   if (task_content_warning_waits(path))
   {
      command_reply_error(cmd, "LOAD_CORE", "could not load %s", path);
      return false;
   }
#endif
   if (!command_core_at(cmd, "LOAD_CORE", path))
      return false;
   if (!task_push_load_new_core(path, NULL,
            &content_info, CORE_TYPE_PLAIN, NULL, NULL))
   {
#ifdef HAVE_CORE_LOAD_CHECK
      if (task_content_park_core_load(path))
         return true;
#endif
      command_reply_error(cmd, "LOAD_CORE", "could not load %s", path);
      return false;
   }
   return true;
}

/* START_CORE
 *
 * Mirrors the Main Menu "Start Core" entry, action_ok_start_core():
 * clears the content path and starts the currently loaded core without
 * content.  The list_cache() call that entry makes first is menu
 * animation bookkeeping and has no equivalent here. */
bool command_start_core(command_t *cmd, const char* arg)
{
   content_ctx_info_t content_info = {0};

#ifdef HAVE_CORE_LOAD_CHECK
   if (task_content_warning_waits(path_get(RARCH_PATH_CORE)))
   {
      command_reply_error(cmd, "START_CORE", "could not start %s",
            path_get(RARCH_PATH_CORE));
      return false;
   }
#endif

   if (!task_push_start_current_core(&content_info))
      return false;
   return command_content_reply(cmd, "START_CORE", false, false, false);
}

/* LOAD_CONTENT <core path>|<content path>
 *
 * The separator is '|' rather than a space because both operands are
 * filesystem paths and may legitimately contain spaces.  Routed through
 * the companion UI entry point so that the command interface takes the
 * same content load path as any other frontend-external requester,
 * rather than duplicating the menu-only variant.
 *
 * Both paths are resolved and checked before that load is pushed: the
 * task unloads the running core first and only then finds out that a
 * path is unusable, so a typo would otherwise cost the caller the game
 * it was playing. */
bool command_load_content(command_t *cmd, const char* arg)
{
   char core_path[PATH_MAX_LENGTH];
#if TARGET_OS_IPHONE
   char expanded[PATH_MAX_LENGTH];
#endif
   content_ctx_info_t content_info = {0};
   const char *content_path        = NULL;
   const char *sep                 = NULL;
   const char *last;
   char       *trimmed             = NULL;
   size_t _len                     = 0;
   bool pause                      = false;
   bool ret                        = false;

   if (!arg || !*arg || !(sep = strchr(arg, '|')))
   {
      command_reply_error(cmd, "LOAD_CONTENT",
            "a core path, '|' and a content path");
      return false;
   }

   _len = (size_t)(sep - arg);
   if (_len >= sizeof(core_path))
   {
      command_reply_error(cmd, "LOAD_CONTENT", "core path is too long");
      return false;
   }
   if (!*(sep + 1))
   {
      command_reply_error(cmd, "LOAD_CONTENT", "no content path after '|'");
      return false;
   }

   memcpy(core_path, arg, _len);
   core_path[_len] = '\0';

   /* "|on" or "|off" after the content path: whether to pause once it
    * has loaded. Anything else after a "|" is the path's own. */
   content_path    = sep + 1;
   if ((last = strrchr(content_path, '|')))
   {
      size_t word  = command_path_unblanked(last + 1);
      bool on      = word == 2 && !memcmp(last + 1, "on", 2);
      if (on || (word == 3 && !memcmp(last + 1, "off", 3)))
      {
         _len  = (size_t)(last - content_path);
         pause = on;
         if (!(trimmed = (char*)malloc(_len + 1)))
            return false;
         memcpy(trimmed, content_path, _len);
         trimmed[_len] = '\0';
         content_path  = trimmed;
      }
   }
   /* Blanks ending the line are not the content's name, unless a file
    * is named so. */
   _len = command_path_unblanked(content_path);
   if (content_path[_len] && !playlist_content_path_is_valid(content_path))
   {
      if (!trimmed)
      {
         if (!(trimmed = (char*)malloc(_len + 1)))
            return false;
         memcpy(trimmed, content_path, _len);
         content_path = trimmed;
      }
      trimmed[_len] = '\0';
   }
#if TARGET_OS_IPHONE
   fill_pathname_expand_special(expanded, content_path, sizeof(expanded));
   content_path    = expanded;
#endif

   /* Content inside an archive is named as one path, which
    * path_is_valid() would reject */
   if (!playlist_content_path_is_valid(content_path))
   {
      command_reply_error(cmd, "LOAD_CONTENT", "no content at %s",
            content_path);
      goto end;
   }

#ifdef HAVE_CORE_LOAD_CHECK
   /* Before the core's probe, which would put it through the load
    * check while the Security Warning waits */
   if (task_content_warning_waits(content_path))
   {
      command_reply_error(cmd, "LOAD_CONTENT", "could not load %s",
            content_path);
      goto end;
   }
#endif

   /* A playlist entry with no core of its own carries DETECT, so take
    * that, and nothing at all, as a request for a core that supports
    * the content.  The menu asks the user to pick one where the
    * playlist's default core does not settle it; nobody is here to
    * answer that, so an ambiguous one says so and leaves the choice;
    * LIST_CORES, given the same content path, lists the candidates. */
   if (!*core_path || string_is_equal(core_path, FILE_PATH_DETECT))
   {
      core_info_list_t *core_info_list = NULL;
      const core_info_t *supported     = NULL;
      size_t count                     = 0;

      if (core_info_get_list(&core_info_list))
         core_info_list_get_supported_cores(core_info_list, content_path,
               &supported, &count);

      if (count == 0)
      {
         command_reply_error(cmd, "LOAD_CONTENT",
               "no installed core supports %s", content_path);
         goto end;
      }
      if (count > 1)
      {
         command_reply_error(cmd, "LOAD_CONTENT",
               "%u cores support %s, name one of them; LIST_CORES with "
               "that content path lists them", (unsigned)count,
               content_path);
         goto end;
      }

      /* An entry whose core file is gone keeps its info and loses its
       * path; it supports the content and cannot be loaded. */
      if (!supported[0].path)
      {
         command_reply_error(cmd, "LOAD_CONTENT",
               "the only core that supports %s is not installed",
               content_path);
         goto end;
      }
      strlcpy(core_path, supported[0].path, sizeof(core_path));
   }
   else if (!command_core_at(cmd, "LOAD_CONTENT", core_path))
      goto end;

   if (!task_push_load_content_with_new_core_from_companion_ui(
         core_path, content_path, NULL, NULL, NULL, &content_info, NULL, NULL))
   {
      command_reply_error(cmd, "LOAD_CONTENT", "could not load %s with %s",
            content_path, core_path);
      goto end;
   }
   ret = command_content_reply(cmd, "LOAD_CONTENT", false, false, pause);
end:
   free(trimmed);
   return ret;
}

/* CLOSE_CONTENT
 *
 * On HAVE_MENU builds this is CMD_EVENT_CLOSE_CONTENT, the same event the
 * Quick Menu "Close Content" entry issues.
 *
 * On builds without a menu, CMD_EVENT_CLOSE_CONTENT is defined as
 * CMD_EVENT_QUIT -- reasonable for a hotkey on a frontend that has
 * nowhere to return to, but wrong here: a command interface consumer
 * asking to close content is not asking to terminate the process, and
 * has no way to discover that the two are the same on this build.  Use
 * CMD_EVENT_UNLOAD_CORE instead, which unloads the core and starts the
 * dummy core.  That is as close to "content closed" as a menuless build
 * gets, and it leaves the process alive to accept further commands.
 *
 * This was previously a map[] entry driving RARCH_CLOSE_CONTENT_KEY,
 * which is not what the menu entry does either: the hotkey path in
 * runloop_iterate() also applies the 'confirm_close' double press timer,
 * and nothing external can produce the second press inside the window,
 * so with that setting enabled the command was silently swallowed.  The
 * menu entry's confirmation is a dialog rather than a timer and is
 * equally unreachable over the command interface, so neither form of
 * confirmation applies on this path. */
bool command_close_content(command_t *cmd, const char* arg)
{
#ifdef HAVE_MENU
   /* this quits instead, and there is no unload to wait for */
   if (should_quit_on_close())
      return command_event(CMD_EVENT_CLOSE_CONTENT, NULL);
   /* the menu unloads the core on a later frame */
   if (!command_event(CMD_EVENT_CLOSE_CONTENT, NULL))
      return false;
   return command_content_reply(cmd, "CLOSE_CONTENT", true, true, false);
#else
   if (!command_event(CMD_EVENT_UNLOAD_CORE, NULL))
      return false;
   return command_content_reply(cmd, "CLOSE_CONTENT", false, true, false);
#endif
}

/* UNLOAD_CORE
 *
 * CMD_EVENT_UNLOAD_CORE releases the core and starts the dummy core, and
 * is not menu dependent.  The Main Menu "Unload Core" entry issues the
 * same event and then clears the last core path; that clear is a
 * frontend path operation rather than a menu one, so it belongs here
 * too.  Only the entry refresh afterwards is menu state. */
bool command_unload_core(command_t *cmd, const char* arg)
{
   if (!command_event(CMD_EVENT_UNLOAD_CORE, NULL))
      return false;

   command_content_reply(cmd, "UNLOAD_CORE", false, true, false);
   path_clear(RARCH_PATH_CORE_LAST);

#ifdef HAVE_MENU
   {
      struct menu_state *menu_st = menu_state_get_ptr();
      if (menu_st)
         menu_st->flags |=  MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                         |  MENU_ST_FLAG_PREVENT_POPULATE;
   }
#endif

   return true;
}

/* VIDEO_REINIT / AUDIO_REINIT / DRIVERS_REINIT
 *
 * Driver reinit, split by scope.  None has a menu equivalent; they exist
 * so that a driver teardown and rebuild can be triggered on its own,
 * rather than only as a side effect of loading content.
 *
 * CMD_EVENT_REINIT takes an optional driver mask through its data
 * pointer and falls back to DRIVERS_CMD_ALL when passed NULL, so
 * VIDEO_REINIT passes DRIVER_VIDEO_MASK explicitly rather than relying on
 * the default -- otherwise it would tear down audio, input, MIDI and the
 * rest as well, and would not be a video reinit at all.  A video-only
 * mask through video_driver_reinit() is what the CRT switch path already
 * does.  DRIVERS_REINIT keeps the all-drivers behaviour under a name that
 * says so. */
bool command_video_reinit(command_t *cmd, const char* arg)
{
   int flags = DRIVER_VIDEO_MASK;
   command_event(CMD_EVENT_REINIT, &flags);
   return true;
}

bool command_audio_reinit(command_t *cmd, const char* arg)
{
   return command_event(CMD_EVENT_AUDIO_REINIT, NULL);
}

bool command_drivers_reinit(command_t *cmd, const char* arg)
{
   command_event(CMD_EVENT_REINIT, NULL);
   return true;
}

/* A core with no memory map still hands over its RAM as blocks, once a
 * game is loaded: system RAM from address 0 and save RAM straight after
 * it, as the achievements lay them out when they know no console - for
 * the SNES, the addresses RetroAchievements' notes give. Fills @blocks
 * (data, start, size) for the system and the save block, a NULL data
 * where the core has none; false where it has neither. */
static bool command_memory_core_blocks(struct command_ram_block blocks[2])
{
   runloop_state_t        *runloop_st = runloop_state_get_ptr();
   retro_ctx_memory_info_t info;
   memset(blocks, 0, 2 * sizeof(*blocks));
   if (     !(runloop_st->current_core.flags & RETRO_CORE_FLAG_GAME_LOADED)
         || !runloop_st->current_core.retro_get_memory_data
         || !runloop_st->current_core.retro_get_memory_size)
      return false;
   info.id = RETRO_MEMORY_SYSTEM_RAM;
   core_get_memory(&info);
   if (info.data && info.size)
   {
      blocks[0].data = (uint8_t*)info.data;
      blocks[0].size = info.size;
   }
   info.id = RETRO_MEMORY_SAVE_RAM;
   core_get_memory(&info);
   if (info.data && info.size)
   {
      blocks[1].data  = (uint8_t*)info.data;
      blocks[1].start = blocks[0].size;
      blocks[1].size  = info.size;
   }
   return blocks[0].data || blocks[1].data;
}

static uint8_t *command_memory_get_pointer(struct command_mem *m,
      unsigned address, unsigned int* max_bytes,
      int for_write, char *s, size_t len)
{
   const rarch_system_info_t *sys_info = m->sys;
   if (!sys_info || sys_info->mmaps.num_descriptors == 0)
   {
      const struct command_ram_block *blocks = m->blocks;
      unsigned                        n;
      if (!m->asked)
      {
         m->any   = command_memory_core_blocks(m->blocks);
         m->asked = true;
      }
      for (n = 0; n < 2; n++)
         if (     blocks[n].data && address >= blocks[n].start
               && address < blocks[n].start + blocks[n].size)
         {
            *max_bytes = (unsigned int)(blocks[n].start + blocks[n].size
                  - address);
            m->start   = blocks[n].start;
            m->space   = "core";
            return blocks[n].data + (address - blocks[n].start);
         }
      if (m->any)
         strlcpy_lit(s, " -1 no descriptor for address\n", len);
      else
         strlcpy_lit(s, " -1 no memory map defined\n", len);
   }
   else
   {
      size_t offset;
      const struct retro_memory_descriptor* desc = memdesc_find(
            sys_info->mmaps.descriptors, sys_info->mmaps.num_descriptors,
            address, &offset);
      if (!desc)
         strlcpy_lit(s, " -1 no descriptor for address\n", len);
      else if (!desc->ptr)
         strlcpy_lit(s, " -1 no data for descriptor\n", len);
      else if (for_write && (desc->flags & RETRO_MEMDESC_CONST))
         strlcpy_lit(s, " -1 descriptor data is readonly\n", len);
      else
      {
         *max_bytes = (unsigned int)(desc->len - offset);
         m->start   = desc->start;
         m->space   = desc->addrspace ? desc->addrspace : "";
         return (uint8_t*)desc->ptr + desc->offset + offset;
      }
   }

   *max_bytes = 0;
   return NULL;
}

/* @v in lowercase hexadecimal, whatever the width of size_t */
static void command_hex(char *s, size_t v)
{
   char   tmp[24];
   size_t n = 0;
   do
   {
      tmp[n++] = "0123456789abcdef"[v & 15];
      v      >>= 4;
   } while (v);
   while (n)
      *s++ = tmp[--n];
   *s = '\0';
}

/* GET_MEMORY_MAP
 *
 * The running core's memory map, one region per line, tab separated:
 * the first system address READ_CORE_MEMORY takes in it, its length,
 * its select and disconnect masks (all hexadecimal), what it holds
 * (system, save, video or other), rw, ro, or none when nothing backs
 * it, its byte order, and its address space name. The masks are cut to
 * the 32 bits an address a command takes can have.
 *
 * A ninth field follows on a region a client should not trust as it is
 * listed: one the frontend could not prepare - "malformed: ..." - or
 * one whose first or last address an earlier region answers for -
 * "hidden: 80000000 reads region 0" - which a mirror with too few bits
 * in its select does to every region above it. */
static const char *command_memory_map_problem(
      const rarch_memory_map_t *mmap, unsigned i, char *s, size_t len)
{
   const struct retro_memory_descriptor *d = &mmap->descriptors[i];
   size_t at[2];
   unsigned k;

   /* A map the frontend could not prepare is no problem by itself: a
    * region is marked only where its own addresses do not read from
    * it. */
   if (!d->len)
      return "malformed: no length";
   /* the last address is start + len - 1 only where no bit between is
    * left out */
   at[0] = d->start;
   at[1] = d->disconnect ? d->start : d->start + d->len - 1;
   for (k = 0; k < 2; k++)
   {
      size_t off = 0;
      const struct retro_memory_descriptor *f;
      char a[24], b[24];
      if ((at[k] >> 16) >> 16)
         continue;
      f = memdesc_find(mmap->descriptors, mmap->num_descriptors,
            at[k], &off);
      if (f == d && off == at[k] - d->start)
         continue;
      command_hex(a, at[k]);
      if (f && f != d)
      {
         command_hex(b, f->start);
         snprintf(s, len, "hidden: %s reads region %s", a, b);
      }
      else
         snprintf(s, len, "malformed: %s does not read from it", a);
      return s;
   }
   return NULL;
}

bool command_get_memory_map(command_t *cmd, const char *arg)
{
   unsigned i;
   size_t _len                     = 0;
   char *reply;
   bool lent;
   runloop_state_t *runloop_st     = runloop_state_get_ptr();
   const rarch_memory_map_t *mmap  = runloop_st ? &runloop_st->system.mmaps
                                                : NULL;

   if (!(reply = command_reply_alloc(cmd, COMMAND_LIST_REPLY_MAX + 1,
               &lent)))
   {
      command_reply_error(cmd, "GET_MEMORY_MAP", "out of memory");
      return false;
   }
   /* no map: the RAM the core hands over, where READ_CORE_MEMORY reads
    * it, in an address space named core */
   if (!mmap || !mmap->num_descriptors)
   {
      struct command_ram_block blocks[2];
      command_memory_core_blocks(blocks);
      for (i = 0; i < 2; i++)
      {
         char s_start[24], s_len[24];
         if (!blocks[i].data)
            continue;
         command_hex(s_start, blocks[i].start);
         command_hex(s_len,   blocks[i].size);
         _len += (size_t)snprintf(reply + _len,
               COMMAND_LIST_REPLY_MAX + 1 - _len,
               "%s\t%s\t0\t0\t%s\trw\tlittle\tcore\n", s_start, s_len,
               i ? "save" : "system");
      }
      if (!_len)
      {
         if (!lent)
            free(reply);
         command_reply_error(cmd, "GET_MEMORY_MAP",
               "the running core has no memory map, and hands over no RAM");
         return false;
      }
      cmd->replier(cmd, reply, _len);
      if (!lent)
         free(reply);
      return true;
   }

   for (i = 0; i < mmap->num_descriptors; i++)
   {
      const struct retro_memory_descriptor *d = &mmap->descriptors[i];
      const char *kind   = (d->flags & RETRO_MEMDESC_SYSTEM_RAM) ? "system"
                         : (d->flags & RETRO_MEMDESC_SAVE_RAM)   ? "save"
                         : (d->flags & RETRO_MEMDESC_VIDEO_RAM)  ? "video"
                         : "other";
      const char *access = !d->ptr ? "none"
                         : (d->flags & RETRO_MEMDESC_CONST) ? "ro" : "rw";
      char start[24], len[24], sel[24], disc[24], why[80];
      const char *problem = command_memory_map_problem(mmap, i, why,
            sizeof(why));
      int n;
      command_hex(start,      d->start);
      command_hex(len,        d->len);
      command_hex(sel,        d->select     & 0xFFFFFFFFUL);
      command_hex(disc,       d->disconnect & 0xFFFFFFFFUL);
      n = snprintf(reply + _len, COMMAND_LIST_REPLY_MAX + 1 - _len,
            "%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s%s%s\n",
            start, len, sel, disc, kind, access,
            (d->flags & RETRO_MEMDESC_BIGENDIAN) ? "big" : "little",
            d->addrspace ? d->addrspace : "",
            problem ? "\t" : "", problem ? problem : "");
      if (n < 0 || (size_t)n >= COMMAND_LIST_REPLY_MAX + 1 - _len)
      {
         if (!lent)
            free(reply);
         command_reply_error(cmd, "GET_MEMORY_MAP",
               "the map did not fit one reply, stopping at region %u", i);
         return false;
      }
      _len += (size_t)n;
   }

   cmd->replier(cmd, reply, _len);
   if (!lent)
      free(reply);
   return true;
}

bool command_get_status(command_t *cmd, const char* arg)
{
   size_t _len;
   /* a status, a system name and a file name */
   char reply[1024];
   uint8_t flags;

   if (!cmd)
      return false;

   if (!cmd->replier)
      return false;

   flags = content_get_flags();

   if (flags & CONTENT_ST_FLAG_IS_INITED)
   {
      /* add some content info */
      core_info_t *core_info      = NULL;
      runloop_state_t *runloop_st = runloop_state_get_ptr();
      const char *basename_path   = NULL;

      if (!runloop_st)
      {
         _len = strlcpy_lit(reply, "GET_STATUS ERROR", sizeof(reply));
         cmd->replier(cmd, reply, _len);
         return false;
      }

      core_info_get_current_core(&core_info);

      _len = 0;
      strlcpy_append(reply, sizeof(reply), &_len, "GET_STATUS ");

      if (runloop_st->flags & RUNLOOP_FLAG_PAUSED)
         strlcpy_append(reply, sizeof(reply), &_len, "PAUSED");
      else
         strlcpy_append(reply, sizeof(reply), &_len, "PLAYING");

      strlcpy_append(reply, sizeof(reply), &_len, " ");

      if (core_info && core_info->system_id)
         strlcpy_append(reply, sizeof(reply), &_len, core_info->system_id);
      else if (runloop_st->system.info.library_name)
         strlcpy_append(reply, sizeof(reply), &_len,
               runloop_st->system.info.library_name);
      else
         strlcpy_append(reply, sizeof(reply), &_len, "UNKNOWN");

      strlcpy_append(reply, sizeof(reply), &_len, ",");

      basename_path = path_get(RARCH_PATH_BASENAME);
      if (basename_path)
      {
         const char *basename = path_basename(basename_path);
         if (basename)
            strlcpy_append(reply, sizeof(reply), &_len, basename);
         else
            strlcpy_append(reply, sizeof(reply), &_len, "UNKNOWN");
      }
      else
         strlcpy_append(reply, sizeof(reply), &_len, "UNKNOWN");

      strlcpy_append(reply, sizeof(reply), &_len, "\n");
   }
   else
      _len = strlcpy_lit(reply, "GET_STATUS CONTENTLESS", sizeof(reply));

   cmd->replier(cmd, reply, _len);
   return true;
}

/* READ_CORE_MEMORY <address> <bytes> [<address> <bytes>]...[|on]
 *
 * Each range a line of its own, in the order asked, so the arrays a
 * step needs - positions, health - are one request rather than one
 * apiece. Where nothing maps a range its line says so, as it always
 * has, and the others still answer; where nothing maps any of them,
 * the first one's line alone is the answer, and an error.
 *
 * With |on, each range that was read is followed by the region its
 * first byte came from - "REGION 7e0000", and "SPACE OAM" where the
 * core names its address space - so a read that a mirror answered in
 * another region's place shows. */
#define COMMAND_READ_RANGES_MAX 16

bool command_read_memory(command_t *cmd, const char *arg)
{
   char* reply                        = NULL;
   char* reply_at                     = NULL;
   const uint8_t* data                = NULL;
   unsigned int addrs[COMMAND_READ_RANGES_MAX];
   unsigned int counts[COMMAND_READ_RANGES_MAX];
   unsigned int nranges               = 0;
   unsigned int total                 = 0;
   unsigned int r;
   unsigned int nbytes                = 0;
   unsigned int alloc_size            = 0;
   unsigned int address               = -1;
   size_t _len                        = 0;
   unsigned int max_bytes             = 0;
   unsigned int failed                = 0;
   bool regions                       = false;
   bool lent;
   struct command_mem mem;

   COMMAND_MEM_INIT(&mem);
   while (arg && *arg)
   {
      char *end       = NULL;
      unsigned long num;
      /* the ranges end on whether to name their regions */
      if (*arg == '|' && nranges)
      {
         if (string_is_equal(arg + 1, "on"))
            regions = true;
         else if (!string_is_equal(arg + 1, "off"))
         {
            command_reply_error(cmd, "READ_CORE_MEMORY",
                  "on or off after the |");
            return false;
         }
         break;
      }
      if (nranges >= COMMAND_READ_RANGES_MAX)
      {
         command_reply_error(cmd, "READ_CORE_MEMORY",
               "at most %u ranges", (unsigned)COMMAND_READ_RANGES_MAX);
         return false;
      }
      if (!command_parse_address(arg, &address, &end) || *end != ' ')
      {
         command_reply_error(cmd, "READ_CORE_MEMORY",
               "a hexadecimal address, a space and a byte count");
         return false;
      }
      num             = strtoul(end + 1, &end, 10);
      nbytes          = num <= COMMAND_READ_NBYTES_MAX ? (unsigned)num : 0;
      if (nbytes == 0 || total + nbytes > COMMAND_READ_NBYTES_MAX)
      {
         command_reply_error(cmd, "READ_CORE_MEMORY", nranges
               ? "byte counts from 1, %u in all"
               : "a byte count from 1 to %u", COMMAND_READ_NBYTES_MAX);
         return false;
      }
      addrs[nranges]  = address;
      counts[nranges] = nbytes;
      nranges++;
      total          += nbytes;
      /* another address and count, or the end of the line */
      for (arg = end; *arg && (unsigned char)*arg <= ' '; arg++)
         ;
   }
   if (!nranges)
   {
      command_reply_error(cmd, "READ_CORE_MEMORY",
            "a hexadecimal address, a space and a byte count");
      return false;
   }

   /* Ensure large enough to return all requested bytes, with the lines
    * that follow a range, or an error message */
   alloc_size = 224 * nranges + total * 3;
   reply      = command_reply_alloc(cmd, alloc_size, &lent);

   if (!reply)
   {
      command_reply_error(cmd, "READ_CORE_MEMORY", "out of memory");
      return false;
   }

   for (r = 0; r < nranges; r++)
   {
      char *line = reply + _len;
      address    = addrs[r];
      nbytes     = counts[r];
      reply_at   = line + snprintf(line, alloc_size - _len - 1,
            "READ_CORE_MEMORY %x", address);

      if ((data = command_memory_get_pointer(
                  &mem, address, &max_bytes,
                  0, reply_at, alloc_size - (size_t)(reply_at - reply))))
      {
         char         why[128];
         char         start[24];
         char        *end   = reply_at;
         unsigned int read  = 0;
         const char  *space = mem.space;
         command_hex(start, mem.start);
         /* on into the region that follows, as a core that splits its RAM
          * maps it; where nothing maps the rest, how much was read */
         while (data)
         {
            unsigned int n = nbytes - read < max_bytes
               ? nbytes - read : max_bytes;
            if (!n)
               break;
            end   = command_hex_bytes(end, data, n);
            read += n;
            if (read >= nbytes)
               break;
            data  = command_memory_get_pointer(&mem, address + read,
                  &max_bytes, 0, why, sizeof(why));
         }
         *end++               = '\n';
         if (read < nbytes)
            end += snprintf(end, alloc_size - (size_t)(end - reply),
                  "TRUNCATED %u\n", read);
         if (regions)
         {
            end += snprintf(end, alloc_size - (size_t)(end - reply),
                  "REGION %s\n", start);
            if (*space)
               end += snprintf(end, alloc_size - (size_t)(end - reply),
                     "SPACE %.63s\n", space);
         }
         _len                 = (size_t)(end - reply);
      }
      else
      {
         /* command_memory_get_pointer() has put the reason in the reply,
          * in the form line clients have always read */
         _len                += strlen(line);
         failed++;
      }
   }
   /* nothing was read: the first range's line alone, as one range's
    * has always been */
   if (failed == nranges)
   {
      const char *eol = (const char*)memchr(reply, '\n', _len);
      if (eol)
         _len          = (size_t)(eol - reply) + 1;
      cmd->error       = true;
   }

   cmd->replier(cmd, reply, _len);
   if (!lent)
      free(reply);
   return !cmd->error;
}

/* DUMP_CORE_MEMORY <address> <bytes> file <name>
 *
 * The bytes raw to <name> in the screenshot directory rather than into
 * a reply, for a block too large to read: up to a megabyte, on into
 * the regions that follow as READ_CORE_MEMORY reads. Answers the
 * address and the file's path, then WROTE and how many bytes the file
 * holds - short of those asked where memory ended. The name is only a
 * name and always ends ".bin", so nothing is written elsewhere; a
 * ".bin" file already there of that name is replaced, whatever wrote
 * it, but a screenshot never is.
 * A command of its own, so that the one that reads writes nothing. */
bool command_dump_memory(command_t *cmd, const char *arg)
{
   static const char name[]  = "DUMP_CORE_MEMORY";
   /* the answer, the file's path in its place in it */
   char           reply[PATH_MAX_LENGTH + 64];
   char          *path;
   char           why[128];
   char           file[COMMAND_DUMP_NAME_MAX + 2];
   const char    *dir        = config_get_ptr()->paths.directory_screenshot;
   char          *end        = NULL;
   unsigned       address    = 0;
   unsigned       max_bytes  = 0;
   unsigned       copied     = 0;
   unsigned long  num        = 0;
   size_t         name_len;
   size_t         _len;
   uint8_t       *buf;
   const uint8_t *data;
   struct command_mem mem;

   if (     !command_parse_address(arg, &address, &end) || *end != ' '
         || !(num = strtoul(end + 1, &end, 10))
         || num > COMMAND_DUMP_NBYTES_MAX
         || strncmp(end, " file ", 6))
   {
      command_reply_error(cmd, name, "a hexadecimal address, a byte count "
            "from 1 to %u, and file <name>", COMMAND_DUMP_NBYTES_MAX);
      return false;
   }
   /* a name and nothing more: no directory, so nowhere but this one */
   if (     !command_arg_name(end + 6, file, sizeof(file))
         || !(name_len = command_name_len(file))
         || name_len > COMMAND_DUMP_NAME_MAX || *file == '.')
   {
      command_reply_error(cmd, name, "a file name of up to %u letters, "
            "digits, \"_\", \"-\" and \".\", not starting with \".\": it "
            "goes in the screenshot directory, as <name>.bin",
            COMMAND_DUMP_NAME_MAX);
      return false;
   }
   if (!*dir || (!path_is_directory(dir) && !path_mkdir(dir)))
   {
      command_reply_error(cmd, name, "no screenshot directory to write in");
      return false;
   }
   path = reply + snprintf(reply, sizeof(reply), "%s %x ", name, address);
   fill_pathname_join_special(path, dir, file, PATH_MAX_LENGTH);
   if (!string_ends_with_size(path, ".bin", strlen(path), 4))
      strlcat(path, ".bin", PATH_MAX_LENGTH);

   COMMAND_MEM_INIT(&mem);
   if (!(data = command_memory_get_pointer(&mem, address, &max_bytes, 0,
               why, sizeof(why))))
   {
      command_reply_error(cmd, name, "%s", command_memory_why(why));
      return false;
   }
   if (!(buf = (uint8_t*)malloc(num)))
   {
      command_reply_error(cmd, name, "out of memory");
      return false;
   }
   while (data && copied < num && max_bytes)
   {
      unsigned chunk = num - copied < max_bytes
         ? (unsigned)(num - copied) : max_bytes;
      memcpy(buf + copied, data, chunk);
      copied += chunk;
      if (copied < num)
         data = command_memory_get_pointer(&mem, address + copied,
               &max_bytes, 0, why, sizeof(why));
   }
   if (!filestream_write_file(path, buf, copied))
   {
      free(buf);
      command_reply_error(cmd, name, "could not write %s", path);
      return false;
   }
   free(buf);
   _len  = strlen(reply);
   _len += (size_t)snprintf(reply + _len, sizeof(reply) - _len,
         "\nWROTE %u\n", copied);
   cmd->replier(cmd, reply, _len);
   return true;
}

bool command_write_memory(command_t *cmd, const char *arg)
{
   unsigned int address         = 0;
   unsigned int max_bytes       = 0;
   char reply[128]              = "";
   char *end                    = NULL;
   char *reply_at;
   uint8_t *data;
   struct command_mem mem;

   if (     !command_parse_address(arg, &address, &end)
         || !command_bytes_valid(end))
   {
      command_reply_error(cmd, "WRITE_CORE_MEMORY", "a hexadecimal "
            "address, then bytes from 00 to ff separated by spaces");
      return false;
   }
   arg      = end;
   COMMAND_MEM_INIT(&mem);
   reply_at = reply + snprintf(reply, sizeof(reply) - 1, "WRITE_CORE_MEMORY %x", address);
   data     = command_memory_get_pointer(&mem, address, &max_bytes, 1,
         reply_at, sizeof(reply) - strlen(reply) - 1);

   if (data)
   {
      uint8_t* start = data;
      core_state_changed();
      while (max_bytes > 0 && command_next_byte(&arg, data) > 0)
      {
         --max_bytes;
         data++;
      }

      snprintf(reply_at, sizeof(reply) - strlen(reply) - 1,
            " %u\n", (unsigned)(data - start));

#ifdef HAVE_CHEEVOS
      if (rcheevos_hardcore_active())
      {
         RARCH_LOG("[Command] Achievements hardcore mode disabled by WRITE_CORE_MEMORY.\n");
         rcheevos_pause_hardcore();
      }
#endif
   }
   else
      /* command_memory_get_pointer() has put the reason in the reply,
       * in the form line clients have always read; nothing was written */
      cmd->error = true;

   cmd->replier(cmd, reply, strlen(reply));
   return !cmd->error;
}
#endif

static void command_event_queue_volume(float volume)
{
   char msg[128];
   int len = snprintf(msg, sizeof(msg), "%s: %.1f dB",
         msg_hash_to_str(MSG_AUDIO_VOLUME), volume);

   if (len < 0)
      return;
   if ((size_t)len >= sizeof(msg))
      len = sizeof(msg) - 1;

   runloop_msg_queue_push(msg, len, 1, 180, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
   RARCH_LOG("[Audio] %s.\n", msg);
}

void command_event_set_volume(
      settings_t *settings,
      float gain,
      bool widgets_active,
      bool audio_driver_mute_enable)
{
   float new_volume = settings->floats.audio_volume + gain;
   new_volume       = MAX(new_volume, -80.0f);
   new_volume       = MIN(new_volume, 12.0f);
   configuration_set_float(settings, settings->floats.audio_volume, new_volume);

#ifdef HAVE_GFX_WIDGETS
   if (widgets_active)
   {
      gfx_widget_volume_update_and_show(new_volume,
            audio_driver_mute_enable);
      RARCH_LOG("[Audio] %s: %.1f dB.\n",
            msg_hash_to_str(MSG_AUDIO_VOLUME), new_volume);
   }
   else
#endif
      command_event_queue_volume(new_volume);
   audio_set_float(AUDIO_ACTION_VOLUME_GAIN, new_volume);
}

/**
 * event_set_mixer_volume:
 * @gain      : amount of gain to be applied to current volume level.
 *
 * Adjusts the current audio volume level.
 *
 **/
void command_event_set_mixer_volume(
      settings_t *settings,
      float gain)
{
   float new_volume = settings->floats.audio_mixer_volume + gain;
   new_volume       = MAX(new_volume, -80.0f);
   new_volume       = MIN(new_volume, 12.0f);
   configuration_set_float(settings, settings->floats.audio_mixer_volume, new_volume);
   command_event_queue_volume(new_volume);
   audio_set_float(AUDIO_ACTION_VOLUME_GAIN, new_volume);
}

void command_event_init_controllers(rarch_system_info_t *sys_info,
      settings_t *settings, unsigned num_active_users)
{
   unsigned port;
   unsigned num_core_ports = sys_info->ports.size;

   for (port = 0; port < num_core_ports; port++)
   {
      size_t i;
      retro_ctx_controller_info_t pad;
      unsigned device                                 = RETRO_DEVICE_NONE;
      const struct retro_controller_description *desc = NULL;

      /* Check whether current core port is mapped
       * to an input device
       * > If is not, leave 'device' set to
       *   'RETRO_DEVICE_NONE'
       * > For example: if input ports 0 and 1 are
       *   mapped to core port 0, core port 1 will
       *   be unmapped and should be disabled */
      for (i = 0; i < num_active_users; i++)
      {
         if (i >= MAX_USERS)
            break;

         if (port == input_remapping_user_port((unsigned)i))
         {
            device = input_config_get_device(port);
            break;
         }
      }

      desc = libretro_find_controller_description(
            &sys_info->ports.data[port], device);

      if (desc && !desc->desc)
      {
         /* If we're trying to connect a completely unknown device,
          * revert back to JOYPAD. */
         if (device != RETRO_DEVICE_JOYPAD && device != RETRO_DEVICE_NONE)
         {
            /* Do not fix device,
             * because any use of dummy core will reset this,
             * which is not a good idea. */
            RARCH_WARN("[Input] Input device ID %u is unknown to this "
                  "libretro implementation. Using RETRO_DEVICE_JOYPAD.\n",
                  device);
            device = RETRO_DEVICE_JOYPAD;
         }
      }

      pad.device     = device;
      pad.port       = port;
      core_set_controller_port_device(&pad);
   }
}

#ifdef HAVE_CONFIGFILE
static size_t command_event_save_config(const char *config_path,
   char *s, size_t len, enum message_queue_category *category)
{
   size_t _len      = 0;
   bool path_exists = *config_path;
   const char *str  = path_exists ? config_path :
      path_get(RARCH_PATH_CONFIG);

   /* Workaround for libdecor 0.2.0 setting unwanted locale */
#if defined(HAVE_WAYLAND) && defined(HAVE_DYNAMIC)
   setlocale(LC_NUMERIC,"C");
#endif
   if (path_exists && config_save_file(config_path))
   {
#if TARGET_OS_IPHONE
      char tmp[PATH_MAX_LENGTH] = {0};
      fill_pathname_abbreviate_special(tmp, config_path, sizeof(tmp));
      _len = snprintf(s, len, "%s \"%s\".",
            msg_hash_to_str(MSG_SAVED_NEW_CONFIG_TO),
            tmp);
#else
      _len = snprintf(s, len, "%s \"%s\".",
            msg_hash_to_str(MSG_SAVED_NEW_CONFIG_TO),
            config_path);
#endif
      RARCH_LOG("[Config] %s\n", s);
      *category = MESSAGE_QUEUE_CATEGORY_SUCCESS;
      return _len;
   }

   *category = MESSAGE_QUEUE_CATEGORY_ERROR;
   if (str && *str)
   {
      _len = snprintf(s, len, "%s \"%s\".",
            msg_hash_to_str(MSG_FAILED_SAVING_CONFIG_TO),
            str);
      RARCH_ERR("[Config] %s\n", s);
   }

   return _len;
}
#endif

static size_t command_event_undo_save_state(char *s, size_t len)
{
   if (content_undo_save_buf_is_empty())
   {
      enum msg_hash_enums msg = content_undo_save_disabled()
         ? MSG_CORE_DOES_NOT_SUPPORT_SAVESTATE_UNDO
         : MSG_NO_SAVE_STATE_HAS_BEEN_OVERWRITTEN_YET;
      return strlcpy(s, msg_hash_to_str(msg), len);
   }
   if (!content_undo_save_state())
      return strlcpy(s,
         msg_hash_to_str(MSG_FAILED_TO_UNDO_SAVE_STATE), len);
   return strlcpy(s,
         msg_hash_to_str(MSG_UNDOING_SAVE_STATE), len);
}

static size_t command_event_undo_load_state(char *s, size_t len)
{
   if (content_undo_load_buf_is_empty())
   {
      enum msg_hash_enums msg = content_undo_save_disabled()
         ? MSG_CORE_DOES_NOT_SUPPORT_SAVESTATE_UNDO
         : MSG_NO_STATE_HAS_BEEN_LOADED_YET;
      return strlcpy(s, msg_hash_to_str(msg), len);
   }
   if (!content_undo_load_state())
      return snprintf(s, len, "%s \"%s\".",
            msg_hash_to_str(MSG_FAILED_TO_UNDO_LOAD_STATE),
            "RAM");
#ifdef HAVE_NETWORKING
   netplay_driver_ctl(RARCH_NETPLAY_CTL_LOAD_SAVESTATE, NULL);
#endif
   return strlcpy(s,
         msg_hash_to_str(MSG_UNDID_LOAD_STATE), len);
}

void command_event_refresh_savestate_thumbnail(void)
{
#ifdef HAVE_MENU
   struct menu_state *menu_st = menu_state_get_ptr();
   settings_t *settings       = config_get_ptr();
   if (menu_st)
   {
      menu_st->flags |=  MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                      |  MENU_ST_FLAG_PREVENT_POPULATE;

      menu_quick_preview_reset();
      /* The selected row's path is unchanged while the file under it
       * is not, so the reload is forced */
      if (menu_st->driver_ctx && settings->bools.savestate_thumbnail_enable)
      {
         if (menu_st->driver_ctx->update_savestate_thumbnail_path)
            menu_st->driver_ctx->update_savestate_thumbnail_path(
                  menu_st->userdata,
                    (unsigned)menu_st->selection_ptr
                  | MENU_SAVESTATE_THUMBNAIL_FORCE_RELOAD);
         if (menu_st->driver_ctx->update_savestate_thumbnail_image)
            menu_st->driver_ctx->update_savestate_thumbnail_image(
                  menu_st->userdata);
      }
   }
#endif
}

static size_t command_event_delete_state(char *s, size_t len, bool *ret)
{
   char path[PATH_MAX_LENGTH];
   size_t _len;
   settings_t *settings = config_get_ptr();
   int state_slot       = settings ? settings->ints.state_slot : 0;

#ifdef HAVE_MENU
   /* In a slot dropdown the selected row names the slot */
   {
      bool slot_dropdown;
      int row_slot = menu_savestate_row_slot(
            menu_state_get_ptr()->selection_ptr, state_slot, &slot_dropdown);
      if (slot_dropdown)
         state_slot = row_slot;
   }
#endif

   /* The delete says whether the file was there; the thumbnail's
    * path is the state's with the extension written on its end */
   if (     (_len = runloop_savestate_name_slot_path(path, sizeof(path),
               runloop_state_get_ptr()->name.savestate, state_slot))
         && !filestream_delete(path))
   {
      *ret = true;
      strlcpy(path + _len, FILE_PATH_PNG_EXTENSION, sizeof(path) - _len);
      filestream_delete(path);
   }

   if (*ret)
   {
      runloop_savestate_files_changed();

      /* Menu must be refreshed because delete does not resume */
      command_event_refresh_savestate_thumbnail();

      if (state_slot < 0)
         return strlcpy(s,
               msg_hash_to_str(MSG_DELETED_STATE_AUTO), len);
      else
         return snprintf(s, len,
               msg_hash_to_str(MSG_DELETED_STATE),
               state_slot);
   }
   else
      return strlcpy(s,
            msg_hash_to_str(MSG_FAILED_TO_DELETE_STATE), len);
}

bool command_event_resize_windowed_scale(settings_t *settings,
      unsigned window_scale)
{
   unsigned idx = 0;
   bool video_fullscreen = settings->bools.video_fullscreen
         || (video_driver_get_disp_flags() & VIDEO_FLAG_FORCE_FULLSCREEN);

   if (window_scale == 0)
      return false;

   configuration_set_uint(settings, settings->uints.video_scale, window_scale);

   if (!video_fullscreen)
   {
      if (     !video_driver_test_all_flags(GFX_CTX_FLAGS_WINDOW_RESIZE_IN_PLACE)
            || !video_driver_set_video_mode(
                  video_driver_window_dims(false), false))
      {
         int reinit_flags = DRIVER_VIDEO_AND_INPUT_MASK;
         command_event(CMD_EVENT_REINIT, &reinit_flags);
      }
   }

   retroarch_ctl(RARCH_CTL_SET_WINDOWED_SCALE, &idx);

   return true;
}

size_t command_event_save_auto_state(void)
{
   size_t _len;
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   const char *name_savestate  = runloop_st->name.savestate;
   char savestate_name_auto[PATH_MAX_LENGTH];
   const char *a = NULL;

   if (!core_info_current_supports_savestate())
      return 0;
   a = path_basename(path_get(RARCH_PATH_BASENAME));
   if (!a || !*a)
      return 0;
   _len = strlcpy(savestate_name_auto, name_savestate,
         sizeof(savestate_name_auto));
   _len += strlcpy_lit(savestate_name_auto + _len, ".auto",
           sizeof(savestate_name_auto) - _len);
   if (content_auto_save_state((const char*)savestate_name_auto))
      RARCH_LOG("[State] %s \"%s\" %s.\n",
            msg_hash_to_str(MSG_AUTO_SAVE_STATE_TO),
            savestate_name_auto, "succeeded");
   else
      RARCH_LOG("[State] %s \"%s\" %s.\n",
            msg_hash_to_str(MSG_AUTO_SAVE_STATE_TO),
            savestate_name_auto, "failed");
   return _len;
}

#ifdef HAVE_CHEATS
void command_event_init_cheats(
      bool apply_cheats_after_load,
      const char *path_cheat_db,
      const char *path_cheat_user,
      void *bsv_movie_data)
{
#ifdef HAVE_NETWORKING
   bool allow_cheats             = !netplay_driver_ctl(
         RARCH_NETPLAY_CTL_IS_DATA_INITED, NULL);
#else
   bool allow_cheats             = true;
#endif
#ifdef HAVE_BSV_MOVIE
   allow_cheats                 &= !(bsv_movie_data != NULL);
#endif

   if (!allow_cheats)
      return;

   cheat_manager_alloc_if_empty();
   cheat_manager_load_game_specific_cheats(path_cheat_db, path_cheat_user);

   if (apply_cheats_after_load)
      cheat_manager_apply_cheats(
            config_get_ptr()->bools.notification_show_cheats_applied);
}
#endif

bool command_event_load_entry_state(settings_t *settings)
{
   char entry_state_path[PATH_MAX_LENGTH] = "";
   runloop_state_t *runloop_st     = runloop_state_get_ptr();
   bool ret                        = false;

   /* No early save-capability gate here: content_load_state() decides,
    * and an existing entry-state file outranks stale metadata. */

#ifdef HAVE_CHEEVOS
   if (rcheevos_hardcore_active())
      return false;
#endif
#ifdef HAVE_NETWORKING
   if (netplay_driver_ctl(RARCH_NETPLAY_CTL_IS_ENABLED, NULL))
      return false;
#endif

   if (!runloop_get_entry_state_path(
         entry_state_path, sizeof(entry_state_path),
         runloop_st->entry_state_slot))
      return false;

   if (!path_is_valid(entry_state_path))
   {
      if (!runloop_get_savestate_path(
            entry_state_path, sizeof(entry_state_path),
            runloop_st->entry_state_slot))
         return false;
   }

   if (!path_is_valid(entry_state_path))
      return false;

   ret = content_load_state(entry_state_path, false, true);

   RARCH_LOG("[State] %s \"%s\".\n",
         msg_hash_to_str(MSG_FOUND_ENTRY_STATE_IN),
         entry_state_path);
   RARCH_LOG("[State] %s \"%s\" %s.\n",
         msg_hash_to_str(MSG_LOADING_ENTRY_STATE_FROM),
         entry_state_path,
         ret ? "succeeded" : "failed");

   return ret;
}

bool command_event_load_auto_state(void)
{
   size_t _len;
   int there;
   char savestate_name_auto[PATH_MAX_LENGTH];
   runloop_state_t *runloop_st     = runloop_state_get_ptr();
   const char *name_savestate      = runloop_st->name.savestate;
   bool ret                        = false;
   bool must_initialize            = (core_serialization_quirks()
         & RETRO_SERIALIZATION_QUIRK_MUST_INITIALIZE) != 0;

   /* No early save-capability gate here: content_load_state() decides,
    * and an existing .auto state file outranks stale metadata. */

#ifdef HAVE_CHEEVOS
   if (rcheevos_hardcore_active())
      return false;
#endif
#ifdef HAVE_NETWORKING
   if (netplay_driver_ctl(RARCH_NETPLAY_CTL_IS_ENABLED, NULL))
      return false;
#endif

   if (must_initialize
         && runloop_st->auto_state_load_attempted
         && !runloop_st->auto_state_load_ready)
      return false;

   _len = strlcpy(savestate_name_auto, name_savestate,
         sizeof(savestate_name_auto));
   strlcpy_lit(savestate_name_auto + _len, ".auto",
         sizeof(savestate_name_auto) - _len);

   /* The one of the last time, which its share did not take */
   if (content_state_is_kept(savestate_name_auto,
            &runloop_st->auto_state_unread))
      there                         = 1;
   else
   {
      there                         = path_presence_soon(savestate_name_auto);
      runloop_st->auto_state_unread = there < 0;
   }
   if (there <= 0)
   {
      if (there < 0)
      {
         char msg[NAME_MAX_LENGTH + 64];
         _len = snprintf(msg, sizeof(msg),
               msg_hash_to_str(MSG_AUTOLOADING_SAVESTATE_FAILED),
               path_basename(savestate_name_auto));
         if (_len >= sizeof(msg))
            _len = sizeof(msg) - 1;
         RARCH_ERR("[State] %s\n", msg);
         runloop_msg_queue_push(msg, _len, 2, 360, false, NULL,
               MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
      }
      return false;
   }

   if (must_initialize && !runloop_st->auto_state_load_ready)
   {
      if (!runloop_st->auto_state_load_pending)
      {
         runloop_st->auto_state_load_pending = true;
         RARCH_LOG("[State] Auto-loading savestate \"%s\" deferred until core initialization completes.\n",
               savestate_name_auto);
      }
      return true;
   }

   if (must_initialize)
   {
      runloop_st->auto_state_load_pending  = false;
      runloop_st->auto_state_load_attempted = true;
   }

   ret = content_load_state(savestate_name_auto, false, true);

   RARCH_LOG("[State] %s \"%s\".\n",
         msg_hash_to_str(MSG_FOUND_AUTO_SAVESTATE_IN),
         savestate_name_auto);
   RARCH_LOG("[State] %s \"%s\" %s.\n",
         msg_hash_to_str(MSG_AUTOLOADING_SAVESTATE_FROM),
         savestate_name_auto,
         ret ? "succeeded" : "failed");

   return ret;
}

/* A canonical slot suffix: digits without a leading zero.  Slot 0 is
 * no suffix at all for states, and "0" for replays (@zero_suffix). */
static bool command_slot_index(const char *suffix, bool zero_suffix,
      unsigned *index)
{
   unsigned long value;
   char *end;
   *index = 0;
   if (!*suffix)
      return !zero_suffix;
   if (zero_suffix && suffix[0] == '0' && !suffix[1])
      return true;
   if (*suffix < '1' || *suffix > '9')
      return false;
   errno = 0;
   value = strtoul(suffix, &end, 10);
   if (errno == ERANGE || *end || value > INT_MAX)
      return false;
   *index = (unsigned)value;
   return true;
}

#define COMMAND_STATE_SLOT_WORDS 32

/* Writes each present slot's modification time into @mtimes[slot + 1]
 * for slots -1 (Auto) to @count - 1, and 0 for a slot with no file.
 * One walk of the state folder in place of a stat per slot: the
 * folder's own entries carry the times (free on Windows, one fstatat
 * for a matching entry on POSIX) and an absent slot costs nothing.
 * The same walk sets bit slot + 1 of @png_bits, when given, for each
 * slot whose thumbnail (the state's name + ".png") is there.
 * Returns the number of slots found. */
size_t command_event_savestate_slot_mtimes(const char *name_savestate,
      int64_t *mtimes, uint8_t *png_bits, int count)
{
   char state_dir[DIR_MAX_LENGTH];
   const char *state_base;
   size_t name_len;
   size_t base_len;
   size_t found = 0;
   struct RDIR *dir;

   memset(mtimes, 0, (size_t)(count + 1) * sizeof(*mtimes));
   if (png_bits)
      memset(png_bits, 0, ((size_t)count + 1 + 7) / 8);
   if (!name_savestate || !*name_savestate || count < 0)
      return 0;

   name_len   = strlen(name_savestate);
   state_base = name_savestate + name_len;
   while (     state_base > name_savestate
         && state_base[-1] != '/' && state_base[-1] != '\\')
      state_base--;
   base_len   = name_savestate + name_len - state_base;
   fill_pathname_basedir(state_dir, name_savestate, sizeof(state_dir));
   if (!(dir = retro_opendir_include_hidden(state_dir, true)))
      return 0;
   if (retro_dirent_error(dir))
   {
      retro_closedir(dir);
      return 0;
   }

   while (retro_readdir(dir))
   {
      int slot;
      unsigned idx;
      size_t suffix_len;
      char png_suffix[16];
      bool png          = false;
      int64_t mtime     = 0;
      const char *name  = retro_dirent_get_name(dir);
      const char *suffix;
      if (!name || strncmp(name, state_base, base_len))
         continue;
      suffix            = name + base_len;
      suffix_len        = strlen(suffix);
      /* "<state><suffix>.png" is the thumbnail of the state with that
       * suffix: its slot is read from what precedes ".png" */
      if (     suffix_len >= STRLEN_CONST(".png")
            && string_is_equal(suffix + suffix_len - STRLEN_CONST(".png"),
               ".png"))
      {
         suffix_len    -= STRLEN_CONST(".png");
         if (!png_bits || suffix_len >= sizeof(png_suffix))
            continue;
         memcpy(png_suffix, suffix, suffix_len);
         png_suffix[suffix_len] = '\0';
         suffix         = png_suffix;
         png            = true;
      }
      if (string_is_equal(suffix, ".auto"))
         slot = -1;
      else if (     command_slot_index(suffix, false, &idx)
               && idx < (unsigned)count)
         slot = (int)idx;
      else
         continue;
      if (retro_dirent_is_dir(dir, NULL))
         continue;
      if (png)
      {
         png_bits[(slot + 1) >> 3] |= (uint8_t)(1u << ((slot + 1) & 7));
         continue;
      }
      /* A backend with no time in its entries is asked by path */
      if (     !(retro_dirent_stat(dir, NULL, &mtime)
               & RETRO_VFS_STAT_IS_VALID)
            || mtime <= 0)
      {
         char path[PATH_MAX_LENGTH];
         size_t _len = strlcpy(path, state_dir, sizeof(path));
         if (_len && _len < sizeof(path) - 1
               && path[_len - 1] != '/' && path[_len - 1] != '\\')
            path[_len++] = PATH_DEFAULT_SLASH_C();
         if (_len < sizeof(path))
            strlcpy(path + _len, name, sizeof(path) - _len);
         if (!path_get_mtime(path, &mtime))
            continue;
      }
      mtimes[slot + 1] = mtime;
      found++;
   }
   retro_closedir(dir);
   return found;
}

/* Restores an existing slot and optionally finds one excess state to
 * prune.  @name_savestate's first @name_len characters are the state
 * name (the rest, if any, a slot suffix).  The folder is read entry
 * by entry and only matching slots are kept, as bits of the
 * 0..@savestate_max_keep range.  With @savestate_max_keep 0, the
 * index found is the highest slot present.  Returns -1 when the folder
 * could not be listed, 1 when every slot in the range is taken, else 0. */
static int command_scan_states(
      const char *name_savestate, size_t name_len,
      bool zero_suffix, bool show_hidden_files,
      unsigned savestate_max_keep,
      int curr_state_slot,
      unsigned *last_index, char *s, size_t len)
{
   char state_dir[DIR_MAX_LENGTH];
   uint32_t bits_local[COMMAND_STATE_SLOT_WORDS];
   uint32_t *bits         = NULL;
   const char *state_base;
   size_t base_len;
   size_t words           = 0;
   unsigned max_idx       = 0;
   unsigned loa_idx       = 0;
   unsigned first_idx     = UINT_MAX;
   unsigned last_idx      = 0;
   unsigned gap_idx       = 0;
   unsigned del_idx       = UINT_MAX;
   unsigned i;
   struct RDIR *dir;
   size_t cnt             = 0;
   size_t cnt_in_range    = 0;

   if (!name_savestate || !name_len)
      return -1;
   state_base = name_savestate + name_len;
   while (     state_base > name_savestate
         && state_base[-1] != '/' && state_base[-1] != '\\')
      state_base--;
   base_len = name_savestate + name_len - state_base;
   fill_pathname_basedir(state_dir, name_savestate, sizeof(state_dir));
   if (!(dir = retro_opendir_include_hidden(state_dir, show_hidden_files)))
      return -1;
   if (retro_dirent_error(dir))
   {
      retro_closedir(dir);
      return -1;
   }

   if (savestate_max_keep)
   {
      words = savestate_max_keep / 32 + 1;
      if (words <= COMMAND_STATE_SLOT_WORDS)
         bits = bits_local;
      else if (!(bits = (uint32_t*)malloc(words * sizeof(*bits))))
      {
         retro_closedir(dir);
         return -1;
      }
      memset(bits, 0, words * sizeof(*bits));
   }

   while (retro_readdir(dir))
   {
      unsigned idx;
      const char *name = retro_dirent_get_name(dir);
      if (     !name
            || (!show_hidden_files && (*name == '.' || *name == '$'))
            || strncmp(name, state_base, base_len)
            || !command_slot_index(name + base_len, zero_suffix, &idx)
            || retro_dirent_is_dir(dir, NULL))
         continue;
      if (idx > max_idx)
         max_idx = idx;
      cnt++;
      if (idx <= savestate_max_keep)
      {
         cnt_in_range++;
         if (bits)
            bits[idx >> 5] |= (uint32_t)1 << (idx & 31);
      }
   }
   /* The state to delete can't be told from part of a listing */
   if (retro_dirent_error(dir))
      s = NULL;
   retro_closedir(dir);

   if (!savestate_max_keep || !cnt_in_range)
      loa_idx = cnt ? max_idx : MIN(savestate_max_keep, INT_MAX);
   else
   {
      for (i = 0; i <= savestate_max_keep; i++)
      {
         if (!(bits[i >> 5] & ((uint32_t)1 << (i & 31))))
            continue;
         if (first_idx == UINT_MAX)
            first_idx = i;
         last_idx = i;
         if (i == gap_idx)
            gap_idx++;
         if (     del_idx == UINT_MAX
               && (curr_state_slot < 0 || i > (unsigned)curr_state_slot))
            del_idx = i;
      }

      if (gap_idx > savestate_max_keep)
      {
         if (max_idx > savestate_max_keep)
            loa_idx = max_idx;
         else if (curr_state_slot >= 0
               && (unsigned)curr_state_slot <= savestate_max_keep)
            loa_idx = (unsigned)curr_state_slot;
         else
            loa_idx = savestate_max_keep;
      }
      else
         loa_idx = gap_idx ? gap_idx - 1 : last_idx;
      if (del_idx == UINT_MAX)
         del_idx = first_idx;
   }
   if (bits != bits_local)
      free(bits);

   RARCH_DBG("[State] Save state scanning finished, used slots (in range): "
             "%u (%u), max:%u, load index %u, gap index %u, delete index %u.\n",
             (unsigned)cnt, (unsigned)cnt_in_range, max_idx,
             loa_idx, gap_idx, del_idx);
   if (last_index)
      *last_index = loa_idx;

   /* A committed replacement only needs pruning when it added a file. */
   if (s && cnt_in_range > savestate_max_keep && del_idx != UINT_MAX)
   {
      s[0] = '\0';
      if (name_len < len)
      {
         memcpy(s, name_savestate, name_len);
         s[name_len] = '\0';
         if (del_idx > 0)
         {
            int written = snprintf(s + name_len, len - name_len, "%u", del_idx);
            if (written < 0 || (size_t)written >= len - name_len)
               s[0] = '\0';
         }
      }
   }
   return savestate_max_keep && gap_idx > savestate_max_keep ? 1 : 0;
}

static int command_next_savestate_auto_index(int new_state_slot,
      unsigned savestate_max_keep)
{
   if (new_state_slot < 0 || new_state_slot == INT_MAX)
      return 0;
   new_state_slot++;
   /* If previous save was above the wraparound range, or it overflows,
      return to the start of the range. */
   if (     (savestate_max_keep > 0)
         && (unsigned)new_state_slot > savestate_max_keep)
      return 0;
   return new_state_slot;
}

/**
 * Determines next savestate slot in case of auto-increment,
 * i.e. save state scanning was done already earlier.
 * Logic moved here so that all save state wraparound code is
 * in this file.
 *
 * @param settings The usual RetroArch settings ptr.
 * @return \c The next savestate slot.
 */
int command_event_get_next_savestate_auto_index(settings_t *settings)
{
   return command_next_savestate_auto_index(settings->ints.state_slot,
         settings->uints.savestate_max_keep);
}

bool command_event_advance_savestate_auto_index(settings_t *settings)
{
   char path[PATH_MAX_LENGTH];
   const char *name = runloop_state_get_ptr()->name.savestate;
   int slot         = command_event_get_next_savestate_auto_index(settings);
   int full         = -1;
   unsigned kept    = 0;

   /* A share may have been away when the folder was listed: a state in
    * the slot is then one the listing missed */
   path[0]          = '\0';
   while (path_is_share(name))
   {
      unsigned last = 0;
      bool aside;
      bool named    = runloop_savestate_name_slot_path(path, sizeof(path),
            name, slot) != 0;
      int there;
      /* Nor over one that is still to go to the share */
      if (     named && content_state_is_kept(path, &aside)
            && kept <= settings->uints.savestate_max_keep)
      {
         if (settings->uints.savestate_max_keep)
            kept++;
         slot       = command_next_savestate_auto_index(slot,
               settings->uints.savestate_max_keep);
         continue;
      }
      there         = named ? path_presence(path) : -1;
      if (!there || (there > 0 && full > 0))
         break;
      /* It is kept here then, and gets a slot of its own later */
      if (there < 0 && named)
      {
         runloop_state_get_ptr()->state_slot_unsure = true;
         break;
      }
      if (     there < 0
            || full >= 0
            || (full = command_scan_states(name, strlen(name), false,
                     settings->bools.show_hidden_files,
                     settings->uints.savestate_max_keep,
                     settings->ints.state_slot, &last, NULL, 0)) < 0)
      {
         char msg[NAME_MAX_LENGTH + 64];
         size_t _len = snprintf(msg, sizeof(msg), "%s \"%s\".",
               msg_hash_to_str(MSG_FAILED_TO_SAVE_STATE_TO),
               path_basename(path));
         if (_len >= sizeof(msg))
            _len     = sizeof(msg) - 1;
         RARCH_ERR("[State] %s\n", msg);
         runloop_msg_queue_push(msg, _len, 2, 180, true, NULL,
               MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
         return false;
      }
      slot          = command_next_savestate_auto_index(
            last <= (unsigned)INT_MAX ? (int)last : INT_MAX,
            settings->uints.savestate_max_keep);
   }

   configuration_set_int(settings, settings->ints.state_slot, slot);
   return true;
}

unsigned command_event_last_state_slot(const char *state_path,
      bool show_hidden_files, unsigned savestate_max_keep, int state_slot)
{
   unsigned max_idx          = 0;
   if (state_path)
      command_scan_states(state_path, strlen(state_path), false,
            show_hidden_files, savestate_max_keep, state_slot,
            &max_idx, NULL, 0);
   return max_idx;
}

/**
 * Determines most recent savestate slot in case of content load.
 *
 * @param settings The usual RetroArch settings ptr.
 * @return \c The most recent savestate slot.
 */
unsigned command_event_get_savestate_auto_index(settings_t *settings,
      const char *state_path)
{
   return command_event_last_state_slot(state_path,
         settings->bools.show_hidden_files,
         settings->uints.savestate_max_keep, settings->ints.state_slot);
}

void command_event_set_savestate_auto_index(settings_t *settings)
{
   bool savestate_auto_index = settings->bools.savestate_auto_index;
   if (savestate_auto_index)
   {
      int prev_slot          = settings->ints.state_slot;
      const char *name       = runloop_state_get_ptr()->name.savestate;
      /* Whether the slot is free is asked as a state goes to it */
      unsigned max_idx       = path_is_unanswered(name) ? 0
            : command_event_get_savestate_auto_index(settings, name);
      configuration_set_int(settings, settings->ints.state_slot, max_idx);
      RARCH_LOG("[State] %s: #%d (slot reset %d -> %u from on-disk scan, "
            "max_keep %u). If the previous slot was higher, earlier saves "
            "may be missing on disk.\n",
            msg_hash_to_str(MSG_FOUND_LAST_STATE_SLOT),
            max_idx, prev_slot, max_idx,
            settings->uints.savestate_max_keep);
   }
   else
      /* Reset savestate index to 0 when loading content. */
      configuration_set_int(settings, settings->ints.state_slot, 0);
}

/* The path and policy belong to the write that actually completed. */
void command_event_set_savestate_garbage_collect(const char *path,
      int slot, unsigned max_keep, bool show_hidden_files)
{
   size_t i;
   unsigned path_slot;
   const char *ext;
   char state_to_delete[PATH_MAX_LENGTH];
   if (!path || slot < 0 || !max_keep)
      return;
   ext = path_get_extension(path);
   if (     strncmp(ext, "state", STRLEN_CONST("state"))
         || !command_slot_index(ext + STRLEN_CONST("state"), false,
               &path_slot)
         || path_slot != (unsigned)slot)
      return;
   /* The state name is @path up to its slot suffix */
   state_to_delete[0] = '\0';
   command_scan_states(path, ext + STRLEN_CONST("state") - path, false,
         show_hidden_files, max_keep, slot, NULL,
         state_to_delete, sizeof(state_to_delete));
   /* Only delete one save state per save action
    * > Conservative behaviour, designed to minimise
    *   the risk of deleting multiple incorrect files
    *   in case of accident */
   if (     *state_to_delete
         && !content_state_file_in_use(state_to_delete)
         && filestream_delete(state_to_delete) == 0)
   {
      RARCH_DBG("[State] Garbage collect, deleting \"%s\".\n",state_to_delete);
      /* Construct the save state thumbnail name
       * and delete that one as well. */
      i = strlen(state_to_delete);
      strlcpy_lit(state_to_delete + i,".png",STRLEN_CONST(".png")+1);
      filestream_delete(state_to_delete);
      RARCH_DBG("[State] Garbage collect, deleting \"%s\".\n",state_to_delete);
   }
}

struct command_save_state
{
   unsigned max_keep;
   int slot;
   int prev_slot;       /* the one before the auto index moved on */
   bool show_hidden_files;
};

static void command_save_state_cb(retro_task_t *task,
      void *task_data, void *user_data, const char *error)
{
   /* The last save that failed with another already on its way */
   static int failed_slot = INT_MIN;
   static int failed_prev = INT_MIN;
   struct command_save_state *save = (struct command_save_state*)user_data;
   bool aside;
   (void)task;
   if (!error && task_data)
   {
      failed_slot = INT_MIN;
      if (save->max_keep)
      {
         command_event_set_savestate_garbage_collect((const char*)task_data,
               save->slot, save->max_keep, save->show_hidden_files);
         runloop_savestate_files_changed();
      }
   }
   /* One that is kept here has its slot all the same */
   else if (error && save->prev_slot != save->slot
         && !(task_data && content_state_is_kept((const char*)task_data,
               &aside)))
   {
      /* Nothing was written to the slot moved to, on a full disk say:
       * back to the last state there is, for the next load. The save
       * after this one may have failed too, and came from here. */
      settings_t *settings = config_get_ptr();
      if (save->prev_slot == failed_slot)
         save->prev_slot   = failed_prev;
      if (settings->ints.state_slot == save->slot)
      {
         configuration_set_int(settings, settings->ints.state_slot,
               save->prev_slot);
         failed_slot       = INT_MIN;
      }
      else
      {
         failed_slot       = save->slot;
         failed_prev       = save->prev_slot;
      }
   }
   free(save);
}

void command_event_set_replay_auto_index(settings_t *settings)
{
   unsigned max_idx       = 0;
   const char *name_replay = runloop_state_get_ptr()->name.replay;

   if (!settings->bools.replay_auto_index || !*name_replay)
      return;
   /* The highest slot of <name.replay><N> in its folder. On a share that
    * does not answer, that is found out as one is recorded. */
   if (!path_is_unanswered(name_replay))
      command_scan_states(name_replay, strlen(name_replay), true,
            settings->bools.show_hidden_files, 0, -1, &max_idx, NULL, 0);
   configuration_set_int(settings, settings->ints.replay_slot, max_idx);

   if (max_idx)
      RARCH_LOG("[Replay] %s: #%d\n",
            msg_hash_to_str(MSG_FOUND_LAST_REPLAY_SLOT),
            max_idx);
}

/* After a recording to the replay slot @path has started: when more
 * than @max_keep slots of its name are on disk, the lowest-numbered
 * one other than @path is deleted - one per recording, as a state
 * save prunes one. */
void command_event_replay_prune(const char *path, unsigned max_keep,
      bool show_hidden_files)
{
   char state_dir[DIR_MAX_LENGTH];
   char victim[PATH_MAX_LENGTH];
   const char *suffix;
   const char *base;
   size_t name_len, base_len;
   unsigned slot, idx;
   unsigned min_idx = UINT_MAX;
   size_t cnt       = 0;
   struct RDIR *dir;

   if (!path || !*path || !max_keep)
      return;
   /* <name.replay><slot>, slot 0 spelled "0" */
   suffix = path + strlen(path);
   while (suffix > path && ISDIGIT((unsigned char)suffix[-1]))
      suffix--;
   name_len = suffix - path;
   if (     name_len < STRLEN_CONST("replay")
         || memcmp(suffix - STRLEN_CONST("replay"), "replay",
               STRLEN_CONST("replay"))
         || !command_slot_index(suffix, true, &slot))
      return;
   base = path + name_len;
   while (base > path && base[-1] != '/' && base[-1] != '\\')
      base--;
   base_len = path + name_len - base;

   fill_pathname_basedir(state_dir, path, sizeof(state_dir));
   if (!(dir = retro_opendir_include_hidden(state_dir, show_hidden_files)))
      return;
   if (retro_dirent_error(dir))
   {
      retro_closedir(dir);
      return;
   }
   while (retro_readdir(dir))
   {
      const char *name = retro_dirent_get_name(dir);
      if (     !name
            || (!show_hidden_files && (*name == '.' || *name == '$'))
            || strncmp(name, base, base_len)
            || !command_slot_index(name + base_len, true, &idx)
            || retro_dirent_is_dir(dir, NULL))
         continue;
      cnt++;
      if (idx != slot && idx < min_idx)
         min_idx = idx;
   }
   /* The lowest slot can't be told from part of a listing */
   if (retro_dirent_error(dir))
      min_idx = UINT_MAX;
   retro_closedir(dir);

   if (cnt <= max_keep || min_idx == UINT_MAX || name_len >= sizeof(victim))
      return;
   memcpy(victim, path, name_len);
   snprintf(victim + name_len, sizeof(victim) - name_len, "%u", min_idx);
   if (filestream_delete(victim) == 0)
      RARCH_LOG("[Replay] Over the limit of %u, deleted \"%s\".\n",
            max_keep, victim);
}

#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
bool command_set_shader(command_t *cmd, const char *arg)
{
   enum  rarch_shader_type type = RARCH_SHADER_NONE;
   settings_t  *settings        = config_get_ptr();
   bool apply_new_shader        = arg && *arg;
   char abs_arg[PATH_MAX_LENGTH];
#ifdef HAVE_COMMAND
   struct command_reply *r;
#endif

   if (apply_new_shader)
   {
      size_t len;
      gfx_ctx_flags_t flags;
      flags.flags     = 0;
      video_context_driver_get_flags(&flags);

      /* rebase on shader directory */
      if (!path_is_absolute(arg))
      {
         const char *ref_path = settings->paths.directory_video_shader;
         fill_pathname_join_special(abs_arg, ref_path, arg, sizeof(abs_arg));
         arg = abs_arg;
      }
      /* Blanks ending the line are not the preset's name, unless a
       * file is named so. */
      len = command_path_unblanked(arg);
      if (arg[len] && len < sizeof(abs_arg) && !path_is_valid(arg))
      {
         if (arg != abs_arg)
            memcpy(abs_arg, arg, len);
         abs_arg[len] = '\0';
         arg          = abs_arg;
      }
      type = video_shader_parse_type(arg);

      if (!BIT32_GET(flags.flags, video_shader_type_to_flag(type)))
      {
         command_reply_error(cmd, "SET_SHADER",
               "the video driver cannot run this kind of shader");
         return false;
      }
      /* drivers fall back to the stock shader for a preset they
       * cannot read, and call that success */
      if (!path_is_valid(arg))
      {
         command_reply_error(cmd, "SET_SHADER", "no shader preset at %s",
               arg);
         return false;
      }
   }

   /* only once it is known what to apply: a refused preset leaves the
    * setting as it was */
   configuration_set_bool(settings, settings->bools.video_shader_enable, apply_new_shader);
   if (!video_shader_apply_shader(settings, type, arg, true))
   {
      command_reply_error(cmd, "SET_SHADER",
            apply_new_shader ? "the preset could not be applied"
                             : "the shader could not be turned off");
      return false;
   }

#ifdef HAVE_COMMAND
   /* A deferred load compiles over the next frames: answered once it
    * is through. */
   if (cmd && cmd->structured && (r = command_reply_new("SET_SHADER")))
   {
      if (video_shader_deferred_notify(command_reply_done, r))
      {
         command_deferred_take(&r->deferred, cmd);
         return true;
      }
      free(r);
   }
#endif
   return true;
}
#endif

#ifdef HAVE_CONFIGFILE
bool command_event_save_core_config(
      const char *dir_menu_config,
      const char *rarch_path_config)
{
   char msg[128];
   char config_dir[DIR_MAX_LENGTH];
   char config_path[PATH_MAX_LENGTH];
   char config_name[NAME_MAX_LENGTH];
   size_t _len                     = 0;
   bool new_path_available         = false;
   bool overrides_active           = false;
   enum message_queue_category category = MESSAGE_QUEUE_CATEGORY_INFO;
   const char *core_path           = NULL;
   runloop_state_t *runloop_st     = runloop_state_get_ptr();

   msg[0]                          = '\0';

   if (dir_menu_config && *dir_menu_config)
      _len = strlcpy(config_dir, dir_menu_config, sizeof(config_dir));
   else if (rarch_path_config && *rarch_path_config) /* Fallback */
      _len = fill_pathname_basedir(config_dir, rarch_path_config,
            sizeof(config_dir));

   if (_len == 0)
   {
      const char *_msg = msg_hash_to_str(MSG_CONFIG_DIRECTORY_NOT_SET);
      runloop_msg_queue_push(_msg, strlen(_msg), 1, 180, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
      RARCH_ERR("[Config] %s\n", _msg);
      return false;
   }

   core_path                       = path_get(RARCH_PATH_CORE);

   /* Infer file name based on libretro core. */
   if (path_is_valid(core_path))
   {
      unsigned i;
      char tmp[PATH_MAX_LENGTH + 8];
      RARCH_LOG("[Config] %s\n", msg_hash_to_str(MSG_USING_CORE_NAME_FOR_NEW_CONFIG));

      fill_pathname(config_name, path_basename(core_path), "",
            sizeof(config_name));
      fill_pathname_join_special(config_path, config_dir, config_name,
            sizeof(config_path));

      /* In case of collision, find an alternative name. */
      for (i = 0; i < 16; i++)
      {
         size_t __len = strlcpy(tmp, config_path, sizeof(tmp));

         if (i)
            __len += snprintf(tmp + __len, sizeof(tmp) - __len, "-%u", i);
         strlcpy_lit(tmp + __len, ".cfg", sizeof(tmp) - __len);

         if (!path_is_valid(tmp))
         {
            strlcpy(config_path, tmp, sizeof(config_path));
            new_path_available = true;
            break;
         }
      }
   }

   if (!new_path_available)
   {
      /* Fallback to system time... */
      RARCH_WARN("[Config] %s\n",
            msg_hash_to_str(MSG_CANNOT_INFER_NEW_CONFIG_PATH));
      fill_dated_filename(config_name, ".cfg", sizeof(config_name));
      fill_pathname_join_special(config_path, config_dir, config_name,
            sizeof(config_path));
   }

   if (runloop_st->flags & RUNLOOP_FLAG_OVERRIDES_ACTIVE)
   {
      /* Overrides block config file saving,
       * make it appear as overrides weren't enabled
       * for a manual save. */
      runloop_st->flags &= ~RUNLOOP_FLAG_OVERRIDES_ACTIVE;
      overrides_active   = true;
   }

#ifdef HAVE_CONFIGFILE
   _len = command_event_save_config(config_path, msg, sizeof(msg), &category);
#endif

   if (_len > 0)
      runloop_msg_queue_push(msg, _len, 1, 180, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, category);

   if (overrides_active)
      runloop_st->flags |=  RUNLOOP_FLAG_OVERRIDES_ACTIVE;
   else
      runloop_st->flags &= ~RUNLOOP_FLAG_OVERRIDES_ACTIVE;

   return true;
}

void command_event_save_current_config(enum override_type type)
{
   runloop_state_t *runloop_st     = runloop_state_get_ptr();

   switch (type)
   {
      default:
      case OVERRIDE_NONE:
         {
            size_t _len;
            char msg[256];
            enum message_queue_category msg_cat = MESSAGE_QUEUE_CATEGORY_INFO;

            msg[0] = '\0';

            if (path_is_empty(RARCH_PATH_CONFIG))
            {
               msg_cat = MESSAGE_QUEUE_CATEGORY_ERROR;
               _len    = strlcpy_lit(msg, "Config directory not set, cannot save configuration.", sizeof(msg));
               RARCH_ERR("[Config] %s\n", msg);
            }
            else
            {
               if (runloop_st->flags & RUNLOOP_FLAG_OVERRIDES_ACTIVE)
               {
                  msg_cat = MESSAGE_QUEUE_CATEGORY_ERROR;
                  _len    = strlcpy(msg, msg_hash_to_str(MSG_OVERRIDES_ACTIVE_NOT_SAVING), sizeof(msg));
                  RARCH_ERR("[Override] %s\n", msg);
               }
               else
                  _len    = command_event_save_config(path_get(RARCH_PATH_CONFIG),
                        msg, sizeof(msg), &msg_cat);
            }

            runloop_msg_queue_push(msg, _len, 1, 180, true, NULL,
                  MESSAGE_QUEUE_ICON_DEFAULT, msg_cat);
         }
         break;
      case OVERRIDE_GAME:
      case OVERRIDE_CORE:
      case OVERRIDE_CONTENT_DIR:
         {
            size_t _len;
            char msg[256];
            int8_t ret      = config_save_overrides(type, &runloop_st->system, false, NULL);
            enum message_queue_category msg_cat = MESSAGE_QUEUE_CATEGORY_INFO;

            switch (ret)
            {
               case 1:
                  msg_cat = MESSAGE_QUEUE_CATEGORY_SUCCESS;
                  _len    = strlcpy(msg,
                        msg_hash_to_str(MSG_OVERRIDES_SAVED_SUCCESSFULLY), sizeof(msg));
                  /* set overrides to active so the original config can be
                     restored after closing content */
                  runloop_st->flags |= RUNLOOP_FLAG_OVERRIDES_ACTIVE;
                  break;
               case -1:
                  msg_cat = MESSAGE_QUEUE_CATEGORY_WARNING;
                  _len    = strlcpy(msg, msg_hash_to_str(MSG_OVERRIDES_NOT_SAVED), sizeof(msg));
                  break;
               case -2:
                  msg_cat = MESSAGE_QUEUE_CATEGORY_ERROR;
                  _len    = strlcpy(msg, msg_hash_to_str(MSG_FILE_UNREAD_NOT_SAVED), sizeof(msg));
                  break;
               default:
               case 0:
                  msg_cat = MESSAGE_QUEUE_CATEGORY_ERROR;
                  _len = strlcpy(msg, msg_hash_to_str(MSG_OVERRIDES_ERROR_SAVING), sizeof(msg));
                  break;
            }

            switch (msg_cat)
            {
               case MESSAGE_QUEUE_CATEGORY_ERROR:
                  RARCH_ERR("[Override] %s\n", msg);
                  break;
               case MESSAGE_QUEUE_CATEGORY_WARNING:
                  RARCH_WARN("[Override] %s\n", msg);
                  break;
               case MESSAGE_QUEUE_CATEGORY_SUCCESS:
               default:
                  RARCH_LOG("[Override] %s\n", msg);
                  break;
            }

            runloop_msg_queue_push(msg, _len, 1, 180, true, NULL,
                  MESSAGE_QUEUE_ICON_DEFAULT, msg_cat);

#ifdef HAVE_MENU
            {
               struct menu_state *menu_st      = menu_state_get_ptr();
               menu_st->flags                 |=  MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                                               |  MENU_ST_FLAG_PREVENT_POPULATE;
            }
#endif
         }
         break;
   }
}

void command_event_remove_current_config(enum override_type type)
{
   runloop_state_t *runloop_st     = runloop_state_get_ptr();

   switch (type)
   {
      default:
      case OVERRIDE_NONE:
         break;
      case OVERRIDE_GAME:
      case OVERRIDE_CORE:
      case OVERRIDE_CONTENT_DIR:
         {
            size_t _len;
            char msg[256];
            enum message_queue_category msg_cat = MESSAGE_QUEUE_CATEGORY_INFO;

            if (config_save_overrides(type, &runloop_st->system, true, NULL))
            {
               msg_cat = MESSAGE_QUEUE_CATEGORY_SUCCESS;
               _len    = strlcpy(msg, msg_hash_to_str(MSG_OVERRIDES_REMOVED_SUCCESSFULLY), sizeof(msg));
            }
            else
            {
               msg_cat = MESSAGE_QUEUE_CATEGORY_ERROR;
               _len    = strlcpy(msg, msg_hash_to_str(MSG_OVERRIDES_ERROR_REMOVING), sizeof(msg));
            }

            if (msg_cat == MESSAGE_QUEUE_CATEGORY_ERROR)
               RARCH_ERR("[Override] %s\n", msg);
            else
               RARCH_LOG("[Override] %s\n", msg);

            runloop_msg_queue_push(msg, _len, 1, 180, true, NULL,
                  MESSAGE_QUEUE_ICON_DEFAULT, msg_cat);
#ifdef HAVE_MENU
            {
               struct menu_state *menu_st      = menu_state_get_ptr();
               menu_st->flags                 |=  MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                                               |  MENU_ST_FLAG_PREVENT_POPULATE;
            }
#endif
         }
         break;
   }
}
#endif

/* The slot the save being started was moved on from, or INT_MIN */
static int command_auto_index_from = INT_MIN;

bool command_event_save_state(unsigned cmd, settings_t *settings)
{
   int  prev_slot = settings->ints.state_slot;
   bool advanced  = false;
   bool ret;
   runloop_state_get_ptr()->state_slot_unsure = false;
   if (     cmd == CMD_EVENT_SAVE_STATE
         && settings->bools.savestate_auto_index)
   {
      if (!command_event_advance_savestate_auto_index(settings))
         return false;
      RARCH_LOG("[State] auto-index advance: slot %d -> %d "
            "(max_keep %u) before save.\n",
            prev_slot, settings->ints.state_slot,
            settings->uints.savestate_max_keep);
      advanced = true;
      command_auto_index_from = prev_slot;
   }
   ret = command_event_main_state(cmd);
   command_auto_index_from = INT_MIN;
   if (!ret)
   {
      /* Turned away, the save wrote nothing to the slot moved
       * to: the next load would have found it empty */
      if (advanced)
         configuration_set_int(settings, settings->ints.state_slot,
            prev_slot);
      return false;
   }
   return true;
}

bool command_event_main_state(unsigned cmd)
{
   char msg[128]               = "";
   char state_path[PATH_MAX_LENGTH] = "";
   size_t _len                 = 0;
   settings_t *settings        = config_get_ptr();
   bool savestates_enabled     = core_info_current_supports_savestate();
   bool ret                    = false;

   if (savestates_enabled)
   {
      size_t info_size;
      runloop_get_current_savestate_path(state_path,
            sizeof(state_path));

      info_size          = core_serialize_size();

      /* Deleting from playlist does not require a running core */
      savestates_enabled = (info_size > 0 || cmd == CMD_EVENT_DELETE_STATE);
   }

  /* TODO: Load state should act in one of three ways:
     - [X] Not during recording or playback: normally
     - [-] During playback: If the state is part of this replay, go back to
           that state and rewind the replay (not yet implemented); otherwise
           halt playback and go to that state normally.
     - [-] During recording: If the state is part of this replay, go back to
           that state and rewind the replay, clobbering the stuff in between
           then and now (not yet implemented); if the state is not part of
           the replay, do nothing and log a warning.
   */
   if (savestates_enabled)
   {
      switch (cmd)
      {
         case CMD_EVENT_SAVE_STATE:
         case CMD_EVENT_SAVE_STATE_TO_RAM:
            {
               /* TODO: Saving state during recording should associate
                * the state with the replay. */
               video_driver_state_t *video_st                 =
                  video_state_get_ptr();
               bool savestate_auto_index                      =
                     settings->bools.savestate_auto_index;
               unsigned savestate_max_keep                    =
                     settings->uints.savestate_max_keep;
               bool frame_time_counter_auto_reset             =
                     settings->bools.frame_time_counter_auto_reset;
               bool queued                                    = true;

               if (cmd == CMD_EVENT_SAVE_STATE)
               {
                  if (savestate_auto_index)
                  {
                     struct command_save_state *save =
                           (struct command_save_state*)malloc(sizeof(*save));
                     queued = false;
                     if (save)
                     {
                        save->slot = settings->ints.state_slot;
                        save->prev_slot = command_auto_index_from != INT_MIN
                           ? command_auto_index_from : save->slot;
                        save->max_keep = savestate_max_keep;
                        save->show_hidden_files = settings->bools.show_hidden_files;
                        queued = content_save_state_notify(state_path, true,
                              command_save_state_cb, save);
                        if (!queued)
                           free(save);
                     }
                  }
                  else
                     queued = content_save_state(state_path, true);
                  RARCH_LOG("[State] Save dispatch for slot %d, path "
                        "\"%s\": content_save_state queued=%s "
                        "(auto_index=%s, max_keep=%u). NOTE: actual disk "
                        "write is asynchronous; success is only known when "
                        "the save task completes.\n",
                        settings->ints.state_slot, state_path,
                        queued ? "yes" : "NO",
                        savestate_auto_index ? "on" : "off",
                        savestate_max_keep);
                  /* Turned away - the saves and loads held behind the
                   * one in flight are already at their bound: said,
                   * rather than the hotkey doing nothing */
                  if (!queued)
                     _len = snprintf(msg, sizeof(msg), "%s \"%s\".",
                           msg_hash_to_str(MSG_FAILED_TO_SAVE_STATE_TO),
                           path_basename(state_path));
               }
               else
                  queued = content_save_state_to_ram();

               if (frame_time_counter_auto_reset)
                  video_st->frame_time_count = 0;

               /* false for a save turned away, so the caller can take
                * back the slot it advanced for it */
               ret      = queued;

               if (ret)
                  command_post_state_saved();
            }
            break;
         case CMD_EVENT_LOAD_STATE:
         case CMD_EVENT_LOAD_STATE_FROM_RAM:
            {
               bool res = false;
               if (cmd == CMD_EVENT_LOAD_STATE)
                  res = content_load_state(state_path, false, false);
               else
                  res = content_load_state_from_ram();

               if (res)
               {
                  command_post_state_loaded();
                  ret = true;
               }
               /* Turned away (the hold behind the state task in flight
                * is full) or not begun: said, rather than nothing */
               else if (cmd == CMD_EVENT_LOAD_STATE)
                  _len = strlcpy(msg,
                        msg_hash_to_str(MSG_FAILED_TO_LOAD_STATE),
                        sizeof(msg));
            }
            break;
        case CMD_EVENT_UNDO_LOAD_STATE:
           {
              /* TODO: To support this through re-recording would take some
               * care around moving the replay recording forward to the time
               * when the undo happened, which would need undo support for
               * replays. For now, forbid it during recording and halt
               * playback. */
#ifdef HAVE_BSV_MOVIE
              input_driver_state_t *input_st   = input_state_get_ptr();
              if (input_st->bsv_movie_state.flags & BSV_FLAG_MOVIE_RECORDING)
              {
                 RARCH_ERR("[State] Can't undo load state during movie record.\n");
                 return false;
              }
              if (input_st->bsv_movie_state.flags & BSV_FLAG_MOVIE_PLAYBACK)
              {
                 RARCH_LOG("[State] Undo load state during movie playback, halting playback.\n");
                 movie_stop(input_st);
              }
#endif
              _len = command_event_undo_load_state(msg, sizeof(msg));
              ret = true;
              break;
            }
         case CMD_EVENT_UNDO_SAVE_STATE:
            _len = command_event_undo_save_state(msg, sizeof(msg));
            ret  = true;
            break;
         case CMD_EVENT_DELETE_STATE:
            _len = command_event_delete_state(msg, sizeof(msg), &ret);
            break;
      }
   }
   else
      _len = strlcpy(msg, msg_hash_to_str(
               MSG_CORE_DOES_NOT_SUPPORT_SAVESTATES), sizeof(msg));

   if (_len > 0)
   {
      runloop_msg_queue_push(msg, _len, 2, 180, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT,
            (ret) ? MESSAGE_QUEUE_CATEGORY_SUCCESS : MESSAGE_QUEUE_CATEGORY_ERROR);
      RARCH_LOG("[State] %s\n", msg);
   }

   return ret;
}

bool command_event_disk_control_append_image(
      const char *path)
{
   runloop_state_t *runloop_st    = runloop_state_get_ptr();
   rarch_system_info_t *sys_info  = runloop_st ? (rarch_system_info_t*)&runloop_st->system : NULL;
   if (     !sys_info
         || !disk_control_append_image(&sys_info->disk_control, path))
      return false;

#ifdef HAVE_THREADS
   if (runloop_st->flags & RUNLOOP_FLAG_USE_SRAM)
      autosave_deinit();
#endif

   command_event(CMD_EVENT_AUTOSAVE_INIT, NULL);

   return true;
}

/* Read-side callback for the snapshot phase of command_event_reinit.
 * Receives the cached frame's pixels (or NULL if HW-render / no
 * cached frame), copies into the static reuse buffer, and reports
 * dims back to the caller via userdata.  Skips the work entirely
 * if data is NULL -- caller checks the reported size to know
 * whether a snapshot was actually taken. */
struct command_reinit_snapshot_ctx
{
   void   **buf_p;       /* static cached_snapshot in the caller */
   size_t  *cap_p;       /* static cached_snapshot_cap in the caller */
   unsigned dims;
   size_t   p, size;
};

static void command_reinit_snapshot_cb(void *userdata,
      const void *data,
      unsigned dims, size_t pitch)
{
   struct command_reinit_snapshot_ctx *ctx
      = (struct command_reinit_snapshot_ctx*)userdata;
   size_t want;

   if (!ctx || !data || !VIDEO_SCALE_W(dims) || !VIDEO_SCALE_H(dims) || !pitch)
      return;

   want = pitch * VIDEO_SCALE_H(dims);
   if (want > *ctx->cap_p)
   {
      void *tmp = realloc(*ctx->buf_p, want);
      if (!tmp)
         return;
      *ctx->buf_p = tmp;
      *ctx->cap_p = want;
   }
   if (!*ctx->buf_p)
      return;

   if (*ctx->buf_p != data)
      memcpy(*ctx->buf_p, data, want);
   ctx->dims = dims;
   ctx->p    = pitch;
   ctx->size = want;
}

bool command_event_reinit(const int flags)
{
   settings_t *settings           = config_get_ptr();
   video_driver_state_t *video_st = video_state_get_ptr();
#ifdef HAVE_MENU
   gfx_display_t *p_disp          = disp_get_ptr();
   struct menu_state *menu_st     = menu_state_get_ptr();
   bool video_fullscreen          = settings->bools.video_fullscreen;
   bool adaptive_vsync            = settings->bools.video_adaptive_vsync;
   unsigned swap_interval_config  = settings->uints.video_swap_interval;
#endif
   enum input_game_focus_cmd_type
      game_focus_cmd              = GAME_FOCUS_CMD_REAPPLY;

   /* Snapshot the last cached core frame before tearing the video
    * driver down.  video_driver_free() invalidates the cache as
    * part of the reinit cycle (the pointer was borrowed from the
    * core's own framebuffer and isn't guaranteed to stay live
    * across the driver swap), so without a snapshot the new
    * driver would come up with no core image to replay.  Restored
    * + replayed below so the paused-core background remains
    * visible when reinit is triggered from inside the menu (e.g.
    * HDR mode toggle).
    *
    * The snapshot buffer is static and reused across reinits — we
    * need it to outlive command_event_reinit because we publish
    * the pointer back through video_driver_cached_frame_publish
    * for the new driver to read via video_driver_cached_frame(),
    * and the core's next real frame will replace the pointer at
    * its leisure.  Resizing in place on each call keeps it
    * bounded at one buffer's worth.
    *
    * The actual copy happens inside the cached_frame_read
    * callback (which is what this function was hand-rolling
    * before the unified read API existed -- exactly the same
    * pattern, lifted into one place).  HW-render frames are
    * skipped: the callback receives data == NULL for those, so
    * we don't even allocate. */
   static void  *cached_snapshot      = NULL;
   static size_t cached_snapshot_cap  = 0;
   unsigned      cached_snapshot_dims = 0;
   size_t        cached_snapshot_p    = 0;
   size_t        cached_snapshot_size = 0;
   /* A reinit while the video driver is down must not create a
    * driver instance. It happens when content loads over running
    * content: core deinit tears the drivers down, then unloading
    * the old content's override fires CMD_EVENT_REINIT (the
    * override changed video_fullscreen, and CORE_RUNNING is still
    * set). An instance created here is replaced by
    * retroarch_main_init's drivers_init without being freed - an
    * orphaned window and device that widget fonts keep drawing
    * into - while the next drivers_init applies the restored mode
    * anyway. Guarded here, in the layer that owns reinit, so every
    * caller is covered and call sites stay bare command_events.
    *
    * The reasons the pointer is captured for are kept above the
    * drivers, so there is nothing to put right about the grab here:
    * the next video driver has them applied to it. */
   if (!video_st->data)
      return false;

   /* A staged content load ends in a reinit of every driver against
    * the new core: one asked for before then - the old override
    * unloading, the new core's SET_SYSTEM_AV_INFO - would rebuild
    * the drivers the stage is about to rebuild again. */
   if (runloop_is_content_switching())
      return false;

   if (recording_gpu_defer_reinit(flags))
      return true;



   if (flags & DRIVER_VIDEO_AND_INPUT_MASK)
   {
      struct command_reinit_snapshot_ctx ctx;
      ctx.buf_p = &cached_snapshot;
      ctx.cap_p = &cached_snapshot_cap;
      ctx.dims  = 0;
      ctx.p     = 0;
      ctx.size  = 0;
      video_driver_cached_frame_read(&ctx, command_reinit_snapshot_cb);
      cached_snapshot_dims = ctx.dims;
      cached_snapshot_p    = ctx.p;
      cached_snapshot_size = ctx.size;
   }
   (void)cached_snapshot_size;

   video_driver_reinit(flags);

   /* The hotkey that asked for this may still be down, and is not to
    * ask again when the new window gets the focus. */
   input_driver_hold_over_window_change();

   /* Restore the snapshot and ask the new driver to replay it so the
    * paused-core background appears in the first post-reinit frame.
    * The buffer stays live across subsequent frame_cb calls from the
    * core (which overwrite the pointer) and is reused on the next
    * reinit.  The static cached_snapshot itself is not freed at
    * shutdown - it's a one-shot leak bounded at one framebuffer's
    * worth of memory, reclaimed by the OS on process exit.  Adding
    * a teardown hook would mean wiring command_event_reinit's
    * statics into retroarch_deinit_drivers; the size cap makes the
    * leak benign in practice, so we leave it. */
   if (cached_snapshot_p && VIDEO_SCALE_H(cached_snapshot_dims))
   {
      video_driver_cached_frame_publish(cached_snapshot,
            cached_snapshot_dims, cached_snapshot_p);

#ifdef HAVE_MENU
      /* If the menu is alive across the reinit, the runloop's
       * pre-frame menu work (driver_ctx->render +
       * set_texture_enable) doesn't get a chance to run before
       * the cached_frame() replay below.  Two consequences if we
       * don't reproduce that work here:
       *
       * 1. The new video driver instance starts with its
       *    menu-texture flag (D3D11_ST_FLAG_MENU_ENABLE,
       *    GL2_FLAG_MENU_TEXTURE_ENABLE, etc.) cleared, so the
       *    replay frame falls into the driver's "else if
       *    (statistics_show)" branch and draws OSD stats on the
       *    bare core framebuffer instead of the menu overlay.
       *
       * 2. Menu drivers like ozone cache layout/font dimensions
       *    keyed on the previous viewport size and only
       *    recompute them when their render() callback notices a
       *    width/height change.  If we replay before render()
       *    runs, the menu draws at the old (windowed) scale into
       *    the new (fullscreen) viewport, so fonts and widgets
       *    appear undersized for one frame until the next
       *    runloop iteration corrects them.
       *
       * Mirroring the runloop's pre-frame menu sequence here --
       * render with the new dimensions, then raise the
       * texture-enable flag -- keeps the snapshot replay
       * visually consistent with subsequent frames.
       *
       * Gated on a valid snapshot: without one we won't be
       * pushing a replay frame anyway, and calling render() on a
       * freshly-(re)initialised menu driver before the runloop
       * has had a chance to populate it can leave it in a
       * partially-computed state for the next real frame
       * (e.g. ozone clears OZONE_FLAG_NEED_COMPUTE after a
       * premature render). */
      if (menu_st->flags & MENU_ST_FLAG_ALIVE)
      {
         unsigned output_size = VIDEO_DRIVER_OUTPUT_DIMS(video_st);
         if (     menu_st->driver_ctx
               && menu_st->driver_ctx->render)
            menu_st->driver_ctx->render(
                  menu_st->userdata, output_size, false);

         if (     video_st->poke
               && video_st->poke->set_texture_enable)
            video_st->poke->set_texture_enable(video_st->data,
                  true, false);
      }
#endif

      video_driver_cached_frame();
   }

   /* Poll input to avoid possibly stale data to corrupt things. */
   input_driver_poll_devices();
   command_event(CMD_EVENT_GAME_FOCUS_TOGGLE, &game_focus_cmd);

#ifdef HAVE_MENU
   p_disp->flags |= GFX_DISP_FLAG_FB_DIRTY;
   if (video_fullscreen)
   {
      if (     video_st->poke
            && video_st->poke->show_mouse)
         video_st->poke->show_mouse(video_st->data, false);
   }
   /* The menu runs with vsync if vsync is on - the rule
    * menu_driver_toggle() applies when the menu comes up - and only
    * then. This used to switch it on whenever the menu was up, whatever
    * the setting: with vsync off, every reinit with the menu up (a
    * fullscreen toggle, say) started the new driver without vsync, as
    * configured, and a few frames later turned it on here, which
    * rebuilds the swapchain that had just been made. The menu ran with
    * a vsync the user had switched off, unlike at startup, and on at
    * least one Windows Vulkan setup the first present after that second
    * swapchain failed or left a dead picture. */
   if (     (menu_st->flags & MENU_ST_FLAG_ALIVE)
         &&  settings->bools.video_vsync
         && !settings->bools.video_scanline_sync
         && video_st->current_video->set_nonblock_state)
      video_st->current_video->set_nonblock_state(
            video_st->data, false,
               video_driver_test_all_flags(GFX_CTX_FLAGS_ADAPTIVE_VSYNC)
            && adaptive_vsync,
            runloop_get_video_swap_interval(swap_interval_config));
#endif
   return true;
}
