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

/* Local AI harnesses, reached one of two ways, neither needing a key:
 *
 * - ACP: an agent CLI started on this machine and spoken to over its
 *   stdin/stdout with the Agent Client Protocol (JSON-RPC 2.0), as
 *   editors do. The agent runs with the login it already has.
 *   Connecting performs initialize and session/new; the process stays
 *   up while connected.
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
   char session[128];  /* ACP session id while connected */
   unsigned count;
   unsigned generation;
   int active;         /* connected harness, -1 when none */
   int connecting;     /* harness being connected, -1 when none */
   int pid;            /* ACP agent process while connected, -1 */
   int fd_in;          /* its stdin, our write end */
   int fd_out;         /* its stdout, our read end */
   bool loaded;
   bool scanned;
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

/* Stops a connected agent; for shutdown. */
void ai_harness_deinit(void);

RETRO_END_DECLS

#endif
