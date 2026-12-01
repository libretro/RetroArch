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

#include "../msg_hash.h"
#include "../paths.h"
#include "../runloop.h"
#include "../verbosity.h"
#include "../version.h"
#include "../tasks/tasks_internal.h"

#ifdef HAVE_MENU
#include "../msg_hash_lbl_str.h"
#include "../menu/menu_driver.h"
#include "../menu/menu_entries.h"
#endif

#define AI_HARNESS_TAG_GEN_MASK  0xFFFFFFu
#define AI_ACP_TIMEOUT_USEC      (90 * 1000000LL)
#define AI_ACP_PARK_USEC         20000
#define AI_ACP_LINE_MAX          (1024 * 1024)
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

enum ai_acp_phase
{
   AI_ACP_PHASE_INITIALIZE = 0,
   AI_ACP_PHASE_SESSION,
   AI_ACP_PHASE_DONE,
   AI_ACP_PHASE_FAILED
};

typedef struct ai_acp_handshake
{
   retro_time_t deadline;
   char *buf;
   size_t len;
   size_t cap;
   enum ai_acp_phase phase;
   unsigned idx;
   unsigned generation;
   int pid;
   int fd_in;
   int fd_out;
   char info[96];
   char session[128];
   char error[160];
} ai_acp_handshake_t;

/* What one JSON-RPC message carries that the handshake needs */
typedef struct ai_acp_reply
{
   int id;
   bool has_id;
   bool is_error;
   char message[160];
   char session[128];
   char agent_name[64];
   char agent_version[32];
} ai_acp_reply_t;

static void ai_acp_parse(const char *line, size_t len, ai_acp_reply_t *r)
{
   /* Per level: object (true) or array, and for objects whether the
    * next string is a key */
   bool is_obj[AI_ACP_DEPTH_MAX];
   bool want_key[AI_ACP_DEPTH_MAX];
   char key[32];
   enum rjson_type type;
   int depth       = 0;
   int agent_depth = -1;
   rjson_t *json   = rjson_open_buffer(line, len);

   memset(r, 0, sizeof(*r));
   key[0] = '\0';

   if (!json)
      return;

   while (     (type = rjson_next(json)) != RJSON_DONE
            && type != RJSON_ERROR)
   {
      if (type == RJSON_OBJECT || type == RJSON_ARRAY)
      {
         if (depth == 1 && string_is_equal(key, "error"))
            r->is_error = true;
         if (     depth == 2 && agent_depth == -1
               && string_is_equal(key, "agentInfo"))
            agent_depth = depth + 1;
         depth++;
         if (depth <= AI_ACP_DEPTH_MAX)
         {
            is_obj[depth - 1]   = (type == RJSON_OBJECT);
            want_key[depth - 1] = (type == RJSON_OBJECT);
         }
         key[0] = '\0';
         continue;
      }

      if (type == RJSON_OBJECT_END || type == RJSON_ARRAY_END)
      {
         if (depth == agent_depth)
            agent_depth = -2; /* read */
         depth--;
         if (depth > 0 && depth <= AI_ACP_DEPTH_MAX)
            want_key[depth - 1] = is_obj[depth - 1];
         key[0] = '\0';
         continue;
      }

      /* A key */
      if (     type == RJSON_STRING
            && depth > 0 && depth <= AI_ACP_DEPTH_MAX
            && is_obj[depth - 1] && want_key[depth - 1])
      {
         strlcpy(key, rjson_get_string(json, NULL), sizeof(key));
         want_key[depth - 1] = false;
         continue;
      }

      /* A scalar value */
      if (depth == 1 && type == RJSON_NUMBER && string_is_equal(key, "id"))
      {
         r->id     = rjson_get_int(json);
         r->has_id = true;
      }
      else if (type == RJSON_STRING)
      {
         const char *str = rjson_get_string(json, NULL);

         if (depth == 2 && r->is_error && string_is_equal(key, "message"))
            strlcpy(r->message, str, sizeof(r->message));
         else if (depth == 2 && string_is_equal(key, "sessionId"))
            strlcpy(r->session, str, sizeof(r->session));
         else if (depth == agent_depth && string_is_equal(key, "name"))
            strlcpy(r->agent_name, str, sizeof(r->agent_name));
         else if (depth == agent_depth && string_is_equal(key, "version"))
            strlcpy(r->agent_version, str, sizeof(r->agent_version));
      }

      if (depth > 0 && depth <= AI_ACP_DEPTH_MAX && is_obj[depth - 1])
         want_key[depth - 1] = true;
      key[0] = '\0';
   }

   rjson_free(json);
}

