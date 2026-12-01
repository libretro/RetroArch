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

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef __APPLE__
#include <TargetConditionals.h>
#endif

#include <boolean.h>
#include <retro_miscellaneous.h>
#include <compat/strl.h>
#include <features/features_cpu.h>
#include <file/config_file.h>
#include <file/file_path.h>
#include <formats/rjson.h>
#include <net/net_compat.h>
#include <queues/task_queue.h>
#include <string/stdstring.h>

/* Agents over stdio need fork/exec and pipes: desktop Unix only */
#if (defined(__linux__) && !defined(ANDROID)) \
   || (defined(__APPLE__) && defined(TARGET_OS_OSX) && TARGET_OS_OSX) \
   || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
#define AI_HARNESS_HAVE_ACP 1
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/wait.h>
#endif

#include "ai_harness.h"

#include "../configuration.h"
#include "../msg_hash.h"
#include "../paths.h"
#include "../runloop.h"
#include "../verbosity.h"
#include "../version.h"
#include "../tasks/tasks_internal.h"

#ifdef HAVE_MCP
#include "../command.h"
#include "../input/input_driver.h"
#include "mcp_server.h"
#ifdef HAVE_CRYPTO
#include <crypto/crypto.h>
#include <crypto/kdf.h>
#endif
#endif

#ifdef HAVE_MENU
#include "../msg_hash_lbl_str.h"
#include "../menu/menu_driver.h"
#include "../menu/menu_entries.h"
#endif

#define AI_HARNESS_TAG_GEN_MASK  0xFFFFFFu
#define AI_ACP_TIMEOUT_USEC      (90 * 1000000LL)
#define AI_ACP_PARK_USEC         20000
#define AI_ACP_PROMPT_USEC       (20 * 60 * 1000000LL)
#define AI_MCP_PORT_FIRST        55440
#define AI_MCP_PORT_LAST         55459
#define AI_ACP_LINE_MAX          (16 * 1024 * 1024)
#define AI_ACP_DEPTH_MAX         32

static ai_harness_state_t ai_harness_st;
static bool ai_harness_st_init;

/* Agents that speak ACP over stdio, and local OpenAI-compatible
 * servers; none needs a key */
static const struct
{
   const char *name;
   const char *command;
   const char *url;
} ai_harness_defaults[] = {
   { "Hermes Agent", "hermes acp",                NULL },
   { "OpenCode",     "opencode acp",              NULL },
   { "Gemini CLI",   "gemini --experimental-acp", NULL },
   { "Claude Code",  "claude-code-acp",           NULL },
   { "Codex",        "codex-acp",                 NULL },
   { "Ollama",       NULL, "http://127.0.0.1:11434"    },
   { "LM Studio",    NULL, "http://127.0.0.1:1234"     }
};

ai_harness_state_t *ai_harness_state_get_ptr(void)
{
   if (!ai_harness_st_init)
   {
      ai_harness_st.active     = -1;
      ai_harness_st.connecting = -1;
      ai_harness_st.pid        = -1;
      ai_harness_st.fd_in      = -1;
      ai_harness_st.fd_out     = -1;
      ai_harness_st_init       = true;
   }
   return &ai_harness_st;
}

static void ai_harness_cfg_path(char *s, size_t len)
{
   const char *cfg = path_get(RARCH_PATH_CONFIG);

   if (cfg && *cfg)
   {
      char dir[DIR_MAX_LENGTH];
      fill_pathname_basedir(dir, cfg, sizeof(dir));
      fill_pathname_join_special(s, dir, AI_HARNESS_FILE, len);
   }
   else
      strlcpy(s, AI_HARNESS_FILE, len);
}

static void ai_harness_menu_refresh(void)
{
#ifdef HAVE_MENU
   const char *path             = NULL;
   const char *label            = NULL;
   unsigned menu_type           = 0;
   enum msg_hash_enums enum_idx = MSG_UNKNOWN;
   struct menu_state *menu_st   = menu_state_get_ptr();

   menu_entries_get_last_stack(&path, &label, &menu_type, &enum_idx, NULL);

   if (string_is_equal(label, MENU_ENUM_LABEL_AI_TAB_STR))
      menu_st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                      | MENU_ST_FLAG_PREVENT_POPULATE;
#endif
}

