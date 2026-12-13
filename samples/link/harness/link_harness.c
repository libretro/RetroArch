/* link_harness: runs a scenario's consoles on one link bus, a step to
 * each frame of console 0, writes a trace of each console's per-frame
 * hashes and compares it with an expected one. Exit 0: the run passed; 1:
 * it failed; 2: a usage or input error, with nothing run. */

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <features/features_cpu.h>
#include <file/file_path.h>
#include <formats/rpng.h>
#include <streams/file_stream.h>
#include <encodings/xxh64.h>
#include <link/link_bus.h>
#include <link/link_sched.h>

#include "link_scenario.h"
#include "link_console.h"
#ifdef HAVE_EGL
#include "link_gl.h"
#endif

#define LINK_HARNESS_PASS  0
#define LINK_HARNESS_FAIL  1
#define LINK_HARNESS_USAGE 2
#define LINK_HARNESS_LINE  192
#define LINK_HARNESS_CHUNK 65536
#define LINK_HARNESS_RENDER_STACK 8388608 /* driver code runs on the console's cothread */
#define LINK_HARNESS_STATE_MAGIC   "LNKS"
#define LINK_HARNESS_STATE_VERSION 2

#define LINK_HARNESS_HI(x) ((unsigned long)((x) >> 32))
#define LINK_HARNESS_LO(x) ((unsigned long)((x) & 0xFFFFFFFFUL))

struct link_harness_input   /* a core, ROM or save file, which must not change */
{
   const char *path;
   uint64_t hash;
};

struct link_harness_sent    /* a journal entry and its place in the journal */
{
   const struct link_bus_sent *e;
   size_t order;
};

struct link_harness_reader  /* the rest of a state file */
{
   const unsigned char *s;
   size_t left;
};

struct link_harness
{
   struct link_scenario scn;
   struct link_binding *bindings;
   const char *scenario, *out, *expect_path;
   const char *require_renderer; /* what a GPU console's renderer must name */
   const char *state_path;   /* --from or --rewind */
   const char *times_path;   /* --times */
   const char **settings;    /* --option: its console, then KEY=VALUE, for each */
   unsigned char *state;     /* that state, read whole */
   const unsigned char **saved; /* in it, each console's retro_serialize output */
   const unsigned char *saved_bus; /* and the bus blob */
   uint64_t *saved_frame;    /* each console's own frames finished */
   bool *saved_in_frame;     /* whether it is inside an advance */
   const unsigned char **saved_audio; /* and the audio of that frame before the save */
   size_t *saved_audio_len;  /* its sample count */
   size_t *saved_len;
   size_t saved_bus_len;
   char *expect_text;
   char **expect;            /* the expected trace's lines */
   struct link_harness_input *inputs;
   link_console_t *consoles;
   link_bus_t *bus;
   link_sched_t *sched;
   RFILE *trace, *messages, *times;
   retro_perf_tick_t *spans; /* --times: each step's, in marks */
   struct link_bus_sent *journal;
   struct link_harness_sent *sent;
   uint64_t *targets, *retargets; /* a step's run's, one per console */
   char *system_dir;
   size_t binding_count, min_stack;
   size_t setting_count, span_count;
   size_t expect_count, expect_next;
   size_t input_count, journal_cap;
   size_t state_event;       /* the line after the save line that wrote the state */
   unsigned long state_frame, frames;
   unsigned long ended_at;   /* the run's last frame, which names a call at the close */
   enum link_sched_pick pick;
   uint32_t seed;
   unsigned others_named;    /* bit k: a callback of kind k from another thread named */
   bool rewinding;           /* --rewind: the state is loaded at the last edge */
   bool no_follow;           /* --no-context-follow: no context is made current as
                                consoles take turns */
   bool vk_validate;         /* --vk-validate */
   bool log_info;            /* --log-info */
   bool loaded;              /* a state has been loaded: no console is a fresh machine */
   bool foreign_named;       /* a refused call from another thread has been named */
   bool other_errors_named;  /* an error logged from another thread has been named */
   bool differed, failed;
};

static const char *const link_harness_kind[] = {
   "cable", "uncable", "hold", "unhold", "reset", "save", "checkpoint", "expect", "device",
   "end"
};

static int link_harness_usage(const char *why)
{
   fprintf(stderr, "link_harness: %s\n"
         "usage: link_harness --scenario FILE --out DIR [--path NAME=FILE]...\n"
         "         [--pick lowest|reversed|shuffled:SEED]\n"
         "         [--from STATE | --rewind STATE] [--expect TRACE]\n"
         "         [--min-stack BYTES] [--require-renderer TEXT] [--no-context-follow]\n"
         "         [--vk-validate] [--option C KEY=VALUE]... [--times FILE]\n"
         "         [--log-info]\n", why);
   return LINK_HARNESS_USAGE;
}

static int link_harness_options(struct link_harness *h, int argc, char **argv)
{
   int i;
   if (     !(h->bindings = (struct link_binding*)calloc((size_t)argc, sizeof(*h->bindings)))
         || !(h->settings = (const char**)calloc((size_t)argc, sizeof(*h->settings))))
      return link_harness_usage("out of memory");
   for (i = 1; i < argc; i++)
   {
      const char *arg   = argv[i];
      const char *value = i + 1 < argc ? argv[i + 1] : NULL;
      uint64_t v;
      if (!strcmp(arg, "--no-context-follow"))
      {
         h->no_follow = true;
         continue;
      }
      if (!strcmp(arg, "--vk-validate"))
      {
         h->vk_validate = true;
         continue;
      }
      if (!strcmp(arg, "--log-info"))
      {
         h->log_info = true;
         continue;
      }
      if (!value)
         return link_harness_usage(arg);
      i++;
      if (!strcmp(arg, "--scenario"))
         h->scenario = value;
      else if (!strcmp(arg, "--out"))
         h->out = value;
      else if (!strcmp(arg, "--from") || !strcmp(arg, "--rewind"))
      {
         if (h->state_path)
            return link_harness_usage("--from and --rewind take one state between them");
         h->state_path = value;
         h->rewinding  = !strcmp(arg, "--rewind");
      }
      else if (!strcmp(arg, "--expect"))
         h->expect_path = value;
      else if (!strcmp(arg, "--path"))
      {
         const char *eq = strchr(value, '=');
         if (!eq || eq == value || !eq[1])
            return link_harness_usage("--path takes NAME=FILE");
         h->bindings[h->binding_count].name     = value;
         h->bindings[h->binding_count].name_len = (size_t)(eq - value);
         h->bindings[h->binding_count++].path   = eq + 1;
      }
      else if (!strcmp(arg, "--pick"))
      {
         if (!strcmp(value, "lowest"))
            h->pick = LINK_SCHED_PICK_LOWEST;
         else if (!strcmp(value, "reversed"))
            h->pick = LINK_SCHED_PICK_REVERSED;
         else if (!strncmp(value, "shuffled:", 9)
               && link_scenario_number(value + 9, 0xFFFFFFFFUL, &v))
         {
            h->pick = LINK_SCHED_PICK_SHUFFLED;
            h->seed = (uint32_t)v;
         }
         else
            return link_harness_usage("--pick takes lowest, reversed or shuffled:SEED");
      }
      else if (!strcmp(arg, "--min-stack"))
      {
         if (!link_scenario_number(value, (size_t)-1, &v))
            return link_harness_usage("--min-stack takes a number of bytes");
         h->min_stack = (size_t)v;
      }
      else if (!strcmp(arg, "--require-renderer"))
         h->require_renderer = value;
      else if (!strcmp(arg, "--times"))
         h->times_path = value;
      else if (!strcmp(arg, "--option"))
      {
         const char *pair = i + 1 < argc ? argv[++i] : NULL;
         if (!pair || !strchr(pair, '=') || pair[0] == '=')
            return link_harness_usage("--option takes C KEY=VALUE");
         h->settings[2 * h->setting_count]     = value;
         h->settings[2 * h->setting_count + 1] = pair;
         h->setting_count++;
      }
      else
         return link_harness_usage(arg);
   }
   if (!h->scenario || !h->out)
      return link_harness_usage("--scenario and --out are needed");
   return LINK_HARNESS_PASS;
}

