/* The core option manager, driven directly.
 *
 * core_option_manager.c is linked as shipped against the real
 * libretro-common config_file, string_list and nested_list.
 * string_list_append is wrapped (--wrap) so a test can make the
 * Nth append fail and check that the manager refuses the options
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

static unsigned notified = 0;
void ui_companion_driver_notify_core_options(void) { notified++; }

/* --- the failing append ------------------------------------------- */

bool __real_string_list_append(struct string_list *list, const char *elem,
      union string_list_elem_attr attr);

/* 0: never fail; N: the Nth append from now fails */
static unsigned append_fail_at;
static unsigned append_calls;

bool __wrap_string_list_append(struct string_list *list, const char *elem,
      union string_list_elem_attr attr)
{
   append_calls++;
   if (append_fail_at && append_calls == append_fail_at)
      return false;
   return __real_string_list_append(list, elem, attr);
}

/* Count copies of the fixture's distinct labels alongside value appends.
 * Other strdup calls belong to configuration and map setup. */
char *__real_strdup(const char *s);
char *__wrap_strdup(const char *s)
{
   if (!strcmp(s, "Double") || !strcmp(s, "ON") || !strcmp(s, "OFF"))
   {
      append_calls++;
      if (append_fail_at && append_calls == append_fail_at)
         return NULL;
   }
   return __real_strdup(s);
}

static void fail_append(unsigned n)
{
   append_calls   = 0;
   append_fail_at = n;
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
   write_conf("t_flag = \"enabled\"\n");
   fail_append(0);

   opt = core_option_manager_new(CONF_PATH, NULL, &v2_opts, true);
   CHECK(opt != NULL, "manager not created");
   if (!opt)
      return;
   CHECK(opt->size == 3, "option count");
   CHECK(nested_list_get_item(opt->option_map, "video:#t_res", ":")
         && nested_list_get_item(opt->option_map, "video:#t_full", ":"),
         "shared category contains both options");
   CHECK(nested_list_get_item(opt->option_map, "#t_flag", ":"),
         "unknown category leaves the option at the root");

   i = find_option(opt, "t_res");
   CHECK(i != (size_t)-1, "t_res missing");
   if (i != (size_t)-1)
   {
      CHECK(opt->opts[i].vals->size == 3, "t_res value count");
      CHECK(opt->opts[i].vals->cap == 3, "t_res reserves only the defined slots");
      CHECK(opt->opts[i].val_labels && !opt->opts[i].val_labels[0]
            && !opt->opts[i].val_labels[2], "only custom labels are copied");
      CHECK(core_option_value_label(&opt->opts[i], 0) == opt->opts[i].vals->elems[0].data
            && core_option_value_label(&opt->opts[i], 2) == opt->opts[i].vals->elems[2].data,
            "t_res borrows values before and after the custom label");
      CHECK(opt->opts[i].index == 1, "t_res default not applied");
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
   }

   i = find_option(opt, "t_full");
   CHECK(i != (size_t)-1, "t_full missing");
   if (i != (size_t)-1)
   {
      CHECK(opt->opts[i].vals->size == RETRO_NUM_CORE_OPTION_VALUES_MAX,
            "t_full value count");
      CHECK(!opt->opts[i].val_labels, "t_full shares values");
      CHECK(opt->opts[i].index == 5, "t_full default");
      CHECK(core_option_manager_get_val_idx(opt, i, "127", &idx) && idx == 127,
            "t_full lookup of the last value");
   }

   core_option_manager_free(opt);
}

/* Each append a v2 parse makes, made to fail in turn: the manager
 * must come back NULL with nothing written past a list. The first
 * failure is the first value of the first option, which a write
 * through 'elems[size - 1]' would have put before the list. */
