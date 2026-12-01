/*  RetroArch - A frontend for libretro.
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

#ifndef __RARCH_AI_HARNESS_H
#define __RARCH_AI_HARNESS_H

#include <stdint.h>
#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

#define AI_HARNESS_MAX      32
#define AI_HARNESS_FILE     "ai_harnesses.cfg"
#define AI_HARNESS_REPLY_MAX 4096

/* Local AI harnesses, reached one of two ways, neither needing a key:
 *
 * - ACP: an agent CLI started on this machine and spoken to over its
 *   stdin/stdout with the Agent Client Protocol (JSON-RPC 2.0), as
 *   editors do. The agent runs with the login it already has.
 *   Connecting performs initialize and session/new; the process stays
 *   up while connected.
 *   While an agent is connected, RetroArch offers itself to it as an
 *   MCP server (a private instance on loopback, see mcp_server.h), so
 *   the agent can read and control RetroArch; requests typed in the
 *   menu are sent with session/prompt and the answer is shown.
 * - HTTP: a local OpenAI-compatible server (GET <url>/v1/models).
 *
 * The list lives in ai_harnesses.cfg next to retroarch.cfg; without
 * one, the well-known agents and local model servers are listed. */

enum ai_harness_transport
{
   AI_HARNESS_TRANSPORT_ACP = 0,
   AI_HARNESS_TRANSPORT_HTTP
};

enum ai_harness_status
{
   AI_HARNESS_STATUS_UNKNOWN = 0,
   AI_HARNESS_STATUS_CHECKING,
   AI_HARNESS_STATUS_AVAILABLE,
   AI_HARNESS_STATUS_ONLINE,
   AI_HARNESS_STATUS_NOT_INSTALLED,
   AI_HARNESS_STATUS_UNSUPPORTED,
   AI_HARNESS_STATUS_AUTH,
   AI_HARNESS_STATUS_OFFLINE
};

typedef struct ai_harness
{
   enum ai_harness_transport transport;
   enum ai_harness_status status;
   char name[64];
   char info[96];      /* agent name and version, or model id */
   char command[256];  /* ACP: command line, run through /bin/sh */
   char url[256];      /* HTTP: base URL */
   char key[256];      /* HTTP: optional bearer token */
} ai_harness_t;

typedef struct ai_harness_state
{
   ai_harness_t list[AI_HARNESS_MAX];
   char reply[AI_HARNESS_REPLY_MAX]; /* last answer */
   char session[128];  /* ACP session id while connected */
   char mcp_token[64]; /* the agent's MCP server token */
   void *prompt_task;  /* retro_task_t of the running prompt */
   unsigned count;
   unsigned generation;
   unsigned conn;      /* counts connections, to tell stale work */
   unsigned mcp_port;  /* the agent's MCP server, 0 when none */
   int prompt_id;
   int active;         /* connected harness, -1 when none */
   int connecting;     /* harness being connected, -1 when none */
   int pid;            /* ACP agent process while connected, -1 */
   int fd_in;          /* its stdin, our write end */
   int fd_out;         /* its stdout, our read end */
   bool loaded;
   bool scanned;
   bool busy;          /* a prompt is running */
   bool prompted;      /* the session was given its context */
} ai_harness_state_t;

ai_harness_state_t *ai_harness_state_get_ptr(void);

/* Reads ai_harnesses.cfg (or the defaults) when not yet loaded. */
void ai_harness_init(void);

/* Rereads the list and checks every harness. */
void ai_harness_refresh(void);

/* Connects to harness @idx in the background; the outcome is shown
 * as a notification and in the menu. */
bool ai_harness_connect(unsigned idx);

void ai_harness_disconnect(void);

const ai_harness_t *ai_harness_get_active(void);

/* Whether the connected harness takes requests (an ACP agent) */
bool ai_harness_can_prompt(void);

/* Sends @text to the connected agent; the answer arrives as a
 * notification and in ai_harness_state_t.reply. */
bool ai_harness_prompt(const char *text);

/* The private MCP server again, for the command slot when the command
 * interfaces are rebuilt; NULL when no agent wants one. */
struct command_handler *ai_harness_mcp_command_new(void);

/* Stops a connected agent; for shutdown. */
void ai_harness_deinit(void);

RETRO_END_DECLS

#endif