/* Each --option after the scenario's own option lines, which it wins over,
 * and named on a line of the run's header. It is not in the scenario's
 * hash: a state made without it loads with it. */
static bool link_harness_settings(struct link_harness *h)
{
   struct link_scenario_option *o;
   size_t i;
   if (!h->setting_count)
      return true;
   if (!(o = (struct link_scenario_option*)realloc(h->scn.options,
         (h->scn.option_count + h->setting_count) * sizeof(*o))))
      return false;
   h->scn.options = o;
   for (i = 0; i < h->setting_count; i++)
   {
      const char *pair = h->settings[2 * i + 1];
      size_t key_len   = (size_t)(strchr(pair, '=') - pair);
      uint64_t c;
      if (     !link_scenario_number(h->settings[2 * i], 0xFFFFFFFFUL, &c)
            || c >= h->scn.console_count)
      {
         link_harness_usage("--option takes a console of the scenario");
         return false;
      }
      o        = &h->scn.options[h->scn.option_count];
      o->key   = (char*)malloc(key_len + 1);
      o->value = (char*)malloc(strlen(pair + key_len + 1) + 1);
      if (!o->key || !o->value)
      {
         free(o->key);
         free(o->value);
         return false;
      }
      memcpy(o->key, pair, key_len);
      o->key[key_len] = '\0';
      strcpy(o->value, pair + key_len + 1);
      o->console      = (unsigned)c;
      o->line         = 0;
      h->scn.option_count++;
      printf("link_harness: option %u %s\n", o->console, pair);
   }
   return true;
}

/* --times makes no state pass of its own: no run that compares a trace or
 * rewinds, and no save line the run would make */
static bool link_harness_timed(const struct link_harness *h)
{
   unsigned long last = h->scn.stuck_line ? h->scn.stuck_frame : h->scn.end_frame;
   size_t i;
   if (h->expect_path || h->rewinding)
   {
      link_harness_usage("--times takes no --expect or --rewind");
      return false;
   }
   for (i = h->state_path ? h->state_event : 0; i < h->scn.event_count; i++)
      if (h->scn.events[i].kind == LINK_SCENARIO_SAVE && h->scn.events[i].frame <= last)
      {
         fprintf(stderr, "link_harness: %s:%u: the run would save a state here\n",
               h->scn.path, h->scn.events[i].line);
         link_harness_usage("--times saves no state");
         return false;
      }
   return true;
}

static bool link_harness_read_expect(struct link_harness *h)
{
   void *buf = NULL;
   char *s;
   size_t n  = 1;
   if (!filestream_read_file(h->expect_path, &buf, NULL))
   {
      fprintf(stderr, "link_harness: missing file %s\n", h->expect_path);
      return false;
   }
   h->expect_text = (char*)buf;
   for (s = h->expect_text; *s; s++)
      n += *s == '\n';
   if (!(h->expect = (char**)calloc(n, sizeof(*h->expect))))
      return false;
   for (s = h->expect_text; *s;)
   {
      char *end = strchr(s, '\n');
      size_t len;
      if (end)
         *end = '\0';
      len = strlen(s);
      if (len && s[len - 1] == '\r')
         s[len - 1] = '\0';
      h->expect[h->expect_count++] = s;
      if (!end)
         break;
      s = end + 1;
   }
   return true;
}

static bool link_harness_get(struct link_harness_reader *r, unsigned bytes, uint64_t *v)
{
   unsigned i;
   if (r->left < bytes)
      return false;
   *v = 0;
   for (i = 0; i < bytes; i++)
      *v |= (uint64_t)r->s[i] << (i * 8);
   r->s    += bytes;
   r->left -= bytes;
   return true;
}

/* A size, then that many bytes */
static bool link_harness_get_block(struct link_harness_reader *r, const unsigned char **out,
      size_t *len)
{
   uint64_t v;
   if (!link_harness_get(r, 8, &v) || v > r->left)
      return false;
   *out     = r->s;
   *len     = (size_t)v;
   r->s    += *len;
   r->left -= *len;
   return true;
}

static bool link_harness_bad_state(const struct link_harness *h, const char *why)
{
   fprintf(stderr, "link_harness: %s: bad state: %s\n", h->state_path, why);
   return false;
}

/* The --from or --rewind state, read whole and checked against the
 * scenario before anything runs */
static bool link_harness_read_state(struct link_harness *h)
{
   struct link_harness_reader r;
   void *buf   = NULL;
   int64_t len = 0;
   uint64_t v;
   unsigned i;
   if (!filestream_read_file(h->state_path, &buf, &len))
   {
      fprintf(stderr, "link_harness: missing file %s\n", h->state_path);
      return false;
   }
   h->state = (unsigned char*)buf;
   r.s      = h->state;
   r.left   = (size_t)len;
   if (r.left < 4 || memcmp(r.s, LINK_HARNESS_STATE_MAGIC, 4))
      return link_harness_bad_state(h, "not a session state");
   r.s    += 4;
   r.left -= 4;
   if (!link_harness_get(&r, 4, &v))
      return link_harness_bad_state(h, "truncated");
   if (v != LINK_HARNESS_STATE_VERSION)
      return link_harness_bad_state(h, "not version 2");
   if (!link_harness_get(&r, 8, &v))
      return link_harness_bad_state(h, "truncated");
   if (v > h->scn.end_frame)
      return link_harness_bad_state(h, "a frame past the scenario's end");
   h->state_frame = (unsigned long)v;
   if (!link_harness_get(&r, 8, &v))
      return link_harness_bad_state(h, "truncated");
   if (v != h->scn.hash)
      return link_harness_bad_state(h, "a state of another scenario");
   for (h->state_event = 0; h->state_event < h->scn.event_count; h->state_event++)
      if (     h->scn.events[h->state_event].frame == h->state_frame
            && h->scn.events[h->state_event].kind == LINK_SCENARIO_SAVE)
         break;
   if (h->state_event == h->scn.event_count)
      return link_harness_bad_state(h, "no save line of the scenario at its frame");
   h->state_event++;
   if (!link_harness_get(&r, 4, &v))
      return link_harness_bad_state(h, "truncated");
   if (v != h->scn.console_count)
      return link_harness_bad_state(h, "a state of another number of consoles");
   if (     !(h->saved = (const unsigned char**)calloc(h->scn.console_count, sizeof(*h->saved)))
         || !(h->saved_len = (size_t*)calloc(h->scn.console_count, sizeof(*h->saved_len)))
         || !(h->saved_frame = (uint64_t*)calloc(h->scn.console_count,
               sizeof(*h->saved_frame)))
         || !(h->saved_in_frame = (bool*)calloc(h->scn.console_count,
               sizeof(*h->saved_in_frame)))
         || !(h->saved_audio = (const unsigned char**)calloc(h->scn.console_count,
               sizeof(*h->saved_audio)))
         || !(h->saved_audio_len = (size_t*)calloc(h->scn.console_count,
               sizeof(*h->saved_audio_len))))
      return link_harness_bad_state(h, "out of memory");
   for (i = 0; i < h->scn.console_count; i++)
   {
      if (     !link_harness_get_block(&r, &h->saved[i], &h->saved_len[i])
            || !link_harness_get(&r, 8, &h->saved_frame[i]))
         return link_harness_bad_state(h, "truncated");
      if (h->saved_frame[i] != (unsigned long)h->saved_frame[i])
         return link_harness_bad_state(h, "a frame index too large");
      if (!link_harness_get(&r, 1, &v))
         return link_harness_bad_state(h, "truncated");
      if (v > 1)
         return link_harness_bad_state(h, "an inside-an-advance byte neither 0 nor 1");
      h->saved_in_frame[i] = v != 0;
      if (!link_harness_get(&r, 4, &v) || v > r.left / 2)
         return link_harness_bad_state(h, "truncated");
      if (v && !h->saved_in_frame[i])
         return link_harness_bad_state(h, "audio of a frame for a console at an edge");
      h->saved_audio[i]     = r.s;
      h->saved_audio_len[i] = (size_t)v;
      r.s                  += 2 * (size_t)v;
      r.left               -= 2 * (size_t)v;
   }
   if (!link_harness_get_block(&r, &h->saved_bus, &h->saved_bus_len))
      return link_harness_bad_state(h, "truncated");
   if (r.left)
      return link_harness_bad_state(h, "bytes past its end");
   return true;
}

