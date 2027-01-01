/* The core option manager, driven directly.
 *
 * core_option_manager.c is linked as shipped against the real
 * libretro-common config_file.
 * The manager's malloc calls are redirected so a test can make the
 * Nth allocation fail and check that the manager refuses the options
 * cleanly - no write outside a list, no leak - under ASan. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <libretro.h>
#include <lists/string_list.h>
#include <file/config_file.h>

#include "../../core_option_manager.h"
#include "../../msg_hash.h"
#include "../../verbosity.h"

static unsigned failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { printf("      FAIL: %s\n", msg); failures++; } } while (0)

/* --- what core_option_manager.c needs from the frontend ------------- */

const char *msg_hash_to_str(enum msg_hash_enums msg)
{
   switch (msg)
   {
      case MENU_ENUM_LABEL_VALUE_ON:
         return "ON";
      case MENU_ENUM_LABEL_VALUE_OFF:
         return "OFF";
      case MENU_ENUM_LABEL_ENABLED:
         return "enabled";
      case MENU_ENUM_LABEL_DISABLED:
         return "disabled";
      default:
         break;
   }
   return "\x01";
}

void RARCH_DBG(const char *fmt, ...) { (void)fmt; }
void RARCH_ERR(const char *fmt, ...) { (void)fmt; }

static unsigned notified = 0;
void ui_companion_driver_notify_core_options(void) { notified++; }

/* --- the failing allocation ------------------------------------------- */

/* 0: never fail; N: the Nth allocation from now fails */
static unsigned allocation_fail_at;
static unsigned allocation_calls;

void *core_options_test_malloc(size_t bytes)
{
   allocation_calls++;
   if (allocation_fail_at && allocation_calls == allocation_fail_at)
      return NULL;
   return malloc(bytes);
}

static void fail_allocation(unsigned n)
{
   allocation_calls   = 0;
   allocation_fail_at = n;
}

/* --- fixtures ------------------------------------------------------ */

#define CONF_PATH "core_options_test.cfg"

static void write_conf(const char *text)
{
   FILE *f = fopen(CONF_PATH, "wb");
   if (f)
   {
      fputs(text, f);
      fclose(f);
   }
}

static size_t find_option(core_option_manager_t *opt, const char *key)
{
   size_t i;
   for (i = 0; i < opt->size; i++)
      if (opt->opts[i].key && !strcmp(opt->opts[i].key, key))
         return i;
   return (size_t)-1;
}

static struct retro_core_option_v2_definition v2_defs[4];
static struct retro_core_options_v2 v2_opts;

static void build_v2(void)
{
   memset(v2_defs, 0, sizeof(v2_defs));

   v2_defs[0].key                = "t_res";
   v2_defs[0].desc               = "Resolution";
   v2_defs[0].values[0].value    = "320x240";
   v2_defs[0].values[1].value    = "640x480";
   v2_defs[0].values[1].label    = "Double";
   v2_defs[0].values[2].value    = "1280x960";
   v2_defs[0].default_value      = "640x480";

   v2_defs[1].key                = "t_flag";
   v2_defs[1].desc               = "Flag";
   v2_defs[1].values[0].value    = "disabled";
   v2_defs[1].values[1].value    = "enabled";
   v2_defs[1].default_value      = "disabled";

   /* Every value slot filled: the count stops at the array's end */
   {
      static char vals[RETRO_NUM_CORE_OPTION_VALUES_MAX][12];
      int i;
      v2_defs[2].key  = "t_full";
      v2_defs[2].desc = "Full";
      for (i = 0; i < RETRO_NUM_CORE_OPTION_VALUES_MAX; i++)
      {
         snprintf(vals[i], sizeof(vals[i]), "%d", i);
         v2_defs[2].values[i].value = vals[i];
      }
      v2_defs[2].default_value = "5";
   }

   v2_opts.categories  = NULL;
   v2_opts.definitions = v2_defs;
}

/* --- v2 interface -------------------------------------------------- */