static void ai_acp_send_session_new(ai_acp_handshake_t *hs)
{
   char cwd[PATH_MAX_LENGTH];
   char msg[PATH_MAX_LENGTH + 128];
   const char *home = getenv("HOME");
   int n;

   ai_acp_json_escape(cwd, sizeof(cwd), (home && *home) ? home : "/");
   n = snprintf(msg, sizeof(msg),
         "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"session/new\","
         "\"params\":{\"cwd\":\"%s\",\"mcpServers\":[]}}\n", cwd);

   if (     n <= 0 || (size_t)n >= sizeof(msg)
         || !ai_acp_write(hs->fd_in, msg, (size_t)n))
   {
      strlcpy(hs->error, "write failed", sizeof(hs->error));
      hs->phase = AI_ACP_PHASE_FAILED;
      return;
   }
   hs->phase = AI_ACP_PHASE_SESSION;
}

static void ai_acp_handle_line(ai_acp_handshake_t *hs,
      const char *line, size_t len)
{
   ai_acp_reply_t r;

   ai_acp_parse(line, len, &r);
   if (!r.has_id)
      return;   /* a notification, or a request we do not serve */

   if (r.is_error)
   {
      strlcpy(hs->error, *r.message ? r.message : "error",
            sizeof(hs->error));
      hs->phase = AI_ACP_PHASE_FAILED;
      return;
   }

   if (r.id == 1 && hs->phase == AI_ACP_PHASE_INITIALIZE)
   {
      if (*r.agent_name)
         snprintf(hs->info, sizeof(hs->info), "%s%s%s", r.agent_name,
               *r.agent_version ? " " : "", r.agent_version);
      ai_acp_send_session_new(hs);
   }
   else if (r.id == 2 && hs->phase == AI_ACP_PHASE_SESSION)
   {
      if (!*r.session)
      {
         strlcpy(hs->error, "no session", sizeof(hs->error));
         hs->phase = AI_ACP_PHASE_FAILED;
         return;
      }
      strlcpy(hs->session, r.session, sizeof(hs->session));
      hs->phase = AI_ACP_PHASE_DONE;
   }
}

/* Reads what the agent wrote and handles each complete line */
static void ai_acp_pump(ai_acp_handshake_t *hs)
{
   for (;;)
   {
      ssize_t n;
      size_t start, i;

      if (hs->cap - hs->len < 4096)
      {
         size_t cap = hs->cap ? hs->cap * 2 : 16384;
         char  *buf;
         if (cap > AI_ACP_LINE_MAX)
         {
            strlcpy(hs->error, "reply too long", sizeof(hs->error));
            hs->phase = AI_ACP_PHASE_FAILED;
            return;
         }
         if (!(buf = (char*)realloc(hs->buf, cap)))
         {
            strlcpy(hs->error, "out of memory", sizeof(hs->error));
            hs->phase = AI_ACP_PHASE_FAILED;
            return;
         }
         hs->buf = buf;
         hs->cap = cap;
      }

      n = read(hs->fd_out, hs->buf + hs->len, hs->cap - hs->len - 1);
      if (n < 0)
      {
         if (errno == EINTR)
            continue;
         return;   /* EAGAIN: nothing more for now */
      }
      if (n == 0)
      {
         strlcpy(hs->error, "agent exited", sizeof(hs->error));
         hs->phase = AI_ACP_PHASE_FAILED;
         return;
      }
      hs->len += (size_t)n;

      start = 0;
      for (i = 0; i < hs->len; i++)
      {
         if (hs->buf[i] != '\n')
            continue;
         hs->buf[i] = '\0';
         if (i > start)
            ai_acp_handle_line(hs, hs->buf + start, i - start);
         start = i + 1;
         if (     hs->phase == AI_ACP_PHASE_DONE
               || hs->phase == AI_ACP_PHASE_FAILED)
            return;
      }
      if (start)
      {
         memmove(hs->buf, hs->buf + start, hs->len - start);
         hs->len -= start;
      }
   }
}

static void ai_acp_task_handler(retro_task_t *task)
{
   ai_acp_handshake_t *hs = (ai_acp_handshake_t*)task->state;

   if ((task_get_flags(task) & RETRO_TASK_FLG_CANCELLED) > 0)
   {
      strlcpy(hs->error, "cancelled", sizeof(hs->error));
      hs->phase = AI_ACP_PHASE_FAILED;
   }
   else
      ai_acp_pump(hs);

   if (     hs->phase != AI_ACP_PHASE_DONE
         && hs->phase != AI_ACP_PHASE_FAILED
         && cpu_features_get_time_usec() > hs->deadline)
   {
      strlcpy(hs->error, "timed out", sizeof(hs->error));
      hs->phase = AI_ACP_PHASE_FAILED;
   }

   if (     hs->phase == AI_ACP_PHASE_DONE
         || hs->phase == AI_ACP_PHASE_FAILED)
   {
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
      return;
   }

   task_queue_park(task, AI_ACP_PARK_USEC);
}