static bool link_harness_hash_file(const char *path, uint64_t *out)
{
   RFILE *f = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
   unsigned char *buf;
   xxh64_state_t state;
   int64_t got;
   if (!f)
      return false;
   if (!(buf = (unsigned char*)malloc(LINK_HARNESS_CHUNK)))
   {
      filestream_close(f);
      return false;
   }
   xxh64_reset(&state, 0);
   while ((got = filestream_read(f, buf, LINK_HARNESS_CHUNK)) > 0)
      xxh64_update(&state, buf, (size_t)got);
   free(buf);
   filestream_close(f);
   *out = xxh64_digest(&state);
   return got == 0;
}

/* Every core, ROM and save file, and the state, hashed before the run */
static bool link_harness_hash_inputs(struct link_harness *h)
{
   size_t i;
   if (!(h->inputs = (struct link_harness_input*)calloc(h->scn.console_count * 3 + 1,
               sizeof(*h->inputs))))
      return false;
   if (h->state_path)
      h->inputs[h->input_count++].path = h->state_path;
   for (i = 0; i < h->scn.console_count; i++)
   {
      const struct link_scenario_console *k = &h->scn.consoles[i];
      h->inputs[h->input_count++].path = k->core;
      if (k->rom)
         h->inputs[h->input_count++].path = k->rom;
      if (k->save)
         h->inputs[h->input_count++].path = k->save;
   }
   for (i = 0; i < h->input_count; i++)
      if (!link_harness_hash_file(h->inputs[i].path, &h->inputs[i].hash))
      {
         fprintf(stderr, "link_harness: cannot read %s\n", h->inputs[i].path);
         return false;
      }
   return true;
}

static void link_harness_check_inputs(struct link_harness *h)
{
   size_t i;
   for (i = 0; i < h->input_count; i++)
   {
      uint64_t hash;
      if (link_harness_hash_file(h->inputs[i].path, &hash) && hash == h->inputs[i].hash)
         continue;
      fprintf(stderr, "link_harness: input file changed: %s\n", h->inputs[i].path);
      h->failed = true;
   }
}

static RFILE *link_harness_create(const char *out, const char *name)
{
   char *path = link_scenario_join(out, name);
   RFILE *f   = path ? filestream_open(path, RETRO_VFS_FILE_ACCESS_WRITE,
         RETRO_VFS_FILE_ACCESS_HINT_NONE) : NULL;
   if (!f)
      fprintf(stderr, "link_harness: cannot write %s\n", path ? path : name);
   free(path);
   return f;
}

static void link_harness_write(RFILE *f, char *line)
{
   size_t len = strlen(line);
   line[len]  = '\n';
   filestream_write(f, line, (int64_t)len + 1);
   line[len]  = '\0';
}

static bool link_harness_outputs(struct link_harness *h)
{
   if (!path_mkdir(h->out))
   {
      fprintf(stderr, "link_harness: cannot make %s\n", h->out);
      return false;
   }
   if (h->scn.system)
      h->system_dir = (char*)malloc(strlen(h->scn.system) + 1);
   else
      h->system_dir = link_scenario_join(h->out, "system");
   if (!h->system_dir)
      return false;
   if (h->scn.system)
      strcpy(h->system_dir, h->scn.system);
   else if (!path_mkdir(h->system_dir))
   {
      fprintf(stderr, "link_harness: cannot make %s\n", h->system_dir);
      return false;
   }
   if (h->times_path)
   {
      /* A step for each frame from the first to the end */
      if (!(h->spans = (retro_perf_tick_t*)calloc(h->scn.end_frame - h->state_frame + 1,
            sizeof(*h->spans))))
         return false;
      if (!(h->times = filestream_open(h->times_path, RETRO_VFS_FILE_ACCESS_WRITE,
            RETRO_VFS_FILE_ACCESS_HINT_NONE)))
      {
         fprintf(stderr, "link_harness: cannot write %s\n", h->times_path);
         return false;
      }
   }
   return (h->trace = link_harness_create(h->out, "trace.txt"))
      && (h->messages = link_harness_create(h->out, "messages.log"));
}

/* The bus, the scheduler and every console loaded */
static bool link_harness_session(struct link_harness *h)
{
   unsigned n = (unsigned)h->scn.console_count;
   unsigned i;
   if (     !(h->bus = link_bus_new(n))
         || !(h->sched = link_sched_new(h->bus))
         || !(h->consoles = (link_console_t*)calloc(n, sizeof(*h->consoles)))
         || !(h->targets = (uint64_t*)calloc(2 * (size_t)n, sizeof(*h->targets))))
      return false;
   /* its scenarios read what was sent */
   link_bus_set_journal(h->bus, true);
   h->retargets = h->targets + n;
   link_sched_set_pick(h->sched, h->pick, h->seed);
   link_sched_set_done(h->sched, link_console_done);
   if (!h->no_follow)
      link_sched_set_resume(h->sched, link_console_enter);
   link_console_session(h->sched, h->bus, h->consoles, &h->scn, h->system_dir,
         h->require_renderer, h->vk_validate, h->log_info, h->times_path != NULL);
   for (i = 0; i < n; i++)
   {
      size_t stack = h->scn.consoles[i].stack ? h->scn.consoles[i].stack : LINK_SCHED_DEFAULT_STACK;
      if (stack < h->min_stack)
         stack = h->min_stack;
      if (h->scn.consoles[i].render && stack < LINK_HARNESS_RENDER_STACK)
         stack = LINK_HARNESS_RENDER_STACK;
      if (link_sched_add(h->sched, link_console_run, &h->consoles[i], stack) != (int)i)
         return false;
   }
   for (i = 0; i < n; i++)
      if (!link_console_open(&h->consoles[i], i, h->out) || !link_console_start(&h->consoles[i]))
         return false;
   return true;
}

static bool link_harness_write_file(const char *dir, const char *name, const void *data,
      size_t len)
{
   char *path = link_scenario_join(dir, name);
   bool ok    = path && filestream_write_file(path, data, (int64_t)len);
   if (!ok)
      fprintf(stderr, "link_harness: cannot write %s in %s\n", name, dir);
   free(path);
   return ok;
}

/* Each console's state saved again right after a load, before its next
 * retro_run, as a frontend may save while paused: it must be the state the
 * console loaded, and saving it must make no call the bus counts as
 * misplaced */