static void t_v2_append_failures(void)
{
   unsigned n, total;
   core_option_manager_t *opt;

   printf("   v2: every value append and label copy failing in turn\n");
   build_v2();
   write_conf("");

   fail_append(0);
   opt   = core_option_manager_new(CONF_PATH, NULL, &v2_opts, false);
   total = append_calls;
   core_option_manager_free(opt);
   CHECK(total > 0, "no appends counted");

   for (n = 1; n <= total; n++)
   {
      fail_append(n);
      opt = core_option_manager_new(CONF_PATH, NULL, &v2_opts, false);
      if (opt)
      {
         printf("      FAIL: append %u of %u failed and a manager was still made\n",
               n, total);
         failures++;
         core_option_manager_free(opt);
      }
   }
   fail_append(0);
}

/* --- legacy interface ---------------------------------------------- */

static const struct retro_variable legacy_vars[] = {
   { "t_mode",  "Mode; fast|accurate|slow" },
   { "t_nodesc", "; on|off" },
   { "t_gaps",  "Gaps; a||b|" },
   { NULL, NULL },
};

static void t_legacy(void)
{
   core_option_manager_t *opt;
   size_t i, idx;

   printf("   legacy: values, description, empty tokens, config value\n");
   write_conf("t_mode = \"slow\"\nt_gaps = \"b\"\n");
   fail_append(0);

   opt = core_option_manager_new_vars(CONF_PATH, NULL, legacy_vars);
   CHECK(opt != NULL, "manager not created");
   if (!opt)
      return;

   i = find_option(opt, "t_mode");
   CHECK(i != (size_t)-1, "t_mode missing");
   if (i != (size_t)-1)
   {
      CHECK(opt->opts[i].desc && !strcmp(opt->opts[i].desc, "Mode"), "t_mode desc");
      CHECK(!opt->opts[i].val_labels, "t_mode shares values");
      CHECK(opt->opts[i].vals->size == 3, "t_mode value count");
      CHECK(opt->opts[i].index == 2, "t_mode config value not applied");
      CHECK(core_option_manager_get_val_idx(opt, i, "fast", &idx) && idx == 0,
            "t_mode lookup");
   }

   i = find_option(opt, "t_nodesc");
   CHECK(i != (size_t)-1, "t_nodesc missing");
   if (i != (size_t)-1)
   {
      CHECK(opt->opts[i].desc == NULL, "t_nodesc was given a description");
      CHECK(opt->opts[i].vals->cap == 0 && opt->opts[i].val_labels && opt->opts[i].val_labels[0]
            && opt->opts[i].val_labels[1],
            "t_nodesc packs values and reserves two translated labels");
      CHECK(!strcmp(core_option_manager_get_val_label(opt, i), "ON"),
            "t_nodesc label not sanitised");
   }

   i = find_option(opt, "t_gaps");
   CHECK(i != (size_t)-1, "t_gaps missing");
   if (i != (size_t)-1)
   {
      CHECK(opt->opts[i].vals->size == 2, "t_gaps kept an empty value");
      CHECK(opt->opts[i].index == 1, "t_gaps config value not applied");
   }

   core_option_manager_free(opt);
}

static void t_legacy_append_failures(void)
{
   unsigned n, total;
   core_option_manager_t *opt;

   printf("   legacy: every label copy failing in turn\n");
   write_conf("");

   fail_append(0);
   opt   = core_option_manager_new_vars(CONF_PATH, NULL, legacy_vars);
   total = append_calls;
   core_option_manager_free(opt);
   CHECK(total > 0, "no appends counted");

   for (n = 1; n <= total; n++)
   {
      fail_append(n);
      opt = core_option_manager_new_vars(CONF_PATH, NULL, legacy_vars);
      if (opt)
      {
         printf("      FAIL: append %u of %u failed and a manager was still made\n",
               n, total);
         failures++;
         core_option_manager_free(opt);
      }
   }
   fail_append(0);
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
      vars[i].value = "Option; on|off";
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
   t_v2_append_failures();
   t_legacy();
   t_legacy_append_failures();
   t_lookup(30);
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
