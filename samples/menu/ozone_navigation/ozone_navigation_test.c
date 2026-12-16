/* Exercises the shipping footer layout and pointer dispatch.
 * Build RetroArch without Qt, then run ./build.sh from this directory. */
#include "../../../menu/drivers/ozone.c"

#include <stdio.h>
#include <stdlib.h>

static unsigned failures;

#define CHECK(condition, message) \
   do { \
      if (!(condition)) \
      { \
         fprintf(stderr, "FAIL line %u: %s\n", __LINE__, message); \
         failures++; \
      } \
   } while (0)

static void check_footer(ozone_handle_t *ozone, unsigned width,
      float scale, bool swap)
{
   ozone_footer_label_t *labels[] = {
      &ozone->footer_labels.ok, &ozone->footer_labels.back,
      &ozone->footer_labels.resume, &ozone->footer_labels.search,
      &ozone->footer_labels.cycle_thumbnails,
      &ozone->footer_labels.random_select,
      &ozone->footer_labels.clear_setting,
      &ozone->footer_labels.delete_state, &ozone->footer_labels.scan,
      &ozone->footer_labels.combo_right, &ozone->footer_labels.combo_left,
      &ozone->footer_labels.reset_to_default, &ozone->footer_labels.help,
      &ozone->footer_labels.fullscreen_thumbnails,
      &ozone->footer_labels.manage, &ozone->footer_labels.metadata_override
   };
   const enum menu_action actions[] = {
      MENU_ACTION_OK, MENU_ACTION_CANCEL, MENU_ACTION_RESUME,
      MENU_ACTION_SEARCH, MENU_ACTION_SEARCH, MENU_ACTION_SCAN,
      MENU_ACTION_SCAN, MENU_ACTION_SCAN, MENU_ACTION_SCAN,
      MENU_ACTION_RIGHT, MENU_ACTION_LEFT, MENU_ACTION_START,
      MENU_ACTION_INFO, MENU_ACTION_START, MENU_ACTION_START, MENU_ACTION_INFO
   };
   float ok_x, back_x;
   size_t i, j;

   ozone->last_scale_factor = scale;
   for (i = 0; i < ARRAY_SIZE(labels); i++)
   {
      labels[i]->width = (i == 2) ? 0 : (int)(60 * scale);
      labels[i]->show = true;
   }
   ozone_layout_footer(ozone, width, 40 * scale, 35 * scale,
         1.6f * scale, 51 * scale, swap);
   ok_x   = ozone->footer_labels.ok.x;
   back_x = ozone->footer_labels.back.x;

   for (i = 0; i < ARRAY_SIZE(labels); i++)
   {
      float end;
      if (!labels[i]->show)
         continue;
      end = labels[i]->x + labels[i]->width + 36.6f * scale;
      CHECK(labels[i]->x >= 40 * scale, "hint extends past left margin");
      CHECK(end <= width - 40 * scale + 0.1f,
            "hint extends past right margin");
      CHECK(ozone_footer_action(ozone, (unsigned)(labels[i]->x + 5 * scale))
            == actions[i], "visible hint dispatches the wrong action");
      for (j = i + 1; j < ARRAY_SIZE(labels); j++)
         if (labels[j]->show)
            CHECK(end <= labels[j]->x || labels[j]->x
                  + labels[j]->width + 36.6f * scale <= labels[i]->x,
                  "visible hints overlap");
   }
   CHECK(ozone->footer_labels.combo_left.show
         == ozone->footer_labels.combo_right.show,
         "combination controls are only partly visible");
   CHECK(ozone_footer_action(ozone, 0) == MENU_ACTION_NOOP,
         "left margin triggers an action");
   CHECK(ozone_footer_action(ozone, width - 1) == MENU_ACTION_NOOP,
         "right margin triggers an action");
   CHECK(ozone_footer_action(ozone, (unsigned)(ok_x - 2 * scale))
         == MENU_ACTION_NOOP, "gap beside OK triggers an action");

   ozone->footer_labels.resume.show = false;
   ozone_layout_footer(ozone, width, 40 * scale, 35 * scale,
         1.6f * scale, 51 * scale, swap);
   CHECK(ozone->footer_labels.ok.x == ok_x,
         "OK moves when Resume disappears");
   CHECK(ozone->footer_labels.back.x == back_x,
         "Back moves when Resume disappears");
   CHECK(swap ? back_x > ok_x : ok_x > back_x,
         "OK/Back swap preference is ignored");

   /* Metadata remains independently clickable if its thumbnail hint
    * is absent. Hidden labels must never expand hit areas. */
   for (i = 2; i < ARRAY_SIZE(labels); i++)
      labels[i]->show = false;
   ozone->footer_labels.metadata_override.show = true;
   ozone_layout_footer(ozone, width, 40 * scale, 35 * scale,
         1.6f * scale, 51 * scale, swap);
   if (ozone->footer_labels.metadata_override.show)
      CHECK(ozone_footer_action(ozone, (unsigned)
               (ozone->footer_labels.metadata_override.x + 5 * scale))
            == MENU_ACTION_INFO, "metadata depends on thumbnail hint");

   /* A long translation is omitted without moving primary controls. */
   ozone->footer_labels.search.show = true;
   ozone->footer_labels.search.width = (int)width;
   ozone_layout_footer(ozone, width, 40 * scale, 35 * scale,
         1.6f * scale, 51 * scale, swap);
   CHECK(!ozone->footer_labels.search.show, "overwide hint is still drawn");
   CHECK(ozone->footer_labels.ok.x == ok_x,
         "long translation moves OK");
   CHECK(ozone->footer_labels.back.x == back_x,
         "long translation moves Back");
}

int main(void)
{
   static const unsigned widths[] = {320, 640, 1280, 1920};
   ozone_handle_t *ozone = (ozone_handle_t*)calloc(1, sizeof(*ozone));
   size_t i;
   if (!ozone)
      return 1;
   for (i = 0; i < ARRAY_SIZE(widths); i++)
   {
      check_footer(ozone, widths[i], 1.0f, false);
      check_footer(ozone, widths[i], 1.0f, true);
      check_footer(ozone, widths[i], 0.75f, false);
      check_footer(ozone, widths[i], 0.75f, true);
   }
   free(ozone);
   if (failures)
      return 1;
   puts("ozone_navigation: all lanes passed");
   return 0;
}