static void link_harness_resave(struct link_harness *h)
{
   unsigned i;
   for (i = 0; i < h->scn.console_count; i++)
   {
      link_console_t *c = &h->consoles[i];
      struct link_bus_counts before, after;
      unsigned char *buf;
      size_t size, at = 0;
      bool ok;
      link_bus_get_counts(h->bus, &before);
      size = link_console_state_size(c);
      ok   = (buf = (unsigned char*)malloc(size ? size : 1)) != NULL
         && link_console_serialize(c, buf, size);
      link_bus_get_counts(h->bus, &after);
      if (after.misplaced_call != before.misplaced_call)
      {
         fprintf(stderr, "link_harness: console %u made a link call while its state was saved"
               " right after the load\n", i);
         h->failed = true;
      }
      if (!ok)
      {
         fprintf(stderr, "link_harness: console %u: no state saved right after the load\n", i);
         h->failed = true;
      }
      else
      {
         while (at < size && at < h->saved_len[i] && buf[at] == h->saved[i][at])
            at++;
         if (at < size || size != h->saved_len[i])
         {
            fprintf(stderr, "link_harness: console %u: a save right after the load differs at"
                  " byte %lu from the state it loaded\n", i, (unsigned long)at);
            link_harness_write_file(c->dir, "resaved.state", buf, size);
            h->failed = true;
         }
      }
      free(buf);
   }
}

/* At a frame edge, into cores that are loaded: the bus, then each core's
 * state inside its own entry, then a re-join of its ports */
static bool link_harness_load_state(struct link_harness *h)
{
   unsigned i;
   if (!link_bus_load(h->bus, h->saved_bus, h->saved_bus_len))
      return link_harness_bad_state(h, "the bus refused it");
   for (i = 0; i < h->scn.console_count; i++)
   {
      if (!link_console_unserialize(&h->consoles[i], h->saved[i], h->saved_len[i]))
      {
         fprintf(stderr, "link_harness: %s: bad state: console %u's core refused it\n",
               h->state_path, i);
         return false;
      }
      if (link_sched_in_frame(h->sched, i) != h->saved_in_frame[i])
      {
         fprintf(stderr, "link_harness: %s: bad state: console %u is inside an advance in the"
               " bus's state or in its own, not both\n", h->state_path, i);
         return false;
      }
      if (     h->saved_in_frame[i]
            && !link_console_resume(&h->consoles[i], h->saved_audio[i], h->saved_audio_len[i]))
         return false;
      h->consoles[i].frame = (unsigned long)h->saved_frame[i];
      link_bus_renumbered(h->bus, i);
   }
   h->loaded = true;
   if (!h->times_path)
      link_harness_resave(h);
   return true;
}

/* Every option key must be one its core declared */
static void link_harness_check_options(struct link_harness *h)
{
   size_t i;
   for (i = 0; i < h->scn.option_count; i++)
   {
      const struct link_scenario_option *o = &h->scn.options[i];
      if (link_console_declared(&h->consoles[o->console], o->key))
         continue;
      if (o->line)
         fprintf(stderr, "link_harness: %s:%u: console %u's core declares no option %s\n",
               h->scn.path, o->line, o->console, o->key);
      else
         fprintf(stderr, "link_harness: --option %u %s: its core declares no such option\n",
               o->console, o->key);
      h->failed = true;
   }
}

/* v in decimal: C89's printf has no 64-bit format. s holds 21 chars. */
static const char *link_harness_dec(char *s, uint64_t v)
{
   char *d = s + 20;
   *d      = '\0';
   do
   {
      *--d = (char)('0' + (unsigned)(v % 10));
      v   /= 10;
   } while (v);
   return d;
}

static unsigned char *link_harness_put(unsigned char *s, uint64_t v, unsigned bytes)
{
   unsigned i;
   for (i = 0; i < bytes; i++, v >>= 8)
      *s++ = (unsigned char)(v & 0xFF);
   return s;
}

/* A console inside a frame is saved only if its core set
 * RETRO_LINK_SAVE_IN_ADVANCE */
static bool link_harness_savable(struct link_harness *h, const struct link_scenario_event *e)
{
   unsigned i;
   bool ok = true;
   for (i = 0; i < h->scn.console_count; i++)
      if (     link_sched_in_frame(h->sched, i)
            && !(link_bus_get_flags(h->bus, i) & RETRO_LINK_SAVE_IN_ADVANCE))
      {
         fprintf(stderr, "link_harness: %s:%u: console %u is inside a frame and its core did not"
               " set RETRO_LINK_SAVE_IN_ADVANCE\n", h->scn.path, e->line, i);
         h->failed = true;
         ok        = false;
      }
   return ok;
}

/* The samples a save keeps of console i's frame: those before it, if it
 * is inside an advance */
static size_t link_harness_kept(const struct link_harness *h, unsigned i)
{
   return link_sched_in_frame(h->sched, i) ? h->consoles[i].kept_count : 0;
}

/* Whether console i is inside an advance, and the audio of that frame */
static unsigned char *link_harness_save_frame(const struct link_harness *h, unsigned i,
      unsigned char *s)
{
   size_t count = link_harness_kept(h, i);
   size_t j;
   s = link_harness_put(s, link_sched_in_frame(h->sched, i), 1);
   s = link_harness_put(s, count, 4);
   for (j = 0; j < count; j++)
      s = link_harness_put(s, (uint16_t)h->consoles[i].kept_audio[j], 2);
   return s;
}

/* out/<name>.state: magic, version, frame, scenario hash, console count;
 * for each console its retro_serialize output after its size, its own
 * frames finished, whether it is inside an advance (1 byte) and the audio
 * of that frame before the save (a count of samples, 4 bytes, then the
 * samples); then the bus blob after its size; little-endian. Each core and
 * the bus write in place. */
static void link_harness_save(struct link_harness *h, const struct link_scenario_event *e,
      unsigned long frame)
{
   size_t bus_len     = link_bus_save_size(h->bus);
   size_t len         = 4 + 4 + 8 + 8 + 4 + 8 + bus_len;
   size_t *sizes      = (size_t*)calloc(h->scn.console_count, sizeof(*sizes));
   unsigned char *buf = NULL, *s;
   char *name         = NULL;
   unsigned i;
   bool ok            = sizes != NULL;
   if (!link_harness_savable(h, e))
   {
      free(sizes);
      return;
   }
   for (i = 0; ok && i < h->scn.console_count; i++)
   {
      sizes[i] = link_console_state_size(&h->consoles[i]);
      len     += 8 + sizes[i] + 8 + 1 + 4 + 2 * link_harness_kept(h, i);
   }
   if (ok)
   {
      buf  = (unsigned char*)malloc(len);
      name = (char*)malloc(strlen(e->name) + sizeof(".state"));
      ok   = buf && name;
   }
   if (ok)
   {
      s = buf;
      memcpy(s, LINK_HARNESS_STATE_MAGIC, 4);
      s = link_harness_put(s + 4, LINK_HARNESS_STATE_VERSION, 4);
      s = link_harness_put(s, frame, 8);
      s = link_harness_put(s, h->scn.hash, 8);
      s = link_harness_put(s, h->scn.console_count, 4);
      for (i = 0; ok && i < h->scn.console_count; i++)
      {
         s = link_harness_put(s, sizes[i], 8);
         if (!link_console_serialize(&h->consoles[i], s, sizes[i]))
         {
            fprintf(stderr, "link_harness: %s:%u: console %u: retro_serialize failed\n",
                  h->scn.path, e->line, i);
            ok = false;
         }
         s = link_harness_put(s + sizes[i], h->consoles[i].frame, 8);
         s = link_harness_save_frame(h, i, s);
      }
      if (ok)
      {
         s = link_harness_put(s, bus_len, 8);
         sprintf(name, "%s.state", e->name);
         ok = link_bus_save(h->bus, s, bus_len)
            && link_harness_write_file(h->out, name, buf, len);
      }
   }
   if (!ok)
   {
      fprintf(stderr, "link_harness: %s:%u: no state saved\n", h->scn.path, e->line);
      h->failed = true;
   }
   free(name);
   free(buf);
   free(sizes);
}