static void t_v2(void)
{
   static struct retro_core_option_v2_category cats[] = {
      { "video", "Video", NULL }, { NULL, NULL, NULL }
   };
   core_option_manager_t *opt;
   size_t i, idx;

   printf("   v2: values, defaults, config value and lookup\n");
   build_v2();
   v2_opts.categories = cats;
   v2_defs[0].category_key = "video";
   v2_defs[1].category_key = "unknown";
   v2_defs[2].category_key = "video";
   write_conf("t_flag = \"enabled\"\n"
              "t_res = \"invalid\"\n"
              "t_full = \"\"\n");
   fail_allocation(0);

   opt = core_option_manager_new(CONF_PATH, NULL, &v2_opts, true);
   CHECK(opt != NULL, "manager not created");
   if (!opt)
      return;
   CHECK(opt->size == 3, "option count");
   CHECK(opt->opts[0].category == &opt->cats[0]
         && opt->cats[0].first_member == 1 && opt->opts[0].next_member == 3
         && opt->opts[2].category == &opt->cats[0] && !opt->opts[2].next_member,
         "shared category contains both options");
   CHECK(!opt->opts[1].category,
         "unknown category leaves the option at the root");

   i = find_option(opt, "t_res");
   CHECK(i != (size_t)-1, "t_res missing");
   if (i != (size_t)-1)
   {
      CHECK(opt->opts[i].num_values == 3, "t_res value count");
      CHECK(opt->opts[i].vals[0].value == (const char*)(opt->opts[i].vals + opt->opts[i].num_values), "t_res uses packed values");
      CHECK(core_option_value_label(&opt->opts[i], 1)
            == opt->opts[i].vals[1].value + sizeof("640x480"),
            "custom label follows the owned value");
      CHECK(core_option_value_label(&opt->opts[i], 0) == opt->opts[i].vals[0].value
            && core_option_value_label(&opt->opts[i], 2) == opt->opts[i].vals[2].value,
            "t_res borrows values before and after the custom label");
      CHECK(opt->opts[i].index == 1, "t_res default not applied");
      CHECK(opt->opts[i].saved_index == 1, "an unknown saved value is the default");
      CHECK(!strcmp(core_option_manager_get_val(opt, i), "640x480"), "t_res value");
      CHECK(!strcmp(core_option_manager_get_val_label(opt, i), "Double"), "t_res label");
      CHECK(core_option_manager_get_val_idx(opt, i, "1280x960", &idx) && idx == 2,
            "t_res lookup of the last value");
      CHECK(!core_option_manager_get_val_idx(opt, i, "1280x96", &idx),
            "t_res lookup matched a value it does not have");
   }

   i = find_option(opt, "t_flag");
   CHECK(i != (size_t)-1, "t_flag missing");
   if (i != (size_t)-1)
   {
      CHECK(opt->opts[i].index == 1, "t_flag config value not applied");
      CHECK(!strcmp(core_option_manager_get_val_label(opt, i), "ON"),
            "t_flag label not sanitised");
      CHECK(opt->opts[i].saved_index == 1 && opt->opts[i].default_index == 0,
            "t_flag saved value differs from its default");
      core_option_manager_set_val(opt, i, 0, false);
      CHECK(opt->opts[i].index == 0 && opt->opts[i].saved_index == 1,
            "a change leaves the saved value");
      core_option_manager_mark_saved(opt);
      CHECK(opt->opts[i].saved_index == 0, "a save takes the current value");
   }

   i = find_option(opt, "t_full");
   CHECK(i != (size_t)-1, "t_full missing");
   if (i != (size_t)-1)
   {
      CHECK(opt->opts[i].num_values == RETRO_NUM_CORE_OPTION_VALUES_MAX,
            "t_full value count");
      CHECK(core_option_value_label(&opt->opts[i], 127) == opt->opts[i].vals[127].value, "t_full shares values");
      CHECK(opt->opts[i].index == 5, "t_full default");
      CHECK(core_option_manager_get_val_idx(opt, i, "127", &idx) && idx == 127,
            "t_full lookup of the last value");
   }

   core_option_manager_free(opt);
}

static void t_v2_long_strings(void)
{
   static char value[UINT16_MAX + 2], label[UINT16_MAX + 2];
   size_t n;

   build_v2();
   write_conf("");
   v2_defs[0].values[1].value = value;
   v2_defs[0].values[1].label = label;
   v2_defs[0].default_value   = value;
   for (n = UINT16_MAX - 2; n <= (size_t)UINT16_MAX + 1; n++)
   {
      core_option_manager_t *opt;
      memset(value, 'v', n);
      memset(label, 'l', n);
      value[n] = label[n] = '\0';
      opt = core_option_manager_new(CONF_PATH, NULL, &v2_opts, false);
      CHECK(opt != NULL, "long value and label accepted");
      if (!opt)
         continue;
      CHECK(!strcmp(core_option_manager_get_val(opt, 0), value)
            && !strcmp(core_option_manager_get_val_label(opt, 0), label),
            "length cache preserves long strings");
      CHECK(!strcmp(core_option_value_label(&opt->opts[0], 2), "1280x960"),
            "following value survives long strings");
      core_option_manager_free(opt);
   }
}

