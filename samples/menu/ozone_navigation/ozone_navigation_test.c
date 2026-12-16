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

static void check_columns(ozone_handle_t *ozone)
{
   ozone->fonts.entries_label.glyph_width = 18;
   ozone->dimensions.entry_padding_horizontal_half = 40;
   ozone->dimensions.entry_icon_size = 46;
   ozone->dimensions.entry_icon_padding = 15;
   ozone->dimensions.sidebar_entry_icon_padding = 15;
   ozone->dimensions.sidebar_width_normal = 408;
   ozone->dimensions.sidebar_width_collapsed = 156;
   ozone->dimensions.thumbnail_bar_width = 377;
   ozone_fit_columns(ozone, 1280);
   CHECK(!ozone->compact_sidebar, "wide window unnecessarily collapses sidebar");
   CHECK(!ozone->hide_thumbnail_bar, "wide window loses artwork");
   ozone_fit_columns(ozone, 720);
   CHECK(ozone->compact_sidebar, "narrow window keeps oversized sidebar");
   CHECK(720 - 156 - ozone->dimensions.thumbnail_bar_width >= 429,
         "artwork squeezes the minimum readable list width");
   CHECK(!ozone->hide_thumbnail_bar, "usable narrow artwork is hidden");
   ozone->fonts.entries_label.glyph_width = 36;
   ozone->fonts.entries_label.line_height = 56;
   ozone->dimensions.spacer_5px = 5;
   ozone_fit_columns(ozone, 720);
   CHECK(ozone->hide_thumbnail_bar, "large type leaves an unusable artwork sliver");
   CHECK(ozone->dimensions.entry_height >= 66,
         "large type overlaps adjacent rows");
   ozone->flags = 0;
   CHECK(ozone_want_collapse(ozone, false, false),
         "compact navigation does not collapse the sidebar");
   ozone->flags = OZONE_FLAG_CURSOR_IN_SIDEBAR;
   CHECK(!ozone_want_collapse(ozone, false, false),
         "sidebar labels remain hidden while choosing a category");
   ozone->fonts.entries_label.glyph_width = 18;
   ozone->dimensions.thumbnail_bar_width = 377;
   ozone_fit_columns(ozone, 1280);
   CHECK(!ozone->hide_thumbnail_bar && !ozone->compact_sidebar,
         "wide layout does not recover after resizing");
}

static void check_motion(ozone_handle_t *ozone)
{
   ozone->reduce_motion = true;
   ozone->theme = &ozone_theme_dark;
   ozone_restart_cursor_animation(ozone);
   CHECK(ozone->theme_dynamic.cursor_border[0]
         == ozone->theme->cursor_border_0[0], "static focus color is lost");
   ozone->flags2 = 0;
   ozone_start_cursor_wiggle(ozone, MENU_ACTION_DOWN);
   CHECK(!(ozone->flags2 & OZONE_FLAG2_CURSOR_WIGGLING),
         "reduced motion starts a boundary wiggle");
   ozone->animations.list_alpha = 0.0f;
   ozone->flags |= OZONE_FLAG_DRAW_OLD_LIST;
   ozone_animation_list_alpha(ozone, true);
   CHECK(ozone->animations.list_alpha == 1.0f,
         "reduced motion queues a list fade");
   CHECK(!(ozone->flags & OZONE_FLAG_DRAW_OLD_LIST),
         "instant navigation retains the outgoing list");
   CHECK(ozone->animations.cursor_alpha == 1.0f,
         "instant navigation hides focus");
}