/* For a person: a PNG of each console's picture in its last finished frame,
 * the bus dump, the counts, and where each console stands. A console not
 * held that has finished a frame since it started, loaded or was held and
 * kept no picture fails the run. */
static void link_harness_checkpoint(struct link_harness *h, const struct link_scenario_event *e)
{
   struct link_bus_counts counts;
   char line[LINK_HARNESS_LINE];
   char dec[21];
   char *dir  = link_scenario_join(h->out, e->name);
   char *text = NULL;
   RFILE *f   = NULL;
   size_t len = 0;
   unsigned i;
   bool ok    = dir && path_mkdir(dir);
   for (i = 0; ok && i < h->scn.console_count; i++)
   {
      const link_console_t *c = &h->consoles[i];
      char *path;
      if (link_bus_is_held(h->bus, i))
         continue;
      if (!c->pictured)
      {
         if (c->ran)
         {
            fprintf(stderr, "link_harness: %s:%u: checkpoint %s: console %u kept no picture\n",
                  h->scn.path, e->line, e->name, i);
            h->failed = true;
         }
         continue;
      }
      sprintf(line, "c%u.png", i);
      if (     !(path = link_scenario_join(dir, line))
            || !rpng_save_image_argb(path, c->shown.argb, c->shown.width, c->shown.height,
               c->shown.width * (unsigned)sizeof(*c->shown.argb)))
         ok = false;
      free(path);
   }
   if (ok)
   {
      len = link_bus_dump(h->bus, NULL, 0);
      ok  = (text = (char*)malloc(len + 1)) != NULL;
   }
   if (ok)
   {
      link_bus_dump(h->bus, text, len + 1);
      ok = link_harness_write_file(dir, "bus.txt", text, len);
   }
   if (ok)
      ok = (f = link_harness_create(dir, "counts.txt")) != NULL;
   if (ok)
   {
      link_bus_get_counts(h->bus, &counts);
      for (i = 0; i < LINK_SCENARIO_COUNTERS; i++)
      {
         sprintf(line, "%s %s", link_scenario_counter_name(i),
               link_harness_dec(dec, link_scenario_counter_value(&counts, i)));
         link_harness_write(f, line);
      }
      filestream_close(f);
      ok = (f = link_harness_create(dir, "consoles.txt")) != NULL;
   }
   if (ok)
   {
      for (i = 0; i < h->scn.console_count; i++)
      {
         sprintf(line, "c%u frame %lu in_frame %d", i, h->consoles[i].frame,
               link_sched_in_frame(h->sched, i) ? 1 : 0);
         link_harness_write(f, line);
      }
      filestream_close(f);
   }
   if (!ok)
   {
      fprintf(stderr, "link_harness: %s:%u: checkpoint %s not written\n", h->scn.path,
            e->line, e->name);
      h->failed = true;
   }
   free(text);
   free(dir);
}

static void link_harness_expect_address(struct link_harness *h,
      const struct link_scenario_event *e)
{
   char address[21];
   unsigned got;
   if (!link_console_address(&h->consoles[e->console], e->address, &got))
   {
      fprintf(stderr, "link_harness: %s:%u: address %s is not mapped\n", h->scn.path, e->line,
            link_harness_dec(address, e->address));
      h->failed = true;
   }
   else if (got != e->value)
   {
      fprintf(stderr, "link_harness: %s:%u: expect failed: console %u address %s is %u, not %u\n",
            h->scn.path, e->line, e->console, link_harness_dec(address, e->address), got,
            e->value);
      h->failed = true;
   }
}

static void link_harness_expect(struct link_harness *h, const struct link_scenario_event *e)
{
   unsigned got;
   if (e->by_address)
   {
      link_harness_expect_address(h, e);
      return;
   }
   /* These read through the core's entry points, which a core inside a
    * frame is not called with; an addr line reads the kept map */
   if (link_sched_in_frame(h->sched, e->console))
   {
      fprintf(stderr, "link_harness: %s:%u: console %u is inside a frame\n",
            h->scn.path, e->line, e->console);
      h->failed = true;
      return;
   }
   if (!link_console_byte(&h->consoles[e->console], e->memory, e->offset, &got))
   {
      fprintf(stderr, "link_harness: %s:%u: console %u's core has no byte %lu there\n",
            h->scn.path, e->line, e->console, e->offset);
      h->failed = true;
   }
   else if (got != e->value)
   {
      fprintf(stderr, "link_harness: %s:%u: expect failed: console %u byte %lu is %u, not %u\n",
            h->scn.path, e->line, e->console, e->offset, got, e->value);
      h->failed = true;
   }
}

/* A membership line the bus refuses fails the run */
static void link_harness_member(struct link_harness *h, const struct link_scenario_event *e,
      bool done)
{
   if (done)
      return;
   fprintf(stderr, "link_harness: %s:%u: the bus refused the %s\n", h->scn.path, e->line,
         link_harness_kind[e->kind]);
   h->failed = true;
}

/* The scenario's lines at a frame, at the edge before it runs */
static void link_harness_edge(struct link_harness *h, unsigned long frame, size_t *next)
{
   while (*next < h->scn.event_count && h->scn.events[*next].frame == frame)
   {
      const struct link_scenario_event *e = &h->scn.events[(*next)++];
      switch (e->kind)
      {
         case LINK_SCENARIO_CABLE:
            link_harness_member(h, e,
                  link_bus_cable(h->bus, e->console, e->port, e->console_b, e->port_b));
            break;
         case LINK_SCENARIO_UNCABLE:
            link_harness_member(h, e, link_bus_uncable(h->bus, e->console, e->port));
            break;
         case LINK_SCENARIO_HOLD:
            if (link_bus_hold(h->bus, e->console))
               link_console_held(&h->consoles[e->console]);
            else
               link_harness_member(h, e, false);
            break;
         case LINK_SCENARIO_UNHOLD:
            link_harness_member(h, e, link_bus_unhold(h->bus, e->console));
            break;
         case LINK_SCENARIO_RESET:
            if (link_sched_in_frame(h->sched, e->console))
            {
               fprintf(stderr, "link_harness: %s:%u: console %u is inside a frame\n",
                     h->scn.path, e->line, e->console);
               h->failed = true;
               break;
            }
            link_console_reset(&h->consoles[e->console]);
            link_bus_renumbered(h->bus, e->console);
            break;
         case LINK_SCENARIO_SAVE:
            link_harness_save(h, e, frame);
            break;
         case LINK_SCENARIO_CHECKPOINT:
            link_harness_checkpoint(h, e);
            break;
         case LINK_SCENARIO_EXPECT:
            link_harness_expect(h, e);
            break;
         case LINK_SCENARIO_DEVICE:
            if (!link_console_device(&h->consoles[e->console], e->port, e->device))
            {
               fprintf(stderr, "link_harness: %s:%u: console %u is inside a frame\n",
                     h->scn.path, e->line, e->console);
               h->failed = true;
            }
            break;
         default:
            break;
      }
   }
}

/* Before step frame's run, the next checkpoint, which each console's frames
 * keep their pictures for: console 0 stands at edge frame, so the
 * checkpoint's instant is its edge that many steps on */