/* Main thread: the connection moves to the state, or is reported */
static void ai_acp_task_callback(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   ai_harness_state_t *st = ai_harness_state_get_ptr();
   ai_acp_handshake_t *hs = (ai_acp_handshake_t*)task->state;
   ai_harness_t *h;

   if (     !hs
         || hs->generation != st->generation
         || hs->idx >= st->count
         || st->connecting != (int)hs->idx)
      return;

   h              = &st->list[hs->idx];
   st->connecting = -1;

   if (hs->phase != AI_ACP_PHASE_DONE)
   {
      h->status = AI_HARNESS_STATUS_OFFLINE;
      ai_harness_notify(MSG_AI_HARNESS_CONNECT_FAILED, h->name, hs->error);
      ai_harness_menu_refresh();
      return;
   }

   st->pid    = hs->pid;
   st->fd_in  = hs->fd_in;
   st->fd_out = hs->fd_out;
   st->active = (int)hs->idx;
   hs->pid    = -1;
   hs->fd_in  = -1;
   hs->fd_out = -1;
   strlcpy(st->session, hs->session, sizeof(st->session));
   if (*hs->info)
      strlcpy(h->info, hs->info, sizeof(h->info));
   h->status  = AI_HARNESS_STATUS_ONLINE;

   RARCH_LOG("[AI] ACP session \"%s\".\n", st->session);
   ai_harness_notify(MSG_AI_HARNESS_CONNECTED, h->name, h->info);
   ai_harness_menu_refresh();
}

static void ai_acp_task_cleanup(retro_task_t *task)
{
   ai_acp_handshake_t *hs = (ai_acp_handshake_t*)task->state;

   if (!hs)
      return;
   if (hs->pid > 0 || hs->fd_in >= 0 || hs->fd_out >= 0)
      ai_acp_stop(hs->pid, hs->fd_in, hs->fd_out);
   free(hs->buf);
   free(hs);
   task->state = NULL;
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
   ai_acp_handshake_t *hs;
   retro_task_t *task;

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

   if (!(hs = (ai_acp_handshake_t*)calloc(1, sizeof(*hs))))
      return false;
   hs->idx        = idx;
   hs->generation = st->generation;
   hs->deadline   = cpu_features_get_time_usec() + AI_ACP_TIMEOUT_USEC;
   hs->phase      = AI_ACP_PHASE_INITIALIZE;
   hs->fd_in      = -1;
   hs->fd_out     = -1;

   if ((hs->pid = ai_acp_spawn(h->command, &hs->fd_in, &hs->fd_out)) < 0)
   {
      free(hs);
      ai_harness_notify(MSG_AI_HARNESS_CONNECT_FAILED, h->name,
            "spawn failed");
      return false;
   }

   if (!ai_acp_write(hs->fd_in, init, sizeof(init) - 1))
   {
      ai_acp_stop(hs->pid, hs->fd_in, hs->fd_out);
      free(hs);
      ai_harness_notify(MSG_AI_HARNESS_CONNECT_FAILED, h->name,
            "write failed");
      return false;
   }

   if (!(task = task_init()))
   {
      ai_acp_stop(hs->pid, hs->fd_in, hs->fd_out);
      free(hs);
      return false;
   }

   task->handler  = ai_acp_task_handler;
   task->callback = ai_acp_task_callback;
   task->cleanup  = ai_acp_task_cleanup;
   task->state    = hs;
   task_set_flags(task, RETRO_TASK_FLG_MUTE, true);

   st->connecting = (int)idx;
   h->status      = AI_HARNESS_STATUS_CHECKING;
   task_queue_push(task);
   return true;
}

/* An agent that exited while connected is no longer connected */
static void ai_acp_reap(ai_harness_state_t *st)
{
   if (st->pid > 0 && waitpid((pid_t)st->pid, NULL, WNOHANG) == st->pid)
   {
      if (st->fd_in >= 0)
         close(st->fd_in);
      if (st->fd_out >= 0)
         close(st->fd_out);
      st->pid    = -1;
      st->fd_in  = -1;
      st->fd_out = -1;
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

void ai_harness_disconnect(void)
{
   ai_harness_state_t *st = ai_harness_state_get_ptr();
   ai_harness_t *h;

   if (st->active < 0 || (unsigned)st->active >= st->count)
      return;
   h = &st->list[st->active];

#ifdef AI_HARNESS_HAVE_ACP
   if (st->pid > 0 || st->fd_in >= 0 || st->fd_out >= 0)
      ai_acp_stop(st->pid, st->fd_in, st->fd_out);
#endif
   st->pid        = -1;
   st->fd_in      = -1;
   st->fd_out     = -1;
   st->session[0] = '\0';
   st->active     = -1;
   h->status      = (h->transport == AI_HARNESS_TRANSPORT_ACP)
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

void ai_harness_deinit(void)
{
   ai_harness_state_t *st = ai_harness_state_get_ptr();
#ifdef AI_HARNESS_HAVE_ACP
   if (st->pid > 0 || st->fd_in >= 0 || st->fd_out >= 0)
      ai_acp_stop(st->pid, st->fd_in, st->fd_out);
#endif
   st->pid        = -1;
   st->fd_in      = -1;
   st->fd_out     = -1;
   st->active     = -1;
   st->connecting = -1;
}