static void check_confirmation(ozone_handle_t *ozone)
{
   file_list_t list;
   struct item_file item;
   menu_file_list_cbs_t cbs;
   unsigned swap, kind;
   float ok_x, back_x;
   memset(&list, 0, sizeof(list));
   memset(&item, 0, sizeof(item));
   memset(&cbs, 0, sizeof(cbs));
   list.list = &item;
   list.size = 1;
   item.actiondata = &cbs;
   ozone->flags = 0;
   ozone->flags2 = 0;
   CHECK(ozone_confirm_for_selection(ozone, NULL, 0, false, false)
         == OZONE_CONFIRM_OK, "empty selection has a misleading verb");
   item.type = FILE_TYPE_DIRECTORY;
   CHECK(ozone_confirm_for_selection(ozone, &list, 0, false, false)
         == OZONE_CONFIRM_OPEN, "directory confirmation does not say Open");
   item.type = FILE_TYPE_RPL_ENTRY;
   ozone->flags = OZONE_FLAG_IS_PLAYLIST;
   CHECK(ozone_confirm_for_selection(ozone, &list, 0, false, false)
         == OZONE_CONFIRM_OPTIONS, "playlist options are presented as launch");
   CHECK(ozone_confirm_for_selection(ozone, &list, 0, true, false)
         == OZONE_CONFIRM_RUN, "single-click launch does not say Run");
   CHECK(ozone_confirm_for_selection(ozone, &list, 0, true, true)
         == OZONE_CONFIRM_OPEN, "media preview is presented as game launch");
   ozone->flags2 = OZONE_FLAG2_SHOW_FULLSCREEN_THUMBNAILS;
   CHECK(ozone_confirm_for_selection(ozone, &list, 0, true, false)
         == OZONE_CONFIRM_OK, "fullscreen viewer advertises game launch");
   ozone->flags2 = 0;
   ozone->flags = OZONE_FLAG_CURSOR_IN_SIDEBAR;
   CHECK(ozone_confirm_for_selection(ozone, &list, 0, true, false)
         == OZONE_CONFIRM_OPEN, "category confirmation is presented as launch");
   ozone->flags |= OZONE_FLAG_EMPTY_PLAYLIST;
   CHECK(ozone_confirm_for_selection(ozone, &list, 0, true, false)
         == OZONE_CONFIRM_OK, "empty category advertises an unavailable action");
   ozone->flags = 0;
   item.type = FILE_TYPE_PLAIN;
   cbs.enum_idx = MENU_ENUM_LABEL_RESUME_CONTENT;
   CHECK(ozone_confirm_for_selection(ozone, &list, 0, false, false)
         == OZONE_CONFIRM_RESUME, "Resume entry has the wrong confirmation");
   CHECK(ozone_confirm_for_selection(ozone, &list, 2, false, false)
         == OZONE_CONFIRM_OK, "stale selection reads an entry past the list");

   ozone->last_scale_factor = 1.0f;
   ozone->footer_labels.ok.width = 100;
   ozone->footer_labels.back.width = 60;
   for (kind = 0; kind < OZONE_CONFIRM_LAST; kind++)
      ozone->footer_labels.confirm[kind].width = 20 + kind * 20;
   for (swap = 0; swap < 2; swap++)
   {
      ozone_layout_footer(ozone, 1280, 40, 35, 1.6f, 51, swap != 0);
      ok_x = ozone->footer_labels.ok.x;
      back_x = ozone->footer_labels.back.x;
      for (kind = 0; kind < OZONE_CONFIRM_LAST; kind++)
      {
         ozone->confirm_action = (enum ozone_confirm_action)kind;
         ozone_layout_footer(ozone, 1280, 40, 35, 1.6f, 51, swap != 0);
         CHECK(ozone->footer_labels.ok.x == ok_x
               && ozone->footer_labels.back.x == back_x,
               "changing the action verb moves primary controls");
         CHECK(ozone_footer_action(ozone, (unsigned)(ok_x + 5)) == MENU_ACTION_OK,
               "changing the action verb changes pointer dispatch");
      }
      ozone->confirm_action = OZONE_CONFIRM_OK;
      CHECK(ozone_footer_action(ozone, (unsigned)(ok_x + 62)) == MENU_ACTION_NOOP,
            "reserved space beyond a short label triggers confirmation");
   }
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
   check_columns(ozone);
   check_motion(ozone);
   check_confirmation(ozone);
   free(ozone);
   if (failures)
      return 1;
   puts("ozone_navigation: all lanes passed");
   return 0;
}