static void link_harness_keep(const struct link_harness *h, size_t next, unsigned long frame)
{
   uint64_t since, span, rate = 0, at = 0;
   unsigned long steps = 0;
   for (; next < h->scn.event_count; next++)
      if (h->scn.events[next].kind == LINK_SCENARIO_CHECKPOINT)
      {
         steps = h->scn.events[next].frame - frame;
         break;
      }
   if (     steps && link_bus_console_edge(h->bus, 0, &since, &span, &rate) && span
         && steps <= (~(uint64_t)0 - since) / span)
      at = since + steps * span;
   else
      rate = 0;
   link_console_step(steps, at, rate);
}

/* out/stuck.txt: each console parked at the release, and what bounds it,
 * or that it was parked for advancing without progress */
static void link_harness_stuck(struct link_harness *h, unsigned long frame)
{
   char line[LINK_HARNESS_LINE];
   unsigned n = link_sched_stuck_report(h->sched, NULL, 0);
   struct link_sched_stuck *k = (struct link_sched_stuck*)calloc(n + 1, sizeof(*k));
   RFILE *f   = k ? link_harness_create(h->out, "stuck.txt") : NULL;
   unsigned i;
   if (!f)
   {
      h->failed = true;
      free(k);
      return;
   }
   link_sched_stuck_report(h->sched, k, n);
   for (i = 0; i < n; i++)
   {
      if (k[i].port == UINT_MAX)
         sprintf(line, "F %lu C %u no progress local %08lx%08lx request %08lx%08lx"
               " grant %08lx%08lx", frame, k[i].console,
               LINK_HARNESS_HI(k[i].local_tick), LINK_HARNESS_LO(k[i].local_tick),
               LINK_HARNESS_HI(k[i].request_tick), LINK_HARNESS_LO(k[i].request_tick),
               LINK_HARNESS_HI(k[i].bound), LINK_HARNESS_LO(k[i].bound));
      else
         sprintf(line, "F %lu C %u port %u local %08lx%08lx request %08lx%08lx"
               " bound %08lx%08lx by %u:%u%s", frame, k[i].console, k[i].port,
               LINK_HARNESS_HI(k[i].local_tick), LINK_HARNESS_LO(k[i].local_tick),
               LINK_HARNESS_HI(k[i].request_tick), LINK_HARNESS_LO(k[i].request_tick),
               LINK_HARNESS_HI(k[i].bound), LINK_HARNESS_LO(k[i].bound),
               k[i].bound_console, k[i].bound_port, k[i].edge_unknown ? " edge unknown" : "");
      link_harness_write(f, line);
   }
   filestream_close(f);
   free(k);
}

static void link_harness_where(const char *line, char *where)
{
   unsigned long frame = 0;
   unsigned console    = 0;
   if (sscanf(line, "F %lu C %u", &frame, &console) == 2)
      sprintf(where, "frame %lu console %u", frame, console);
   else if (sscanf(line, "F %lu", &frame) == 1)
      sprintf(where, "frame %lu console bus", frame);
   else
      strcpy(where, "the end");
}

/* Whether two trace lines are equal with the fields cut names left out */
static bool link_harness_same(const char *a, const char *b, const char *cut)
{
   for (;; a++, b++)
   {
      while (a[0] == ' ' && a[1] && strchr(cut, a[1]) && a[2] == ' ' && !strncmp(a, b, 3))
      {
         a += 3;
         b += 3;
         while (*a && *a != ' ')
            a++;
         while (*b && *b != ' ')
            b++;
      }
      if (*a != *b)
         return false;
      if (!*a)
         return true;
   }
}

/* Compares a trace line with the expected one, up to the first difference.
 * Until a state is loaded the frames are a fresh machine's, compared in the
 * fields the scenario's compare-fresh line names. */
static void link_harness_compare(struct link_harness *h, const char *line)
{
   const char *want;
   char where[64];
   if (!h->expect_text || h->differed)
      return;
   want = h->expect_next < h->expect_count ? h->expect[h->expect_next++] : NULL;
   if (want && line && link_harness_same(want, line, h->loaded ? "" : h->scn.fresh_cut))
      return;
   link_harness_where(line ? line : want, where);
   fprintf(stderr, "trace differs at %s: expected %s got %s\n", where,
         want ? want : "(nothing)", line ? line : "(nothing)");
   h->differed = true;
   h->failed   = true;
}

/* Each frame a console finished in step frame, by console and then its own
 * frame; a held console that finished none is HELD */
static void link_harness_trace(struct link_harness *h, unsigned long frame)
{
   char line[LINK_HARNESS_LINE];
   unsigned i;
   size_t j;
   uint64_t bus;
   for (i = 0; i < h->scn.console_count; i++)
   {
      link_console_t *c = &h->consoles[i];
      if (!c->finished_count && link_bus_is_held(h->bus, i))
      {
         sprintf(line, "F %lu C %u HELD", frame, i);
         link_harness_write(h->trace, line);
         link_harness_compare(h, line);
      }
      for (j = 0; j < c->finished_count; j++)
      {
         const struct link_console_finished *f = &c->finished[j];
         int len = sprintf(line, "F %lu C %u N %lu V %08lx%08lx A %08lx%08lx S ", frame, i,
               f->frame, LINK_HARNESS_HI(f->video), LINK_HARNESS_LO(f->video),
               LINK_HARNESS_HI(f->audio), LINK_HARNESS_LO(f->audio));
         /* --times saves no state */
         if (h->times_path)
            strcpy(line + len, "-");
         else
         {
            if (!f->saved)
            {
               fprintf(stderr, "link_harness: console %u: retro_serialize failed in its frame"
                     " %lu\n", i, f->frame);
               h->failed = true;
            }
            sprintf(line + len, "%08lx%08lx", LINK_HARNESS_HI(f->state),
                  LINK_HARNESS_LO(f->state));
         }
         link_harness_write(h->trace, line);
         link_harness_compare(h, line);
      }
      c->finished_count = 0;
   }
   bus = link_bus_hash(h->bus);
   sprintf(line, "F %lu BUS %08lx%08lx", frame, LINK_HARNESS_HI(bus), LINK_HARNESS_LO(bus));
   link_harness_write(h->trace, line);
   link_harness_compare(h, line);
}

/* Receiving port, then sender, then the sender's own order: never the
 * order the consoles happened to run in */
static int link_harness_sent_cmp(const void *a, const void *b)
{
   const struct link_harness_sent *x = (const struct link_harness_sent*)a;
   const struct link_harness_sent *y = (const struct link_harness_sent*)b;
   if (x->e->to_console != y->e->to_console)
      return x->e->to_console < y->e->to_console ? -1 : 1;
   if (x->e->to_port != y->e->to_port)
      return x->e->to_port < y->e->to_port ? -1 : 1;
   if (x->e->from_console != y->e->from_console)
      return x->e->from_console < y->e->from_console ? -1 : 1;
   if (x->e->from_port != y->e->from_port)
      return x->e->from_port < y->e->from_port ? -1 : 1;
   return x->order < y->order ? -1 : x->order > y->order;
}