/* Fail each v2 manager allocation and check partial cleanup. */
static void t_v2_allocation_failures(void)
{
   unsigned n, total;
   core_option_manager_t *opt;

   printf("   v2: every manager allocation failing in turn\n");
   build_v2();
   write_conf("");

   fail_allocation(0);
   opt   = core_option_manager_new(CONF_PATH, NULL, &v2_opts, false);
   total = allocation_calls;
   core_option_manager_free(opt);
   CHECK(total == 8, "manager allocations exercised");

   for (n = 1; n <= total; n++)
   {
      fail_allocation(n);
      opt = core_option_manager_new(CONF_PATH, NULL, &v2_opts, false);
      if (opt)
      {
         printf("      FAIL: allocation %u of %u failed and a manager was still made\n",
               n, total);
         failures++;
         core_option_manager_free(opt);
      }
   }
   fail_allocation(0);
}

/* --- legacy interface ---------------------------------------------- */

static const struct retro_variable legacy_vars[] = {
   { "t_mode",  "Mode; fast|accurate|slow" },
   { "t_nodesc", "; on|off" },
   { "t_gaps",  "Gaps; a||b|" },
   { NULL, NULL },
};

static void t_config_paths(void)
{
   core_option_manager_t *opt;
   build_v2();
   write_conf("t_flag = \"enabled\"\nt_mode = \"slow\"\n");

   opt = core_option_manager_new("", NULL, &v2_opts, false);
   CHECK(opt && opt->conf && !*opt->conf_path && opt->opts[0].index == 1,
         "v2 defaults without a config path");
   core_option_manager_free(opt);
   opt = core_option_manager_new(NULL, CONF_PATH, &v2_opts, false);
   CHECK(opt && opt->conf && !*opt->conf_path && opt->opts[1].index == 1,
         "v2 source config without an output path");
   core_option_manager_free(opt);

   opt = core_option_manager_new_vars(NULL, NULL, legacy_vars);
   CHECK(opt && opt->conf && !*opt->conf_path && opt->opts[0].index == 0,
         "legacy defaults without a config path");
   core_option_manager_free(opt);
   opt = core_option_manager_new_vars("", CONF_PATH, legacy_vars);
   CHECK(opt && opt->conf && !*opt->conf_path && opt->opts[0].index == 2,
         "legacy source config without an output path");
   core_option_manager_free(opt);
}

static void t_legacy_empty(void)
{
   static const struct retro_variable vars[] = {
      { "t_empty", "Empty; " },
      { "t_separators", "Separators; ||" },
      { NULL, NULL },
   };
   size_t i;
   core_option_manager_t *opt = core_option_manager_new_vars(NULL, NULL, vars);
   CHECK(opt != NULL, "legacy empty defaults");
   if (!opt)
      return;
   CHECK(core_option_manager_get_idx(opt, "t_empty", &i)
         && !strcmp(core_option_manager_get_val(opt, i), ""), "empty default");
   CHECK(core_option_manager_get_idx(opt, "t_separators", &i)
         && !strcmp(core_option_manager_get_val(opt, i), ""), "separator-only default");
   core_option_manager_free(opt);
}

static void t_legacy(void)
{
   core_option_manager_t *opt;
   size_t i, idx;

   printf("   legacy: values, description, empty tokens, config value\n");
   write_conf("t_mode = \"slow\"\nt_gaps = \"b\"\n");
   fail_allocation(0);

   opt = core_option_manager_new_vars(CONF_PATH, NULL, legacy_vars);
   CHECK(allocation_calls == 8, "legacy values and labels require no separate copies");
   CHECK(opt != NULL, "manager not created");
   if (!opt)
      return;

   i = find_option(opt, "t_mode");
   CHECK(i != (size_t)-1, "t_mode missing");
   if (i != (size_t)-1)
   {
      CHECK(opt->opts[i].desc && !strcmp(opt->opts[i].desc, "Mode"), "t_mode desc");
      CHECK(core_option_value_label(&opt->opts[i], 0) == opt->opts[i].vals[0].value, "t_mode shares values");
      CHECK(opt->opts[i].num_values == 3, "t_mode value count");
      CHECK(opt->opts[i].index == 2, "t_mode config value not applied");
      CHECK(core_option_manager_get_val_idx(opt, i, "fast", &idx) && idx == 0,
            "t_mode lookup");
   }

   i = find_option(opt, "t_nodesc");
   CHECK(i != (size_t)-1, "t_nodesc missing");
   if (i != (size_t)-1)
   {
      CHECK(opt->opts[i].desc == NULL, "t_nodesc was given a description");
      CHECK(opt->opts[i].vals[0].value == (const char*)(opt->opts[i].vals + opt->opts[i].num_values)
            && core_option_value_label(&opt->opts[i], 0) == msg_hash_to_str(MENU_ENUM_LABEL_VALUE_ON)
            && core_option_value_label(&opt->opts[i], 1) == msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OFF),
            "t_nodesc packs values and borrows translated labels");
      CHECK(!strcmp(core_option_manager_get_val_label(opt, i), "ON"),
            "t_nodesc label not sanitised");
   }

   i = find_option(opt, "t_gaps");
   CHECK(i != (size_t)-1, "t_gaps missing");
   if (i != (size_t)-1)
   {
      CHECK(opt->opts[i].num_values == 2, "t_gaps kept an empty value");
      CHECK(opt->opts[i].index == 1, "t_gaps config value not applied");
   }

   core_option_manager_free(opt);
}