static void ai_harness_notify(enum msg_hash_enums msg,
      const char *name, const char *detail)
{
   char s[256];
   size_t _len = strlcpy(s, msg_hash_to_str(msg), sizeof(s));

   if (name && *name && _len < sizeof(s))
   {
      _len += strlcpy(s + _len, ": ", sizeof(s) - _len);
      if (_len < sizeof(s))
         _len += strlcpy(s + _len, name, sizeof(s) - _len);
   }
   if (detail && *detail && _len < sizeof(s))
   {
      _len += strlcpy(s + _len, " (", sizeof(s) - _len);
      if (_len < sizeof(s))
         _len += strlcpy(s + _len, detail, sizeof(s) - _len);
      if (_len < sizeof(s))
         _len += strlcpy(s + _len, ")", sizeof(s) - _len);
   }
   if (_len >= sizeof(s))
      _len = sizeof(s) - 1;

   RARCH_LOG("[AI] %s.\n", s);
   runloop_msg_queue_push(s, _len, 1, 180, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
}

/* ---------------------------------------------------------------------
 * RetroArch as an MCP server for the connected agent
 * ------------------------------------------------------------------- */

/* A private instance of the MCP server, on loopback with a token of its
 * own, lives in its own command slot while an agent is connected: the
 * agent gets RetroArch's tools without the user enabling or
 * configuring the MCP server. */
static void ai_harness_mcp_token(char *s, size_t len)
{
   uint8_t raw[24];
   unsigned i;
   bool ok = false;

#if defined(HAVE_MCP) && defined(HAVE_CRYPTO)
   ok = crypto_random_bytes(raw, sizeof(raw)) == 0;
#endif
   if (!ok)
   {
      /* No random source: the token keeps other local programs from
       * guessing, not a determined local attacker */
      uint32_t x = (uint32_t)cpu_features_get_time_usec()
         ^ (uint32_t)(uintptr_t)s ^ (uint32_t)rand();
      for (i = 0; i < sizeof(raw); i++)
      {
         x      = x * 1664525u + 1013904223u;
         raw[i] = (uint8_t)(x >> 24);
      }
   }
   s[0] = '\0';
   for (i = 0; i < sizeof(raw) && 2 * i + 3 <= len; i++)
      snprintf(s + 2 * i, 3, "%02x", raw[i]);
#if defined(HAVE_MCP) && defined(HAVE_CRYPTO)
   crypto_memzero(raw, sizeof(raw));
#endif
}

struct command_handler *ai_harness_mcp_command_new(void)
{
#ifdef HAVE_MCP
   ai_harness_state_t *st = ai_harness_state_get_ptr();
   if (st->mcp_port && *st->mcp_token)
      return command_mcp_new((uint16_t)st->mcp_port, "127.0.0.1",
            st->mcp_token);
#endif
   return NULL;
}

static bool ai_harness_mcp_start(void)
{
#ifdef HAVE_MCP
   unsigned port;
   ai_harness_state_t *st = ai_harness_state_get_ptr();

   if (st->mcp_port)
      return true;

   ai_harness_mcp_token(st->mcp_token, sizeof(st->mcp_token));
   for (port = AI_MCP_PORT_FIRST; port <= AI_MCP_PORT_LAST; port++)
   {
      command_t *cmd = command_mcp_new((uint16_t)port, "127.0.0.1",
            st->mcp_token);
      if (cmd)
      {
         st->mcp_port = port;
         input_driver_command_set(CMD_DRIVER_SLOT_AI, cmd);
         RARCH_LOG("[AI] RetroArch MCP server for the agent on "
               "127.0.0.1:%u.\n", port);
         return true;
      }
   }
   st->mcp_token[0] = '\0';
   RARCH_WARN("[AI] No port for the agent's MCP server.\n");
#endif
   return false;
}

static void ai_harness_mcp_stop(void)
{
#ifdef HAVE_MCP
   ai_harness_state_t *st = ai_harness_state_get_ptr();
   if (!st->mcp_port)
      return;
   input_driver_command_set(CMD_DRIVER_SLOT_AI, NULL);
   st->mcp_port     = 0;
   st->mcp_token[0] = '\0';
#endif
}

/* ---------------------------------------------------------------------
 * The list
 * ------------------------------------------------------------------- */

/* Takes the slot after the last one, filled in place */
static void ai_harness_commit(ai_harness_state_t *st)
{
   ai_harness_t *h = &st->list[st->count];
   size_t _len     = strlen(h->url);

   while (_len > 0 && h->url[_len - 1] == '/')
      h->url[--_len] = '\0';

   if (*h->command)
      h->transport = AI_HARNESS_TRANSPORT_ACP;
   else if (_len)
      h->transport = AI_HARNESS_TRANSPORT_HTTP;
   else
      return;

   if (!*h->name)
      strlcpy(h->name, *h->command ? h->command : h->url,
            sizeof(h->name));
   h->status = AI_HARNESS_STATUS_UNKNOWN;
   st->count++;
}

static void ai_harness_write_defaults(const ai_harness_state_t *st,
      const char *path)
{
   unsigned i;
   config_file_t *conf = config_file_new_alloc();

   if (!conf)
      return;

   config_set_uint(conf, "ai_harness_count", st->count);
   for (i = 0; i < st->count; i++)
   {
      char key[48];
      const ai_harness_t *h = &st->list[i];

      snprintf(key, sizeof(key), "ai_harness_%u_name", i);
      config_set_string(conf, key, h->name);
      if (h->transport == AI_HARNESS_TRANSPORT_ACP)
      {
         snprintf(key, sizeof(key), "ai_harness_%u_command", i);
         config_set_string(conf, key, h->command);
      }
      else
      {
         snprintf(key, sizeof(key), "ai_harness_%u_url", i);
         config_set_string(conf, key, h->url);
      }
   }

   if (!config_file_write(conf, path, true))
      RARCH_ERR("[AI] Could not write \"%s\".\n", path);
   config_file_free(conf);
}

/* Keeps the connected harness across a reload when it is still listed */
static void ai_harness_load(ai_harness_state_t *st)
{
   char path[PATH_MAX_LENGTH];
   char active[64];
   unsigned i;
   config_file_t *conf = NULL;

   active[0] = '\0';
   if (st->active >= 0 && (unsigned)st->active < st->count)
      strlcpy(active, st->list[st->active].name, sizeof(active));

   st->count  = 0;
   st->active = -1;

   ai_harness_cfg_path(path, sizeof(path));

   if (path_is_valid(path))
      conf = config_file_new_from_path_to_string(path);

   if (conf)
   {
      unsigned count = 0;

      config_get_uint(conf, "ai_harness_count", &count);

      for (i = 0; i < count && st->count < AI_HARNESS_MAX; i++)
      {
         char key[48];
         ai_harness_t *h = &st->list[st->count];

         memset(h, 0, sizeof(*h));
         snprintf(key, sizeof(key), "ai_harness_%u_command", i);
         config_get_array(conf, key, h->command, sizeof(h->command));
         snprintf(key, sizeof(key), "ai_harness_%u_url", i);
         config_get_array(conf, key, h->url, sizeof(h->url));
         snprintf(key, sizeof(key), "ai_harness_%u_name", i);
         config_get_array(conf, key, h->name, sizeof(h->name));
         snprintf(key, sizeof(key), "ai_harness_%u_key", i);
         config_get_array(conf, key, h->key, sizeof(h->key));

         ai_harness_commit(st);
      }

      config_file_free(conf);
   }

   if (!st->count)
   {
      for (i = 0; i < ARRAY_SIZE(ai_harness_defaults); i++)
      {
         ai_harness_t *h = &st->list[st->count];

         memset(h, 0, sizeof(*h));
         strlcpy(h->name, ai_harness_defaults[i].name, sizeof(h->name));
         if (ai_harness_defaults[i].command)
            strlcpy(h->command, ai_harness_defaults[i].command,
                  sizeof(h->command));
         if (ai_harness_defaults[i].url)
            strlcpy(h->url, ai_harness_defaults[i].url, sizeof(h->url));
         ai_harness_commit(st);
      }

      /* Something to edit */
      if (!path_is_valid(path))
         ai_harness_write_defaults(st, path);
   }

   if (*active)
      for (i = 0; i < st->count; i++)
         if (string_is_equal(st->list[i].name, active))
         {
            st->active = (int)i;
            break;
         }

   st->loaded = true;
}

/* ---------------------------------------------------------------------
 * ACP over stdio
 * ------------------------------------------------------------------- */

#ifdef AI_HARNESS_HAVE_ACP
/* The PATH plus the directories a desktop session may leave off it,
 * where agent CLIs install themselves */
static size_t ai_acp_search_path(char *s, size_t len)
{
   static const char *const extra[] = {
      "/.local/bin", "/.npm-global/bin", "/.bun/bin",
      "/.cargo/bin", "/go/bin"
   };
   unsigned i;
   const char *path = getenv("PATH");
   const char *home = getenv("HOME");
   size_t _len      = strlcpy(s, (path && *path)
         ? path : "/usr/local/bin:/usr/bin:/bin", len);

   if (home && *home)
      for (i = 0; i < ARRAY_SIZE(extra) && _len < len; i++)
      {
         _len += strlcpy(s + _len, ":", len - _len);
         if (_len < len)
            _len += strlcpy(s + _len, home, len - _len);
         if (_len < len)
            _len += strlcpy(s + _len, extra[i], len - _len);
      }
   if (_len < len)
      _len += strlcpy(s + _len, ":/usr/local/bin:/opt/homebrew/bin",
            len - _len);
   return (_len < len) ? _len : len - 1;
}

/* Whether the program of @command can be run */
static bool ai_acp_command_exists(const char *command)
{
   char prog[256];
   char search[2048];
   char *save = NULL;
   char *dir;
   size_t i   = 0;

   while (*command == ' ')
      command++;
   while (command[i] && command[i] != ' ' && i < sizeof(prog) - 1)
   {
      prog[i] = command[i];
      i++;
   }
   prog[i] = '\0';

   if (!*prog)
      return false;
   if (strchr(prog, '/'))
      return access(prog, X_OK) == 0;

   ai_acp_search_path(search, sizeof(search));

   for (dir = strtok_r(search, ":", &save); dir;
         dir = strtok_r(NULL, ":", &save))
   {
      char full[PATH_MAX_LENGTH];
      if (!*dir)
         continue;
      fill_pathname_join_special(full, dir, prog, sizeof(full));
      if (access(full, X_OK) == 0)
         return true;
   }
   return false;
}

/* Starts @command through /bin/sh in its own process group, its
 * stdin and stdout piped to us and stderr discarded */
static int ai_acp_spawn(const char *command, int *fd_in, int *fd_out)
{
   char search[2048];
   char line[300];
   int to_child[2];
   int from_child[2];
   pid_t pid;

   if (pipe(to_child) != 0)
      return -1;
   if (pipe(from_child) != 0)
   {
      close(to_child[0]);
      close(to_child[1]);
      return -1;
   }

   /* Built before the fork, so the child only redirects and execs */
   ai_acp_search_path(search, sizeof(search));
   snprintf(line, sizeof(line), "exec %s", command);

   if ((pid = fork()) < 0)
   {
      close(to_child[0]);
      close(to_child[1]);
      close(from_child[0]);
      close(from_child[1]);
      return -1;
   }

   if (pid == 0)
   {
      int null_fd = open("/dev/null", O_WRONLY);

      setsid();
      dup2(to_child[0], STDIN_FILENO);
      dup2(from_child[1], STDOUT_FILENO);
      if (null_fd >= 0)
         dup2(null_fd, STDERR_FILENO);
      close(to_child[0]);
      close(to_child[1]);
      close(from_child[0]);
      close(from_child[1]);
      if (null_fd > STDERR_FILENO)
         close(null_fd);
      setenv("PATH", search, 1);
      signal(SIGPIPE, SIG_DFL);
      execl("/bin/sh", "sh", "-c", line, (char*)NULL);
      _exit(127);
   }

   close(to_child[0]);
   close(from_child[1]);

   fcntl(to_child[1],   F_SETFD, FD_CLOEXEC);
   fcntl(from_child[0], F_SETFD, FD_CLOEXEC);
   fcntl(from_child[0], F_SETFL,
         fcntl(from_child[0], F_GETFL) | O_NONBLOCK);

   *fd_in  = to_child[1];
   *fd_out = from_child[0];
   return (int)pid;
}

/* Closes the pipes and ends the agent's process group */
static void ai_acp_stop(int pid, int fd_in, int fd_out)
{
   if (fd_in >= 0)
      close(fd_in);
   if (fd_out >= 0)
      close(fd_out);
   if (pid > 0)
   {
      kill(-(pid_t)pid, SIGTERM);
      if (waitpid((pid_t)pid, NULL, WNOHANG) == 0)
      {
         kill(-(pid_t)pid, SIGKILL);
         waitpid((pid_t)pid, NULL, 0);
      }
   }
}

static bool ai_acp_write(int fd, const char *s, size_t len)
{
   while (len)
   {
      ssize_t n = write(fd, s, len);
      if (n < 0)
      {
         if (errno == EINTR)
            continue;
         return false;
      }
      s   += n;
      len -= (size_t)n;
   }
   return true;
}

/* JSON string body for @in: quotes, backslashes and controls escaped */
static void ai_acp_json_escape(char *s, size_t len, const char *in)
{
   size_t o = 0;
   for (; *in && o + 7 < len; in++)
   {
      unsigned char c = (unsigned char)*in;
      if (c == '"' || c == '\\')
      {
         s[o++] = '\\';
         s[o++] = (char)c;
      }
      else if (c < 0x20)
         o += snprintf(s + o, len - o, "\\u%04x", c);
      else
         s[o++] = (char)c;
   }
   s[o] = '\0';
}

/* Walks one JSON document and hands every scalar to @visit with its
 * dotted path ("params.update.content.text"); an array adds "[]" to
 * its key and @elem is the element of the innermost array. */
typedef void (*ai_json_visit_t)(void *ud, const char *path,
      enum rjson_type type, rjson_t *json, int elem);

typedef struct ai_json_walker
{
   char path[256];
   size_t base[AI_ACP_DEPTH_MAX + 1];
   int elem[AI_ACP_DEPTH_MAX + 1];
   bool is_obj[AI_ACP_DEPTH_MAX + 1];
   bool want_key[AI_ACP_DEPTH_MAX + 1];
} ai_json_walker_t;

static void ai_json_walk(ai_json_walker_t *w, const char *buf, size_t len,
      ai_json_visit_t visit, void *ud)
{
   enum rjson_type type;
   int depth     = 0;
   rjson_t *json = rjson_open_buffer(buf, len);

   if (!json)
      return;

   w->path[0]     = '\0';
   w->base[0]     = 0;
   w->elem[0]     = -1;
   w->is_obj[0]   = false;
   w->want_key[0] = false;

   while (     (type = rjson_next(json)) != RJSON_DONE
            && type != RJSON_ERROR)
   {
      bool in_obj = depth > 0 && w->is_obj[depth];

      if (type == RJSON_OBJECT_END || type == RJSON_ARRAY_END)
      {
         if (depth == 0)
            break;
         depth--;
         w->path[w->base[depth]] = '\0';
         if (depth > 0 && w->is_obj[depth])
            w->want_key[depth] = true;
         else if (depth > 0)
            w->elem[depth]++;
         continue;
      }

      /* A key */
      if (in_obj && w->want_key[depth] && type == RJSON_STRING)
      {
         size_t _len = w->base[depth];
         if (_len && _len < sizeof(w->path))
            _len += strlcpy(w->path + _len, ".", sizeof(w->path) - _len);
         if (_len < sizeof(w->path))
            strlcpy(w->path + _len, rjson_get_string(json, NULL),
                  sizeof(w->path) - _len);
         w->want_key[depth] = false;
         continue;
      }

      if (type == RJSON_OBJECT || type == RJSON_ARRAY)
      {
         size_t _len = strlen(w->path);
         if (depth >= AI_ACP_DEPTH_MAX)
            break;
         if (type == RJSON_ARRAY && _len < sizeof(w->path))
            _len += strlcpy(w->path + _len, "[]", sizeof(w->path) - _len);
         if (_len >= sizeof(w->path))
            _len = sizeof(w->path) - 1;
         depth++;
         w->base[depth]     = _len;
         w->is_obj[depth]   = (type == RJSON_OBJECT);
         w->want_key[depth] = (type == RJSON_OBJECT);
         w->elem[depth]     = (type == RJSON_ARRAY) ? 0 : w->elem[depth - 1];
         continue;
      }

      visit(ud, w->path, type, json, w->elem[depth]);

      if (depth > 0)
      {
         w->path[w->base[depth]] = '\0';
         if (w->is_obj[depth])
            w->want_key[depth] = true;
         else
            w->elem[depth]++;
      }
   }

   rjson_free(json);
}

/* What one JSON-RPC message from the agent carries */
typedef struct ai_acp_msg
{
   int id;
   int perm_elem_allow;
   int perm_elem_always;
   int perm_elem_reject;
   bool has_id;
   bool id_is_str;
   bool is_error;
   char id_str[64];
   char method[48];
   char message[160];
   char session[128];
   char agent_name[64];
   char agent_version[32];
   char stop_reason[32];
   char update[40];      /* params.update.sessionUpdate */
   char status[24];      /* params.update.status */
   char title[160];      /* tool call title */
   char opt_allow[64];
   char opt_always[64];
   char opt_reject[64];
   char kind[8][24];     /* params.options[].kind by element */
   char optid[8][64];    /* params.options[].optionId by element */
   char *text;           /* params.update.content.text, heap */
   size_t text_len;
   size_t text_cap;
} ai_acp_msg_t;

static void ai_acp_visit(void *ud, const char *path,
      enum rjson_type type, rjson_t *json, int elem)
{
   ai_acp_msg_t *m = (ai_acp_msg_t*)ud;
   const char *str;
   size_t _len     = 0;

   if (string_is_equal(path, "id"))
   {
      m->has_id = true;
      if (type == RJSON_NUMBER)
         m->id  = rjson_get_int(json);
      else if (type == RJSON_STRING)
      {
         m->id_is_str = true;
         strlcpy(m->id_str, rjson_get_string(json, NULL), sizeof(m->id_str));
      }
      return;
   }
   if (!strncmp(path, "error.", 6))
      m->is_error = true;
   if (type != RJSON_STRING)
      return;

   str = rjson_get_string(json, &_len);

   if (string_is_equal(path, "method"))
      strlcpy(m->method, str, sizeof(m->method));
   else if (string_is_equal(path, "error.message"))
      strlcpy(m->message, str, sizeof(m->message));
   else if (string_is_equal(path, "result.sessionId"))
      strlcpy(m->session, str, sizeof(m->session));
   else if (string_is_equal(path, "result.agentInfo.name"))
      strlcpy(m->agent_name, str, sizeof(m->agent_name));
   else if (string_is_equal(path, "result.agentInfo.version"))
      strlcpy(m->agent_version, str, sizeof(m->agent_version));
   else if (string_is_equal(path, "result.stopReason"))
      strlcpy(m->stop_reason, str, sizeof(m->stop_reason));
   else if (string_is_equal(path, "params.update.sessionUpdate"))
      strlcpy(m->update, str, sizeof(m->update));
   else if (string_is_equal(path, "params.update.status"))
      strlcpy(m->status, str, sizeof(m->status));
   else if (     string_is_equal(path, "params.update.title")
            || string_is_equal(path, "params.toolCall.title"))
      strlcpy(m->title, str, sizeof(m->title));
   else if (     string_is_equal(path, "params.options[].kind")
            && elem >= 0 && elem < 8)
      strlcpy(m->kind[elem], str, sizeof(m->kind[elem]));
   else if (     string_is_equal(path, "params.options[].optionId")
            && elem >= 0 && elem < 8)
      strlcpy(m->optid[elem], str, sizeof(m->optid[elem]));
   else if (string_is_equal(path, "params.update.content.text") && m->text)
   {
      if (m->text_len + _len + 1 > m->text_cap)
         _len = (m->text_cap > m->text_len + 1)
            ? m->text_cap - m->text_len - 1 : 0;
      memcpy(m->text + m->text_len, str, _len);
      m->text_len            += _len;
      m->text[m->text_len]    = '\0';
   }
}

/* @text: where content text goes, or NULL */
static void ai_acp_msg_parse(ai_json_walker_t *w, ai_acp_msg_t *m,
      const char *line, size_t len, char *text, size_t text_cap)
{
   unsigned i;

   memset(m, 0, sizeof(*m));
   m->text     = text;
   m->text_cap = text_cap;
   if (text && text_cap)
      text[0]  = '\0';

   ai_json_walk(w, line, len, ai_acp_visit, m);

   for (i = 0; i < 8; i++)
   {
      if (!*m->optid[i])
         continue;
      if (!*m->opt_allow && string_is_equal(m->kind[i], "allow_once"))
         strlcpy(m->opt_allow, m->optid[i], sizeof(m->opt_allow));
      else if (!*m->opt_always && string_is_equal(m->kind[i], "allow_always"))
         strlcpy(m->opt_always, m->optid[i], sizeof(m->opt_always));
      else if (!*m->opt_reject && !strncmp(m->kind[i], "reject", 6))
         strlcpy(m->opt_reject, m->optid[i], sizeof(m->opt_reject));
   }
}

/* The id of @m as JSON: a number, or a quoted string */
static void ai_acp_msg_id(const ai_acp_msg_t *m, char *s, size_t len)
{
   if (m->id_is_str)
   {
      char esc[140];
      ai_acp_json_escape(esc, sizeof(esc), m->id_str);
      snprintf(s, len, "\"%s\"", esc);
   }
   else
      snprintf(s, len, "%d", m->id);
}

enum ai_acp_phase
{
   AI_ACP_PHASE_INITIALIZE = 0,
   AI_ACP_PHASE_SESSION,
   AI_ACP_PHASE_PROMPT,
   AI_ACP_PHASE_DONE,
   AI_ACP_PHASE_FAILED
};

/* One exchange with the agent, run as a task: the handshake
 * (initialize, session/new) or a prompt (session/prompt) */
typedef struct ai_acp_job
{
   ai_json_walker_t walker;
   ai_acp_msg_t msg;
   retro_time_t deadline;
   char *buf;
   char *chunk;          /* text of the message being handled */
   char *reply;          /* the answer, gathered from chunks */
   size_t len;
   size_t cap;
   size_t reply_len;
   enum ai_acp_phase phase;
   unsigned idx;
   unsigned generation;
   unsigned conn;        /* ai_harness_state_t.conn it belongs to */
   unsigned mcp_port;
   int pid;
   int fd_in;
   int fd_out;
   int prompt_id;
   bool owns_process;    /* handshake: the process is the job's */
   bool mcp_offered;
   char info[96];
   char session[128];
   char error[160];
   char mcp_token[64];
} ai_acp_job_t;

#define AI_ACP_CHUNK_MAX   8192
#define AI_ACP_REPLY_MAX   (AI_HARNESS_REPLY_MAX - 1)

static ai_acp_job_t *ai_acp_job_new(void)
{
   ai_acp_job_t *job = (ai_acp_job_t*)calloc(1, sizeof(*job));
   if (!job)
      return NULL;
   job->chunk = (char*)malloc(AI_ACP_CHUNK_MAX);
   job->reply = (char*)malloc(AI_ACP_REPLY_MAX + 1);
   if (!job->chunk || !job->reply)
   {
      free(job->chunk);
      free(job->reply);
      free(job);
      return NULL;
   }
   job->reply[0] = '\0';
   job->pid      = -1;
   job->fd_in    = -1;
   job->fd_out   = -1;
   return job;
}

static void ai_acp_job_free(ai_acp_job_t *job)
{
   free(job->buf);
   free(job->chunk);
   free(job->reply);
   free(job);
}

static void ai_acp_fail(ai_acp_job_t *job, const char *why)
{
   strlcpy(job->error, why, sizeof(job->error));
   job->phase = AI_ACP_PHASE_FAILED;
}

static void ai_acp_send_session_new(ai_acp_job_t *job, int id,
      bool with_mcp)
{
   char mcp[256];
   char *msg, *cwd;
   const char *home = getenv("HOME");
   size_t cap       = PATH_MAX_LENGTH * 2 + 512;
   int n;

   msg = (char*)malloc(cap);
   cwd = (char*)malloc(PATH_MAX_LENGTH);
   if (!msg || !cwd)
   {
      free(msg);
      free(cwd);
      ai_acp_fail(job, "out of memory");
      return;
   }

   ai_acp_json_escape(cwd, PATH_MAX_LENGTH, (home && *home) ? home : "/");

   /* RetroArch itself, as an MCP server the agent may use */
   mcp[0] = '\0';
   if (with_mcp && job->mcp_port)
      snprintf(mcp, sizeof(mcp),
            "{\"type\":\"http\",\"name\":\"retroarch\","
            "\"url\":\"http://127.0.0.1:%u/mcp\","
            "\"headers\":[{\"name\":\"Authorization\","
            "\"value\":\"Bearer %s\"}]}",
            job->mcp_port, job->mcp_token);
   job->mcp_offered = (*mcp != '\0');

   n = snprintf(msg, cap,
         "{\"jsonrpc\":\"2.0\",\"id\":%d,\"method\":\"session/new\","
         "\"params\":{\"cwd\":\"%s\",\"mcpServers\":[%s]}}\n",
         id, cwd, mcp);

   if (     n <= 0 || (size_t)n >= cap
         || !ai_acp_write(job->fd_in, msg, (size_t)n))
      ai_acp_fail(job, "write failed");
   else
      job->phase = AI_ACP_PHASE_SESSION;
   free(msg);
   free(cwd);
}

/* Answers what the agent asks of us while it works */
static void ai_acp_answer_request(ai_acp_job_t *job, const ai_acp_msg_t *m)
{
   char id[80];
   char out[512];
   int n;

   ai_acp_msg_id(m, id, sizeof(id));

   if (string_is_equal(m->method, "session/request_permission"))
   {
      const char *opt = *m->opt_allow ? m->opt_allow : m->opt_always;
      char esc[140];

      /* The request came from the user at the TV: what the agent
       * does for it is allowed, and shown */
      if (*opt)
      {
         ai_acp_json_escape(esc, sizeof(esc), opt);
         n = snprintf(out, sizeof(out),
               "{\"jsonrpc\":\"2.0\",\"id\":%s,\"result\":{\"outcome\":"
               "{\"outcome\":\"selected\",\"optionId\":\"%s\"}}}\n",
               id, esc);
         RARCH_LOG("[AI] Allowed: %s.\n", m->title);
      }
      else
         n = snprintf(out, sizeof(out),
               "{\"jsonrpc\":\"2.0\",\"id\":%s,\"result\":{\"outcome\":"
               "{\"outcome\":\"cancelled\"}}}\n", id);
   }
   else
      n = snprintf(out, sizeof(out),
            "{\"jsonrpc\":\"2.0\",\"id\":%s,\"error\":{\"code\":-32601,"
            "\"message\":\"Method not found\"}}\n", id);

   if (n > 0 && (size_t)n < sizeof(out))
      ai_acp_write(job->fd_in, out, (size_t)n);
}

/* A worker may queue a message: shown by the main thread */
static void ai_acp_progress(const char *prefix, const char *what)
{
   char s[200];
   size_t _len = strlcpy(s, prefix, sizeof(s));
   if (_len < sizeof(s))
      _len += strlcpy(s + _len, what, sizeof(s) - _len);
   if (_len >= sizeof(s))
      _len = sizeof(s) - 1;
   runloop_msg_queue_push(s, _len, 1, 120, false, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
}

static void ai_acp_handle_line(ai_acp_job_t *job,
      const char *line, size_t len)
{
   ai_acp_msg_t *m = &job->msg;

   ai_acp_msg_parse(&job->walker, m, line, len,
         job->chunk, AI_ACP_CHUNK_MAX);

   /* A request from the agent */
   if (*m->method && m->has_id)
   {
      ai_acp_answer_request(job, m);
      if (*m->title)
         ai_acp_progress("AI: ", m->title);
      return;
   }

   /* A notification */
   if (*m->method)
   {
      if (     job->phase != AI_ACP_PHASE_PROMPT
            || !string_is_equal(m->method, "session/update"))
         return;
      if (     string_is_equal(m->update, "agent_message_chunk")
            && m->text_len)
      {
         size_t room = AI_ACP_REPLY_MAX - job->reply_len;
         size_t _len = (m->text_len < room) ? m->text_len : room;
         memcpy(job->reply + job->reply_len, m->text, _len);
         job->reply_len               += _len;
         job->reply[job->reply_len]    = '\0';
      }
      else if (string_is_equal(m->update, "tool_call") && *m->title)
      {
         RARCH_LOG("[AI] Tool: %s.\n", m->title);
         ai_acp_progress("AI: ", m->title);
      }
      return;
   }

   if (!m->has_id || m->id_is_str)
      return;

   if (m->is_error)
   {
      /* An agent that will not take RetroArch's MCP server still
       * gets a session */
      if (     job->phase == AI_ACP_PHASE_SESSION
            && job->mcp_offered && m->id == 2)
      {
         RARCH_WARN("[AI] Agent refused the MCP server: %s.\n",
               *m->message ? m->message : "error");
         ai_acp_send_session_new(job, 3, false);
         return;
      }
      ai_acp_fail(job, *m->message ? m->message : "error");
      return;
   }

   switch (job->phase)
   {
      case AI_ACP_PHASE_INITIALIZE:
         if (m->id != 1)
            break;
         if (*m->agent_name)
            snprintf(job->info, sizeof(job->info), "%s%s%s",
                  m->agent_name, *m->agent_version ? " " : "",
                  m->agent_version);
         ai_acp_send_session_new(job, 2, true);
         break;
      case AI_ACP_PHASE_SESSION:
         if (m->id != 2 && m->id != 3)
            break;
         if (!*m->session)
         {
            ai_acp_fail(job, "no session");
            break;
         }
         if (m->id == 3)
            job->mcp_offered = false;
         strlcpy(job->session, m->session, sizeof(job->session));
         job->phase = AI_ACP_PHASE_DONE;
         break;
      case AI_ACP_PHASE_PROMPT:
         if (m->id == job->prompt_id)
         {
            if (*m->stop_reason)
               strlcpy(job->info, m->stop_reason, sizeof(job->info));
            job->phase = AI_ACP_PHASE_DONE;
         }
         break;
      default:
         break;
   }
}

/* Reads what the agent wrote and handles each complete line */
static void ai_acp_pump(ai_acp_job_t *job)
{
   for (;;)
   {
      ssize_t n;
      size_t start, i;

      if (job->cap - job->len < 4096)
      {
         size_t cap = job->cap ? job->cap * 2 : 16384;
         char  *buf;
         if (cap > AI_ACP_LINE_MAX)
         {
            ai_acp_fail(job, "reply too long");
            return;
         }
         if (!(buf = (char*)realloc(job->buf, cap)))
         {
            ai_acp_fail(job, "out of memory");
            return;
         }
         job->buf = buf;
         job->cap = cap;
      }

      n = read(job->fd_out, job->buf + job->len, job->cap - job->len - 1);
      if (n < 0)
      {
         if (errno == EINTR)
            continue;
         return;   /* EAGAIN: nothing more for now */
      }
      if (n == 0)
      {
         ai_acp_fail(job, "agent exited");
         return;
      }
      job->len += (size_t)n;

      start = 0;
      for (i = 0; i < job->len; i++)
      {
         if (job->buf[i] != '\n')
            continue;
         job->buf[i] = '\0';
         if (i > start)
            ai_acp_handle_line(job, job->buf + start, i - start);
         start = i + 1;
         if (     job->phase == AI_ACP_PHASE_DONE
               || job->phase == AI_ACP_PHASE_FAILED)
            return;
      }
      if (start)
      {
         memmove(job->buf, job->buf + start, job->len - start);
         job->len -= start;
      }
   }
}

static void ai_acp_task_handler(retro_task_t *task)
{
   ai_acp_job_t *job = (ai_acp_job_t*)task->state;

   if ((task_get_flags(task) & RETRO_TASK_FLG_CANCELLED) > 0)
      ai_acp_fail(job, "cancelled");
   else
      ai_acp_pump(job);

   if (     job->phase != AI_ACP_PHASE_DONE
         && job->phase != AI_ACP_PHASE_FAILED
         && cpu_features_get_time_usec() > job->deadline)
      ai_acp_fail(job, "timed out");

   if (     job->phase == AI_ACP_PHASE_DONE
         || job->phase == AI_ACP_PHASE_FAILED)
   {
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
      return;
   }

   task_queue_park(task, AI_ACP_PARK_USEC);
}

static void ai_acp_task_cleanup(retro_task_t *task)
{
   ai_harness_state_t *st = ai_harness_state_get_ptr();
   ai_acp_job_t *job      = (ai_acp_job_t*)task->state;

   if (!job)
      return;
   /* A handshake that did not hand its process over, or a prompt
    * whose connection was closed while it ran, ends the agent */
   if (job->owns_process || job->conn != st->conn)
      if (job->pid > 0 || job->fd_in >= 0 || job->fd_out >= 0)
         ai_acp_stop(job->pid, job->fd_in, job->fd_out);
   if (st->prompt_task == (void*)task)
      st->prompt_task = NULL;
   ai_acp_job_free(job);
   task->state = NULL;
}

/* Main thread: the connection moves to the state, or is reported */
static void ai_acp_connect_callback(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   ai_harness_state_t *st = ai_harness_state_get_ptr();
   ai_acp_job_t *job      = (ai_acp_job_t*)task->state;
   ai_harness_t *h;

   if (     !job
         || job->generation != st->generation
         || job->idx >= st->count
         || st->connecting != (int)job->idx)
      return;

   h              = &st->list[job->idx];
   st->connecting = -1;

   if (job->phase != AI_ACP_PHASE_DONE)
   {
      h->status = AI_HARNESS_STATUS_OFFLINE;
      ai_harness_mcp_stop();
      ai_harness_notify(MSG_AI_HARNESS_CONNECT_FAILED, h->name, job->error);
      ai_harness_menu_refresh();
      return;
   }

   st->pid           = job->pid;
   st->fd_in         = job->fd_in;
   st->fd_out        = job->fd_out;
   st->active        = (int)job->idx;
   st->conn++;
   st->prompted      = false;
   st->reply[0]      = '\0';
   job->owns_process = false;
   job->conn         = st->conn;
   strlcpy(st->session, job->session, sizeof(st->session));
   if (*job->info)
      strlcpy(h->info, job->info, sizeof(h->info));
   h->status         = AI_HARNESS_STATUS_ONLINE;
   if (!job->mcp_offered)
      ai_harness_mcp_stop();

   RARCH_LOG("[AI] ACP session \"%s\"%s.\n", st->session,
         job->mcp_offered ? ", RetroArch offered as MCP server" : "");
   ai_harness_notify(MSG_AI_HARNESS_CONNECTED, h->name, h->info);
   ai_harness_menu_refresh();
}

static bool ai_acp_push(ai_acp_job_t *job, retro_task_callback_t cb,
      retro_task_t **out)
{
   retro_task_t *task = task_init();

   if (!task)
      return false;
   task->handler  = ai_acp_task_handler;
   task->callback = cb;
   task->cleanup  = ai_acp_task_cleanup;
   task->state    = job;
   task_set_flags(task, RETRO_TASK_FLG_MUTE, true);
   if (out)
      *out = task;
   task_queue_push(task);
   return true;
}

static bool ai_acp_connect(unsigned idx)
{
   static const char init[] =
      "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\","
      "\"params\":{\"protocolVersion\":1,"
      "\"clientCapabilities\":{\"fs\":{\"readTextFile\":false,"
      "\"writeTextFile\":false},\"terminal\":false},"
      "\"clientInfo\":{\"name\":\"retroarch\",\"title\":\"RetroArch\","
      "\"version\":\"" PACKAGE_VERSION "\"}}}\n";
   ai_harness_state_t *st = ai_harness_state_get_ptr();
   ai_harness_t *h        = &st->list[idx];
   ai_acp_job_t *job;

   if (!ai_acp_command_exists(h->command))
   {
      h->status = AI_HARNESS_STATUS_NOT_INSTALLED;
      ai_harness_notify(MSG_AI_HARNESS_CONNECT_FAILED, h->name,
            msg_hash_to_str(MSG_AI_HARNESS_STATUS_NOT_INSTALLED));
      return false;
   }

   /* A write to an agent that has gone must not end RetroArch:
    * this ignores SIGPIPE */
   network_init();

   if (!(job = ai_acp_job_new()))
      return false;
   job->idx          = idx;
   job->generation   = st->generation;
   job->deadline     = cpu_features_get_time_usec() + AI_ACP_TIMEOUT_USEC;
   job->phase        = AI_ACP_PHASE_INITIALIZE;
   job->owns_process = true;

   if (ai_harness_mcp_start())
   {
      job->mcp_port = st->mcp_port;
      strlcpy(job->mcp_token, st->mcp_token, sizeof(job->mcp_token));
   }

   if ((job->pid = ai_acp_spawn(h->command, &job->fd_in,
               &job->fd_out)) < 0)
   {
      ai_acp_job_free(job);
      ai_harness_mcp_stop();
      ai_harness_notify(MSG_AI_HARNESS_CONNECT_FAILED, h->name,
            "spawn failed");
      return false;
   }

   if (     !ai_acp_write(job->fd_in, init, sizeof(init) - 1)
         || !ai_acp_push(job, ai_acp_connect_callback, NULL))
   {
      ai_acp_stop(job->pid, job->fd_in, job->fd_out);
      ai_acp_job_free(job);
      ai_harness_mcp_stop();
      ai_harness_notify(MSG_AI_HARNESS_CONNECT_FAILED, h->name,
            "write failed");
      return false;
   }

   st->connecting = (int)idx;
   h->status      = AI_HARNESS_STATUS_CHECKING;
   return true;
}

/* What the agent is told with the first request of a session */
static size_t ai_acp_context(char *s, size_t len)
{
   settings_t *settings = config_get_ptr();
   const char *cfg      = path_get(RARCH_PATH_CONFIG);

   return (size_t)snprintf(s, len,
         "[Context from RetroArch %s, not typed by the user]\n"
         "The user is talking to you from RetroArch's AI menu, on a TV. "
         "RetroArch is connected to you as the MCP server named "
         "\"retroarch\": use its tools to read and control it. For the "
         "library prefer them to editing files: BIOS checks the system "
         "files the cores need, PLAYLIST checks, cleans, sorts and fixes "
         "a playlist and downloads its thumbnails, SCAN imports content, "
         "UPDATE downloads cores, databases and cheats, CHEAT and "
         "FIND_CHEATS handle the running game's cheats, GET_LOG reads the "
         "log for debugging. Before deleting or overwriting the user's "
         "files, say what and ask. Keep the answer short and plain: it is "
         "shown on screen, without Markdown.\n"
         "Configuration: %s\n"
         "System/BIOS directory: %s\n"
         "Playlists: %s\n"
         "Cores: %s\n"
         "Core info files: %s\n"
         "Cheats: %s\n"
         "Databases: %s\n"
         "Thumbnails: %s\n"
         "Logs: %s\n"
         "[End of context]\n\n",
         PACKAGE_VERSION,
         (cfg && *cfg) ? cfg : "",
         settings->paths.directory_system,
         settings->paths.directory_playlist,
         settings->paths.directory_libretro,
         settings->paths.path_libretro_info,
         settings->paths.path_cheat_database,
         settings->paths.path_content_database,
         settings->paths.directory_thumbnails,
         settings->paths.log_dir);
}

/* Main thread: the answer is shown, and kept for the menu */
static void ai_acp_prompt_callback(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   ai_harness_state_t *st = ai_harness_state_get_ptr();
   ai_acp_job_t *job      = (ai_acp_job_t*)task->state;
   char name[64];
   char *p;

   st->busy = false;
   name[0]  = '\0';
   if (st->active >= 0 && (unsigned)st->active < st->count)
      strlcpy(name, st->list[st->active].name, sizeof(name));

   if (!job || job->conn != st->conn)
   {
      ai_harness_menu_refresh();
      return;
   }

   if (job->phase != AI_ACP_PHASE_DONE)
      RARCH_WARN("[AI] Request ended: %s.\n", job->error);

   /* Trimmed, for the screen */
   p = job->reply;
   while (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')
      p++;
   string_trim_whitespace_right(p);

   if (*p)
   {
      size_t _len;
      strlcpy(st->reply, p, sizeof(st->reply));
      _len = strlen(st->reply);
      RARCH_LOG("[AI] Answer (%s): %s\n",
            *job->info ? job->info : "?", st->reply);
      runloop_msg_queue_push(st->reply, _len, 1, 600, true,
            *name ? name : NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
   }
   else if (job->phase != AI_ACP_PHASE_DONE)
   {
      strlcpy(st->reply, job->error, sizeof(st->reply));
      ai_harness_notify(MSG_AI_HARNESS_NO_ANSWER, name, job->error);
   }
   else
      ai_harness_notify(MSG_AI_HARNESS_NO_ANSWER, name, NULL);

   /* A timed-out or cancelled turn is stopped on the agent too */
   if (job->phase == AI_ACP_PHASE_FAILED && st->fd_in >= 0)
   {
      char msg[256];
      char esc[140];
      int n;
      ai_acp_json_escape(esc, sizeof(esc), st->session);
      n = snprintf(msg, sizeof(msg),
            "{\"jsonrpc\":\"2.0\",\"method\":\"session/cancel\","
            "\"params\":{\"sessionId\":\"%s\"}}\n", esc);
      if (n > 0 && (size_t)n < sizeof(msg))
         ai_acp_write(st->fd_in, msg, (size_t)n);
   }

   ai_harness_menu_refresh();
}

static bool ai_acp_prompt(const char *text)
{
   char sid[140];
   char *esc, *msg;
   size_t ctx_len, cap, tlen;
   ai_acp_job_t *job;
   int n;
   ai_harness_state_t *st = ai_harness_state_get_ptr();

   tlen = strlen(text);
   cap  = 4096 + tlen;
   if (!(esc = (char*)malloc(cap * 2 + 8)))
      return false;
   if (!(msg = (char*)malloc(cap * 2 + 512)))
   {
      free(esc);
      return false;
   }

   /* The context, then what the user typed */
   ctx_len = st->prompted ? 0 : ai_acp_context(msg, cap);
   if (ctx_len >= cap)
      ctx_len = cap - 1;
   strlcpy(msg + ctx_len, text, cap - ctx_len);
   ai_acp_json_escape(esc, cap * 2 + 8, msg);
   ai_acp_json_escape(sid, sizeof(sid), st->session);

   st->prompt_id++;
   n = snprintf(msg, cap * 2 + 512,
         "{\"jsonrpc\":\"2.0\",\"id\":%d,\"method\":\"session/prompt\","
         "\"params\":{\"sessionId\":\"%s\",\"prompt\":"
         "[{\"type\":\"text\",\"text\":\"%s\"}]}}\n",
         1000 + st->prompt_id, sid, esc);
   free(esc);

   if (!(job = ai_acp_job_new()))
   {
      free(msg);
      return false;
   }
   job->phase      = AI_ACP_PHASE_PROMPT;
   job->prompt_id  = 1000 + st->prompt_id;
   job->conn       = st->conn;
   job->pid        = st->pid;
   job->fd_in      = st->fd_in;
   job->fd_out     = st->fd_out;
   job->deadline   = cpu_features_get_time_usec() + AI_ACP_PROMPT_USEC;
   strlcpy(job->session, st->session, sizeof(job->session));

   if (     n <= 0
         || !ai_acp_write(st->fd_in, msg, (size_t)n)
         || !ai_acp_push(job, ai_acp_prompt_callback,
               (retro_task_t**)&st->prompt_task))
   {
      free(msg);
      ai_acp_job_free(job);
      return false;
   }
   free(msg);

   st->prompted = true;
   st->busy     = true;
   return true;
}

/* An agent that exited while connected is no longer connected */
static void ai_acp_reap(ai_harness_state_t *st)
{
   /* A running prompt reads its pipes: it notices first */
   if (st->busy)
      return;
   if (st->pid > 0 && waitpid((pid_t)st->pid, NULL, WNOHANG) == st->pid)
   {
      if (st->fd_in >= 0)
         close(st->fd_in);
      if (st->fd_out >= 0)
         close(st->fd_out);
      st->pid    = -1;
      st->fd_in  = -1;
      st->fd_out = -1;
      st->conn++;
      ai_harness_mcp_stop();
      if (st->active >= 0 && (unsigned)st->active < st->count)
      {
         st->list[st->active].status = AI_HARNESS_STATUS_AVAILABLE;
         ai_harness_notify(MSG_AI_HARNESS_DISCONNECTED,
               st->list[st->active].name, NULL);
      }
      st->active     = -1;
      st->session[0] = '\0';
   }
}
#endif

/* ---------------------------------------------------------------------
 * HTTP (OpenAI-compatible)
 * ------------------------------------------------------------------- */

static enum ai_harness_status ai_harness_status_from(
      const http_transfer_data_t *data)
{
   if (!data)
      return AI_HARNESS_STATUS_OFFLINE;
   if (data->status == 200)
      return AI_HARNESS_STATUS_ONLINE;
   if (data->status == 401 || data->status == 403)
      return AI_HARNESS_STATUS_AUTH;
   return AI_HARNESS_STATUS_OFFLINE;
}

/* The first model id of a GET /v1/models reply */
static void ai_harness_parse_model(ai_harness_t *h,
      const http_transfer_data_t *data)
{
   rjson_t *json;
   enum rjson_type type;
   bool next_is_id = false;

   h->info[0] = '\0';

   if (!data || !data->data || !data->len)
      return;
   if (!(json = rjson_open_buffer(data->data, data->len)))
      return;

   while (     (type = rjson_next(json)) != RJSON_DONE
            && type != RJSON_ERROR)
   {
      const char *str;

      if (type != RJSON_STRING)
      {
         next_is_id = false;
         continue;
      }

      str = rjson_get_string(json, NULL);
      if (next_is_id)
      {
         strlcpy(h->info, str, sizeof(h->info));
         break;
      }
      next_is_id = string_is_equal(str, "id");
   }

   rjson_free(json);
}

static ai_harness_t *ai_harness_from_tag(void *user_data, unsigned *idx)
{
   uintptr_t tag          = (uintptr_t)user_data;
   ai_harness_state_t *st = ai_harness_state_get_ptr();

   *idx = (unsigned)(tag & 0xFF);

   if ((unsigned)(tag >> 8) != (st->generation & AI_HARNESS_TAG_GEN_MASK))
      return NULL;
   if (*idx >= st->count)
      return NULL;
   return &st->list[*idx];
}

static void ai_http_probe_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   unsigned idx;
   ai_harness_t *h = ai_harness_from_tag(user_data, &idx);

   if (!h)
      return;

   h->status = ai_harness_status_from((http_transfer_data_t*)task_data);
   if (h->status == AI_HARNESS_STATUS_ONLINE)
      ai_harness_parse_model(h, (http_transfer_data_t*)task_data);

   ai_harness_menu_refresh();
}

static void ai_http_connect_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   unsigned idx;
   ai_harness_state_t *st = ai_harness_state_get_ptr();
   ai_harness_t *h        = ai_harness_from_tag(user_data, &idx);

   if (!h || st->connecting != (int)idx)
      return;

   st->connecting = -1;
   h->status      = ai_harness_status_from((http_transfer_data_t*)task_data);

   switch (h->status)
   {
      case AI_HARNESS_STATUS_ONLINE:
         ai_harness_parse_model(h, (http_transfer_data_t*)task_data);
         st->active = (int)idx;
         ai_harness_notify(MSG_AI_HARNESS_CONNECTED, h->name, h->info);
         break;
      case AI_HARNESS_STATUS_AUTH:
         ai_harness_notify(MSG_AI_HARNESS_CONNECT_FAILED, h->name,
               msg_hash_to_str(MSG_AI_HARNESS_STATUS_AUTH));
         break;
      default:
         ai_harness_notify(MSG_AI_HARNESS_CONNECT_FAILED, h->name,
               msg_hash_to_str(MSG_AI_HARNESS_STATUS_OFFLINE));
         break;
   }

   ai_harness_menu_refresh();
}

static bool ai_http_push_probe(unsigned idx, retro_task_callback_t cb)
{
   char url[PATH_MAX_LENGTH];
   char headers[320];
   ai_harness_state_t *st = ai_harness_state_get_ptr();
   const ai_harness_t *h  = &st->list[idx];
   uintptr_t tag          = ((uintptr_t)(st->generation
            & AI_HARNESS_TAG_GEN_MASK) << 8) | idx;
   size_t _len            = strlcpy(url, h->url, sizeof(url));

   strlcpy(url + _len, "/v1/models", sizeof(url) - _len);

   headers[0] = '\0';
   if (*h->key)
   {
      size_t hl = strlcpy(headers, "Authorization: Bearer ",
            sizeof(headers));
      if (hl < sizeof(headers))
         hl += strlcpy(headers + hl, h->key, sizeof(headers) - hl);
      if (hl < sizeof(headers))
         strlcpy(headers + hl, "\r\n", sizeof(headers) - hl);
   }

   return task_push_http_transfer_with_headers(url, true, "GET",
         *headers ? headers : NULL, cb, (void*)tag) != NULL;
}

/* ---------------------------------------------------------------------
 * Interface
 * ------------------------------------------------------------------- */

void ai_harness_init(void)
{
   ai_harness_state_t *st = ai_harness_state_get_ptr();
   if (!st->loaded)
      ai_harness_load(st);
#ifdef AI_HARNESS_HAVE_ACP
   ai_acp_reap(st);
#endif
}

void ai_harness_refresh(void)
{
   unsigned i;
   ai_harness_state_t *st = ai_harness_state_get_ptr();

   ai_harness_load(st);
   st->generation++;
   st->scanned    = true;
   st->connecting = -1;

   for (i = 0; i < st->count; i++)
   {
      ai_harness_t *h = &st->list[i];

      if (st->active == (int)i)
      {
         h->status = AI_HARNESS_STATUS_ONLINE;
         continue;
      }

      if (h->transport == AI_HARNESS_TRANSPORT_ACP)
      {
#ifdef AI_HARNESS_HAVE_ACP
         h->status = ai_acp_command_exists(h->command)
            ? AI_HARNESS_STATUS_AVAILABLE
            : AI_HARNESS_STATUS_NOT_INSTALLED;
#else
         h->status = AI_HARNESS_STATUS_UNSUPPORTED;
#endif
         continue;
      }

      h->status = AI_HARNESS_STATUS_CHECKING;
      if (!ai_http_push_probe(i, ai_http_probe_cb))
         h->status = AI_HARNESS_STATUS_OFFLINE;
   }

   ai_harness_menu_refresh();
}

bool ai_harness_connect(unsigned idx)
{
   ai_harness_state_t *st = ai_harness_state_get_ptr();
   ai_harness_t *h;

   ai_harness_init();

   if (idx >= st->count)
      return false;
   h = &st->list[idx];

   if (st->active == (int)idx)
   {
      ai_harness_notify(MSG_AI_HARNESS_CONNECTED, h->name, h->info);
      return true;
   }
   if (st->connecting >= 0)
      return false;

   ai_harness_disconnect();

   if (h->transport == AI_HARNESS_TRANSPORT_ACP)
   {
#ifdef AI_HARNESS_HAVE_ACP
      if (!ai_acp_connect(idx))
      {
         ai_harness_menu_refresh();
         return false;
      }
#else
      h->status = AI_HARNESS_STATUS_UNSUPPORTED;
      ai_harness_notify(MSG_AI_HARNESS_CONNECT_FAILED, h->name,
            msg_hash_to_str(MSG_AI_HARNESS_STATUS_UNSUPPORTED));
      return false;
#endif
   }
   else
   {
      st->connecting = (int)idx;
      h->status      = AI_HARNESS_STATUS_CHECKING;
      if (!ai_http_push_probe(idx, ai_http_connect_cb))
      {
         st->connecting = -1;
         h->status      = AI_HARNESS_STATUS_OFFLINE;
         ai_harness_notify(MSG_AI_HARNESS_CONNECT_FAILED, h->name, NULL);
         return false;
      }
   }

   ai_harness_notify(MSG_AI_HARNESS_CONNECTING, h->name, NULL);
   ai_harness_menu_refresh();
   return true;
}

/* Closes the agent's connection; a prompt still running takes the
 * process with it and ends it when it stops */
static void ai_harness_close(ai_harness_state_t *st)
{
#ifdef AI_HARNESS_HAVE_ACP
   if (st->busy && st->prompt_task)
      task_set_flags((retro_task_t*)st->prompt_task,
            RETRO_TASK_FLG_CANCELLED, true);
   else if (st->pid > 0 || st->fd_in >= 0 || st->fd_out >= 0)
      ai_acp_stop(st->pid, st->fd_in, st->fd_out);
#endif
   ai_harness_mcp_stop();
   st->conn++;
   st->busy       = false;
   st->pid        = -1;
   st->fd_in      = -1;
   st->fd_out     = -1;
   st->session[0] = '\0';
   st->active     = -1;
}

void ai_harness_disconnect(void)
{
   ai_harness_state_t *st = ai_harness_state_get_ptr();
   ai_harness_t *h;

   if (st->active < 0 || (unsigned)st->active >= st->count)
      return;
   h = &st->list[st->active];

   ai_harness_close(st);
   h->status = (h->transport == AI_HARNESS_TRANSPORT_ACP)
      ? AI_HARNESS_STATUS_AVAILABLE : AI_HARNESS_STATUS_ONLINE;

   ai_harness_notify(MSG_AI_HARNESS_DISCONNECTED, h->name, NULL);
   ai_harness_menu_refresh();
}

const ai_harness_t *ai_harness_get_active(void)
{
   ai_harness_state_t *st = ai_harness_state_get_ptr();

   if (!st->loaded)
      return NULL;
#ifdef AI_HARNESS_HAVE_ACP
   ai_acp_reap(st);
#endif
   if (st->active < 0 || (unsigned)st->active >= st->count)
      return NULL;
   return &st->list[st->active];
}

bool ai_harness_can_prompt(void)
{
   const ai_harness_t *h = ai_harness_get_active();
   return h && h->transport == AI_HARNESS_TRANSPORT_ACP;
}

bool ai_harness_prompt(const char *text)
{
   ai_harness_state_t *st = ai_harness_state_get_ptr();
   const ai_harness_t *h  = ai_harness_get_active();

   if (!h || !text || !*text)
      return false;
   if (st->busy)
   {
      ai_harness_notify(MSG_AI_HARNESS_BUSY, h->name, NULL);
      return false;
   }
#ifdef AI_HARNESS_HAVE_ACP
   if (h->transport == AI_HARNESS_TRANSPORT_ACP && ai_acp_prompt(text))
   {
      RARCH_LOG("[AI] Asked: %s\n", text);
      ai_harness_notify(MSG_AI_HARNESS_THINKING, NULL, h->name);
      ai_harness_menu_refresh();
      return true;
   }
#endif
   ai_harness_notify(MSG_AI_HARNESS_NO_ANSWER, h->name, NULL);
   return false;
}

void ai_harness_deinit(void)
{
   ai_harness_state_t *st = ai_harness_state_get_ptr();
   ai_harness_close(st);
   st->connecting = -1;
}