static void link_harness_messages(struct link_harness *h, unsigned long frame)
{
   char line[LINK_HARNESS_LINE];
   size_t n = link_bus_journal(h->bus, NULL, 0);
   size_t i;
   if (!n)
      return;
   if (n > h->journal_cap)
   {
      struct link_bus_sent *journal = (struct link_bus_sent*)realloc(h->journal,
            n * sizeof(*journal));
      struct link_harness_sent *sent;
      if (journal)
         h->journal = journal;
      if (!journal || !(sent = (struct link_harness_sent*)realloc(h->sent, n * sizeof(*sent))))
      {
         fprintf(stderr, "link_harness: out of memory in frame %lu\n", frame);
         h->failed = true;
         return;
      }
      h->sent        = sent;
      h->journal_cap = n;
   }
   link_bus_journal(h->bus, h->journal, n);
   for (i = 0; i < n; i++)
   {
      h->sent[i].e     = &h->journal[i];
      h->sent[i].order = i;
   }
   qsort(h->sent, n, sizeof(*h->sent), link_harness_sent_cmp);
   for (i = 0; i < n; i++)
   {
      const struct link_bus_sent *e = h->sent[i].e;
      sprintf(line, "F %lu %u:%u -> %u:%u stamp %08lx%08lx landing %08lx%08lx len %lu"
            " head %02x%02x%02x%02x%02x%02x%02x%02x", frame,
            e->from_console, e->from_port, e->to_console, e->to_port,
            LINK_HARNESS_HI(e->stamp), LINK_HARNESS_LO(e->stamp),
            LINK_HARNESS_HI(e->landing), LINK_HARNESS_LO(e->landing),
            (unsigned long)e->len, e->head[0], e->head[1], e->head[2], e->head[3],
            e->head[4], e->head[5], e->head[6], e->head[7]);
      link_harness_write(h->messages, line);
   }
}

/* Every counter must be the scenario's expect-count, else 0 */
static void link_harness_check_counts(struct link_harness *h)
{
   struct link_bus_counts counts;
   char got[21], want[21];
   unsigned i;
   link_bus_get_counts(h->bus, &counts);
   for (i = 0; i < LINK_SCENARIO_COUNTERS; i++)
   {
      uint64_t v      = link_scenario_counter_value(&counts, i);
      uint64_t wanted = 0;
      size_t j;
      for (j = 0; j < h->scn.count_count; j++)
         if (h->scn.counts[j].counter == i)
            wanted = h->scn.counts[j].value;
      if (v == wanted)
         continue;
      fprintf(stderr, "link_harness: the bus counted %s %s times, not %s\n",
            link_scenario_counter_name(i), link_harness_dec(got, v),
            link_harness_dec(want, wanted));
      h->failed = true;
   }
}

/* Step frame: console 0 to its edge frame + 1, and every other console to
 * its first edge at or after that instant or parked inside the frame that
 * crosses it. A run that leaves console 0 short of its edge, parked on a
 * console at its target, has made spans known that move the targets on: it
 * runs again to them, which never take console 0 past its edge. False when
 * they do not move. */
static bool link_harness_step(struct link_harness *h, unsigned long frame,
      enum link_sched_frame *result)
{
   size_t size = h->scn.console_count * sizeof(*h->targets);
   uint64_t goal;
   link_bus_journal_reset(h->bus);
   link_sched_targets_to(h->sched, 0, h->targets);
   goal = h->targets[0];
   for (;;)
   {
      *result = link_sched_run(h->sched, h->targets);
      if (*result == LINK_SCHED_FRAME_RELEASED || link_sched_frames(h->sched, 0) >= goal)
         return true;
      link_sched_targets_to(h->sched, 0, h->retargets);
      if (!memcmp(h->retargets, h->targets, size))
      {
         fprintf(stderr, "link_harness: console 0 stopped short of its edge in frame %lu\n",
               frame);
         h->failed = true;
         return false;
      }
      memcpy(h->targets, h->retargets, size);
   }
}

/* Fails the run, naming the frame, the first time the scheduler has
 * refused a link call from another thread, and the first time a thread of
 * a core's own has made each kind of callback */
static void link_harness_foreign(struct link_harness *h, unsigned long frame)
{
   static const char *const calls[LINK_CONSOLE_CALLS] = {
      "video_refresh", "audio_sample", "audio_sample_batch", "input_poll", "input_state"
   };
   struct link_console_others others;
   struct link_sched_stats stats;
   unsigned i;
   link_console_others(&others);
   for (i = 0; i < LINK_CONSOLE_CALLS; i++)
      if (others.calls[i] && !(h->others_named & (1u << i)))
      {
         fprintf(stderr, "link_harness: frame %lu: %s from another thread\n", frame, calls[i]);
         h->others_named |= 1u << i;
         h->failed        = true;
      }
   if (h->foreign_named)
      return;
   link_sched_get_stats(h->sched, &stats);
   if (!stats.foreign_calls)
      return;
   fprintf(stderr, "link_harness: frame %lu: link calls from another thread were refused\n",
         frame);
   h->foreign_named = true;
   h->failed        = true;
}

/* Goes on from the state: the lines up to the save line that wrote it are
 * in it already and are skipped, and so are the expected trace's lines
 * before its frame */
static void link_harness_resume(struct link_harness *h, unsigned long *frame, size_t *next)
{
   unsigned long f;
   *frame         = h->state_frame;
   *next          = h->state_event;
   h->expect_next = 0;
   while (h->expect_next < h->expect_count
         && sscanf(h->expect[h->expect_next], "F %lu", &f) == 1 && f < h->state_frame)
      h->expect_next++;
}

/* A core is not loaded or unloaded inside a frame: the frames in progress
 * are abandoned, traced nowhere, and must not move the bus counts */
static void link_harness_abandon(struct link_harness *h)
{
   struct link_bus_counts before, after;
   unsigned i;
   bool in_frame = false;
   for (i = 0; i < h->scn.console_count; i++)
      in_frame = in_frame || link_sched_in_frame(h->sched, i);
   if (!in_frame)
      return;
   link_bus_get_counts(h->bus, &before);
   link_sched_abandon(h->sched);
   link_bus_get_counts(h->bus, &after);
   for (i = 0; i < LINK_SCENARIO_COUNTERS; i++)
      if (link_scenario_counter_value(&before, i) != link_scenario_counter_value(&after, i))
      {
         fprintf(stderr, "link_harness: abandoning the frames in progress moved the bus's"
               " count of %s\n", link_scenario_counter_name(i));
         h->failed = true;
      }
}

/* A --from run's warm=1 consoles run their frame 0, with its buttons,
 * before the load, for a core that has no machine to load into before its
 * first retro_run. They run alone: no line of the scenario has acted, so
 * they are cabled to nothing, and no other console runs. The frame is in
 * no trace, messages.log or frame count and keeps no picture or audio. It
 * must finish: a console it leaves parked, or a release, fails the run, and
 * the parked console is abandoned as before a --rewind load. The load then
 * replaces the bus, what the frame sent with it, and every console's state. */
static void link_harness_warm(struct link_harness *h)
{
   enum link_sched_frame result;
   unsigned i;
   bool warm = false;
   for (i = 0; i < h->scn.console_count; i++)
      warm = warm || h->scn.consoles[i].warm;
   if (!warm)
      return;
   for (i = 0; i < h->scn.console_count; i++)
      h->targets[i] = link_sched_frames(h->sched, i) + (h->scn.consoles[i].warm ? 1 : 0);
   link_bus_journal_reset(h->bus);
   if ((result = link_sched_run(h->sched, h->targets)) != LINK_SCHED_FRAME_DONE)
   {
      fprintf(stderr, "link_harness: the warm frame %s\n",
            result == LINK_SCHED_FRAME_RELEASED ? "released the bus" : "left a console parked");
      h->failed = true;
   }
   link_harness_abandon(h);
   for (i = 0; i < h->scn.console_count; i++)
      h->consoles[i].finished_count = 0;
}

/* --times: a line for each step, "<step> <usec>". Where the counter's rate
 * is not stated, as on x86, it is measured from the clock reading before
 * the first step to the one here, the harness's only two. */