/* Keys found by their index, @n of them: few enough to be looked for in
 * order, or six hundred in their slots; every one at its own place, near
 * misses not at all, and the display of each set by its key */
#define LOOKUP_N 600
static void t_lookup(size_t n)
{
   static struct retro_variable vars[LOOKUP_N + 1];
   static char keys[LOOKUP_N][16];
   static const char *misses[] = { "opt_6000", "opt_00", "opt_",
      "opt_0000x", "OPT_0001", "x" };
   core_option_manager_t *opt;
   size_t i, idx;
   unsigned ok = 0;

   printf("   lookup: %u keys by index, misses, display\n", (unsigned)n);
   write_conf("");
   for (i = 0; i < n; i++)
   {
      snprintf(keys[i], sizeof(keys[i]), "opt_%04u", (unsigned)i);
      vars[i].key   = keys[i];
      vars[i].value = (i & 1) ? "Option; a||b|c" : "Option; on|off";
   }
   vars[n].key   = NULL;
   vars[n].value = NULL;
   opt = core_option_manager_new_vars(CONF_PATH, NULL, vars);
   CHECK(opt != NULL, "manager not created");
   if (!opt)
      return;
   for (i = 0; i < n; i++)
      if (core_option_manager_get_idx(opt, keys[i], &idx) && idx == i)
         ok++;
   CHECK(ok == n, "a key not found at its index");
   for (i = 0; i < n; i++)
      CHECK(core_option_manager_get_val_idx(opt, i, (i & 1) ? "c" : "off", &idx)
            && idx == ((i & 1) ? 2 : 1), "value hashes survive key indexing");
   for (i = 0; i < sizeof(misses) / sizeof(misses[0]); i++)
      CHECK(!core_option_manager_get_idx(opt, misses[i], &idx),
            "a key no option has found");
   CHECK(!core_option_manager_get_idx(opt, "", &idx), "the empty key found");
   notified = 0;
   for (i = 0; i < n; i += 7)
      core_option_manager_set_display(opt, keys[i], false);
   CHECK(notified == (n + 6) / 7, "a visibility change not told to the companions");
   {
      unsigned serial = opt->serial;
      CHECK(!core_option_manager_set_display(opt, keys[0], false),
            "hiding a hidden option reported as a change");
      CHECK(notified == (n + 6) / 7 && opt->serial == serial,
            "an unchanged visibility told or moved the serial");
      CHECK(core_option_manager_set_display(opt, keys[0], true)
            && opt->serial != serial, "showing it again not a new layout");
      core_option_manager_set_display(opt, keys[0], false);
   }
   notified = 0;
   core_option_manager_set_display(opt, "opt_9999", false);
   CHECK(!notified, "an unknown key told the companions");
   ok = 0;
   for (i = 0; i < n; i++)
      if (opt->opts[i].visible == (i % 7 != 0))
         ok++;
   CHECK(ok == n, "display set on the wrong option");
   core_option_manager_free(opt);
}

int main(void)
{
   printf("core_options\n");
   t_v2();
   t_v2_long_strings();
   t_v2_allocation_failures();
   t_config_paths();
   t_legacy();
   t_legacy_empty();
   t_lookup(30);
   t_lookup(64);
   t_lookup(65);
   t_lookup(LOOKUP_N);
   remove(CONF_PATH);

   if (failures)
   {
      printf("%u failure(s)\n", failures);
      return 1;
   }
   printf("all passed\n");
   return 0;
}