static void link_harness_times(struct link_harness *h)
{
   char line[LINK_HARNESS_LINE];
   char dec[21];
   size_t i;
   cpu_features_perf_calibrate(cpu_features_get_time_usec());
   for (i = 0; i < h->span_count; i++)
   {
      retro_time_t usec = CPU_FEATURES_MARK_TO_USEC(h->spans[i]);
      sprintf(line, "%lu %s", h->state_frame + (unsigned long)i,
            link_harness_dec(dec, usec > 0 ? (uint64_t)usec : 0));
      link_harness_write(h->times, line);
   }
}

/* Runs from the first frame, or from the --from state. With --rewind the
 * session runs to the scenario's last edge, before the frame of its end or
 * of its release, and there, in place of that edge's lines, the frames in
 * progress are abandoned, the state is loaded into it and it goes on from
 * the state. */
static void link_harness_run(struct link_harness *h)
{
   const struct link_scenario *s = &h->scn;
   unsigned long last  = s->stuck_line ? s->stuck_frame : s->end_frame;
   unsigned long frame = 0;
   size_t next    = 0;
   bool rewinding = h->rewinding;
   bool stuck     = false;
   link_harness_check_options(h);
   if (h->state_path && !rewinding)
      link_harness_resume(h, &frame, &next);
   if (h->times_path)
   {
      (void)CPU_FEATURES_MARK_TO_USEC(0); /* asks for the rate */
      cpu_features_perf_calibrate(cpu_features_get_time_usec());
   }
   for (;; frame++)
   {
      enum link_sched_frame result;
      retro_perf_tick_t start = 0;
      bool stepped;
      if (rewinding && frame == last)
      {
         link_harness_abandon(h);
         if (!link_harness_load_state(h))
         {
            h->failed = true;
            return;
         }
         link_harness_resume(h, &frame, &next);
         rewinding = false;
      }
      link_harness_edge(h, frame, &next);
      if (frame == s->end_frame)
         break;
      link_harness_keep(h, next, frame);
      if (h->times_path)
         start = CPU_FEATURES_MARK();
      stepped = link_harness_step(h, frame, &result);
      if (h->times_path)
         h->spans[h->span_count++] = CPU_FEATURES_MARK() - start;
      link_harness_foreign(h, frame);
      h->frames++;
      link_harness_trace(h, frame);
      link_harness_messages(h, frame);
      if (!stepped)
         break;
      if (result == LINK_SCHED_FRAME_RELEASED)
      {
         link_harness_stuck(h, frame);
         stuck = true;
         if (!s->stuck_line || frame != s->stuck_frame)
         {
            if (s->stuck_line)
               fprintf(stderr, "link_harness: %s:%u: the bus was released in frame %lu, not %lu\n",
                     s->path, s->stuck_line, frame, s->stuck_frame);
            else
               fprintf(stderr, "link_harness: the bus was released in frame %lu\n", frame);
            h->failed = true;
         }
         break;
      }
   }
   link_harness_foreign(h, frame);
   h->ended_at = frame;
   if (h->times_path)
      link_harness_times(h);
   if (s->stuck_line && !stuck)
   {
      fprintf(stderr, "link_harness: %s:%u: no release in frame %lu\n", s->path,
            s->stuck_line, s->stuck_frame);
      h->failed = true;
   }
   if (h->expect_next < h->expect_count)
      link_harness_compare(h, NULL);
   link_harness_check_counts(h);
}

/* The frames in progress abandoned and every core unloaded; closing twice
 * does nothing. No core may have logged an error, finishing an abandoned
 * frame or unloading included, nor any thread of its own, whose unload
 * ends it. */
static void link_harness_close(struct link_harness *h)
{
   struct link_console_others others;
   unsigned i;
   if (!h->consoles)
      return;
   link_harness_abandon(h);
   for (i = 0; i < h->scn.console_count; i++)
   {
      unsigned errors = link_console_close(&h->consoles[i]);
      if (errors)
      {
         fprintf(stderr, "link_harness: console %u: errors logged: %u\n", i, errors);
         h->failed = true;
      }
   }
   link_harness_foreign(h, h->ended_at);
   link_console_others(&others);
   if (others.errors && !h->other_errors_named)
   {
      fprintf(stderr, "link_harness: an error was logged from another thread\n");
      h->other_errors_named = true;
      h->failed             = true;
   }
}

static void link_harness_free(struct link_harness *h)
{
   link_harness_close(h);
   link_sched_free(h->sched);
   link_bus_free(h->bus);
   if (h->trace)
      filestream_close(h->trace);
   if (h->messages)
      filestream_close(h->messages);
   if (h->times)
      filestream_close(h->times);
   free(h->consoles);
   free(h->state);
   free(h->saved);
   free(h->saved_len);
   free(h->saved_frame);
   free(h->saved_in_frame);
   free(h->saved_audio);
   free(h->saved_audio_len);
   free(h->targets);
   free(h->spans);
   free(h->journal);
   free(h->sent);
   free(h->system_dir);
   free(h->inputs);
   free(h->expect);
   free(h->expect_text);
   free(h->bindings);
   free(h->settings);
   link_scenario_free(&h->scn);
   free(h);
}

/* false, and why, where a console asks for an API this harness was built
 * without */
static bool link_harness_built_for(const struct link_harness *h)
{
   size_t i;
   for (i = 0; i < h->scn.console_count; i++)
   {
      const struct link_scenario_console *k = &h->scn.consoles[i];
      const char *without                   = NULL;
#ifndef HAVE_EGL
      if (k->render == LINK_SCENARIO_RENDER_GL)
         without = "HAVE_EGL";
#endif
#ifndef HAVE_VULKAN
      if (k->render == LINK_SCENARIO_RENDER_VULKAN)
         without = "HAVE_VULKAN";
#endif
      if (without)
      {
         fprintf(stderr, "link_harness: %s:%u: this harness was built without %s\n",
               h->scn.path, k->line, without);
         return false;
      }
   }
   return true;
}

static int link_harness_main(struct link_harness *h, int argc, char **argv)
{
   int rc;
   if ((rc = link_harness_options(h, argc, argv)) != LINK_HARNESS_PASS)
      return rc;
   if (     !link_scenario_load(&h->scn, h->scenario, h->bindings, h->binding_count)
         || !link_harness_built_for(h)
         || !link_harness_settings(h))
      return LINK_HARNESS_USAGE;
   if (     (h->state_path && !link_harness_read_state(h))
         || (h->times_path && !link_harness_timed(h))
         || (h->expect_path && !link_harness_read_expect(h))
         || !link_harness_hash_inputs(h)
         || !link_harness_outputs(h))
      return LINK_HARNESS_USAGE;
   if (!link_harness_session(h))
      h->failed = true;
   else
   {
      if (h->state_path && !h->rewinding)
      {
         link_harness_warm(h);
         if (!link_harness_load_state(h))
            return LINK_HARNESS_USAGE;
      }
      link_harness_run(h);
   }
   return LINK_HARNESS_PASS;
}

int main(int argc, char **argv)
{
   struct link_harness *h = (struct link_harness*)calloc(1, sizeof(*h));
   int rc;
   if (!h)
      return LINK_HARNESS_USAGE;
   if ((rc = link_harness_main(h, argc, argv)) == LINK_HARNESS_PASS)
   {
      link_harness_close(h);
      link_harness_check_inputs(h);
      if (h->failed)
         rc = LINK_HARNESS_FAIL;
      else
      {
#ifdef HAVE_EGL
         size_t i;
         for (i = 0; i < h->scn.console_count; i++)
            if (h->scn.consoles[i].render == LINK_SCENARIO_RENDER_GL)
            {
               printf("link_harness: %lu GL context switches\n", link_gl_switches());
               break;
            }
#endif
         printf("link_harness: %s passed, %lu frames\n", h->scenario, h->frames);
      }
   }
   link_harness_free(h);
   return rc;
}
