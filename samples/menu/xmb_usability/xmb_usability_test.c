/* Exercise XMB's shipping layout, rendering and input paths with a
 * deterministic font and recording ticker. No window or wall clock. */
#define gfx_animation_ticker_smooth_view xmb_test_ticker_view
#define gfx_animation_ticker_view xmb_test_basic_ticker_view
#define gfx_animation_ticker_smooth xmb_test_ticker
#define gfx_animation_ticker xmb_test_basic_ticker
#define font_driver_get_message_width xmb_test_text_width
#define gfx_display_draw_text_hp xmb_test_draw_text
#define gfx_display_draw_text xmb_test_draw_text_legacy
#define gfx_display_blend_begin xmb_test_blend_begin
#define menu_setting_meter_draw xmb_test_meter_draw
#define gfx_display_draw_quad xmb_test_draw_quad
#define gfx_display_mesh_stream_draw xmb_test_hint_stream
#define gfx_surface_submit_path_capped xmb_test_wallpaper_submit
#define task_push_image_load xmb_test_wallpaper_legacy
#include "../../../menu/drivers/xmb.c"
#include "../../../menu/menu_icon_policy.h"
#include "../../../menu/menu_cbs.h"
#include "../../../paths.h"
#include "../../../runloop.h"
#undef gfx_animation_ticker_smooth_view
#undef gfx_animation_ticker_view
#undef gfx_animation_ticker_smooth
#undef gfx_animation_ticker
#undef font_driver_get_message_width
#undef gfx_display_draw_text_hp
#undef gfx_display_draw_text
#undef gfx_display_blend_begin
#undef menu_setting_meter_draw
#undef gfx_display_draw_quad
#undef gfx_display_mesh_stream_draw
#undef gfx_surface_submit_path_capped
#undef task_push_image_load

#include <stdio.h>
#include "../../../retroarch.h"
#include "../../../config.def.h"

typedef struct
{
   float expected[4];
   float center_x;
   unsigned calls;
   unsigned mismatches;
} xmb_test_icon_audit_t;

static unsigned glow_draws, glow_total;
static bool glow_last_shadow;
static bool glow_audit;
static const char *glow_title;
static float glow_alpha, glow_energy;
static const font_data_t *glow_font;
static unsigned glow_red, glow_green, glow_blue;
static unsigned parent_icon_draws, passive_icon_draws, back_arrow_draws;
static float parent_icon_x, passive_icon_x, back_arrow_alpha, back_arrow_halo;
static float parent_icon_alpha, passive_icon_alpha;
static unsigned failures;
static unsigned triangle_draws;
static float triangle_x, triangle_y, triangle_scale, triangle_alpha[2];
static bool triangle_missing;
static unsigned scrolling_icon_draws, fixed_meter_draws;
static float scrolling_icon_alpha;
static int fixed_meter_left, fixed_switch_right;
static unsigned wallpaper_submits, wallpaper_legacy_calls, wallpaper_cap;
static gfx_surface_t *wallpaper_surface;
static const char *wallpaper_path;
static bool wallpaper_rgba, wallpaper_submit_ok;
static unsigned hint_vertices;
static const char *hint_name;
static float hint_scale;
static float hint_ink_center;
static unsigned context_action_calls;
static unsigned description_lines;
static bool description_audit, description_tail;
static bool dialog_audit;
static bool dialog_legend_size_audit;
static bool dialog_legend_draw_state;
static unsigned dialog_rules, dialog_panels;
static unsigned dialog_quads;
static float dialog_focus_x;
static float dialog_rule_top, dialog_rule_bottom, dialog_prompt_scale;
static float dialog_prompt_x, dialog_prompt_y;
static const font_data_t *dialog_bloom_font;
static unsigned dialog_bloom_draws;
static uint32_t dialog_bloom_color;
static float dialog_cancel_x, dialog_cancel_y;
static uint32_t dialog_ink;
static unsigned sublabel_draws;
static bool sublabel_unicode;
static float sublabel_y;
static float sublabel_x, parent_x, parent_y, parent_alpha;
static unsigned caption_draws;
static const char *expected_caption;
static bool caption_borrowed;
static float caption_x, caption_y, caption_alpha;
static unsigned caption_field, caption_characters;
static uint64_t caption_ticker_index;
static unsigned label_pixels;
static unsigned value_pixels;
static const char *test_value = "setting-value";
static unsigned value_ticker_calls;
static unsigned value_requests;
static unsigned label_characters;
static unsigned value_characters;
static unsigned info_calls;
static unsigned reset_calls;
static float measured_alpha;
static bool preview_fade_audit;
static unsigned preview_fade_draws;
static float preview_fade_alpha[4];
static bool status_shape_audit, status_corner, status_top, status_left;
static bool status_transition_audit;
static float status_transition_expected;
static unsigned status_transition_quads, status_transition_texts;
static int status_x, status_y, status_w, status_h;
static float bar_text_alpha;
static float render_label_y, render_value_y;
static unsigned quad_calls;
static unsigned invalid_quads;
static unsigned blur_calls, blur_dims;
static int blur_x, blur_y;
static float blur_alpha, blur_dim;
static bool blur_available;
static bool surface_audit, surface_borrowed;
static float *surface_colors;
static unsigned paging_draws, paging_fallbacks;
static float paging_x[2], paging_y[2], paging_scale, paging_alpha;
static unsigned surface_calls;
static bool reflection_audit;
static unsigned reflection_width;
static float reflection_samples[5];
static float surface_bottom, surface_top, surface_left, surface_right;
static const char *expected_label_source;
static const char *expected_value_source;
static bool label_borrowed;
static bool value_borrowed;

#define CHECK(condition, message) do { \
   if (!(condition)) { fprintf(stderr, "FAIL: %s\n", message); failures++; } \
} while (0)

void xmb_test_hint_stream(gfx_display_t *display, void *data, unsigned dims,
      const gfx_display_mesh_stream_t *stream, const gfx_display_mesh_draw_t *draw)
{
   gfx_display_mesh_vertex_t *vertices;
   unsigned i;
   (void)display;
   (void)data;
   (void)dims;
   (void)draw;
   hint_vertices = stream->vertex_count;
   if (hint_ink_center && hint_vertices > 6)
   {
      const xmb_options_hint_mesh_t *hint = (const xmb_options_hint_mesh_t*)stream->user;
      CHECK(hint->glyph.size <= 18,
            "Options symbols match caption ink height");
      CHECK(fabsf(hint->glyph.y + hint->glyph.size * 0.5f - hint_ink_center) < 0.01f,
            "Options symbols share the caption vertical center");
   }
   CHECK(hint_vertices <= 6 + 255u * MENU_BUTTON_STROKE_VERTICES,
         "hint exceeds the shared glyph stroke limit");
   if (hint_vertices > 6 + 255u * MENU_BUTTON_STROKE_VERTICES)
      return;
   vertices = (gfx_display_mesh_vertex_t*)calloc(hint_vertices + 1, sizeof(*vertices));
   CHECK(vertices != NULL, "allocate the hint vertex lend with its sentinel");
   if (!vertices)
      return;
   vertices[hint_vertices].rgba[3] = 37;
   CHECK(stream->write(stream->user, vertices) == hint_vertices
         && vertices[hint_vertices].rgba[3] == 37,
         "hint stream writes exactly its promised vertex count");
   for (i = 6; i < hint_vertices; i++)
      CHECK(vertices[i].x >= vertices[0].x && vertices[i].x <= vertices[5].x
            && vertices[i].y <= vertices[0].y && vertices[i].y >= vertices[5].y,
            "face symbol stays inside the backing");
   free(vertices);
}

int xmb_test_text_width(void *font, const char *text,
      size_t length, float scale)
{
   (void)font;
   (void)text;
   return (int)(length * 12 * scale);
}

void xmb_test_draw_quad(gfx_display_t *display, void *data, unsigned video_dims,
      int x, int y, unsigned dims, unsigned ref_dims, float *color, uintptr_t *texture)
{
   (void)display;
   (void)data;
   (void)x;
   (void)y;
   (void)color;
   (void)texture;
   if (preview_fade_audit)
   {
      unsigned corner;
      preview_fade_draws++;
      for (corner = 0; corner < 4; corner++)
         preview_fade_alpha[corner] = color[corner * 4 + 3];
   }
   if (status_transition_audit)
   {
      unsigned corner;
      status_transition_quads++;
      for (corner = 3; corner < 16; corner += 4)
         CHECK(color[corner] <= status_transition_expected * 0.14f + 0.00001f,
               "status glass follows the Options transition opacity");
   }
   if (status_shape_audit)
   {
      int right = x + VIDEO_SCALE_W(dims), bottom = y + VIDEO_SCALE_H(dims);
      CHECK(x >= status_x - 4 && y >= status_y - 4
            && right <= status_x + status_w + 1 && bottom <= status_y + status_h + 4,
            "rounded status geometry stays inside its feathered strip");
      if (color[3] > 0.08f)
      {
         status_corner |= x <= status_x && y <= status_y
               && right > status_x && bottom > status_y;
         status_top |= x <= status_x + status_w / 2 && y <= status_y
               && right > status_x + status_w / 2 && bottom > status_y;
         status_left |= x <= status_x && y <= status_y + status_h / 2
               && right > status_x && bottom > status_y + status_h / 2;
      }
   }
   if (reflection_audit)
   {
      static const float positions[5] = {0.02f, 0.10f, 0.40f, 0.625f, 0.80f};
      unsigned sample;
      for (sample = 0; sample < ARRAY_SIZE(positions); sample++)
      {
         float pixel = reflection_width * positions[sample];
         if (pixel >= x && pixel < x + VIDEO_SCALE_W(dims))
         {
            float u = (pixel - x) / VIDEO_SCALE_W(dims);
            float a = (color[3] + color[11]) * 0.5f * (1 - u)
                  + (color[7] + color[15]) * 0.5f * u;
            reflection_samples[sample] = color[0] * a
                  + reflection_samples[sample] * (1 - a);
         }
      }
   }
   if (surface_audit)
   {
      surface_borrowed = surface_borrowed && color == surface_colors;
      if (!surface_calls)
      {
         surface_bottom = color[3];
         surface_top = color[11];
      }
      else
      {
         surface_left = color[3];
         surface_right = color[7];
      }
      surface_calls++;
   }
   if (dialog_audit)
   {
      dialog_quads++;
      CHECK(x >= 0 && y >= 0 && x + (int)VIDEO_SCALE_W(dims) <= (int)VIDEO_SCALE_W(video_dims)
            && y + (int)VIDEO_SCALE_H(dims) <= (int)VIDEO_SCALE_H(video_dims),
            "dialog geometry stays on screen");
      if (VIDEO_SCALE_H(dims) <= 2 && color[3] < 1.0f)
      {
         if (!dialog_rules)
            dialog_rule_top = y;
         dialog_rule_bottom = y;
         dialog_rules++;
      }
      else if (VIDEO_SCALE_H(dims) <= 2)
         dialog_focus_x = x + VIDEO_SCALE_W(dims) * 0.5f;
      else if (VIDEO_SCALE_H(dims) > 40)
         dialog_panels++;
   }
   quad_calls++;
   if (!VIDEO_SCALE_W(dims) || !VIDEO_SCALE_H(dims) || ref_dims != video_dims)
      invalid_quads++;
}

bool xmb_test_ticker(gfx_animation_ctx_ticker_smooth_t *ticker)
{
   if (string_is_equal(ticker->src_str, "selected-title"))
      label_pixels = ticker->field_width;
   if (string_is_equal(ticker->src_str, test_value))
      value_ticker_calls++;
   if (string_is_equal(ticker->src_str, "setting-value"))
      value_pixels = ticker->field_width;
   strlcpy(ticker->dst_str, ticker->src_str, ticker->dst_str_len);
   *ticker->x_offset = 0;
   return true;
}

bool xmb_test_basic_ticker(gfx_animation_ctx_ticker_t *ticker)
{
   if (expected_caption && ticker->str == expected_caption)
   {
      caption_characters = ticker->len;
      caption_ticker_index = ticker->idx;
   }
   if (string_is_equal(ticker->str, "selected-title"))
      label_characters = ticker->len;
   if (string_is_equal(ticker->str, test_value))
      value_ticker_calls++;
   if (string_is_equal(ticker->str, "setting-value"))
      value_characters = ticker->len;
   strlcpy(ticker->s, ticker->str, ticker->s_len);
   return true;
}

bool xmb_test_ticker_view(gfx_animation_ctx_ticker_smooth_t *ticker, const char **text)
{
   bool active = xmb_test_ticker(ticker);
   if (expected_caption && ticker->src_str == expected_caption)
   {
      caption_field = ticker->field_width;
      caption_ticker_index = ticker->idx;
   }
   *text = ticker->dst_str;
   if (strlen(ticker->src_str) * 12 * ticker->font_scale <= ticker->field_width)
   {
      *text = ticker->src_str;
      strlcpy(ticker->dst_str, "unused-scratch", ticker->dst_str_len);
      active = false;
   }
   return active;
}

bool xmb_test_basic_ticker_view(gfx_animation_ctx_ticker_t *ticker, const char **text)
{
   bool active = xmb_test_basic_ticker(ticker);
   *text = ticker->s;
   if (utf8len(ticker->str) <= ticker->len)
   {
      *text = ticker->str;
      strlcpy(ticker->s, "unused-scratch", ticker->s_len);
      active = false;
   }
   return active;
}

/* The test's include-time substitution also renamed the declaration. */
void gfx_display_blend_begin(gfx_display_ctx_driver_t *backend, void *userdata);

void xmb_test_blend_begin(gfx_display_ctx_driver_t *backend, void *userdata)
{
   dialog_legend_draw_state = true;
   gfx_display_blend_begin(backend, userdata);
}

void xmb_test_draw_text_legacy(const font_data_t *font, const char *text,
      float x, float y, unsigned dims, uint32_t color,
      enum text_alignment align, float scale, bool shadows,
      float shadow_offset, bool outside)
{
   float rgba[4];
   dialog_legend_draw_state = false;
   rgba[0] = FONT_COLOR_GET_RED(color) / 255.0f;
   rgba[1] = FONT_COLOR_GET_GREEN(color) / 255.0f;
   rgba[2] = FONT_COLOR_GET_BLUE(color) / 255.0f;
   rgba[3] = FONT_COLOR_GET_ALPHA(color) / 255.0f;
   xmb_test_draw_text(font, text, x, y, dims, color, rgba,
         align, scale, shadows, shadow_offset, outside);
}

void xmb_test_draw_text(const font_data_t *font, const char *text,
      float x, float y, unsigned dims, uint32_t color, const float *rgba,
      enum text_alignment align, float scale, bool shadows,
      float shadow_offset, bool outside)
{
   if (status_transition_audit)
   {
      status_transition_texts++;
      CHECK(fabsf(rgba[3] - status_transition_expected) < 0.00001f,
            "date and battery text share the Options transition opacity");
   }
   if (string_is_equal(text, "\xe2\x96\xb2") || string_is_equal(text, "\xe2\x96\xbc"))
   {
      unsigned direction = string_is_equal(text, "\xe2\x96\xbc") ? 1 : 0;
      paging_draws++;
      paging_x[direction] = x; paging_y[direction] = y;
      paging_scale = scale; paging_alpha = rgba[3];
   }
   if (string_is_equal(text, "^") || string_is_equal(text, "v"))
      paging_fallbacks++;
   if (string_is_equal(text, "\xe2\x97\x80"))
   {
      triangle_x = x; triangle_y = y; triangle_scale = scale;
      if (triangle_draws < 2)
         triangle_alpha[triangle_draws] = rgba[3];
      triangle_draws++;
   }
   if (string_is_equal(text, "Back"))
      bar_text_alpha = rgba[3];
   if (dialog_audit && *text)
   {
      if (font == dialog_bloom_font)
      {
         dialog_bloom_draws++;
         dialog_bloom_color = color;
      }
      else
         CHECK(color == dialog_ink, "dialog body and labels use contrasting ink");
      if (string_is_equal(text, "Press again to quit..."))
      {
         dialog_prompt_scale = scale;
         dialog_prompt_x = x;
         dialog_prompt_y = y;
      }
      if (font != dialog_bloom_font && string_is_equal(text,
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_CANCEL)))
      {
         dialog_cancel_x = x;
         dialog_cancel_y = y;
      }
   }
   if (text == glow_title)
   {
      glow_total++;
      glow_last_shadow = shadows;
   }
   if (glow_audit)
   {
      unsigned sample = glow_draws++;
      CHECK(text == glow_title, "halo borrows the exact title without copies");
      CHECK(fabsf(rgba[0] - glow_red / 255.0f) < 0.0001f
            && fabsf(rgba[1] - glow_green / 255.0f) < 0.0001f
            && fabsf(rgba[2] - glow_blue / 255.0f) < 0.0001f,
            "title halo retains the foreground theme color");
      if (!sample)
      {
         glow_energy = rgba[3];
         CHECK(font == glow_font && x == 100 && y == 200 && !shadows,
               "halo draws the cached soft glyphs once at the original text origin");
         CHECK(rgba[3] > 0 && rgba[3] <= glow_alpha,
               "soft mask intensity stays within backend alpha limits");
      }
      else
         CHECK(sample == 1 && x == 100 && y == 200 && rgba[3] == glow_alpha,
               "the crisp title is drawn last at its original position and opacity");
   }
   if (text == hint_name)
      hint_scale = scale;
   if (description_audit && *text)
   {
      const char *cursor = text;
      unsigned lines = 1;
      while (*cursor)
         if (*cursor++ == '\n')
            lines++;
      description_lines = MAX(description_lines, lines);
      description_tail |= strstr(text, "Sixth") != NULL;
   }
   if (strstr(text, "Core: fixture"))
   {
      sublabel_draws++;
      sublabel_unicode = strstr(text, "\xe6\x97\xa5\xe6\x9c\xac") != NULL;
      sublabel_y = y;
      sublabel_x = x;
   }
   if (string_is_equal(text, "parent-title") && rgba[3] > 0.9f)
   {
      parent_x = x;
      parent_y = y;
      parent_alpha = rgba[3];
   }
   if (expected_caption)
   {
      caption_draws++;
      caption_borrowed = text == expected_caption;
      caption_alpha = rgba[3];
      caption_x = x;
      caption_y = y;
   }
   if (string_is_equal(text, "selected-title"))
   {
      label_borrowed = text == expected_label_source;
      render_label_y = y;
   }
   if (string_is_equal(text, "setting-value"))
   {
      value_borrowed = text == expected_value_source;
      render_value_y = y;
   }
   (void)font;
   (void)x;
   (void)y;
   (void)dims;
   (void)color;
   (void)align;
   (void)scale;
   (void)shadows;
   (void)shadow_offset;
   (void)outside;
   if (string_is_equal(text, "selected-title"))
      measured_alpha = rgba[3];
}

bool xmb_test_wallpaper_submit(gfx_surface_t *surface, const char *path,
      bool rgba, unsigned cap)
{
   wallpaper_submits++;
   wallpaper_surface = surface;
   wallpaper_path = path;
   wallpaper_rgba = rgba;
   wallpaper_cap = cap;
   return wallpaper_submit_ok;
}

bool xmb_test_wallpaper_legacy(const char *path, bool rgba,
      unsigned upscale, unsigned cap, retro_task_callback_t callback, void *data)
{
   (void)path;
   (void)rgba;
   (void)upscale;
   (void)cap;
   (void)callback;
   (void)data;
   wallpaper_legacy_calls++;
   return true;
}

static void xmb_test_wallpaper_requests(xmb_handle_t *xmb, const char *existing_file)
{
   const char *first = "missing-xmb-wallpaper-a.png";
   const char *second = existing_file;
   gfx_surface_t *surface;
   bool file_exists = second && path_is_valid(second);
   CHECK(file_exists, "the relocated fixture supplies an existing file for path validation");
   if (!file_exists)
      return;
   wallpaper_submits = wallpaper_legacy_calls = 0;
   wallpaper_submit_ok = true;
   xmb_set_wallpaper(xmb, first, false);
   surface = xmb->textures.bg;
   CHECK(wallpaper_submits == 1 && wallpaper_legacy_calls == 0
         && surface && wallpaper_surface == surface && wallpaper_path == first
         && wallpaper_rgba == gfx_surface_wants_rgba()
         && wallpaper_cap == menu_display_wallpaper_cap(),
         "wallpapers submit the borrowed request path to their capped surface owner");
   if (wallpaper_submits)
   {
      const char *owned = xmb->bg_file_path;
      xmb_set_wallpaper(xmb, owned, false);
      CHECK(xmb->bg_file_path == owned && string_is_equal(owned, first),
            "same-path reloads retain owned storage even when the argument aliases it");
   }
   xmb_set_wallpaper(xmb, second, false);
   CHECK(wallpaper_submits == 3 && wallpaper_surface == surface
         && wallpaper_path == second && string_is_equal(xmb->bg_file_path, second),
         "category changes stay on the surface that rejects stale decode completions");
   wallpaper_submit_ok = false;
   {
      const char *owned = xmb->bg_file_path;
      xmb_set_wallpaper(xmb, first, false);
      CHECK(xmb->textures.bg == surface && xmb->bg_file_path == owned
            && xmb->wallpaper_request_failed
            && string_is_equal(xmb->bg_file_path, second),
            "a refused wallpaper request preserves the displayed surface and cached path");
   }
   wallpaper_submit_ok = true;
   {
      settings_t *settings = config_get_ptr();
      char *saved = strdup(settings->paths.path_menu_wallpaper);
      bool dynamic = settings->bools.menu_dynamic_wallpaper_enable;
      CHECK(saved != NULL, "save the wallpaper setting for the retry fixture");
      if (saved)
      {
         /* An existing file for path validation; the decoder is a recording stub. */
         strlcpy(settings->paths.path_menu_wallpaper, second,
               sizeof(settings->paths.path_menu_wallpaper));
         settings->bools.menu_dynamic_wallpaper_enable = false;
         xmb_update_dynamic_wallpaper(xmb, false);
         CHECK(wallpaper_submits == 5 && !xmb->wallpaper_request_failed
               && string_is_equal(xmb->bg_file_path, second),
               "a matching cached wallpaper is retried after a refused request");
         strlcpy(settings->paths.path_menu_wallpaper, saved,
               sizeof(settings->paths.path_menu_wallpaper));
         settings->bools.menu_dynamic_wallpaper_enable = dynamic;
         free(saved);
      }
   }
   xmb_set_wallpaper(xmb, first, false);
   CHECK(wallpaper_submits == 6 && xmb->textures.bg == surface
         && !xmb->wallpaper_request_failed
         && string_is_equal(xmb->bg_file_path, first),
         "an accepted retry commits the new wallpaper path");
   wallpaper_submit_ok = false;
   xmb_set_wallpaper(xmb, xmb->bg_file_path, true);
   CHECK(!xmb->bg_file_path && xmb->wallpaper_request_failed,
         "a refused reset clears the retired wallpaper key so it can be retried");
   xmb_set_wallpaper(xmb, "", false);
   CHECK(!xmb->textures.bg && !xmb->bg_file_path && !xmb->wallpaper_request_failed,
         "clearing a wallpaper retires the surface and its pending requests");
   wallpaper_submit_ok = true;
   xmb_set_wallpaper(xmb, first, true);
   CHECK(wallpaper_submits == 8 && wallpaper_legacy_calls == 0
         && wallpaper_surface == xmb->textures.bg && wallpaper_path == first,
         "reset fallback also stays bound to its wallpaper surface");
   xmb_set_wallpaper(xmb, "", false);
}

static int xmb_test_info(unsigned type, const char *label)
{
   (void)type;
   (void)label;
   info_calls++;
   return 0;
}

static int xmb_test_reset(const char *path, const char *label,
      unsigned type, size_t index, size_t entry_index)
{
   (void)path;
   (void)label;
   (void)type;
   (void)index;
   (void)entry_index;
   reset_calls++;
   return 0;
}

static int xmb_test_reset_select(struct menu_row_view *entry, size_t idx)
{
   return xmb_test_reset(entry->path, entry->label, entry->type, idx, entry->entry_idx);
}

static size_t xmb_test_value(menu_rows_t *list, unsigned *spacing,
      unsigned type, unsigned index, const char *label, char *value,
      size_t value_length, const char *path, char *newpath, size_t path_length)
{
   (void)list;
   (void)spacing;
   (void)type;
   (void)index;
   (void)label;
   value_requests++;
   strlcpy(newpath, path, path_length);
   return strlcpy(value, test_value, value_length);
}

static void xmb_test_memory(xmb_handle_t *xmb, menu_rows_t *list)
{
   struct menu_state *menu_st = menu_state_get_ptr();
   struct menu_row moved;

   xmb_tab_remember_selection(xmb, list, 0);
   moved = list->list[0];
   list->list[0] = list->list[1];
   list->list[1] = moved;
   menu_st->selection_ptr = 0;
   xmb_tab_set_selection(xmb);
   CHECK(menu_st->selection_ptr == 1, "reordering must preserve the selected item");

   /* Reordering categories must not transfer a selection to another tab. */
   xmb->tabs[0] = XMB_SYSTEM_TAB_SETTINGS;
   xmb->tabs[1] = XMB_SYSTEM_TAB_MAIN;
   xmb->categories_selection_ptr = 1;
   menu_st->selection_ptr = 0;
   xmb_tab_set_selection(xmb);
   CHECK(menu_st->selection_ptr == 1, "system tab identity must survive reordering");

   xmb->categories_selection_ptr = 2;
   menu_rows_append(&xmb->horizontal_list, "a.lpl", "", 0, 0, 0);
   menu_rows_append(&xmb->horizontal_list, "b.lpl", "", 0, 0, 0);
   xmb_tab_remember_selection(xmb, list, 0);
   moved = xmb->horizontal_list.list[0];
   xmb->horizontal_list.list[0] = xmb->horizontal_list.list[1];
   xmb->horizontal_list.list[1] = moved;
   xmb->categories_selection_ptr = 3;
   menu_st->selection_ptr = 1;
   xmb_tab_set_selection(xmb);
   CHECK(menu_st->selection_ptr == 0, "playlist identity must survive reordering");

   xmb->categories_selection_ptr = 1;
   list->size = 1;
   xmb_tab_set_selection(xmb);
   CHECK(menu_st->selection_ptr == 0, "removed content must use a valid fallback");
   list->size = 2;
}

static void xmb_test_browser_preview(xmb_handle_t *xmb, menu_list_t *lists)
{
   struct menu_state *menu = menu_state_get_ptr();
   gfx_thumbnail_path_data_t *saved = menu->thumbnail_path_data;
   menu_rows_t *old = lists->selection_buf[0];
   size_t selection = menu->selection_ptr;
   menu_rows_t list = {0};
   struct menu_row row = {0};
   xmb_node_t node = {0};
   menu_file_list_cbs_t cbs = {0};
   menu->thumbnail_path_data = gfx_thumbnail_path_init();
   lists->selection_buf[0] = &list;
   menu->selection_ptr = 0;
   list.browser_sortable = true;
   list.list = &row;
   list.size = 1;
   row.type = FILE_TYPE_IMAGE;
   row.path = "cover.png";
   row.userdata = &node;
   row.actiondata = &cbs;
   node.fullpath = "images";
   cbs.enum_idx = MSG_UNKNOWN;
   menu_cbs_init_bind_get_string_representation(&cbs, row.path, "", row.type, 0);
   cbs.file_unit = 1;
   xmb_set_thumbnail_content(xmb, "imageviewer");
   CHECK(xmb->fullscreen_thumbnails_available, "preview an image row with metadata");
   row.type = FILE_TYPE_IMAGEVIEWER;
   menu_cbs_init_bind_get_string_representation(&cbs, row.path, "", row.type, 0);
   cbs.file_unit = 0;
   xmb_set_thumbnail_content(xmb, "imageviewer");
   CHECK(xmb->fullscreen_thumbnails_available, "preview the original image filename");
   row.path = "unsupported.txt";
   xmb_set_thumbnail_content(xmb, "imageviewer");
   CHECK(!xmb->fullscreen_thumbnails_available, "reject unsupported preview content");
   list.size = 0;
   xmb_set_thumbnail_content(xmb, "imageviewer");
   CHECK(!xmb->fullscreen_thumbnails_available, "ignore a stale preview selection");
   free(menu->thumbnail_path_data);
   menu->thumbnail_path_data = saved;
   menu->selection_ptr = selection;
   lists->selection_buf[0] = old;
}

static void xmb_test_group_thumbnail_targets(xmb_handle_t *xmb, menu_list_t *lists)
{
   struct menu_state *menu = menu_state_get_ptr();
   gfx_thumbnail_path_data_t *saved_paths = menu->thumbnail_path_data;
   menu_rows_t *saved_list = lists->selection_buf[0];
   size_t saved_selection = menu->selection_ptr;
   bool saved_playlist = xmb->is_playlist;
   menu_rows_t list = {0};
   static playlist_config_t cfg;
   const struct playlist_entry *selected = NULL;
   struct playlist_entry entry = {0};
   unsigned i;
   menu->thumbnail_path_data = gfx_thumbnail_path_init();
   cfg.capacity = 3;
   CHECK(playlist_init_cached(&cfg), "initialize grouped artwork fixture");
   entry.core_path = "DETECT";
   entry.core_name = "DETECT";
   for (i = 0; i < 3; i++)
   {
      entry.path = i == 1 ? "selected.rom" : "other.rom";
      entry.label = i == 1 ? "Selected Game" : "Other Game";
      entry.db_name = i == 1 ? "Selected System.lpl" : "Other System.lpl";
      CHECK(playlist_push_unchecked(playlist_get_cached(), &entry), "append artwork fixture");
   }
   menu_rows_append(&list, "display title", "", FILE_TYPE_RPL_ENTRY, 0, 1);
   lists->selection_buf[0] = &list;
   menu->selection_ptr = 0;
   xmb->is_playlist = true;
   /* The playlist may expand relative paths on insertion. */
   playlist_get_index(playlist_get_cached(), 1, &selected);
   xmb_set_thumbnail_content(xmb, NULL);
   CHECK(xmb->fullscreen_thumbnails_available
         && menu->thumbnail_path_data->playlist_index == 1
         && selected && selected->path
         && string_is_equal(path_basename(selected->path), "selected.rom")
         && string_is_equal(menu->thumbnail_path_data->content_path, selected->path)
         && string_is_equal(menu->thumbnail_path_data->content_label, "Selected Game")
         && string_is_equal(menu->thumbnail_path_data->content_db_name, "Selected System"),
         "sorted group artwork resolves the source entry, not its display row");
   list.list[0].type = FILE_TYPE_DIRECTORY;
   xmb_set_thumbnail_content(xmb, NULL);
   CHECK(!xmb->fullscreen_thumbnails_available && !*menu->thumbnail_path_data->content_path,
         "group folders clear game artwork and do not advertise fullscreen thumbnails");
   list.list[0].type = FILE_TYPE_RPL_ENTRY;
   list.list[0].entry_idx = 99;
   xmb_set_thumbnail_content(xmb, NULL);
   CHECK(!xmb->fullscreen_thumbnails_available,
         "stale source indexes do not advertise fullscreen thumbnails");
   playlist_free_cached();
   menu_rows_deinitialize(&list);
   free(menu->thumbnail_path_data);
   menu->thumbnail_path_data = saved_paths;
   menu->selection_ptr = saved_selection;
   lists->selection_buf[0] = saved_list;
   xmb->is_playlist = saved_playlist;
}

static void xmb_test_horizontal_names(void)
{
   menu_rows_t list = {0};
   CHECK(menu_rows_set_strings(&list, 0), "horizontal string store");
   menu_rows_append(&list, "Vue: Test", "Test.lvw",
         MENU_EXPLORE_TAB, 0, 0);
   xmb_set_view_name(&list, 0);
   CHECK(list.list[0].alt == list.list[0].path + 5,
         "saved view borrows the title from list storage");
   menu_rows_deinitialize(&list);
   memset(&list, 0, sizeof(list));
   menu_rows_append(&list, "Vue: Games: Vol. 2", "Games: Vol. 2.lvw",
         MENU_EXPLORE_TAB, 0, 0);
   menu_rows_append(&list, "Vendor - System.lpl", "",
         FILE_TYPE_PLAYLIST_COLLECTION, 0, 0);
   menu_rows_set_alt_at_offset(&list, 0, "Vue: Games: Vol");
   menu_rows_set_alt_at_offset(&list, 1, "System");
   menu_rows_sort_on_alt(&list);
   xmb_set_view_name(&list, 1);
   CHECK(string_is_equal(list.list[1].alt, "Games: Vol. 2"),
         "saved view keeps dots and separators after sorting");
   CHECK(string_is_equal(list.list[0].alt, "System"),
         "saved view caption leaves playlist truncation intact");
   menu_rows_deinitialize(&list);
}

static void xmb_test_borrowed_paths(void)
{
   static const char *paths[] = {
      "/folder/game.ext", "/folder/game", "/folder/.hidden",
      "/folder/.hidden.ext", "/folder/", "archive.tar.gz", "", "."
   };
   static struct menu_row_view entry;
   char expected[NAME_MAX_LENGTH], path[NAME_MAX_LENGTH];
   unsigned i;
   for (i = 0; i < sizeof(paths) / sizeof(paths[0]); i++)
   {
      const char *view;
      strlcpy(path, paths[i], sizeof(path));
      entry.path_buffer = path;
      entry.path = path;
      fill_pathname(expected, path_basename(paths[i]), "", sizeof(expected));
      if (!*expected)
         strlcpy(expected, paths[i], sizeof(expected));
      view = xmb_content_entry_path(&entry);
      CHECK(string_is_equal(view, expected), "borrowed path must preserve basename/extension display rules");
      CHECK(view >= entry.path && view < entry.path + sizeof(path),
            "display path must borrow draw-entry storage rather than another buffer");
      if (i == 0)
         CHECK(view == entry.path + STRLEN_CONST("/folder/"),
               "directory prefix must be skipped by a view, without compacting the path");
   }
}

static void xmb_test_snapshot_storage(xmb_handle_t *xmb)
{
   menu_rows_t list;
   xmb_tab_selection_t *saved;
   char *unchanged;
   memset(&list, 0, sizeof(list));
   menu_rows_append(&list, "game-a", "title-a", FILE_TYPE_PLAIN, 0, 0);
   xmb_tab_remember_selection(xmb, &list, 0);
   saved = xmb_tab_selection_get(xmb, NULL);
   CHECK(saved != NULL, "selection snapshot exists");
   if (saved)
   {
      unchanged = saved->path;
      menu_rows_set_label_at_offset(&list, 0, "title-b");
      CHECK(string_is_equal(saved->label, "title-a"), "snapshot must outlive a replaced list label");
      xmb_tab_remember_selection(xmb, &list, 0);
      CHECK(saved->path == unchanged && string_is_equal(saved->label, "title-b"),
            "label-only updates must keep the owned path allocation");
      unchanged = saved->label;
      free(list.list[0].path);
      list.list[0].path = strdup("game-b");
      CHECK(string_is_equal(saved->path, "game-a"), "snapshot must outlive a replaced list path");
      xmb_tab_remember_selection(xmb, &list, 0);
      CHECK(saved->label == unchanged && string_is_equal(saved->path, "game-b"),
            "path-only updates must keep the owned label allocation");
      menu_rows_set_label_at_offset(&list, 0, "a much longer title for the same game");
      xmb_tab_remember_selection(xmb, &list, 0);
      saved = xmb_tab_selection_get(xmb, NULL);
      CHECK(saved && string_is_equal(saved->path, "game-b")
            && string_is_equal(saved->label, "a much longer title for the same game"),
            "growing the title preserves the path");
      menu_rows_set_label_at_offset(&list, 0, "short");
      xmb_tab_remember_selection(xmb, &list, 0);
      CHECK(saved == xmb_tab_selection_get(xmb, NULL), "shorter titles reuse the tab storage");
      free(list.list[0].path);
      list.list[0].path = strdup("a longer path that fits");
      xmb_tab_remember_selection(xmb, &list, 0);
      menu_rows_deinitialize(&list);
      CHECK(saved && saved == xmb_tab_selection_get(xmb, NULL)
            && string_is_equal(saved->path, "a longer path that fits")
            && string_is_equal(saved->label, "short"),
            "path reuses spare title space and survives list destruction");
   }
   else
      menu_rows_deinitialize(&list);
}

static int xmb_test_parent_sublabel(menu_rows_t *list,
      unsigned type, unsigned i, const char *label, const char *path,
      char *s, size_t len);

void xmb_test_meter_draw(gfx_display_t *display, void *userdata,
      unsigned dims, const struct menu_row_view *entry, int x, int y,
      unsigned width, uint32_t color, enum menu_meter_style style)
{
   (void)display; (void)userdata; (void)dims; (void)entry;
   (void)y; (void)width; (void)color; (void)style;
   fixed_meter_draws++;
   fixed_meter_left = x;
}

static void xmb_test_scrolling_icon(gfx_display_ctx_draw_t *draw,
      void *userdata, unsigned dims)
{
   (void)userdata; (void)dims;
   if (draw->texture == 2)
      fixed_switch_right = VIDEO_POS_X(draw->pos) + VIDEO_SCALE_W(draw->dims);
   else
   {
      scrolling_icon_draws++;
      scrolling_icon_alpha = draw->coords->color[3];
   }
}

static void xmb_test_render(xmb_handle_t *xmb, menu_rows_t *list)
{
   xmb_node_t node;
   xmb_draw_ctx_t ctx;
   video_frame_info_t video;
   menu_file_list_cbs_t cbs;
   float color[16] = {0};
   unsigned narrow;
   bool saved_ps3 = xmb->use_ps3_layout;

   memset(&node, 0, sizeof(node));
   memset(&ctx, 0, sizeof(ctx));
   memset(&video, 0, sizeof(video));
   memset(&cbs, 0, sizeof(cbs));
   node.alpha = 0.6f;
   node.label_alpha = 0.8f;
   node.y = 235.0f;
   list->list[1].userdata = &node;
   list->list[1].actiondata = &cbs;
   cbs.action_get_value = xmb_test_value;
   menu_rows_set_label_at_offset(list, 1, "internal-render-label");
   expected_label_source = xmb->draw_fields.path;
   expected_value_source = xmb->draw_fields.value;
   ctx.xmb = xmb;
   ctx.list = list;
   ctx.menu_st = menu_state_get_ptr();
   ctx.p_anim = anim_get_ptr();
   ctx.video_info = &video;
   ctx.color = color;
   xmb->assets_missing = true;
   xmb->alpha = xmb->alpha_list = 1.0f;
   xmb->last_scale_factor = 1.0f;
   xmb->margins_screen_left = 20;
   xmb->margins_screen_top = 20;
   xmb->margins_label_left = 10;
   xmb->margins_setting_left = 200;
   xmb->icon_spacing_horizontal = 50;
   xmb->icon_spacing_vertical = 32;
   xmb->icon_size = 32;
   xmb->font_size = 20;
   xmb->font2_size = 16;
   xmb->font_glyph_width = xmb->font2_glyph_width = 12;
   xmb->items_passive_alpha = 0.75f;
   video.menu.flags = VIDEO_MENU_FLAG_TICKER_SMOOTH;
   video.menu.xmb_vertical_fade_factor = 100;
   ctx.video_dims = VIDEO_SCALE_PACK(400, 240);
   label_borrowed = value_borrowed = false;
   xmb_draw_item(&ctx, 1, 0);
   CHECK(label_borrowed, "fitting smooth labels must draw borrowed row storage");
   CHECK(!*xmb->draw_entry.label, "rendering must not copy the list-owned icon identifier into entry scratch");
   CHECK(node.alpha == 0.6f && node.label_alpha == 0.8f,
         "drawing must not write animation subjects");
   CHECK(measured_alpha > 0 && measured_alpha < node.label_alpha,
         "edge fading must still affect rendered text");
   ctx.settings_page = true;
   ctx.video_dims = VIDEO_SCALE_PACK(1280,720);
   video.menu.xmb_vertical_fade_factor = 0;
   xmb->use_ps3_layout = true;
   node.label_alpha = 0.75f;
   xmb_draw_item(&ctx, 1, 0);
   CHECK(fabsf(measured_alpha - 0.75f) < 0.0001f && node.label_alpha == 0.75f,
         "passive PS3 Settings labels keep their focus opacity without changing tween subjects");
   node.label_alpha = 1;
   xmb_draw_item(&ctx, 1, 1);
   CHECK(measured_alpha == 1, "selected PS3 Settings text retains full opacity");
   node.label_alpha = 0.75f;
   xmb->use_ps3_layout = false;
   xmb_draw_item(&ctx, 1, 0);
   CHECK(fabsf(measured_alpha - 0.9f) < 0.0001f, "PSP retains its Settings contrast lift");
   xmb->use_ps3_layout = true;
   xmb->assets_missing = false;
   xmb->show_horizontal_list = true;
   xmb->depth = 2;
   node.y = 0;
   label_borrowed = false;
   xmb_draw_item(&ctx, 1, 0);
   CHECK(label_borrowed,
         "preceding PS3 Settings rows remain visible above the selection");
   {
      gfx_display_ctx_driver_t backend = {0};
      gfx_display_t *display = disp_get_ptr();
      gfx_display_ctx_driver_t *saved_backend = display->dispctx;
      gfx_surface_t surface = {0}, toggle = {0};
      gfx_surface_t *saved_setting = xmb->textures.list[XMB_TEXTURE_SETTING];
      gfx_surface_t *saved_subsetting = xmb->textures.list[XMB_TEXTURE_SUBSETTING];
      gfx_surface_t *saved_toggle = xmb->textures.list[XMB_TEXTURE_SWITCH_OFF];
      rarch_setting_t setting = {0};
      const char *saved_value = test_value;
      unsigned step;
      surface.handle = 1;
      toggle.handle = 2;
      xmb->textures.list[XMB_TEXTURE_SETTING] = &surface;
      xmb->textures.list[XMB_TEXTURE_SUBSETTING] = &surface;
      xmb->textures.list[XMB_TEXTURE_SWITCH_OFF] = &toggle;
      backend.draw = xmb_test_scrolling_icon;
      backend.handles_transform = true;
      display->dispctx = ctx.dispctx = &backend;
      ctx.p_disp = display;
      video.menu.flags |= VIDEO_MENU_FLAG_XMB_ENTRY_ICONS;
      node.zoom = 0.5f;
      cbs.enum_idx = MENU_ENUM_LABEL_CONFIGURATION_SETTINGS;
      for (step = 0; step < 164; step++)
      {
         unsigned sample = step % 82;
         video.menu.xmb_hide_submenu_background_icons = step >= 82;
         node.y = -10 + (int)(sample <= 40 ? sample : 81 - sample) * 4;
         scrolling_icon_draws = 0;
         xmb_draw_item(&ctx, 1, 0);
         CHECK(scrolling_icon_draws == 1 && scrolling_icon_alpha > 0,
               "preceding Settings icons scroll continuously with either background preference");
         CHECK(node.alpha == 0.6f && node.label_alpha == 0.75f,
               "scrolling visibility leaves tween subjects unchanged");
      }
      {
         float unfaded;
         node.y = 600;
         xmb_draw_item(&ctx, 1, 0);
         unfaded = scrolling_icon_alpha;
         video.menu.xmb_vertical_fade_factor = 100;
         xmb_draw_item(&ctx, 1, 0);
         CHECK(scrolling_icon_alpha > 0 && scrolling_icon_alpha < unfaded,
               "Settings icons retain the ordinary viewport edge fade");
         video.menu.xmb_vertical_fade_factor = 0;
      }
      setting.type = ST_BOOL;
      cbs.setting = &setting;
      test_value = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OFF);
      video.menu.flags |= VIDEO_MENU_FLAG_XMB_SWITCH_ICONS;
      node.y = 235;
      for (step = 0; step < 2; step++)
      {
         cbs.enum_idx = step ? MENU_ENUM_LABEL_VIDEO_SKIP_DUPE_FRAMES : MENU_ENUM_LABEL_VIDEO_SMOOTH;
         xmb->icon_size = 128;
         xmb->font_size = 32;
         fixed_meter_draws = 0;
         fixed_switch_right = 0;
         xmb_draw_item(&ctx, 1, 1);
         CHECK(fixed_meter_draws == 1 && fixed_switch_right > 0,
               "filtering and duplicate-frame rows draw a switch and diagram");
         CHECK(fixed_meter_left >= fixed_switch_right + 24,
               "fixed diagrams clear the complete switch bounds with a caption-sized gap");
      }
      xmb->icon_size = 32;
      xmb->font_size = 20;
      cbs.setting = NULL;
      cbs.enum_idx = MSG_UNKNOWN;
      {
         unsigned kind, sample, corner;
         unsigned saved_type = list->list[1].type;
         size_t saved_directory = list->list[1].directory_ptr;
         char theme_id[16];
         float palette[16];
         float *gradient = xmb_gradient_ident(XMB_THEME_DARK_PURPLE);
         unsigned saved_theme = config_get_ptr()->uints.menu_xmb_color_theme;
         config_get_ptr()->uints.menu_xmb_color_theme = XMB_THEME_DARK_PURPLE;
         memcpy(palette, gradient, sizeof(palette));
         snprintf(theme_id, sizeof(theme_id), "%u", (unsigned)MENU_ENUM_LABEL_XMB_MENU_COLOR_THEME);
         xmb->margins_setting_left = 300;
         preview_fade_audit = true;
         for (kind = 0; kind < 2; kind++)
         {
            cbs.enum_idx = kind ? MSG_UNKNOWN : MENU_ENUM_LABEL_XMB_MENU_COLOR_THEME;
            list->list[1].type = kind ? MENU_SETTING_DROPDOWN_SETTING_UINT_ITEM : saved_type;
            menu_rows_set_label_at_offset(list, 1, kind ? theme_id : "internal-render-label");
            list->list[1].directory_ptr = XMB_THEME_DARK_PURPLE;
            for (sample = 0; sample < 8; sample++)
            {
               xmb->use_ps3_layout = sample < 4;
               xmb->alpha = sample % 4 == 2 ? 0.3f : 1;
               xmb->alpha_list = sample % 4 == 3 ? 0.4f : 1;
               node.y = sample % 4 == 0 ? 0 : 600;
               video.menu.xmb_vertical_fade_factor = 100;
               preview_fade_draws = 0;
               measured_alpha = -1;
               xmb_draw_item(&ctx, 1, sample % 4 == 3 ? 1 : 2);
               CHECK(preview_fade_draws == 1 && measured_alpha >= 0,
                     "theme setting and dropdown previews draw beside their captions");
               for (corner = 0; corner < 4; corner++)
                  CHECK(fabsf(preview_fade_alpha[corner] - measured_alpha) < 0.0001f,
                        "preview corners share caption edge, list and menu fading in PS3 and PSP layouts");
               CHECK(!memcmp(palette, gradient, sizeof(palette)),
                     "drawing a faded swatch preserves the shared background palette");
            }
         }
         preview_fade_audit = false;
         config_get_ptr()->uints.menu_xmb_color_theme = saved_theme;
         list->list[1].type = saved_type;
         list->list[1].directory_ptr = saved_directory;
         menu_rows_set_label_at_offset(list, 1, "internal-render-label");
         cbs.enum_idx = MSG_UNKNOWN;
         xmb->use_ps3_layout = true;
         xmb->alpha = xmb->alpha_list = 1;
         xmb->margins_setting_left = 200;
         video.menu.xmb_vertical_fade_factor = 0;
      }
      test_value = saved_value;
      xmb->textures.list[XMB_TEXTURE_SETTING] = saved_setting;
      xmb->textures.list[XMB_TEXTURE_SUBSETTING] = saved_subsetting;
      xmb->textures.list[XMB_TEXTURE_SWITCH_OFF] = saved_toggle;
      display->dispctx = saved_backend;
      ctx.dispctx = NULL;
      node.zoom = 0;
      node.y = 0;
      video.menu.flags &= ~(VIDEO_MENU_FLAG_XMB_ENTRY_ICONS | VIDEO_MENU_FLAG_XMB_SWITCH_ICONS);
      video.menu.xmb_hide_submenu_background_icons = false;
   }
   xmb->show_horizontal_list = false;
   xmb_draw_item(&ctx, 1, 0);
   CHECK(label_borrowed,
         "hidden category strip releases the Settings row space");
   xmb->depth = 1;
   xmb->assets_missing = true;
   node.y = 235;
   ctx.settings_page = false;
   ctx.video_dims = VIDEO_SCALE_PACK(400,240);
   video.menu.xmb_vertical_fade_factor = 100;
   xmb->use_ps3_layout = saved_ps3;
   node.label_alpha = 0.8f;
   xmb_draw_item(&ctx, 1, 0);
   CHECK(label_pixels == 212, "label must stop before setting value with a gap");
   CHECK(value_pixels == 112, "value must fit remaining screen width");
   narrow = value_pixels;
   ctx.video_dims = VIDEO_SCALE_PACK(640, 480);
   xmb_draw_item(&ctx, 1, 1);
   CHECK(!(xmb->draw_entry.sublabel_buffer),
         "hidden sublabels must skip the selected row callback");
   video.menu.flags |= VIDEO_MENU_FLAG_SHOW_SUBLABELS;
   xmb_draw_item(&ctx, 1, 1);
   CHECK(xmb->draw_entry.sublabel_buffer,
         "visible selected row must request its sublabel");
   cbs.action_sublabel = xmb_test_parent_sublabel;
   xmb->use_ps3_layout = true;
   xmb->margins_label_top = 8;
   xmb_draw_item(&ctx, 1, 1);
   CHECK(render_label_y == render_value_y,
         "PS3 setting values share the raised title baseline above descriptions");
   cbs.action_sublabel = NULL;
   xmb->margins_label_top = 0;
   xmb->use_ps3_layout = saved_ps3;
   ctx.video_dims = VIDEO_SCALE_PACK(640, 240);
   xmb_draw_item(&ctx, 1, 1);
   CHECK(!(xmb->draw_entry.sublabel_buffer),
         "short viewport must skip the selected row sublabel");
   video.menu.flags &= ~VIDEO_MENU_FLAG_SHOW_SUBLABELS;
   label_borrowed = value_borrowed = false;
   xmb_draw_item(&ctx, 1, 0);
   CHECK(value_borrowed, "fitting smooth values must draw borrowed row storage");
   CHECK(value_pixels == narrow + 240, "wider viewport must expand the value field");
   xmb->margins_setting_left = 600;
   label_borrowed = value_borrowed = false;
   xmb_draw_item(&ctx, 1, 0);
   CHECK(value_pixels == 0, "offscreen value width must clamp without wrapping");
   ctx.content_height = 200;
   CHECK(xmb_draw_item(&ctx, 1, 0) == -1, "rows must not draw behind the control legend");
   ctx.content_height = 0;
   ctx.video_dims = VIDEO_SCALE_PACK(400, 240);
   xmb->margins_setting_left = 200;
   video.menu.flags = 0;
   label_borrowed = value_borrowed = false;
   xmb_draw_item(&ctx, 1, 0);
   CHECK(label_borrowed, "fitting basic labels must draw borrowed row storage");
   CHECK(label_characters == 17 && value_characters == 9,
         "basic ticker must derive its character budget from pixel bounds");
   xmb->font_glyph_width = 24;
   label_borrowed = value_borrowed = false;
   xmb_draw_item(&ctx, 1, 0);
   CHECK(!label_borrowed, "overflowing basic labels must draw generated scratch text");
   CHECK(label_characters == 8 && value_characters == 4,
         "wide glyphs must receive a conservative basic ticker budget");
   test_value = "(DIR)";
   video.menu.flags = VIDEO_MENU_FLAG_TICKER_SMOOTH;
   value_ticker_calls = 0;
   label_borrowed = value_borrowed = false;
   xmb_draw_item(&ctx, 1, 0);
   CHECK(value_ticker_calls == 0, "icon-only values must not produce intermediate smooth ticker text");
   video.menu.flags = 0;
   label_borrowed = value_borrowed = false;
   xmb_draw_item(&ctx, 1, 0);
   CHECK(value_ticker_calls == 0, "icon-only values must not produce intermediate basic ticker text");
   /* Both preview and published rows borrow their filename. Neither
    * needs to request a badge just to discard it before rendering. */
   test_value = "(FILE)";
   value_requests = 0;
   list->browser_preview = true;
   xmb_draw_item(&ctx, 1, 0);
   CHECK(!value_requests && !xmb->draw_entry.value[0],
         "browser preview must skip the badge callback");
   list->browser_preview = false;
   list->browser_sortable = true;
   video.menu.flags = VIDEO_MENU_FLAG_TICKER_SMOOTH;
   xmb_draw_item(&ctx, 1, 0);
   CHECK(!value_requests && !value_ticker_calls && !xmb->draw_entry.value[0],
         "published browser must skip badge generation and ticking");
   cbs.file_unit = 3;
   cbs.data.file_value = 15;
   xmb_draw_item(&ctx, 1, 0);
   CHECK(xmb->draw_entry.file_metadata && string_is_equal(xmb->draw_entry.value, "1.5 KiB"),
         "browser metadata must remain visible");
   cbs.file_unit = 0;
   list->browser_sortable = false;
   test_value = "setting-value";
   xmb_draw_item(&ctx, 1, 0);
   CHECK(value_requests == 1, "ordinary rows must request their values again");
   list->list[1].userdata = NULL;
   list->list[1].actiondata = NULL;
}

static void xmb_test_description_spacing(void)
{
   static xmb_handle_t handle;
   static font_data_t primary, secondary;
   static const font_renderer_t renderer = {
      NULL, NULL, NULL, "spacing", NULL, NULL, NULL, xmb_test_text_width, NULL
   };
   xmb_node_t node = {0};
   xmb_draw_ctx_t ctx = {0};
   video_frame_info_t video = {0};
   unsigned layout, smooth, icons;
   memset(&handle, 0, sizeof(handle));
   primary.metrics.descender = 6;
   secondary.renderer = &renderer;
   secondary.metrics.ascender = 14;
   secondary.metrics.height = 24;
   handle.font = &primary; handle.font2 = &secondary;
   handle.font_size = 32; handle.font2_size = 22;
   handle.alpha = handle.alpha_list = 1;
   handle.margins_screen_top = 100; handle.margins_screen_left = 40;
   handle.margins_label_top = 32.0f / 3;
   handle.margins_label_left = 60;
   handle.icon_size = 100;
   handle.icon_spacing_vertical = 64;
   handle.icon_spacing_horizontal = 128;
   handle.under_item_offset = 5; handle.active_item_factor = 3;
   node.y = 192;
   ctx.xmb = &handle; ctx.video_info = &video; ctx.p_anim = anim_get_ptr();
   ctx.video_dims = video.dims = VIDEO_SCALE_PACK(1280,720);
   for (layout = 0; layout < 2; layout++)
      for (smooth = 0; smooth < 2; smooth++)
         for (icons = 0; icons < 2; icons++)
         {
            float title_y = 100 + node.y - handle.margins_label_top;
            handle.use_ps3_layout = layout != 0;
            sublabel_draws = 0;
            xmb_draw_item_sublabel(&ctx, &node, "Core: fixture\nLocalized description \xe6\x97\xa5\xe6\x9c\xac",
                  TICKER_TYPE_BOUNCE, 80, smooth != 0, icons != 0, 1, 900);
            CHECK(sublabel_draws == 1 && sublabel_unicode,
                  "basic and smooth descriptions retain their multiline localized text");
            CHECK(sublabel_x == 40 + 128 + 60 - (icons ? 0 : 100),
                  "description keeps the title column with or without entry icons");
            if (layout)
               CHECK(sublabel_y - title_y > 28 && sublabel_y - title_y < 30,
                     "PS3 description sits directly below the title with room for descenders");
            else
               CHECK(fabsf(sublabel_y - (100 + node.y + handle.margins_label_top * 3.5f)) < 0.001f,
                     "PSP description retains its existing vertical position");
         }
   handle.use_ps3_layout = true;
   primary.metrics.descender = 12;
   secondary.metrics.ascender = 34;
   xmb_draw_item_sublabel(&ctx, &node, "Core: fixture", TICKER_TYPE_BOUNCE, 80, false, true, 1, 900);
   CHECK(sublabel_y - (100 + node.y - handle.margins_label_top) >= 48,
         "tall custom font metrics prevent title and description overlap");
   primary.metrics.descender = 6;
   secondary.metrics.ascender = 14;
   secondary.metrics.height = 64;
   for (layout = 0; layout < 2; layout++)
   {
      size_t saved_idx = ctx.p_anim->ticker_idx;
      unsigned tick;
      handle.use_ps3_layout = layout != 0;
      description_lines = 0;
      description_tail = false;
      description_audit = true;
      for (tick = 0; tick < 16; tick++)
      {
         ctx.p_anim->ticker_idx = tick * TICKER_LINE_DISPLAY_TICKS(80);
         xmb_draw_item_sublabel(&ctx, &node,
               "Core: fixture\nSecond\nThird\nFourth\nFifth\nSixth",
               TICKER_TYPE_BOUNCE, 80, false, true, 1, 900);
      }
      description_audit = false;
      ctx.p_anim->ticker_idx = saved_idx;
      CHECK(description_lines == 2,
            "basic descriptions fit the available height with tall font metrics");
      CHECK(description_tail,
            "overflowing descriptions scroll through the final line");
   }
   handle.icon_spacing_vertical = 16;
   for (smooth = 0; smooth < 2; smooth++)
   {
      description_lines = 0;
      description_audit = true;
      xmb_draw_item_sublabel(&ctx, &node, "Core: fixture",
            TICKER_TYPE_BOUNCE, 80, smooth != 0, true, 1, 900);
      description_audit = false;
      CHECK(description_lines == 0,
            "both ticker modes hide descriptions when no complete line fits");
   }
   handle.icon_spacing_vertical = 64;
   handle.use_ps3_layout = true;
   handle.font = handle.font2 = NULL;
   xmb_draw_item_sublabel(&ctx, &node, "Core: fixture", TICKER_TYPE_BOUNCE, 80, false, true, 1, 900);
   CHECK(sublabel_y - (100 + node.y - handle.margins_label_top) > 28
         && sublabel_y - (100 + node.y - handle.margins_label_top) < 30,
         "missing font metrics retain a bounded fallback description gap");
   free(handle.wrap_scratch); handle.wrap_scratch = NULL; handle.wrap_scratch_cap = 0;
}

static void xmb_test_controls_setting(const char *path)
{
   rarch_setting_t *settings = menu_setting_new();
   rarch_setting_t *controls = menu_setting_find_enum(MENU_ENUM_LABEL_XMB_CONTROLS);
   rarch_setting_t *automatic = menu_setting_find_enum(MENU_ENUM_LABEL_XMB_CONTROLS_AUTO);
   rarch_setting_t *background = menu_setting_find_enum(MENU_ENUM_LABEL_XMB_SUBMENU_BACKGROUND_ICONS);
   char name[64];
   unsigned mode;

   for (mode = 0; mode < MAX_USERS; mode++)
   {
      rarch_setting_t *axis = menu_setting_find_enum((enum msg_hash_enums)
            (MENU_ENUM_LABEL_INPUT_PLAYER_AXIS_THRESHOLD + mode));
      snprintf(name, sizeof(name), "input_player%u_axis_threshold", mode + 1);
      CHECK(axis && axis->type == ST_FLOAT && string_is_equal(axis->name, name)
            && axis->value.target.fraction == &config_get_ptr()->floats.input_player_axis_threshold[mode],
            "each port has its own editable button axis threshold");
      {
         rarch_setting_t *stick = menu_setting_find_enum((enum msg_hash_enums)
               (MENU_ENUM_LABEL_INPUT_PLAYER_ANALOG_DEADZONE + mode));
         rarch_setting_t *trigger = menu_setting_find_enum((enum msg_hash_enums)
               (MENU_ENUM_LABEL_INPUT_PLAYER_ANALOG_TRIGGER_DEADZONE + mode));
         rarch_setting_t *sensitivity = menu_setting_find_enum((enum msg_hash_enums)
               (MENU_ENUM_LABEL_INPUT_PLAYER_ANALOG_SENSITIVITY + mode));
         rarch_setting_t *range = menu_setting_find_enum((enum msg_hash_enums)
               (MENU_ENUM_LABEL_INPUT_PLAYER_TRIGGER_FULL_RANGE + mode));
         CHECK(stick && menu_setting_is_deadzone(stick->enum_idx)
               && stick->value.target.fraction == &config_get_ptr()->floats.input_player_analog_deadzone[mode],
               "each port has a stick deadzone");
         CHECK(trigger && menu_setting_is_deadzone(trigger->enum_idx)
               && trigger->value.target.fraction == &config_get_ptr()->floats.input_player_analog_trigger_deadzone[mode],
               "each port has a trigger deadzone");
         CHECK(sensitivity && sensitivity->type == ST_FLOAT
               && sensitivity->value.target.fraction == &config_get_ptr()->floats.input_player_analog_sensitivity[mode]
               && menu_setting_has_zero_center(sensitivity->enum_idx),
               "each port has a centered sensitivity slider");
         CHECK(range && range->type == ST_BOOL
               && range->value.target.boolean == &config_get_ptr()->bools.input_player_trigger_full_range[mode],
               "each port has a full-range trigger switch");
      }
   }
   CHECK(settings && controls && controls->type == ST_UINT
         && controls->value.target.unsigned_integer == &config_get_ptr()->uints.menu_xmb_controls,
         "Controls must be an editable menu setting bound to the saved config field");
   CHECK(automatic && automatic->type == ST_BOOL
         && automatic->value.target.boolean == &config_get_ptr()->bools.menu_xmb_controls_auto,
         "Auto-Switch Controls must be an editable bool setting");
   CHECK(background && background->type == ST_BOOL
         && background->value.target.boolean == &config_get_ptr()->bools.menu_xmb_submenu_background_icons,
         "submenu background icons have an editable persisted setting");
   CHECK(config_get_ptr()->bools.menu_xmb_submenu_background_icons,
         "PS3 submenu background icons default to enabled");
   if (controls)
   {
      config_get_ptr()->uints.menu_xmb_controls = 0;
      controls->actions->repr(controls, name, sizeof(name));
      CHECK(string_is_equal(name, "Contextual (PS3)"), "contextual mode must have a readable choice");
      config_get_ptr()->uints.menu_xmb_controls = 1;
      controls->actions->repr(controls, name, sizeof(name));
      CHECK(string_is_equal(name, "Auto-hiding Bar"), "bar mode must have a readable choice");
   }
   if (path)
      for (mode = 0; mode < 2; mode++)
      {
         config_file_t *saved;
         unsigned value = 2;
         bool auto_value = false;
         bool background_value = false;
         config_get_ptr()->uints.menu_xmb_controls = mode;
         config_get_ptr()->bools.menu_xmb_controls_auto = mode == 1;
         config_get_ptr()->bools.menu_xmb_submenu_background_icons = mode == 1;
         float threshold = 0;
         config_get_ptr()->floats.input_player_axis_threshold[0] = mode
               ? config_get_ptr()->floats.input_axis_threshold : 0.75f;
         config_get_ptr()->floats.input_player_analog_deadzone[0] = mode ? 0.0f : 0.5f;
         config_get_ptr()->floats.input_player_analog_trigger_deadzone[0] = mode ? 0.0f : 0.25f;
         config_get_ptr()->floats.input_player_analog_response_curve[0] = mode ? 1.0f : 1.5f;
         config_get_ptr()->bools.input_player_trigger_full_range[0] = mode != 0;
         CHECK(config_save_file(path), "save control preference");
         saved = config_file_new_from_path_to_string(path);
         CHECK(saved && (mode
                  ? !config_get_float(saved, "input_player1_axis_threshold", &threshold)
                  : config_get_float(saved, "input_player1_axis_threshold", &threshold)
                     && threshold == 0.75f), "save and clear a port threshold");
         CHECK(saved && (mode
                  ? !config_get_float(saved, "input_player1_analog_deadzone", &threshold)
                  : config_get_float(saved, "input_player1_analog_deadzone", &threshold)
                     && threshold == 0.5f), "save and clear analog_deadzone for port one");
         CHECK(saved && (mode
                  ? !config_get_float(saved, "input_player1_analog_trigger_deadzone", &threshold)
                  : config_get_float(saved, "input_player1_analog_trigger_deadzone", &threshold)
                     && threshold == 0.25f), "save and clear analog_trigger_deadzone for port one");
         CHECK(saved && (mode
                  ? !config_get_float(saved, "input_player1_analog_response_curve", &threshold)
                  : config_get_float(saved, "input_player1_analog_response_curve", &threshold)
                     && threshold == 1.5f), "save and clear a port response curve");
         CHECK(saved && (mode
                  ? !config_get_bool(saved, "input_player1_trigger_full_range", &auto_value)
                  : config_get_bool(saved, "input_player1_trigger_full_range", &auto_value)
                     && !auto_value), "save and clear a port trigger range");
         CHECK(saved && config_get_uint(saved, "xmb_controls", &value) && value == mode,
               "both control preferences must persist to the config file");
         CHECK(saved && config_get_bool(saved, "xmb_controls_auto", &auto_value) && auto_value == (mode == 1),
               "automatic control switching preference must persist");
         CHECK(saved && config_get_bool(saved, "xmb_submenu_background_icons", &background_value)
               && background_value == (mode == 1), "both background icon preferences persist");
         if (saved)
            config_file_free(saved);
      }
   config_get_ptr()->uints.menu_xmb_controls = DEFAULT_XMB_CONTROLS;
   config_get_ptr()->bools.menu_xmb_controls_auto = true;
   config_get_ptr()->bools.menu_xmb_submenu_background_icons = true;
   menu_setting_free(settings);
}

static void xmb_test_actions(xmb_handle_t *xmb, menu_rows_t *list)
{
   xmb_action_bar_t bar;
   static struct menu_row_view entry;
   menu_file_list_cbs_t cbs;
   rarch_setting_t setting;
   video_frame_info_t video;
   struct menu_state *menu_st = menu_state_get_ptr();

   memset(&entry, 0, sizeof(entry));
   memset(&cbs, 0, sizeof(cbs));
   memset(&setting, 0, sizeof(setting));
   cbs.action_info = xmb_test_info;
   cbs.action_start = xmb_test_reset;
   cbs.setting = &setting;
   setting.type = ST_UINT;
   menu_st->selection_ptr = 0;
   list->list[0].actiondata = &cbs;
   CHECK(config_get_ptr()->bools.menu_xmb_controls_auto, "automatic control switching must default to enabled");
   config_get_ptr()->bools.menu_xmb_controls_auto = false;
   CHECK(config_get_ptr()->uints.menu_xmb_controls == DEFAULT_XMB_CONTROLS,
         "config initialization must apply the platform control default");
   config_get_ptr()->uints.menu_xmb_controls = 0;
   xmb->last_dims = VIDEO_SCALE_PACK(320, 240);
   xmb->pointer.type = MENU_POINTER_DISABLED;
   xmb_action_bar_layout(xmb, xmb->last_dims, &bar);
   CHECK(bar.count == 0 && bar.height == 0 && bar.y == 240,
         "contextual mode must leave the entire viewport free, even on compact screens");
   xmb->pointer.type = MENU_POINTER_MOUSE;
   xmb_action_bar_update(xmb, xmb->last_dims);
   xmb_action_bar_layout(xmb, xmb->last_dims, &bar);
   CHECK(bar.count == 0, "pointer input must not create a bar in contextual mode");
   xmb->is_playlist = true;
   list->list[0].type = FILE_TYPE_RPL_ENTRY;
   CHECK(xmb_parse_menu_entry_action(xmb, MENU_ACTION_SEARCH) == MENU_ACTION_SELECT,
         "Triangle must open selected content actions in contextual mode");
   xmb->is_playlist = false;
   list->list[0].type = FILE_TYPE_PLAIN;
   config_get_ptr()->uints.menu_xmb_controls = 1;
   menu_st->current_time_us = 1000000;
   xmb->pointer.type = MENU_POINTER_DISABLED;
   xmb_action_bar_update(xmb, xmb->last_dims);
   xmb_action_bar_layout(xmb, xmb->last_dims, &bar);
   CHECK(bar.count == 4 && bar.actions[2] == MENU_ACTION_INFO,
         "bar mode must expose commands after controller input");
   xmb->is_playlist = true;
   xmb->show_thumbnails = true;
   CHECK(xmb_parse_menu_entry_action(xmb, MENU_ACTION_INFO) == MENU_ACTION_INFO
         && xmb->show_thumbnails, "compact controller Info must open details");
   xmb->is_playlist = false;
   config_get_ptr()->bools.menu_disable_info_button = true;
   xmb_action_bar_layout(xmb, xmb->last_dims, &bar);
   CHECK(bar.count == 3, "disabled Info preference must be respected");
   config_get_ptr()->bools.menu_disable_info_button = false;
   xmb->pointer.type = MENU_POINTER_TOUCHSCREEN;
   xmb_action_bar_layout(xmb, xmb->last_dims, &bar);
   CHECK(bar.count == 4 && bar.actions[3] == MENU_ACTION_START,
         "settings must expose an explicit Reset command");
   memset(&video, 0, sizeof(video));
   video.dims = xmb->last_dims;
   video.menu.font_color_red = video.menu.font_color_green = video.menu.font_color_blue = 255;
   xmb->pointer.pos = VIDEO_POS_PACK(4, bar.y + 4);
   quad_calls = invalid_quads = 0;
   xmb_draw_action_bar(xmb, &video, NULL, disp_get_ptr());
   CHECK(quad_calls == 5 && invalid_quads == 0,
         "legend backdrop and focus frame must use valid packed geometry");
   xmb->drag_mode = XMB_DRAG_NONE;
   xmb_pointer_up(xmb, 160, 150, 0, MENU_INPUT_GESTURE_LONG_PRESS, &cbs, &entry, 0);
   CHECK(info_calls == 1 && reset_calls == 0, "long press must show Info instead of resetting");
   xmb_pointer_down(xmb, 280, bar.y + 2, 0, &cbs, &entry, 0);
   CHECK(xmb->drag_mode == XMB_DRAG_NONE, "toolbar must not start a list drag");
   xmb_pointer_up(xmb, 280, bar.y + 2, 0, MENU_INPUT_GESTURE_TAP, &cbs, &entry, 0);
   CHECK(reset_calls == 1, "explicit Reset must dispatch the existing callback");
   xmb_pointer_down(xmb, 280, bar.y + 2, 0, &cbs, &entry, 0);
   xmb_pointer_up(xmb, 160, 150, 0, MENU_INPUT_GESTURE_TAP, &cbs, &entry, 0);
   CHECK(reset_calls == 1 && info_calls == 1,
         "releasing outside the pressed control must not activate a row");
   menu_st->current_time_us += XMB_ACTION_BAR_TIMEOUT;
   xmb_action_bar_update(xmb, xmb->last_dims);
   xmb_action_bar_layout(xmb, xmb->last_dims, &bar);
   CHECK(bar.count == 0 && bar.height == 0,
         "idle bar must release its drawing and hit-test space");
   xmb_pointer_down(xmb, 280, 238, 0, &cbs, &entry, 0);
   xmb_pointer_up(xmb, 280, 238, 0, MENU_INPUT_GESTURE_TAP, &cbs, &entry, 0);
   CHECK(reset_calls == 1, "first tap must wake hidden controls without activating them");
   xmb_action_bar_layout(xmb, xmb->last_dims, &bar);
   CHECK(bar.count == 4, "touch must wake the bar");
   xmb->pointer.type = MENU_POINTER_MOUSE;
   xmb->pointer.pos = VIDEO_POS_PACK(4, bar.y + 4);
   menu_st->current_time_us += XMB_ACTION_BAR_TIMEOUT - 1;
   xmb_action_bar_update(xmb, xmb->last_dims);
   menu_st->current_time_us += 2;
   xmb_action_bar_layout(xmb, xmb->last_dims, &bar);
   CHECK(bar.count == 4, "stationary mouse hover over the bar must keep it visible");
   xmb->pointer.pos = VIDEO_POS_PACK(160, 100);
   menu_st->current_time_us += XMB_ACTION_BAR_TIMEOUT;
   xmb_action_bar_update(xmb, xmb->last_dims);
   xmb_action_bar_layout(xmb, xmb->last_dims, &bar);
   CHECK(bar.count == 0, "stationary pointer outside the bar must permit hiding");
   xmb->pointer.flags = MENU_INP_PTR_FLG_ACTIVE;
   xmb_action_bar_update(xmb, xmb->last_dims);
   xmb->pointer.flags = 0;
   xmb_action_bar_layout(xmb, xmb->last_dims, &bar);
   CHECK(bar.count == 0, "ordinary mouse motion must not wake hidden controls");
   xmb->pointer.pos = VIDEO_POS_PACK(4, 238);
   xmb->pointer.flags = MENU_INP_PTR_FLG_ACTIVE;
   xmb_action_bar_update(xmb, xmb->last_dims);
   xmb->pointer.flags = 0;
   xmb_action_bar_layout(xmb, xmb->last_dims, &bar);
   CHECK(bar.count == 4, "deliberate bottom-edge mouse motion reveals controls");
   xmb->pointer.pos = VIDEO_POS_PACK(160, 100);
   menu_st->current_time_us += XMB_ACTION_BAR_TIMEOUT - 250000;
   bar_text_alpha = -1;
   xmb_draw_action_bar(xmb, &video, NULL, disp_get_ptr());
   CHECK(fabsf(bar_text_alpha - xmb->alpha * 0.5f) < 0.0001f,
         "bar legends fade during the last half-second of their existing timeout");
   xmb->pointer.type = MENU_POINTER_TOUCHSCREEN;
   xmb->pointer.flags = MENU_INP_PTR_FLG_PRESSED;
   menu_st->current_time_us += XMB_ACTION_BAR_TIMEOUT + 1;
   xmb_action_bar_update(xmb, xmb->last_dims);
   xmb_action_bar_layout(xmb, xmb->last_dims, &bar);
   CHECK(bar.count == 4, "held touch must keep controls visible");
   xmb->pointer.flags = 0;
   menu_st->current_time_us += XMB_ACTION_BAR_TIMEOUT;
   xmb_action_bar_update(xmb, xmb->last_dims);
   xmb_parse_menu_entry_action(xmb, MENU_ACTION_INFO);
   xmb_action_bar_layout(xmb, xmb->last_dims, &bar);
   CHECK(bar.count == 4, "gamepad actions must wake the bar");
   CHECK(xmb_parse_menu_entry_action(xmb, MENU_ACTION_SEARCH) == MENU_ACTION_SEARCH,
         "bar mode must preserve the Search command");
   config_get_ptr()->uints.menu_xmb_controls = 0;
   xmb_action_bar_update(xmb, xmb->last_dims);
   xmb_action_bar_layout(xmb, xmb->last_dims, &bar);
   CHECK(bar.count == 0, "switching to contextual controls must hide the bar immediately");
   config_get_ptr()->uints.menu_xmb_controls = 1;
   xmb_action_bar_update(xmb, xmb->last_dims);
   xmb->show_fullscreen_thumbnails = true;
   xmb_action_bar_layout(xmb, xmb->last_dims, &bar);
   CHECK(bar.count == 0, "artwork viewer must keep its own controls");
   xmb->show_fullscreen_thumbnails = false;
   config_get_ptr()->bools.menu_xmb_controls_auto = true;
   xmb->pointer.type = MENU_POINTER_MOUSE;
   xmb->pointer.flags = MENU_INP_PTR_FLG_ACTIVE;
   xmb_action_bar_update(xmb, xmb->last_dims);
   xmb_action_bar_layout(xmb, xmb->last_dims, &bar);
   CHECK(bar.count == 0, "incidental mouse activity preserves hidden automatic controls");
   xmb->pointer.pos = VIDEO_POS_PACK(4, 238);
   xmb_action_bar_update(xmb, xmb->last_dims);
   xmb_action_bar_layout(xmb, xmb->last_dims, &bar);
   CHECK(bar.count == 4, "bottom-edge mouse intent selects the automatic bar");
   xmb->pointer.flags = 0;
   xmb_parse_menu_entry_action(xmb, MENU_ACTION_INFO);
   xmb_action_bar_update(xmb, xmb->last_dims);
   xmb_action_bar_layout(xmb, xmb->last_dims, &bar);
   CHECK(bar.count == 0, "gamepad input must select contextual controls despite a connected mouse");
   xmb_action_bar_update(xmb, xmb->last_dims);
   CHECK(!xmb_controls_bar(xmb), "stationary mouse must not override gamepad input");
   xmb->pointer.type = MENU_POINTER_TOUCHSCREEN;
   xmb->pointer.flags = MENU_INP_PTR_FLG_PRESSED;
   xmb_action_bar_update(xmb, xmb->last_dims);
   xmb->pointer.flags = 0;
   xmb_pointer_entry_action(xmb, &entry, 0, MENU_ACTION_START);
   CHECK(xmb_controls_bar(xmb), "pointer-dispatched commands must keep touch controls selected");
   xmb_parse_menu_entry_action(xmb, MENU_ACTION_INFO);
   CHECK(!xmb_controls_bar(xmb), "gamepad must switch back after touch");
   config_get_ptr()->bools.menu_xmb_controls_auto = false;
   CHECK(xmb_controls_bar(xmb), "disabling auto-switch must restore the manual choice");
   config_get_ptr()->uints.menu_xmb_controls = 0;
   xmb->pointer.flags = MENU_INP_PTR_FLG_ACTIVE;
   xmb_action_bar_update(xmb, xmb->last_dims);
   CHECK(!xmb_controls_bar(xmb), "manual contextual choice must survive pointer activity");
   xmb->pointer.flags = 0;
   list->list[0].actiondata = NULL;
}

static void xmb_test_sparkle_mesh(void)
{
   xmb_handle_t *owner = (xmb_handle_t*)calloc(1, sizeof(*owner));
   const gfx_display_mesh_t *mesh;
   unsigned i, triangles = 0;
   CHECK(owner != NULL, "allocate ribbon owner");
   if (!owner)
      return;
   CHECK(xmb_background_mesh(owner, XMB_SHADER_PIPELINE_SNOW, 1.0f)
         == gfx_display_mesh_fullscreen()
         && !xmb_background_mesh(owner, XMB_SHADER_PIPELINE_RIBBON, 0.0f)
         && !owner->ribbon_mesh_attempted,
         "snow and invisible ribbons leave the grid unallocated");
   mesh = xmb_background_mesh(owner, XMB_SHADER_PIPELINE_SIMPLE_RIBBON, 0.0f);
   CHECK(mesh == xmb_background_mesh(owner, XMB_SHADER_PIPELINE_RIBBON, 1.0f),
         "switching ribbon programs reuses the same grid");
   CHECK(mesh != NULL, "allocate sparkle mesh");
   if (!mesh)
   {
      free(owner);
      return;
   }
   CHECK(mesh->vertex_count == XMB_RIBBON_VERTICES + 696,
         "sparkles have a fixed geometry budget");
   for (i = XMB_RIBBON_VERTICES; i + 2 < mesh->vertex_count; i++)
   {
      const gfx_display_mesh_vertex_t *a = &mesh->vertices[i];
      const gfx_display_mesh_vertex_t *b = a + 1;
      const gfx_display_mesh_vertex_t *c = a + 2;
      float area = (b->x - a->x) * (c->y - a->y)
            - (b->y - a->y) * (c->x - a->x);
      CHECK(mesh->positions[2 * i] == a->x
            && mesh->positions[2 * i + 1] == a->y,
            "drivers borrow the same sparkle geometry");
      if (fabsf(area) > 0.00001f)
      {
         unsigned id = (unsigned)((a->y - 2.0f) * 0.25f);
         triangles++;
         CHECK(a->y >= 2.0f && id < 48
               && id == (unsigned)((b->y - 2.0f) * 0.25f)
               && id == (unsigned)((c->y - 2.0f) * 0.25f),
               "sparkle triangles never bridge different lights");
      }
   }
   CHECK(triangles == 12 * 8 + 36 * 2,
         "twelve tapered glints and thirty-six soft motes");
   gfx_display_mesh_free(owner->ribbon_mesh);
   free(owner);
}

static void xmb_test_context_icons(xmb_handle_t *xmb)
{
   static gfx_surface_t file_surface, disc_surface, console_surface;
   struct menu_row row = {0};
   menu_rows_t saved_rows = xmb->horizontal_list;
   xmb_node_t db_node;
   video_frame_info_t video;
   xmb_context_row_t disc, file;
   unsigned saved_tab = xmb->tabs[0];
   memset(&db_node, 0, sizeof(db_node));
   memset(&video, 0, sizeof(video));
   memset(&disc, 0, sizeof(disc));
   memset(&file, 0, sizeof(file));
   file_surface.handle = 101;
   disc_surface.handle = 102;
   console_surface.handle = 103;
   xmb->textures.list[XMB_TEXTURE_FILE] = &file_surface;
   db_node.content_icon = &disc_surface;
   db_node.icon = &console_surface;
   row.path = "Sega - Dreamcast.lpl";
   row.userdata = &db_node;
   xmb->horizontal_list.list = &row;
   xmb->horizontal_list.size = 1;
   menu_playlist_index_begin(&xmb->playlist_node_index, 1);
   menu_playlist_index_add(&xmb->playlist_node_index, &xmb->horizontal_list, 0);
   disc.type = file.type = FILE_TYPE_RPL_ENTRY;
   disc.enum_idx = file.enum_idx = MSG_UNKNOWN;
   disc.db_name = "Sega - Dreamcast.lpl";
   file.db_name = "unmapped.lpl";
   xmb->tabs[0] = XMB_SYSTEM_TAB_HISTORY;
   video.menu.playlist_show_history_icons = PLAYLIST_SHOW_HISTORY_ICONS_CONTENT;
   CHECK(xmb_context_row_icon(xmb, &video, &disc, true) == 102
         && xmb_context_row_icon(xmb, &video, &file, false) == 101,
         "context rows preserve distinct History disc and file icons");
   video.menu.playlist_show_history_icons = PLAYLIST_SHOW_HISTORY_ICONS_MAIN;
   CHECK(xmb_context_row_icon(xmb, &video, &disc, false) == 103,
         "context rows honor the console icon preference");
   video.menu.playlist_show_history_icons = PLAYLIST_SHOW_HISTORY_ICONS_DEFAULT;
   CHECK(xmb_context_row_icon(xmb, &video, &disc, true) == 101,
         "default History icons remain generic");
   xmb->tabs[0] = XMB_SYSTEM_TAB_FAVORITES;
   video.menu.playlist_show_history_icons = PLAYLIST_SHOW_HISTORY_ICONS_CONTENT;
   disc_surface.handle = 104;
   CHECK(xmb_context_row_icon(xmb, &video, &disc, true) == 104,
         "Favorites resolve the current surface after graphics recreation");
   menu_playlist_index_free(&xmb->playlist_node_index);
   xmb->horizontal_list = saved_rows;
   CHECK(xmb_context_row_icon(xmb, &video, &disc, true) == 101,
         "retired database nodes are never borrowed by the snapshot");
   xmb->textures.list[XMB_TEXTURE_FILE] = NULL;
   xmb->tabs[0] = saved_tab;
}

static int xmb_test_parent_sublabel(menu_rows_t *list,
      unsigned type, unsigned i, const char *label, const char *path,
      char *s, size_t len)
{
   (void)list;
   (void)type;
   (void)i;
   (void)label;
   (void)path;
   strlcpy(s, "Core: fixture\nRuntime: 05:56:11\nLast Played: 2026-12-18", len);
   return 1;
}

static void xmb_test_options_proportions(void)
{
   static const unsigned sizes[][2] = {{1280,720}, {1920,1080}, {3840,2160}};
   static const int rows[] = {27,40,80};
   static xmb_handle_t handle;
   xmb_context_layout_t layout;
   unsigned i, step;
   handle.use_ps3_layout = true;
   for (i = 0; i < ARRAY_SIZE(sizes); i++)
   for (step = 0; step <= 4; step++)
   {
      handle.font_size = (unsigned)(32.0f * sizes[i][0] / 1920.0f);
      handle.context_progress = step * 0.25f;
      xmb_context_layout(&handle, VIDEO_SCALE_PACK(sizes[i][0],sizes[i][1]), 0, &layout);
      CHECK(layout.width == (int)(sizes[i][0] * 0.3125f)
            && layout.x == (int)sizes[i][0] - (int)(layout.width * handle.context_progress),
            "PS3 Options uses the reference panel width throughout its slide");
      CHECK(layout.row_height == rows[i]
            && fabsf(handle.font_size * layout.font_scale - sizes[i][0] / 80.0f) < 0.3f,
            "PS3 Options matches reference caption size and row spacing at HD and UHD");
   }
   handle.font_size = 32;
   handle.use_ps3_layout = false;
   xmb_context_layout(&handle, VIDEO_SCALE_PACK(1920,1080), 0, &layout);
   CHECK(layout.width == (int)(1920 * 0.36f) && layout.font_scale == 0.9f
         && layout.row_height == (int)(32 * 1.65f), "PSP Options retains its proportions");
   handle.use_ps3_layout = true;
   handle.font_size = 32.0f * 320 / 1920;
   xmb_context_layout(&handle, VIDEO_SCALE_PACK(320,240), 0, &layout);
   CHECK(handle.font_size * layout.font_scale >= 12 && layout.row_height >= 20,
         "forced PS3 on compact screens retains readable captions and bounded touch rows");
}

static void xmb_test_options_item_anchor(void)
{
   static const unsigned sizes[][2] = {{320,240}, {1280,720}, {1920,1080}, {3840,2160}};
   static xmb_handle_t state;
   xmb_context_layout_t layout;
   unsigned size, depth, step, row;
   memset(&state, 0, sizeof(state));
   state.context_count = 1;
   state.context_active = true;
   for (size = 0; size < ARRAY_SIZE(sizes); size++)
   {
      unsigned dims = VIDEO_SCALE_PACK(sizes[size][0],sizes[size][1]);
      state.font_size = MAX(5, (unsigned)(32.0f * sizes[size][0] / 1920));
      state.margins_label_top = state.font_size / 3.0f;
      state.margins_screen_top = sizes[size][1] * 0.25f;
      state.icon_spacing_vertical = sizes[size][1] * 0.06f;
      state.active_item_factor = 3;
      state.use_ps3_layout = true;
      for (depth = 1; depth <= 3; depth++)
      for (step = 0; step <= 4; step++)
      {
         float baseline;
         state.depth = state.context_depth = depth;
         state.context_progress = step * 0.25f;
         xmb_context_layout(&state, dims, 0, &layout);
         baseline = layout.y + (layout.row_height + state.font_size * layout.font_scale) * 0.5f;
         CHECK(fabsf(baseline - (state.margins_screen_top
                  + state.icon_spacing_vertical * state.active_item_factor
                  + state.margins_label_top + layout.row_height)) < 1.01f,
               "PS3 item actions anchor beneath the retained selection across depth, resolution and slide progress");
         CHECK(layout.rows >= 1 && layout.y + layout.rows * layout.row_height
                  <= (int)(sizes[size][1] - sizes[size][1] / 8),
               "anchored Options rows retain footer clearance");
         if (step == 4)
         {
            for (row = 0; row < (unsigned)layout.rows; row++)
               CHECK(xmb_context_hit(&state, dims, 0, 50, layout.x + 1,
                        layout.y + row * layout.row_height + layout.row_height / 2) == row,
                     "pointer targets follow every anchored action row");
            CHECK(xmb_context_hit(&state, dims, 0, 50, layout.x + 1, layout.y - 1) == SIZE_MAX,
                  "the gap above item actions cannot activate a row");
         }
      }
      state.margins_screen_top = sizes[size][1] * 0.95f;
      xmb_context_layout(&state, dims, 0, &layout);
      CHECK(layout.rows >= 1 && layout.y >= 0
            && layout.y + layout.rows * layout.row_height <= (int)sizes[size][1],
            "low custom item anchors remain inside the viewport");
      state.use_ps3_layout = false;
      xmb_context_layout(&state, dims, 0, &layout);
      CHECK(layout.y == (int)sizes[size][1] / 4,
            "PSP Options retains its original action origin");
   }
}

static void xmb_test_options_parent_text_focus(void)
{
   static xmb_handle_t state;
   xmb_context_row_t row[2];
   video_frame_info_t video;
   math_matrix_4x4 matrix;
   unsigned mode, step;
   memset(&state, 0, sizeof(state));
   memset(&row, 0, sizeof(row));
   memset(&video, 0, sizeof(video));
   video.dims = VIDEO_SCALE_PACK(1280, 720);
   state.alpha = 0.8f;
   state.font_size = 24;
   state.icon_size = 64;
   state.icon_spacing_horizontal = 128;
   state.icon_spacing_vertical = 40;
   state.margins_screen_top = 200;
   state.context_active = true;
   state.context_depth = 1;
   state.context_rows = row;
   state.context_count = 1;
   state.active_item_factor = 1;
   row[0].label = row[1].label = "Options parent title";
   row[0].sublabel = row[0].db_name = row[1].sublabel = row[1].db_name = "";
   row[0].type = row[1].type = FILE_TYPE_PLAIN;
   expected_caption = row[0].label;
   for (mode = 0; mode < 6; mode++)
   {
      bool passive = mode % 3 != 0;
      state.use_ps3_layout = mode < 3;
      state.context_selection = mode % 3 == 1 ? 1 : 0;
      state.context_count = mode % 3 == 2 ? 2 : 1;
      row[0].label = mode % 3 == 2 ? "" : expected_caption;
      for (step = 0; step <= 20; step++)
      {
         float progress = (step <= 10 ? step : 20 - step) * 0.1f;
         float expected = state.alpha * (passive ? 0.75f - 0.30f * progress : 1);
         state.context_progress = progress;
         state.context_closing = step > 10;
         if (state.use_ps3_layout)
            expected *= 1.0f - (passive ? 1.0f : 0.55f) * progress;
         caption_draws = 0;
         xmb_draw_context_parent(&state, &video, false, NULL, disp_get_ptr(), &matrix);
         CHECK(expected > 0 ? caption_draws == 1u && caption_borrowed
               && fabsf(caption_alpha - expected) < 0.0001f : caption_draws == 0,
               "Options hides PS3 neighboring captions above and below, restores them on return and preserves PSP");
      }
   }
   expected_caption = NULL;
}

static void xmb_test_category_caption_visibility(void)
{
   static xmb_handle_t state;
   video_frame_info_t video;
   unsigned mode, step;
   memset(&state, 0, sizeof(state));
   memset(&video, 0, sizeof(video));
   video.dims = VIDEO_SCALE_PACK(1280, 720);
   state.alpha = 1;
   state.show_horizontal_list = true;
   state.font_size = 24;
   state.icon_size = 100;
   state.icon_spacing_horizontal = 200;
   expected_caption = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SETTINGS_TAB);
   for (mode = 0; mode < 6; mode++)
   {
      state.use_ps3_layout = mode != 5;
      state.tabs[0] = mode == 4 ? XMB_SYSTEM_TAB_MAIN : XMB_SYSTEM_TAB_SETTINGS;
      state.context_active = mode == 1 || mode == 5;
      state.context_closing = mode == 2;
      for (step = 0; step <= 20; step++)
      {
         float progress = (step <= 10 ? step : 20 - step) * 0.1f;
         float expected = mode < 3 ? 0.8f * (1.0f - progress) : 0.8f;
         state.depth = step <= 10 ? 2 : 1;
         state.context_progress = progress;
         state.x = mode == 1 || mode == 2 ? 0 : -220 * progress;
         if (mode == 3)
         {
            state.context_active = true;
            state.x = -220;
            expected = 0;
         }
         caption_draws = 0;
         xmb_draw_category_caption(&state, &video, false, 0, 200, 80, 0.8f);
         CHECK(expected > 0 ? caption_draws == 1u
               && fabsf(caption_alpha - expected) < 0.0001f : caption_draws == 0,
               "category captions follow PS3 submenu and Options transitions, including reversal");
      }
   }
   expected_caption = NULL;
}

static void xmb_test_context(xmb_handle_t *xmb)
{
   static playlist_config_t playlist_config;
   static char long_title[MENU_LABEL_MAX_LENGTH * 6];
   struct playlist_entry playlist_entry;
   struct menu_state *menu_st = menu_state_get_ptr();
   const menu_ctx_driver_t *saved_driver = menu_st->driver_ctx;
   menu_ctx_driver_t driver;
   menu_rows_t source;
   menu_rows_t *stack = MENU_LIST_GET(menu_st->entries.list, 0);
   video_frame_info_t video;
   xmb_context_layout_t layout;
   math_matrix_4x4 matrix;
   unsigned i;
   memset(&source, 0, sizeof(source));
   memset(&driver, 0, sizeof(driver));
   memset(&video, 0, sizeof(video));
   video.dims = VIDEO_SCALE_PACK(1280, 720);
   xmb->last_dims = video.dims;
   xmb->depth = 1;
   xmb->alpha = 1;
   xmb->alpha_list = 1;
   xmb->show_horizontal_list = true;
   xmb->font_size = 20;
   xmb->icon_size = 64;
   xmb->icon_spacing_horizontal = 128;
   xmb->icon_spacing_vertical = 32;
   xmb->active_item_factor = 1;
   xmb->categories_selection_ptr = 0;
   xmb->categories_active_idx = 0;
   expected_caption = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MAIN_MENU);
   CHECK(xmb_category_label(xmb) == expected_caption,
         "category caption borrows the localized system name");
   caption_draws = 0;
   xmb_draw_category_caption(xmb, &video, false, 1, 200, 80, 1);
   CHECK(caption_draws == 0, "passive categories have no caption");
   xmb_draw_category_caption(xmb, &video, false, 0, 200, 80, 1);
   CHECK(caption_draws == 1u && caption_borrowed && caption_x >= 8 && caption_y > 80 && caption_y < 120,
         "active caption is centered below its icon without copying fitting text");
   expected_caption = "A very long localized category with UTF-8 \xe6\x97\xa5\xe6\x9c\xac";
   caption_field = 0;
   video.menu.flags |= VIDEO_MENU_FLAG_TICKER_SMOOTH;
   xmb_draw_fitted_label(xmb, &video, false, expected_caption, 8, 120, 80, 1, 1, true, true, NULL);
   CHECK(caption_field == 80, "long category names use pixel-bounded text fitting");
   video.menu.flags &= ~VIDEO_MENU_FLAG_TICKER_SMOOTH;
   xmb->font_glyph_width = 10;
   caption_field = caption_characters = 0;
   xmb_draw_fitted_label(xmb, &video, false, expected_caption, 8, 120, 80, 1, 1, true, true, NULL);
   CHECK(caption_field == 0 && caption_characters == 8,
         "fitted labels honor character scrolling when smooth ticker is disabled");
   caption_characters = 0;
   xmb_draw_fitted_label(xmb, &video, false, expected_caption, 8, 120, 80, 2, 1, true, true, NULL);
   CHECK(caption_characters == 4,
         "character fitting accounts for the drawn font scale");
   {
      static const unsigned sizes[][2] = {{320,240},{480,272},{640,480},{1920,1080}};
      float saved_size = xmb->font_size;
      for (i = 0; i < ARRAY_SIZE(sizes); i++)
      {
         xmb->font_size = 32 * sizes[i][0] / 1920.0f;
         xmb_context_layout(xmb, VIDEO_SCALE_PACK(sizes[i][0], sizes[i][1]), 0, &layout);
         CHECK(xmb->font_size * layout.font_scale >= 11.99f
               && xmb->font_size * layout.font_scale < layout.row_height,
               "compact options keep readable text within their touch rows");
      }
      xmb->font_size = saved_size;
   }
   expected_caption = NULL;
   memset(&playlist_entry, 0, sizeof(playlist_entry));
   playlist_config.capacity = 100;
   CHECK(playlist_init_cached(&playlist_config), "initialize context playlist fixture");
   playlist_entry.path = "parent-content";
   playlist_entry.core_path = "DETECT";
   playlist_entry.core_name = "DETECT";
   for (i = 0; i < 100; i++)
   {
      /* Playlist pushes prepend; leave a distinct database at index 47. */
      playlist_entry.db_name = i == 99 - 47 ? "Sega - Dreamcast.lpl" : "unmapped.lpl";
      CHECK(playlist_push_unchecked(playlist_get_cached(), &playlist_entry),
            "append context playlist fixture entry");
      menu_rows_append(&source, "parent-title", "", FILE_TYPE_RPL_ENTRY, 0, i);
   }
   {
      xmb_node_t *a = xmb_alloc_node();
      xmb_node_t *b = xmb_alloc_node();
      gfx_thumbnail_t *first = a ? xmb_node_icons_get(a) : NULL;
      gfx_thumbnail_t *second = b ? xmb_node_icons_get(b) : NULL;
      settings_t *cfg = config_get_ptr();
      unsigned mode = cfg->uints.menu_icon_thumbnails;
      float delay = gfx_thumb_get_ptr()->stream_delay;
      bool is_playlist = xmb->is_playlist;
      gfx_thumbnail_path_data_t *paths = xmb->icon_paths;
      CHECK(first && second && first != second, "icons own distinct asynchronous targets");
      if (first && second)
      {
         xmb->is_playlist = true;
         cfg->uints.menu_icon_thumbnails = 0;
         gfx_thumbnail_set_stream_delay(2);
         xmb_request_icon(xmb, &source.list[47], playlist_get_cached(), 47, first, 1, cfg);
         CHECK(first->status == GFX_THUMBNAIL_STATUS_UNKNOWN && first->delay_timer == 1
               && xmb->icon_paths == paths, "scroll delay precedes icon path resolution");
         xmb_request_icon(xmb, &source.list[47], playlist_get_cached(), 47, first, 2, cfg);
         paths = xmb->icon_paths;
         CHECK(paths && string_is_equal(paths->content_db_name, "Sega - Dreamcast")
               && first->status == GFX_THUMBNAIL_STATUS_MISSING, "resolve first icon at dispatch");
         if (paths)
            strlcpy(paths->icon_path, "stale", sizeof(paths->icon_path));
         xmb_request_icon(xmb, &source.list[46], playlist_get_cached(), 46, second, 3, cfg);
         CHECK(paths && paths == xmb->icon_paths && !*paths->icon_path
               && !paths->playlist_use_filename
               && string_is_equal(paths->content_db_name, "unmapped")
               && first->status == GFX_THUMBNAIL_STATUS_MISSING,
               "reuse resolver without sharing icon state");
         gfx_thumbnail_set_stream_delay(delay);
         cfg->uints.menu_icon_thumbnails = mode;
         xmb->is_playlist = is_playlist;
      }
      xmb_free_node(a);
      xmb_free_node(b);
   }
   source.list[47].actiondata = calloc(1, sizeof(menu_file_list_cbs_t));
   CHECK(source.list[47].actiondata != NULL, "allocate selected sublabel callback");
   ((menu_file_list_cbs_t*)source.list[47].actiondata)->action_sublabel = xmb_test_parent_sublabel;
   memset(long_title, 'X', sizeof(long_title) - 1);
   long_title[sizeof(long_title) - 1] = '\0';
   free(source.list[46].path);
   source.list[46].path = strdup(long_title);
   source.list[46].actiondata = calloc(1, sizeof(menu_file_list_cbs_t));
   CHECK(source.list[46].actiondata != NULL, "allocate neighboring caption callback");
   ((menu_file_list_cbs_t*)source.list[46].actiondata)->action_get_value = xmb_test_value;
   source.list[45].type = FILE_TYPE_PLAIN;
   source.list[45].actiondata = calloc(1, sizeof(menu_file_list_cbs_t));
   CHECK(source.list[45].actiondata != NULL, "allocate represented caption callback");
   ((menu_file_list_cbs_t*)source.list[45].actiondata)->action_get_value = xmb_test_value;
   value_requests = 0;
   strlcpy(xmb->title_name, "parent-wallpaper", sizeof(xmb->title_name));
   CHECK(xmb_context_capture(xmb, &source, 47), "capture visible context parent");
   CHECK(value_requests == 1, "playlist snapshots skip redundant copies while other rows keep path representation");
   CHECK(xmb->context_count <= 32 && xmb->context_selection < xmb->context_count,
         "parent snapshot is bounded and retains the selected row");
   menu_rows_deinitialize(&source);
   playlist_free_cached();
   CHECK(xmb->context_title == (char*)(xmb->context_rows + xmb->context_count)
         && string_is_equal(xmb->context_title, "parent-wallpaper"),
         "packed parent title survives growth and source destruction");
   CHECK(xmb->context_selection > 0
         && string_is_equal(xmb->context_rows[xmb->context_selection - 1].label, long_title),
         "snapshot owns the complete long playlist caption after source destruction");
   CHECK(string_is_equal(xmb->context_rows[xmb->context_selection].db_name,
            "Sega - Dreamcast.lpl"),
         "parent snapshot owns database identifiers after the playlist is freed");
   CHECK(string_is_equal(xmb->context_rows[xmb->context_selection].label, "parent-title"),
         "parent snapshot owns labels after the source list is destroyed");
   CHECK(strstr(xmb->context_rows[xmb->context_selection].sublabel, "Runtime: 05:56:11")
         && strstr(xmb->context_rows[xmb->context_selection].sublabel, "Last Played:"),
         "snapshot owns the full selected sublabel after source destruction");
   menu_rows_append(stack, "", MENU_ENUM_LABEL_MAIN_MENU_STR, MENU_SETTINGS, 0, 0);
   menu_rows_append(stack, "", MENU_ENUM_LABEL_DEFERRED_RPL_ENTRY_ACTIONS_STR, 0, 47, 0);
   xmb_context_sync(xmb, MENU_ENUM_LABEL_DEFERRED_RPL_ENTRY_ACTIONS_STR, 2);
   CHECK(xmb->context_active && xmb->x == 0, "options preserve the category cross position");
   expected_caption = xmb->context_rows[xmb->context_selection].label;
   xmb->depth = 2;
   xmb_draw_context_parent(xmb, &video, false, NULL, disp_get_ptr(), &matrix);
   CHECK(caption_x == xmb->x + xmb->margins_screen_left + xmb->icon_spacing_horizontal
         + xmb->margins_label_left - xmb->icon_size
         - xmb_context_offset(xmb, video.dims),
         "the parent snapshot respects disabled entry icons");
   expected_caption = NULL;
   xmb->font2_glyph_width = 8;
   xmb->margins_label_top = 4;
   xmb->under_item_offset = 4;
   video.menu.flags |= VIDEO_MENU_FLAG_SHOW_SUBLABELS;
   sublabel_draws = 0;
   xmb_draw_context_parent(xmb, &video, false, NULL, disp_get_ptr(), &matrix);
   CHECK(sublabel_draws == 1 && sublabel_y > xmb->margins_screen_top,
         "context parent renders its selected sublabel with the normal line ticker");
   {
      float start_x, start_y, start_sub_x, start_sub_y;
      xmb_context_layout_t closed, moving, opened;
      xmb->context_progress = 0;
      xmb_context_layout(xmb, video.dims, 0, &closed);
      xmb_draw_context_parent(xmb, &video, false, NULL, disp_get_ptr(), &matrix);
      start_x = parent_x;
      start_y = parent_y;
      start_sub_x = sublabel_x;
      start_sub_y = sublabel_y;
      xmb->context_progress = 0.5f;
      xmb_context_layout(xmb, video.dims, 0, &moving);
      xmb_draw_context_parent(xmb, &video, false, NULL, disp_get_ptr(), &matrix);
      CHECK(parent_x < start_x && parent_y == start_y && parent_alpha == 1,
            "panel motion translates the selected title without vertical or alpha jumps");
      CHECK(fabsf((start_x - parent_x) - (start_sub_x - sublabel_x)) < 0.1f
            && sublabel_y == start_sub_y,
            "selected title and multiline sublabel share the same translation");
      xmb->categories_x_pos = 32;
      xmb_draw_context_parent(xmb, &video, false, NULL, disp_get_ptr(), &matrix);
      CHECK(fabsf(parent_x - (start_x - xmb_context_offset(xmb, video.dims) + 32)) < 0.1f
            && fabsf(sublabel_x - parent_x) < 0.1f,
            "options title and metadata follow the live category scroll position");
      xmb->categories_x_pos = 0;
      xmb->context_progress = 1;
      xmb_context_layout(xmb, video.dims, 0, &opened);
      CHECK(closed.x > moving.x && moving.x > opened.x
            && moving.row_height == opened.row_height && moving.width == opened.width,
            "panel slides in with fixed option spacing and width");
      CHECK(xmb_context_hit(xmb, video.dims, 0, 8, opened.x - 1, opened.y) == SIZE_MAX,
            "parent area stays outside the option hit targets");
      sublabel_draws = 1;
   }
   video.menu.flags &= ~VIDEO_MENU_FLAG_SHOW_SUBLABELS;
   xmb_draw_context_parent(xmb, &video, false, NULL, disp_get_ptr(), &matrix);
   CHECK(sublabel_draws == 1, "disabled sublabels remain hidden behind the panel");
   video.menu.flags |= VIDEO_MENU_FLAG_SHOW_SUBLABELS;
   video.dims = VIDEO_SCALE_PACK(320, 240);
   xmb_draw_context_parent(xmb, &video, false, NULL, disp_get_ptr(), &matrix);
   CHECK(sublabel_draws == 1, "compact context layouts preserve normal sublabel suppression");
   video.dims = VIDEO_SCALE_PACK(1280, 720);
   CHECK(xmb_parse_menu_entry_action(xmb, MENU_ACTION_SEARCH) == MENU_ACTION_CANCEL
         && xmb_parse_menu_entry_action(xmb, MENU_ACTION_LEFT) == MENU_ACTION_CANCEL,
         "Triangle and Left dismiss the contextual panel");
   config_get_ptr()->bools.input_menu_singleclick_playlists = true;
   xmb->alpha_list = 0.5f;
   CHECK(xmb_parse_menu_entry_action(xmb, MENU_ACTION_CANCEL) == MENU_ACTION_CANCEL,
         "Cancel closes the panel even while single-click playlist text is fading");
   config_get_ptr()->bools.input_menu_singleclick_playlists = false;
   xmb->alpha_list = 1.0f;
   CHECK(xmb_parse_menu_entry_action(xmb, MENU_ACTION_RIGHT) == MENU_ACTION_NOOP,
         "Right cannot switch categories behind the panel");
   {
      bool ps3 = xmb->use_ps3_layout;
      xmb->use_ps3_layout = true;
      xmb->context_first = 2;
      menu_rows_append(stack, "", MENU_ENUM_LABEL_DEFERRED_PLAYLIST_VIEW_SORT_STR, 0, 0, 0);
      xmb_context_sync(xmb, MENU_ENUM_LABEL_DEFERRED_PLAYLIST_VIEW_SORT_STR, 3);
      CHECK(xmb->context_active && xmb->context_choice,
            "Sort By choices retain the PS3 Options panel and parent snapshot");
      xmb_context_layout(xmb, video.dims, 1, &layout);
      CHECK(layout.first == 0, "view choices show All instead of inheriting Options scroll");
      CHECK(layout.y == 180 && !layout.general_rows,
            "view choices occupy the panel's upper group");
      CHECK(xmb_context_dismiss(xmb) == MENU_ACTION_CANCEL
            && !xmb->context_closing && xmb->context_progress == 1,
            "Back from a view choice keeps the Options panel open");
      menu_rows_pop(stack, NULL);
      xmb_context_sync(xmb, MENU_ENUM_LABEL_DEFERRED_RPL_ENTRY_ACTIONS_STR, 2);
      CHECK(xmb->context_active && !xmb->context_choice,
            "Back restores the game Options group");
      menu_rows_append(stack, "", MENU_ENUM_LABEL_DEFERRED_PLAYLIST_VIEW_EDIT_STR, 0, 0, 0);
      xmb_context_sync(xmb, MENU_ENUM_LABEL_DEFERRED_PLAYLIST_VIEW_EDIT_STR, 3);
      CHECK(xmb->context_active && xmb->context_choice && xmb->context_edit,
            "Edit Layout preserves the playlist behind the choices");
      xmb_context_layout(xmb, video.dims, 1, &layout);
      CHECK(xmb_context_hit(xmb, video.dims, 1, XMB_PLAYLIST_LAYOUT_LAST,
               layout.x + 1, layout.y + layout.row_height + 1) == 1,
            "Edit Layout hit testing follows the heading");
      menu_rows_pop(stack, NULL);
      xmb_context_sync(xmb, MENU_ENUM_LABEL_DEFERRED_RPL_ENTRY_ACTIONS_STR, 2);
      xmb->use_ps3_layout = ps3;
   }
   menu_rows_append(stack, "", "chooser", 0, 3, 0);
   xmb_context_sync(xmb, "chooser", 3);
   CHECK(!xmb->context_active && xmb->context_rows,
         "nested action screens retain their parent snapshot");
   menu_rows_pop(stack, NULL);
   xmb_context_sync(xmb, MENU_ENUM_LABEL_DEFERRED_RPL_ENTRY_ACTIONS_STR, 2);
   strlcpy(xmb->title_name, "chooser", sizeof(xmb->title_name));
   xmb_set_title(xmb);
   CHECK(string_is_equal(xmb->context_rows[xmb->context_selection].db_name,
            "Sega - Dreamcast.lpl"),
         "nested options preserve the selected row icon identity");
   sublabel_draws = 0;
   xmb_draw_context_parent(xmb, &video, false, NULL, disp_get_ptr(), &matrix);
   CHECK(sublabel_draws == 1, "returning from nested options retains the selected sublabel");
   CHECK(xmb->context_active && string_is_equal(xmb->title_name, "parent-wallpaper"),
         "returning from a nested action restores the panel and parent wallpaper key");
   xmb_context_layout(xmb, VIDEO_SCALE_PACK(320, 240), 14, &layout);
   CHECK(layout.width > 0 && layout.rows > 0 && layout.x > 0,
         "compact panel geometry remains bounded");
   CHECK(xmb_context_hit(xmb, VIDEO_SCALE_PACK(320, 240), 14, 30,
            layout.x + 1, layout.y + 1) == layout.first,
         "panel hit testing follows the scrolled action list");
   CHECK(xmb_context_hit(xmb, VIDEO_SCALE_PACK(320, 240), 14, 30,
            layout.x - 1, layout.y + 1) == SIZE_MAX,
         "background taps cannot activate an option");
   CHECK(xmb_context_hit(xmb, VIDEO_SCALE_PACK(320, 240), 14, 2,
            layout.x + 1, layout.y + 1) == SIZE_MAX,
         "a shortened options list cannot be indexed out of range");
   menu_st->driver_ctx = &driver;
   menu_st->selection_ptr = 2;
   menu_entries_pop_stack(&menu_st->selection_ptr, 0, false);
   CHECK(menu_st->selection_ptr == 47, "the shared menu stack restores the parent selection");
   xmb_context_sync(xmb, MENU_ENUM_LABEL_MAIN_MENU_STR, 1);
   CHECK(!xmb->context_active && !xmb->context_rows && !xmb->context_title,
         "dismissing the panel retires all parent snapshot ownership");
   menu_rows_pop(stack, NULL);
   menu_st->selection_ptr = 0;
   menu_rows_append(&source, "pending-parent", "", FILE_TYPE_RPL_ENTRY, 0, 0);
   xmb->depth = 1;
   CHECK(xmb_context_capture(xmb, &source, 0), "capture pending context action");
   menu_rows_append(stack, "", MENU_ENUM_LABEL_MAIN_MENU_STR, MENU_SETTINGS, 0, 0);
   menu_rows_append(stack, "", MENU_ENUM_LABEL_DEFERRED_RPL_ENTRY_ACTIONS_STR, 0, 0, 0);
   xmb->allow_horizontal_animation = true;
   config_get_ptr()->bools.menu_horizontal_animation = true;
   xmb_context_sync(xmb, MENU_ENUM_LABEL_DEFERRED_RPL_ENTRY_ACTIONS_STR, 2);
   CHECK(xmb->context_active && xmb->context_progress == 0, "enabled context animation starts at the parent anchor");
   gfx_animation_update(1000000, false, 1, video.dims);
   gfx_animation_update(1080000, false, 1, video.dims);
   CHECK(xmb->context_progress > 0 && xmb->context_progress < 1,
         "context animation advances using the existing frame animation clock");
   xmb_context_clear(xmb);
   gfx_animation_update(2000000, false, 1, video.dims);
   CHECK(xmb->context_progress == 0, "retired context state has no surviving animation writer");
   menu_rows_pop(stack, NULL);
   menu_rows_pop(stack, NULL);
   xmb->allow_horizontal_animation = false;
   CHECK(xmb_context_capture(xmb, &source, 0), "recapture pending action after animation cancellation");
   MENU_ENTRY_INITIALIZE(xmb->render_entry);
   xmb_menu_entry_action(xmb, &xmb->render_entry, 0, MENU_ACTION_NOOP);
   CHECK(!xmb->context_rows, "an action that opens no menu retires its pending snapshot");
   menu_rows_deinitialize(&source);
   menu_st->driver_ctx = saved_driver;
   menu_st->selection_ptr = 0;
   xmb->depth = 1;
}


static void xmb_test_selection_motion(void)
{
   static xmb_node_t nodes[2];
   xmb_handle_t *xmb = (xmb_handle_t*)calloc(1, sizeof(*xmb));
   struct menu_state *menu = menu_state_get_ptr();
   menu_rows_t *saved = menu->entries.list->selection_buf[0];
   menu_rows_t list = {0};
   size_t saved_selection = menu->selection_ptr;
   unsigned saved_mode = config_get_ptr()->uints.menu_xmb_animation_move_up_down;
   unsigned dims = VIDEO_SCALE_PACK(1280,720);
   retro_time_t now = MAX((retro_time_t)1000000, anim_get_ptr()->cur_time);
   gfx_animation_ctx_entry_t entry = {0};
   uintptr_t tag = (uintptr_t)&list;
   float origin, previous;
   CHECK(xmb != NULL, "allocate isolated selection motion fixture");
   if (!xmb)
      return;
   memset(nodes, 0, sizeof(nodes));
   menu_rows_append(&list, "first", "", FILE_TYPE_PLAIN, 0, 0);
   menu_rows_append(&list, "second", "", FILE_TYPE_PLAIN, 0, 1);
   list.list[0].userdata = &nodes[0];
   list.list[1].userdata = &nodes[1];
   menu->entries.list->selection_buf[0] = &list;
   xmb->last_dims = dims;
   xmb->depth = 1;
   xmb->icon_size = 64;
   xmb->margins_screen_top = 100;
   xmb->icon_spacing_vertical = 40;
   xmb->active_item_factor = 1;
   xmb->under_item_offset = 3;
   xmb->above_subitem_offset = -1;
   {
      unsigned first, last;
      xmb_calculate_visible_range(xmb, 700, 40, 10, &first, &last);
      CHECK(first == 7 && last == 22, "visible range includes the bottom boundary");
      xmb_calculate_visible_range(xmb, 0, 40, 10, &first, NULL);
      xmb_calculate_visible_range(xmb, 699, 40, 10, NULL, &last);
      CHECK(first == 7 && last == 21, "independent cache and swipe bounds");
      xmb_calculate_visible_range(xmb, 200, 40, 10, NULL, &last);
      CHECK(last == 39, "keep list end when the next row is clipped");
   }
   xmb->items_active_zoom = xmb->items_active_alpha = 1;
   xmb->items_passive_zoom = xmb->items_passive_alpha = 0.5f;
   xmb->skip_thumbnail_reset = true;
   config_get_ptr()->uints.menu_xmb_animation_move_up_down = 0;
   gfx_animation_update(now, false, 1, dims);
   menu->selection_ptr = 0;
   xmb_selection_pointer_changed(xmb, false);
   origin = nodes[0].y;
   menu->selection_ptr = 1;
   xmb_selection_pointer_changed(xmb, true);
   menu->selection_ptr = 0;
   xmb_selection_pointer_changed(xmb, true);
   gfx_animation_update(now += 50000, false, 1, dims);
   CHECK(nodes[0].y == origin && nodes[0].zoom == 1 && nodes[0].alpha == 1,
         "an immediate selection reversal cannot drift toward the abandoned row");
   menu->selection_ptr = 1;
   xmb_selection_pointer_changed(xmb, true);
   gfx_animation_update(now += 50000, false, 1, dims);
   previous = nodes[0].y;
   CHECK(previous < origin, "selection motion advances before retargeting");
   menu->selection_ptr = 0;
   xmb_selection_pointer_changed(xmb, true);
   CHECK(nodes[0].y == previous, "retargeting preserves the interpolated position");
   gfx_animation_update(now += 30000, false, 1, dims);
   CHECK(nodes[0].y > previous && nodes[0].y < origin,
         "a rapid reversal glides back toward the selected anchor");
   config_get_ptr()->uints.menu_xmb_animation_move_up_down = 2;
   xmb_selection_pointer_changed(xmb, true);
   gfx_animation_update(now += 50000, false, 1, dims);
   CHECK(nodes[0].y == origin && nodes[0].zoom == 1 && nodes[0].alpha == 1,
         "disabled selection motion cannot be overwritten by an older tween");
   config_get_ptr()->uints.menu_xmb_animation_move_up_down = 0;
   nodes[0].x = 64;
   entry.duration = XMB_DELAY;
   entry.subject = &nodes[0].x;
   entry.tag = tag;
   entry.easing_enum = EASING_OUT_QUAD;
   gfx_animation_push(&entry);
   menu->selection_ptr = 1;
   xmb_selection_pointer_changed(xmb, true);
   CHECK(nodes[0].x == 64, "selection retargeting preserves an incoming slide position");
   gfx_animation_update(now += 50000, false, 1, dims);
   CHECK(nodes[0].x > 0 && nodes[0].x < 64,
         "an incoming list slide continues after selection retargeting");
   gfx_animation_update(now += 1000000, false, 1, dims);
   CHECK(nodes[0].x == 0 && nodes[1].y == xmb_item_y(xmb, 1, 1),
         "retargeted list and selection settle at their final anchors");
   /* A long jump must settle offscreen rows even on a sparse list.
    * Reversing immediately starts from those settled positions. */
   {
      xmb_node_t far_node = {0};
      unsigned i;
      for (i = 2; i <= 256; i++)
         menu_rows_append(&list, "row", "", FILE_TYPE_PLAIN, 0, i);
      if (list.size == 257)
      {
         list.list[256].userdata = &far_node;
         menu->selection_ptr = 128;
         xmb_selection_pointer_changed(xmb, true);
         CHECK(nodes[1].y == xmb_item_y(xmb, 1, 128)
               && nodes[1].zoom == xmb->items_passive_zoom
               && far_node.y == xmb_item_y(xmb, 256, 128)
               && far_node.alpha == xmb->items_passive_alpha,
               "a long jump settles both sides of the animation window");
         menu->selection_ptr = 1;
         xmb_selection_pointer_changed(xmb, true);
         CHECK(nodes[1].y == xmb_item_y(xmb, 1, 128)
               && far_node.y == xmb_item_y(xmb, 256, 1),
               "reversal starts at the settled position and updates distant rows");
         list.list[256].userdata = NULL;
      }
   }
   gfx_animation_kill_by_tag(&tag);
   list.list[0].userdata = list.list[1].userdata = NULL;
   menu_rows_deinitialize(&list);
   menu->entries.list->selection_buf[0] = saved;
   menu->selection_ptr = saved_selection;
   config_get_ptr()->uints.menu_xmb_animation_move_up_down = saved_mode;
   free(xmb);
}

static void xmb_test_playlist_artwork_inset(void)
{
   static gfx_thumbnail_path_data_t paths;
   xmb_handle_t *xmb = (xmb_handle_t*)calloc(1, sizeof(*xmb));
   if (!xmb)
      return;
   CHECK(!xmb_thumbnail_visible(GFX_THUMBNAIL_STATUS_MISSING, GFX_THUMBNAIL_STATUS_AVAILABLE)
         && !xmb_thumbnail_visible(GFX_THUMBNAIL_STATUS_UNKNOWN, GFX_THUMBNAIL_STATUS_MISSING),
         "missing artwork frees the right side for playlist text");
   CHECK(xmb_thumbnail_visible(GFX_THUMBNAIL_STATUS_AVAILABLE, GFX_THUMBNAIL_STATUS_UNKNOWN)
         && xmb_thumbnail_visible(GFX_THUMBNAIL_STATUS_PENDING, GFX_THUMBNAIL_STATUS_AVAILABLE),
         "visible or transitioning artwork reserves its column");
   paths.playlist_right_mode = paths.playlist_left_mode = PLAYLIST_THUMBNAIL_MODE_BOXARTS;
   xmb->is_playlist = xmb->use_ps3_layout = xmb->show_thumbnails = true;
   xmb->icon_size = 64;
   xmb->icon_spacing_horizontal = 160;
   xmb->thumbnails.right.status = GFX_THUMBNAIL_STATUS_AVAILABLE;
   CHECK(xmb_playlist_artwork_inset(xmb, &paths, 1280, 100, false) == 0,
         "unavailable panels reserve no space for stale artwork");
   xmb->fullscreen_thumbnails_available = true;
   CHECK(xmb_playlist_artwork_inset(xmb, &paths, 1280, 100, false) == 512
         && xmb_playlist_artwork_inset(xmb, &paths, 1280, 50, false) == 396,
         "playlist text follows the scaled panel and keeps its gutter");
   xmb->thumbnails.right.status = GFX_THUMBNAIL_STATUS_MISSING;
   xmb->thumbnails.left.status = GFX_THUMBNAIL_STATUS_AVAILABLE;
   CHECK(xmb_playlist_artwork_inset(xmb, &paths, 1280, 100, false) == 0
         && xmb_playlist_artwork_inset(xmb, &paths, 1280, 100, true) == 512,
         "only a stacked left image occupies the right side");
   free(xmb);
}

static void xmb_test_same_depth_refresh(void)
{
   static xmb_node_t nodes[1800];
   static const unsigned counts[] = {2, 11, 113, 320, 1800};
   xmb_handle_t *xmb = (xmb_handle_t*)calloc(1, sizeof(*xmb));
   struct menu_state *menu = menu_state_get_ptr();
   menu_rows_t *saved = menu->entries.list->selection_buf[0];
   size_t saved_selection = menu->selection_ptr;
   unsigned count, mode, i;
   settings_t *settings = config_get_ptr();
   bool saved_animation = settings->bools.menu_horizontal_animation;
   unsigned saved_remember = settings->uints.menu_remember_selection;
   if (!xmb)
      return;
   xmb->depth = xmb->old_depth = (int)MENU_LIST_GET(menu->entries.list, 0)->size;
   xmb->last_dims = VIDEO_SCALE_PACK(1280,720);
   xmb->icon_size = 64;
   xmb->margins_screen_top = 100;
   xmb->icon_spacing_vertical = 40;
   xmb->active_item_factor = 1;
   xmb->under_item_offset = 3;
   xmb->above_subitem_offset = -1;
   xmb->items_active_zoom = xmb->items_active_alpha = 1;
   xmb->items_passive_zoom = xmb->items_passive_alpha = 0.5f;
   /* Load Core sorts the cores and then prepends Categories or Back.
    * Both the new row and the original first core start at slot zero. */
   for (mode = 0; mode < 2; mode++)
   {
      menu_rows_t list = {0};
      menu->entries.list->selection_buf[0] = &list;
      menu->selection_ptr = 0;
      menu_rows_append(&list, "2048", "", FILE_TYPE_CORE, 0, 0);
      list.list[0].userdata = &nodes[0];
      menu_rows_insert(&list, mode ? "Back" : "Categories", "",
            mode ? FILE_TYPE_CORE_BACK : FILE_TYPE_CORE_VIEW, 0, 0, 0);
      list.list[0].userdata = &nodes[1];
      nodes[0].y = nodes[1].y = xmb_item_y(xmb, 0, 0);
      nodes[0].zoom = nodes[1].zoom = xmb->items_active_zoom;
      xmb_list_open(xmb, 0, false, false);
      CHECK(nodes[1].y == xmb_item_y(xmb, 0, 0)
            && nodes[0].y == xmb_item_y(xmb, 1, 0)
            && nodes[0].zoom == xmb->items_passive_zoom,
            "returning from the core grid separates navigation and the first core");
      list.list[0].userdata = list.list[1].userdata = NULL;
      menu_rows_deinitialize(&list);
   }
   xmb->is_playlist = true;
   xmb->skip_thumbnail_reset = true;
   for (count = 0; count < ARRAY_SIZE(counts); count++)
   {
      menu_rows_t list = {0};
      menu->entries.list->selection_buf[0] = &list;
      menu->selection_ptr = 0;
      memset(nodes, 0, sizeof(nodes));
      for (i = 0; i < counts[count]; i++)
      {
         char title[32];
         snprintf(title, sizeof(title), "Game %04u", i);
         menu_rows_append(&list, title, "", FILE_TYPE_RPL_ENTRY, 0, i);
         list.list[i].userdata = &nodes[i];
      }
      for (mode = PLAYLIST_VIEW_SORT_TITLE_DESCENDING; mode >= PLAYLIST_VIEW_SORT_TITLE; mode--)
      {
         bool placed = true;
         for (i = 0; i < list.size; i++)
            ((xmb_node_t*)list.list[i].userdata)->y = xmb_item_y(xmb, i, 0);
         menu_displaylist_playlist_view_sort_mode(&list, (size_t)-1,
               (enum playlist_view_sort_mode)mode);
         xmb_list_open(xmb, 0, false, false);
         for (i = 0; i < list.size; i++)
            placed &= ((xmb_node_t*)list.list[i].userdata)->y == xmb_item_y(xmb, i, 0);
         CHECK(placed, "a same-depth sorted playlist refresh repositions every row");
         CHECK(list.list[0].entry_idx == (mode == PLAYLIST_VIEW_SORT_TITLE ? 0 : list.size - 1),
               "the first sorted game retains its source index");
         {
            unsigned transition;
            for (transition = 0; transition < 4; transition++)
            {
               settings->bools.menu_horizontal_animation = transition & 1;
               settings->uints.menu_remember_selection = transition & 2
                     ? MENU_REMEMBER_SELECTION_ALWAYS : MENU_REMEMBER_SELECTION_OFF;
               xmb->allow_horizontal_animation = true;
               xmb->categories_selection_ptr = 1;
               xmb->categories_selection_ptr_old = xmb->categories_active_idx_old = 0;
               xmb->categories_active_idx = 0;
               for (i = 0; i < list.size; i++)
               {
                  xmb_node_t *node = (xmb_node_t*)list.list[i].userdata;
                  node->y = xmb_item_y(xmb, (unsigned)list.list[i].entry_idx, 0);
                  node->zoom = list.list[i].entry_idx
                        ? xmb->items_passive_zoom : xmb->items_active_zoom;
               }
               xmb_list_switch(xmb);
               placed = true;
               for (i = 0; i < list.size; i++)
               {
                  const xmb_node_t *node = (const xmb_node_t*)list.list[i].userdata;
                  placed &= node->y == xmb_item_y(xmb, i, 0)
                        && node->zoom == (i ? xmb->items_passive_zoom : xmb->items_active_zoom);
               }
               CHECK(placed,
                     "first playlist tab visit positions sorted rows without a remembered selection");
               {
                  uintptr_t tag = (uintptr_t)&list;
                  gfx_animation_kill_by_tag(&tag);
                  tag = (uintptr_t)&xmb->categories_x_pos;
                  gfx_animation_kill_by_tag(&tag);
               }
            }
         }
      }
      for (i = 0; i < list.size; i++)
         list.list[i].userdata = NULL;
      menu_rows_deinitialize(&list);
   }
   menu->entries.list->selection_buf[0] = saved;
   menu->selection_ptr = saved_selection;
   settings->bools.menu_horizontal_animation = saved_animation;
   settings->uints.menu_remember_selection = saved_remember;
   free(xmb);
}

static void xmb_test_category_motion(void)
{
   xmb_handle_t *xmb = (xmb_handle_t*)calloc(1, sizeof(*xmb));
   xmb_node_t *playlist;
   unsigned dims = VIDEO_SCALE_PACK(1280,720);
   retro_time_t now = MAX((retro_time_t)1000000, anim_get_ptr()->cur_time);
   unsigned style;
   float alpha, zoom;
   CHECK(xmb != NULL, "allocate isolated category motion fixture");
   if (!xmb)
      return;
   xmb->system_tab_end = 1;
   xmb->tabs[0] = XMB_SYSTEM_TAB_MAIN;
   xmb->tabs[1] = XMB_SYSTEM_TAB_SETTINGS;
   xmb->categories_active_alpha = xmb->categories_active_zoom = 1;
   xmb->categories_passive_alpha = 0.25f;
   xmb->categories_passive_zoom = 0.5f;
   xmb->allow_horizontal_animation = true;
   xmb->depth = 1;
   playlist = xmb_alloc_node();
   CHECK(playlist != NULL, "allocate playlist category motion node");
   if (!playlist)
   {
      free(xmb);
      return;
   }
   menu_rows_append(&xmb->horizontal_list, "fixture.lpl", "", FILE_TYPE_PLAIN, 0, 0);
   xmb->horizontal_list.list[0].userdata = playlist;
   xmb->horizontal_list.userdata_free = xmb_free_node_cb;
   gfx_animation_update(now, false, 1, dims);
   for (style = 0; style < 3; style++)
   {
      gfx_animation_update(now += 1000000, false, 1, dims);
      xmb->categories_active_idx = 0;
      xmb_list_switch_horizontal_list(xmb, false, style);
      xmb->categories_active_idx = 1;
      xmb_list_switch_horizontal_list(xmb, true, style);
      xmb->categories_active_idx = 0;
      xmb_list_switch_horizontal_list(xmb, true, style);
      gfx_animation_update(now += 30000, false, 1, dims);
      CHECK(xmb->main_menu_node.alpha == 1 && xmb->main_menu_node.zoom == 1
            && xmb->settings_tab_node.alpha == 0.25f
            && xmb->settings_tab_node.zoom == 0.5f,
            "immediate category reversal cannot drift toward an abandoned highlight");
      xmb->categories_active_idx = 2;
      xmb_list_switch_horizontal_list(xmb, true, style);
      gfx_animation_update(now += 30000, false, 1, dims);
      alpha = playlist->alpha;
      zoom = playlist->zoom;
      CHECK(alpha > 0.25f && zoom > 0.5f,
            "playlist category focus advances before retargeting");
      xmb->categories_active_idx = 1;
      xmb_list_switch_horizontal_list(xmb, true, style);
      CHECK(playlist->alpha == alpha && playlist->zoom == zoom,
            "category retargeting preserves interpolated scale and opacity");
      gfx_animation_update(now += 25000, false, 1, dims);
      CHECK(playlist->alpha < alpha && playlist->zoom < zoom,
            "interrupted playlist focus glides toward the new passive state");
      xmb->allow_horizontal_animation = false;
      xmb->categories_active_idx = 0;
      xmb_list_switch_horizontal_list(xmb, true, style);
      gfx_animation_update(now += 30000, false, 1, dims);
      CHECK(xmb->main_menu_node.alpha == 1 && xmb->main_menu_node.zoom == 1
            && playlist->alpha == 0.25f && playlist->zoom == 0.5f,
            "disabled category motion cannot be overwritten by older tweens");
      xmb->allow_horizontal_animation = true;
   }
   gfx_animation_update(now += 1000000, false, 1, dims);
   xmb->categories_active_idx = 2;
   xmb_list_switch_horizontal_list(xmb, true, 2);
   gfx_animation_update(now += 40000, false, 1, dims);
   alpha = playlist->alpha;
   zoom = playlist->zoom;
   xmb->depth = 2;
   xmb_list_open_horizontal_list(xmb, true);
   CHECK(playlist->alpha == alpha && playlist->zoom == zoom,
         "opening a submenu preserves the current category focus values");
   gfx_animation_update(now += 180000, false, 1, dims);
   gfx_animation_update(now += 10000, false, 1, dims);
   CHECK(xmb->main_menu_node.alpha == 0 && xmb->settings_tab_node.alpha == 0
         && playlist->alpha == 1 && playlist->zoom == 1,
         "submenu category fade cannot be revived by an older highlight");
   xmb->depth = 1;
   xmb->categories_active_idx = 0;
   xmb_list_open_horizontal_list(xmb, false);
   xmb->categories_active_idx = 1;
   xmb_list_switch_horizontal_list(xmb, true, 0);
   gfx_animation_update(now += 30000, false, 1, dims);
   xmb->categories_active_idx = 0;
   xmb_toggle_horizontal_list(xmb);
   gfx_animation_update(now += 30000, false, 1, dims);
   CHECK(xmb->main_menu_node.alpha == 1 && xmb->main_menu_node.zoom == 1
         && xmb->settings_tab_node.alpha == 0.25f,
         "a category refresh retires its previous highlight writers");
   gfx_animation_update(now += 1000000, false, 1, dims);
   xmb->categories_active_idx = 1;
   xmb_list_switch_horizontal_list(xmb, true, 0);
   gfx_animation_update(now += 30000, false, 1, dims);
   alpha = xmb->settings_tab_node.alpha;
   zoom = xmb->settings_tab_node.zoom;
   xmb->context_active = true;
   xmb_list_open_horizontal_list(xmb, true);
   CHECK(xmb->settings_tab_node.alpha == alpha && xmb->settings_tab_node.zoom == zoom,
         "opening options retains the interpolated category focus");
   gfx_animation_update(now += 1000000, false, 1, dims);
   CHECK(xmb->settings_tab_node.alpha == 1 && xmb->settings_tab_node.zoom == 1
         && xmb->main_menu_node.alpha == 0.25f,
         "options keep passive categories visible while focus settles");
   xmb->categories_active_idx = 0;
   xmb_list_switch_horizontal_list(xmb, true, 0);
   xmb_free(xmb);
   free(xmb);
   gfx_animation_update(now + 1000000, false, 1, dims);
}

static void xmb_test_context_navigation(xmb_handle_t *xmb)
{
   unsigned dims = VIDEO_SCALE_PACK(640, 480);
   retro_time_t now = MAX((retro_time_t)1000000, anim_get_ptr()->cur_time);
   xmb_context_layout_t layout;
   float previous;
   xmb_context_clear(xmb);
   xmb->context_progress = 1;
   xmb->font_size = 20;
   gfx_animation_update(now, false, 1, dims);
   xmb_context_focus_update(xmb, dims, 0, true);
   CHECK(xmb->context_focus == 0, "opening options snaps focus to the selected row");
   xmb_context_focus_update(xmb, dims, 1, true);
   gfx_animation_update(now + 50000, false, 1, dims);
   CHECK(xmb->context_focus > 0 && xmb->context_focus < 1,
         "adjacent options animate focus between their real row positions");
   previous = xmb->context_focus;
   xmb_context_focus_update(xmb, dims, 2, true);
   CHECK(xmb->context_focus == previous, "rapid option changes retarget without a focus jump");
   gfx_animation_update(now + 100000, false, 1, dims);
   CHECK(xmb->context_focus > previous && xmb->context_focus < 2,
         "retargeted focus continues from its interpolated position");
   xmb_context_focus_update(xmb, dims, 3, false);
   CHECK(xmb->context_focus == 3, "disabled option animation places focus immediately");
   xmb_context_focus_update(xmb, dims, 8, true);
   CHECK(xmb->context_focus == 8, "page jumps do not sweep focus through intervening options");
   xmb_context_layout(xmb, dims, 0, &layout);
   CHECK(xmb_context_scroll_cues(&layout, layout.rows) == 0,
         "a fully visible options list has no overflow arrows");
   CHECK(xmb_context_scroll_cues(&layout, layout.rows + 3) == 2,
         "top of a clipped list indicates more options below");
   xmb_context_focus_update(xmb, dims, layout.rows + 1, true);
   xmb_context_layout(xmb, dims, layout.rows + 1, &layout);
   CHECK(xmb->context_focus == layout.rows - 1,
         "scrolling keeps the selected focus inside the visible rows");
   CHECK(xmb_context_scroll_cues(&layout, layout.rows + 3) == 3,
         "middle of a clipped list indicates options in both directions");
   xmb_context_layout(xmb, dims, layout.rows + 2, &layout);
   CHECK(xmb_context_scroll_cues(&layout, layout.rows + 3) == 1,
         "bottom of a clipped list indicates more options above");
   CHECK(xmb_context_scroll_cues(&layout, 0) == 0,
         "empty options do not show misleading overflow arrows");
   xmb_context_clear(xmb);
   gfx_animation_update(now + 1000000, false, 1, dims);
   CHECK(xmb->context_focus == 0 && xmb->context_option == SIZE_MAX,
         "retiring options cancels the focus animation writer");
}

static void xmb_test_context_hover(xmb_handle_t *xmb)
{
   menu_input_t input = {0};
   xmb_context_layout_t layout;
   unsigned dims = VIDEO_SCALE_PACK(640, 480);
   size_t selection = 12;
   int x, y;
   xmb_context_clear(xmb);
   xmb->context_active = true;
   xmb->context_progress = 1;
   xmb->font_size = 20;
   xmb_context_focus_update(xmb, dims, selection, false);
   xmb_context_layout(xmb, dims, selection, &layout);
   x = layout.x + 20;
   y = layout.y + layout.row_height / 2;
   xmb->pointer.type = MENU_POINTER_MOUSE;
   xmb->pointer.flags = MENU_INP_PTR_FLG_ACTIVE;
   xmb->pointer.pos = VIDEO_POS_PACK(x, y);
   xmb->pointer.type = MENU_POINTER_TOUCHSCREEN;
   xmb->pointer.pos = VIDEO_POS_PACK(x - 1, y);
   xmb_context_hover(xmb, dims, 20, 480, &input, &selection);
   CHECK(selection == 12, "touch-to-mouse handoff first samples position without selecting");
   xmb->pointer.type = MENU_POINTER_MOUSE;
   xmb->pointer.pos = VIDEO_POS_PACK(x, y);
   xmb_context_hover(xmb, dims, 20, 480, &input, &selection);
   CHECK(selection == layout.first && input.ptr == layout.first,
         "context hover selects the same visible row as click hit testing");
   xmb_context_focus_update(xmb, dims, selection, true);
   xmb_context_layout(xmb, dims, selection, &layout);
   CHECK(layout.y == y - layout.row_height / 2 && layout.first == selection,
         "hovering an upper visible option preserves the scrolled window");
   selection++;
   xmb->pointer.flags |= MENU_INP_PTR_FLG_ACTIVE;
   xmb_context_hover(xmb, dims, 20, 480, &input, &selection);
   CHECK(selection == layout.first + 1, "a parked mouse cannot reclaim gamepad focus");
   xmb->context_pointer_pos = VIDEO_POS_PACK(x - 1, y);
   xmb->pointer.type = MENU_POINTER_TOUCHSCREEN;
   xmb_context_hover(xmb, dims, 20, 480, &input, &selection);
   CHECK(selection == layout.first + 1, "touch contact does not trigger mouse hover");
   xmb->pointer.type = MENU_POINTER_MOUSE;
   xmb->pointer.flags |= MENU_INP_PTR_FLG_PRESSED;
   xmb->context_pointer_pos = VIDEO_POS_PACK(x - 1, y);
   xmb_context_hover(xmb, dims, 20, 480, &input, &selection);
   CHECK(selection == layout.first + 1, "pressed pointer motion does not retarget an option");
   xmb->pointer.flags &= ~MENU_INP_PTR_FLG_PRESSED;
   xmb->context_pointer_pos = VIDEO_POS_PACK(x - 1, y);
   xmb_context_hover(xmb, dims, 20, y, &input, &selection);
   CHECK(selection == layout.first + 1, "the adaptive control bar owns its pointer region");
   xmb->pointer.pos = VIDEO_POS_PACK(layout.x - 1, y);
   xmb_context_hover(xmb, dims, 20, 480, &input, &selection);
   CHECK(selection == layout.first + 1, "hovering the parent cannot select a contextual action");
   xmb->pointer.pos = VIDEO_POS_PACK(x, y);
   xmb->context_progress = 0.5f;
   xmb->context_pointer_pos = VIDEO_POS_PACK(x - 1, y);
   xmb_context_hover(xmb, dims, 20, 480, &input, &selection);
   CHECK(selection == layout.first + 1, "an opening panel cannot move options under a hover");
   xmb_context_clear(xmb);
   memset(&xmb->pointer, 0, sizeof(xmb->pointer));
}

static int xmb_test_context_action(const char *path, const char *label,
      unsigned type, size_t index, size_t entry_index)
{
   (void)path;
   (void)label;
   (void)type;
   (void)index;
   (void)entry_index;
   context_action_calls++;
   return 0;
}

static void xmb_test_context_touch(xmb_handle_t *xmb)
{
   struct menu_state *menu = menu_state_get_ptr();
   menu_rows_t options = {0};
   menu_rows_t *saved = menu->entries.list->selection_buf[0];
   xmb_context_layout_t layout;
   struct menu_row_view entry;
   size_t selection = menu->selection_ptr;
   size_t saved_selection = selection;
   bool saved_inhibit = menu->input_state.select_inhibit;
   unsigned i, x, y, bottom;
   xmb_context_clear(xmb);
   for (i = 0; i < 20; i++)
   {
      menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)calloc(1, sizeof(*cbs));
      CHECK(cbs != NULL, "allocate touch option callback");
      if (!cbs)
         break;
      cbs->action_ok = xmb_test_context_action;
      menu_rows_append(&options, "fixture-option", "", FILE_TYPE_PLAIN, 0, i);
      options.list[i].actiondata = cbs;
   }
   menu->entries.list->selection_buf[0] = &options;
   menu->selection_ptr = 1;
   xmb->context_active = true;
   xmb->context_progress = 1;
   xmb->font_size = 20;
   xmb->last_dims = VIDEO_SCALE_PACK(640, 480);
   xmb->show_fullscreen_thumbnails = false;
   xmb->is_file_list = xmb->is_playlist = false;
   context_action_calls = 0;
   MENU_ENTRY_INITIALIZE(entry);
   xmb_context_layout(xmb, xmb->last_dims, 1, &layout);
   x = layout.x + layout.width / 2;
   y = layout.y + layout.row_height * 2;
   bottom = layout.y + layout.rows * layout.row_height;
   xmb_pointer_down(xmb, x, y, 1, NULL, &entry, MENU_ACTION_NOOP);
   xmb_pointer_up(xmb, x, layout.y + 1, 1,
         MENU_INPUT_GESTURE_SWIPE_UP, NULL, &entry, MENU_ACTION_NOOP);
   CHECK(xmb->context_first == (size_t)layout.rows && menu->selection_ptr == (size_t)layout.rows + 1,
         "a panel swipe reveals the next page while preserving relative focus");
   xmb_pointer_down(xmb, x, bottom + 8, 1, NULL, &entry, MENU_ACTION_NOOP);
   xmb_pointer_up(xmb, x, bottom + 8, 1,
         MENU_INPUT_GESTURE_TAP, NULL, &entry, MENU_ACTION_NOOP);
   CHECK(xmb->context_first == options.size - layout.rows,
         "tapping the lower cue reaches the final bounded options page");
   CHECK(context_action_calls == 0, "swipes and overflow taps never execute an option");
   xmb_pointer_down(xmb, layout.x - 1, y, 1, NULL, &entry, MENU_ACTION_NOOP);
   xmb_pointer_up(xmb, x, y + 50, 1,
         MENU_INPUT_GESTURE_SWIPE_DOWN, NULL, &entry, MENU_ACTION_NOOP);
   CHECK(xmb->context_first == options.size - layout.rows,
         "a swipe beginning outside the panel cannot move its options");
   xmb_pointer_down(xmb, x, layout.y - 8, 1, NULL, &entry, MENU_ACTION_NOOP);
   xmb_pointer_up(xmb, x, y, 1,
         MENU_INPUT_GESTURE_SHORT_PRESS, NULL, &entry, MENU_ACTION_NOOP);
   CHECK(context_action_calls == 0, "moving from a cue into an option cannot activate it");
   xmb_pointer_down(xmb, x, layout.y - 8, 1, NULL, &entry, MENU_ACTION_NOOP);
   xmb_pointer_up(xmb, x, layout.y - 8, 1,
         MENU_INPUT_GESTURE_TAP, NULL, &entry, MENU_ACTION_NOOP);
   CHECK(xmb->context_first < options.size - layout.rows,
         "tapping the upper cue reveals earlier options");
   xmb_pointer_down(xmb, x, y, 1, NULL, &entry, MENU_ACTION_NOOP);
   xmb_pointer_up(xmb, x, y, 1,
         MENU_INPUT_GESTURE_TAP, NULL, &entry, MENU_ACTION_NOOP);
   CHECK(context_action_calls == 1, "a matching option press and release still activates normally");
   xmb_pointer_down(xmb, x, y, 1, NULL, &entry, MENU_ACTION_NOOP);
   menu->selection_ptr++;
   xmb_pointer_up(xmb, x, y, 1,
         MENU_INPUT_GESTURE_TAP, NULL, &entry, MENU_ACTION_NOOP);
   CHECK(context_action_calls == 1, "changing keyboard focus during a press cannot launch another option");
   xmb->context_press_active = false;
   xmb_pointer_up(xmb, x, y, 1,
         MENU_INPUT_GESTURE_TAP, NULL, &entry, MENU_ACTION_NOOP);
   CHECK(context_action_calls == 1, "a release without a panel press cannot activate an option");
   xmb->context_closing = true;
   selection = menu->selection_ptr;
   xmb_pointer_down(xmb, x, y, 1, NULL, &entry, MENU_ACTION_NOOP);
   xmb_pointer_up(xmb, x, y, 1,
         MENU_INPUT_GESTURE_TAP, NULL, &entry, MENU_ACTION_NOOP);
   CHECK(context_action_calls == 1 && menu->selection_ptr == selection
         && menu->input_state.select_inhibit,
         "pointer activation cannot change selection while dismissal owns the panel");
   xmb_context_clear(xmb);
   menu_rows_deinitialize(&options);
   menu->entries.list->selection_buf[0] = saved;
   menu->selection_ptr = saved_selection;
   menu->input_state.select_inhibit = saved_inhibit;
}

static void xmb_test_context_dismissal(xmb_handle_t *xmb)
{
   unsigned dims = VIDEO_SCALE_PACK(640, 480);
   retro_time_t now = MAX((retro_time_t)1000000, anim_get_ptr()->cur_time);
   menu_input_t *input = &menu_state_get_ptr()->input_state;
   bool saved_inhibit = input->select_inhibit;
   uint16_t saved_flags = input->pointer.flags;
   bool saved_animation = config_get_ptr()->bools.menu_horizontal_animation;
   float start;
   xmb_context_clear(xmb);
   xmb->context_active = true;
   xmb->context_progress = 1;
   xmb->allow_horizontal_animation = true;
   config_get_ptr()->bools.menu_horizontal_animation = false;
   CHECK(xmb_parse_menu_entry_action(xmb, MENU_ACTION_CANCEL) == MENU_ACTION_CANCEL
         && !xmb->context_closing,
         "disabled animations dismiss contextual options immediately");
   config_get_ptr()->bools.menu_horizontal_animation = true;
   gfx_animation_update(now, false, 1, dims);
   start = xmb_context_offset(xmb, dims);
   input->pointer.flags |= MENU_INP_PTR_FLG_PRESSED;
   input->select_inhibit = false;
   CHECK(xmb_parse_menu_entry_action(xmb, MENU_ACTION_SEARCH) == MENU_ACTION_NOOP
         && xmb->context_closing && xmb->context_progress == 1,
         "Triangle dismissal starts from the currently displayed panel position");
   CHECK(input->select_inhibit, "dismissal inhibits a held contact until its release");
   input->pointer.flags &= ~MENU_INP_PTR_FLG_PRESSED;
   input->select_inhibit = false;
   gfx_animation_update(now + 60000, false, 1, dims);
   CHECK(xmb->context_progress > 0 && xmb->context_progress < 1
         && xmb_context_offset(xmb, dims) < start,
         "dismissal moves the panel and parent smoothly toward their browsing positions");
   CHECK(xmb_parse_menu_entry_action(xmb, MENU_ACTION_OK) == MENU_ACTION_NOOP
         && xmb_parse_menu_entry_action(xmb, MENU_ACTION_CANCEL) == MENU_ACTION_NOOP,
         "activation and repeated cancel cannot race an in-flight dismissal");
   gfx_animation_update(now + 200000, false, 1, dims);
   CHECK(xmb_parse_menu_entry_action(xmb, MENU_ACTION_NOOP) == MENU_ACTION_CANCEL
         && !xmb->context_closing && xmb->context_progress == 0,
         "completed dismissal emits one cancel through normal menu iteration");
   CHECK(xmb_parse_menu_entry_action(xmb, MENU_ACTION_NOOP) == MENU_ACTION_NOOP,
         "completed dismissal does not queue a second cancel");
   xmb->context_progress = 0.5f;
   CHECK(xmb_parse_menu_entry_action(xmb, MENU_ACTION_LEFT) == MENU_ACTION_NOOP
         && xmb->context_progress == 0.5f,
         "cancel during opening reverses the existing position without a jump");
   gfx_animation_update(now + 250000, false, 1, dims);
   CHECK(xmb->context_progress > 0 && xmb->context_progress < 0.5f,
         "an interrupted opening continues directly into dismissal");
   xmb_context_clear(xmb);
   gfx_animation_update(now + 500000, false, 1, dims);
   CHECK(!xmb->context_closing && xmb->context_progress == 0,
         "retiring the snapshot also retires a pending dismissal");
   xmb->context_active = true;
   xmb->context_progress = 1;
   xmb_parse_menu_entry_action(xmb, MENU_ACTION_CANCEL);
   config_get_ptr()->bools.menu_horizontal_animation = false;
   CHECK(xmb_parse_menu_entry_action(xmb, MENU_ACTION_NOOP) == MENU_ACTION_CANCEL
         && !xmb->context_closing,
         "disabling animation finishes an already-pending dismissal immediately");
   xmb_context_clear(xmb);
   config_get_ptr()->bools.menu_horizontal_animation = saved_animation;
   xmb->allow_horizontal_animation = false;
   input->pointer.flags = saved_flags;
   input->select_inhibit = saved_inhibit;
}

static void xmb_test_icon_draw(gfx_display_ctx_draw_t *draw,
      void *userdata, unsigned dims)
{
   xmb_test_icon_audit_t *audit = (xmb_test_icon_audit_t*)userdata;
   unsigned i;
   (void)dims;
   audit->calls++;
   audit->center_x = VIDEO_POS_X(draw->pos) + VIDEO_SCALE_W(draw->dims) * 0.5f;
   for (i = 0; i < 16; i++)
      if (fabsf(draw->coords->color[i] - audit->expected[i % 4]) > 0.00001f)
         audit->mismatches++;
}

static void xmb_test_dialog_icon_draw(gfx_display_ctx_draw_t *draw,
      void *userdata, unsigned dims)
{
   xmb_test_icon_audit_t *audit = (xmb_test_icon_audit_t*)userdata;
   unsigned i;
   bool visible = true;
   (void)dims;
   audit->calls++;
   if (dialog_legend_size_audit)
   {
      float center_y = VIDEO_SCALE_H(dims) - VIDEO_POS_Y(draw->pos)
            - VIDEO_SCALE_H(draw->dims) * 0.5f;
      CHECK(VIDEO_SCALE_H(draw->dims) <= 15,
            "PS3 footer symbols stay within the scaled label em");
      CHECK(dialog_legend_draw_state,
            "each footer symbol restores display state after the preceding font draw");
      CHECK(fabsf(center_y - (VIDEO_SCALE_H(dims) * 0.865f - 5.25f)) <= 2,
            "PS3 footer symbols align with the label ink rather than the rule");
   }
   for (i = 0; i < 16; i++)
      if (fabsf(draw->coords->color[i] - (i % 4 == 3 && audit->calls == 1
                  ? 1.0f : audit->expected[i % 4])) > 0.00001f)
         visible = false;
   CHECK(visible, "dialog fallback guides match the contrasting ink independently of theme");
   CHECK(draw->pipeline_id == 0, "dialog fallback guides bypass plastic shaders");
}

static void xmb_test_dialog_contrast(void)
{
   struct menu_state *menu = menu_state_get_ptr();
   menu_dialog_t *saved = (menu_dialog_t*)malloc(sizeof(*saved));
   xmb_handle_t *xmb = (xmb_handle_t*)calloc(1, sizeof(*xmb));
   gfx_display_t *display = disp_get_ptr();
   gfx_display_ctx_driver_t *saved_backend = display->dispctx;
   gfx_display_ctx_driver_t backend = {0};
   gfx_surface_t surface = {0};
   font_data_t font = {0};
   video_frame_info_t video = {0};
   math_matrix_4x4 matrix;
   xmb_test_icon_audit_t audit = {0};
   bool saved_pointer = menu->legend_pointer;
   bool saved_keyboard = menu->legend_keyboard;
   unsigned saved_profile = menu->legend_profile;
   unsigned saved_pad = menu->legend_pad;
   unsigned saved_port = menu->legend_port;
   struct retro_keybind *accept = input_config_bind_edit(0, RETRO_DEVICE_ID_JOYPAD_A);
   struct retro_keybind *cancel = input_config_bind_edit(0, RETRO_DEVICE_ID_JOYPAD_B);
   uint64_t saved_accept = accept->joykey;
   uint64_t saved_cancel = cancel->joykey;
   unsigned theme, inverted, plastic, named, layout, i;
   CHECK(saved && xmb, "allocate isolated dialog contrast fixture");
   if (!saved || !xmb)
   {
      free(saved);
      free(xmb);
      return;
   }
   memcpy(saved, &menu->dialog_st, sizeof(*saved));
   memset(&menu->dialog_st, 0, sizeof(menu->dialog_st));
   menu->dialog_st.confirm_cmd = CMD_EVENT_QUIT;
   menu->dialog_st.button_label[0] = MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_CANCEL;
   menu->dialog_st.button_label[1] = MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_OK;
   menu->legend_pointer = menu->legend_keyboard = false;
   menu->legend_profile = true;
   menu->legend_pad = menu->legend_port = 0;
   /* Hat bindings use native direction textures instead of letter glyphs. */
   accept->joykey = HAT_UP_MASK;
   cancel->joykey = HAT_DOWN_MASK;
   backend.draw = xmb_test_dialog_icon_draw;
   backend.handles_transform = true;
   display->dispctx = &backend;
   font.size = xmb->font_size = 20;
   xmb->font = xmb->font2 = &font;
   xmb->last_scale_factor = 0.5f;
   xmb->margins_dialog = 40;
   xmb->margins_slice = 16;
   xmb->alpha = 1;
   xmb->assets_missing = true;
   xmb->word_wrap = word_wrap;
   surface.handle = 101;
   for (i = 0; i < XMB_TEXTURE_LAST; i++)
      xmb->textures.list[i] = &surface;
   video.dims = VIDEO_SCALE_PACK(960,540);
   for (i = 0; i < 3; i++)
      audit.expected[i] = 68.0f / 255.0f;
   audit.expected[3] = 1;
   for (layout = 0; layout < 2; layout++)
   for (theme = 0; theme < XMB_THEME_LAST; theme++)
   for (inverted = 0; inverted < 2; inverted++)
   for (plastic = 0; plastic < 2; plastic++)
   for (named = 0; named < 2; named++)
   {
      xmb->use_ps3_layout = layout != 0;
      dialog_ink = layout ? 0xffffffff : 0x444444ff;
      for (i = 0; i < 3; i++)
         audit.expected[i] = layout ? 1 : 68.0f / 255.0f;
      menu->dialog_st.button_count = named ? 2 : 0;
      menu->dialog_st.button_highlight = named ? 0 : 1;
      audit.expected[3] = named && !layout ? 0.75f : 1;
      video.xmb_color_theme = theme;
      video.menu.flags = plastic ? VIDEO_MENU_FLAG_XMB_PLASTIC_EFFECT_ENABLE : 0;
      for (i = 0; i < 16; i++)
         xmb->item_color_base[i] = i % 4 == 3 ? 1 : inverted ? 0 : 1;
      audit.calls = dialog_rules = dialog_panels = dialog_quads = 0;
      dialog_focus_x = -1;
      dialog_legend_size_audit = layout != 0;
      dialog_audit = true;
      xmb_render_messagebox_internal(&audit, &video, display, &backend,
            video.dims, xmb, "Press again to quit...", false, &matrix);
      dialog_audit = false;
      dialog_legend_size_audit = false;
      CHECK(dialog_rules == (layout ? 2U : 0U) && dialog_panels == (layout ? 0U : 1U),
            "PS3 uses thin rules and PSP retains its panel");
      CHECK(audit.calls == 2, "Quit renders both guides without extra material passes");
      if (layout)
      {
         CHECK(dialog_quads == 3 && dialog_focus_x >= 0
               && (named ? dialog_focus_x < 480 : dialog_focus_x > 480),
               "PS3 confirmation underlines the selected choice without a bloom font");
         CHECK(dialog_rule_top == 101 && dialog_rule_bottom == 445,
               "PS3 confirmation rules frame the screen instead of the buttons");
         CHECK(dialog_prompt_scale == 0.75f && dialog_prompt_x == 480
               && dialog_prompt_y > 240 && dialog_prompt_y < 270,
               "PS3 confirmation uses a smaller centered prompt");
      }
      for (i = 0; i < 16; i++)
         CHECK(xmb->item_color_base[i] == (i % 4 == 3 ? 1 : inverted ? 0 : 1),
               "dialog rendering leaves menu icon colors untouched");
   }
   {
      font_data_t bloom = {0};
      uint32_t peak;
      xmb->font_bloom = &bloom;
      dialog_bloom_font = &bloom;
      dialog_bloom_draws = 0;
      dialog_audit = true;
      video.frame_time = 0;
      xmb_render_messagebox_internal(&audit, &video, display, &backend,
            video.dims, xmb, "Press again to quit...", false, &matrix);
      peak = dialog_bloom_color;
      video.frame_time = 600000;
      xmb_render_messagebox_internal(&audit, &video, display, &backend,
            video.dims, xmb, "Press again to quit...", false, &matrix);
      CHECK((dialog_bloom_color & 255) < (peak & 255),
            "PS3 confirmation focuses its choice with a pulsing halo");
      video.frame_time = 1200000;
      xmb_render_messagebox_internal(&audit, &video, display, &backend,
            video.dims, xmb, "Press again to quit...", false, &matrix);
      CHECK(dialog_bloom_draws == 3 && dialog_bloom_color == peak,
            "PS3 confirmation choice glow repeats without restarting");
      video.menu.xmb_hide_selection_glow = true;
      menu->dialog_st.button_highlight = 1;
      dialog_focus_x = 0;
      xmb->pointer.pos = VIDEO_POS_PACK((int)dialog_cancel_x, (int)dialog_cancel_y);
      xmb_render_messagebox_internal(&audit, &video, display, &backend,
            video.dims, xmb, "Press again to quit...", false, &matrix);
      CHECK(menu->dialog_st.button_hover == 0,
            "plain PS3 choices retain pointer hit areas at their rendered positions");
      CHECK(dialog_focus_x > 480 && dialog_bloom_draws == 3,
            "with glow disabled hovering Cancel leaves OK visibly selected");
      video.menu.xmb_hide_selection_glow = false;
      menu->dialog_st.button_highlight = 0;
      xmb->pointer.pos = VIDEO_POS_PACK(0, 0);
      xmb_render_messagebox_internal(&audit, &video, display, &backend,
            video.dims, xmb, "Press again to quit...", false, &matrix);
      CHECK(menu->dialog_st.button_hover == -1,
            "moving away clears PS3 confirmation hover");
      for (i = 0; i < 3; i++)
      {
         video.dims = i == 0 ? VIDEO_SCALE_PACK(320,240)
            : i == 1 ? VIDEO_SCALE_PACK(320,480) : VIDEO_SCALE_PACK(1920,1080);
         dialog_quads = 0;
         xmb_render_messagebox_internal(&audit, &video, display, &backend,
               video.dims, xmb, "Press again to quit...", false, &matrix);
         CHECK(dialog_quads == 3, "PS3 confirmation rules and focus fit compact and portrait views");
      }
      dialog_audit = false;
      dialog_bloom_font = NULL;
      xmb->font_bloom = NULL;
   }
   dialog_ink = 0x444444ff;
   for (i = 0; i < 3; i++)
      audit.expected[i] = 68.0f / 255.0f;
   audit.calls = dialog_rules = dialog_panels = 0;
   audit.expected[3] = 0.75f;
   dialog_audit = true;
   xmb_render_messagebox_internal(&audit, &video, display, &backend,
         video.dims, xmb, "Name\nvalue", true, &matrix);
   dialog_audit = false;
   CHECK(!dialog_rules && dialog_panels == 1,
         "PS3 text entry retains its light panel and dark ink");
   menu->dialog_st.confirm_cmd = 0;
   menu->dialog_st.button_count = 0;
   dialog_ink = 0xffffffff;
   dialog_rules = dialog_panels = 0;
   dialog_audit = true;
   xmb_render_messagebox_internal(&audit, &video, display, &backend,
         video.dims, xmb, "Updating database...\n50%", false, &matrix);
   dialog_audit = false;
   CHECK(dialog_rules == 2 && !dialog_panels,
         "informational and progress text use the same PS3 rule treatment");
   for (i = 0; i < 3; i++)
   {
      video.dims = i == 0 ? VIDEO_SCALE_PACK(320,480)
         : i == 1 ? VIDEO_SCALE_PACK(640,480) : VIDEO_SCALE_PACK(1920,1080);
      dialog_rules = dialog_panels = 0;
      dialog_audit = true;
      xmb_render_messagebox_internal(&audit, &video, display, &backend,
            video.dims, xmb, "Please wait...", false, &matrix);
      dialog_audit = false;
      CHECK(dialog_rules == 2 && !dialog_panels,
            "PS3 message rules fit portrait, standard and widescreen dimensions");
   }
   {
      size_t length = sizeof(xmb->box_wrap.text) + 32;
      char *large = (char*)malloc(length);
      CHECK(large != NULL, "allocate oversized dialog fixture");
      if (large)
      {
         memset(large, 'a', length - 1);
         large[length - 1] = '\0';
         xmb_render_messagebox_internal(&audit, &video, display, &backend,
               video.dims, xmb, large, false, &matrix);
         CHECK(!xmb->box_wrap.len,
               "oversized dialogs invalidate borrowed line slots after uncached wrapping");
         free(large);
         xmb_render_messagebox_internal(&audit, &video, display, &backend,
               video.dims, xmb, "Please wait...", false, &matrix);
         CHECK(xmb->box_wrap.len && !strcmp(xmb->box_wrap.lines[0], "Please wait..."),
               "cached dialog lines rebuild after oversized text retires");
      }
   }
   display->dispctx = saved_backend;
   memcpy(&menu->dialog_st, saved, sizeof(*saved));
   menu->legend_pointer = saved_pointer;
   menu->legend_keyboard = saved_keyboard;
   menu->legend_profile = saved_profile;
   menu->legend_pad = saved_pad;
   menu->legend_port = saved_port;
   accept->joykey = saved_accept;
   cancel->joykey = saved_cancel;
   free(saved);
   free(xmb);
}

static void xmb_test_context_theme(xmb_handle_t *xmb)
{
   static const float themes[][3] = {{1,1,1}, {0,0,0}, {0.2f,0.4f,0.6f}};
   gfx_display_ctx_driver_t backend = {0};
   gfx_display_t *display = disp_get_ptr();
   gfx_display_ctx_driver_t *saved_backend = display->dispctx;
   gfx_surface_t surface = {0};
   gfx_surface_t *saved_file = xmb->textures.list[XMB_TEXTURE_FILE];
   xmb_context_row_t row = {0};
   video_frame_info_t video = {0};
   math_matrix_4x4 matrix;
   xmb_test_icon_audit_t audit;
   unsigned i, j;
   backend.draw = xmb_test_icon_draw;
   backend.handles_transform = true;
   display->dispctx = &backend;
   surface.handle = 101;
   xmb->textures.list[XMB_TEXTURE_FILE] = &surface;
   row.label = "theme-parent";
   row.sublabel = row.db_name = "";
   row.type = FILE_TYPE_PLAIN;
   xmb->context_rows = &row;
   xmb->context_count = 1;
   xmb->context_selection = 0;
   xmb->context_progress = 1;
   xmb->context_depth = 1;
   xmb->x = 0;
   xmb->margins_screen_top = 100;
   xmb->icon_spacing_horizontal = 128;
   xmb->icon_spacing_vertical = 32;
   xmb->icon_size = 64;
   xmb->font_size = 20;
   xmb->active_item_factor = 1;
   video.dims = VIDEO_SCALE_PACK(640, 480);
   video.menu.flags = VIDEO_MENU_FLAG_XMB_ENTRY_ICONS;
   for (i = 0; i < ARRAY_SIZE(themes); i++)
   {
      memset(&audit, 0, sizeof(audit));
      xmb->alpha = i == 2 ? 0.4f : 1;
      for (j = 0; j < 16; j += 4)
      {
         xmb->item_color_base[j] = audit.expected[0] = themes[i][0];
         xmb->item_color_base[j + 1] = audit.expected[1] = themes[i][1];
         xmb->item_color_base[j + 2] = audit.expected[2] = themes[i][2];
         xmb->item_color_base[j + 3] = 1;
      }
      audit.expected[3] = xmb->alpha;
      xmb_draw_context_parent(xmb, &video, false, &audit, display, &matrix);
      CHECK(audit.calls == 1 && audit.mismatches == 0,
            "context parent submits current theme tint and menu opacity to the real icon draw");
   }
   audit.calls = 0;
   video.menu.flags = 0;
   xmb_draw_context_parent(xmb, &video, false, &audit, display, &matrix);
   CHECK(audit.calls == 0, "hidden entry icons stay hidden in the themed context parent");
   xmb->context_rows = NULL;
   xmb->context_count = 0;
   xmb->textures.list[XMB_TEXTURE_FILE] = saved_file;
   display->dispctx = saved_backend;
   xmb->alpha = 1;
}

static void xmb_test_context_cross(void)
{
   static const unsigned sizes[][2] = {
      {320,240}, {640,480}, {1280,720}, {1920,1080}, {3840,2160}, {1080,1920}
   };
   xmb_handle_t *xmb = (xmb_handle_t*)calloc(1, sizeof(*xmb));
   gfx_display_ctx_driver_t backend = {0};
   gfx_display_t *display = disp_get_ptr();
   gfx_display_ctx_driver_t *saved = display->dispctx;
   gfx_surface_t surface = {0};
   xmb_context_row_t row = {0};
   video_frame_info_t video = {0};
   math_matrix_4x4 matrix;
   xmb_test_icon_audit_t audit = {0};
   float color[16];
   unsigned i, j, depth, closing, step;
   CHECK(xmb != NULL, "allocate the isolated cross geometry fixture");
   if (!xmb)
      return;
   backend.draw = xmb_test_icon_draw;
   backend.handles_transform = true;
   display->dispctx = &backend;
   surface.handle = 101;
   xmb->textures.list[XMB_TEXTURE_FILE] = &surface;
   row.label = "Cross item";
   row.sublabel = row.db_name = "";
   row.enum_idx = MSG_UNKNOWN;
   row.type = FILE_TYPE_PLAIN;
   xmb->context_rows = &row;
   xmb->context_count = 1;
   xmb->context_depth = 1;
   xmb->categories_active_idx = 2;
   xmb->show_horizontal_list = true;
   xmb->active_item_factor = 1;
   xmb->alpha = 1;
   video.menu.flags = VIDEO_MENU_FLAG_XMB_ENTRY_ICONS;
   for (j = 0; j < 16; j++)
      color[j] = xmb->item_color_base[j] = 1;
   for (j = 0; j < 4; j++)
      audit.expected[j] = 1;
   for (i = 0; i < ARRAY_SIZE(sizes); i++)
   {
      video.dims = VIDEO_SCALE_PACK(sizes[i][0],sizes[i][1]);
      xmb->margins_screen_left = sizes[i][0] * 0.1f;
      xmb->margins_screen_top = sizes[i][1] * 0.25f;
      xmb->icon_spacing_horizontal = sizes[i][0] * 0.1f;
      xmb->icon_spacing_vertical = sizes[i][1] * 0.07f;
      xmb->icon_size = sizes[i][0] * 0.05f;
      xmb->font_size = MAX(12.0f, sizes[i][0] * 0.02f);
      xmb->font_glyph_width = 8;
      xmb->categories_x_pos = -2 * xmb->icon_spacing_horizontal;
      for (depth = 0; depth < 2; depth++)
      {
         float closed;
         xmb->x = depth ? -xmb->icon_size * 2.2f : 0;
         for (closing = 0; closing < 2; closing++)
         for (step = 0; step <= 4; step++)
         {
            float category;
            xmb->context_active = true;
            xmb->context_closing = closing != 0;
            xmb->context_progress = closing ? 1 - step * 0.25f : step * 0.25f;
            xmb->categories_x_pos = -2 * xmb->icon_spacing_horizontal
                  + xmb->icon_spacing_horizontal * (closing ? -0.5f : 0.5f)
                  * (1 - xmb->context_progress);
            xmb->context_active = false;
            closed = xmb_category_x(xmb, video.dims, 2);
            xmb->context_active = true;
            category = xmb_category_x(xmb, video.dims, 2);
            if (xmb->context_progress == 0)
               CHECK(fabsf(category - closed) < 0.001f,
                     "inactive and nested views keep the normal category origin");
            CHECK(fabsf(category - xmb_category_x(xmb, video.dims, 1)
                  - xmb->icon_spacing_horizontal) < 0.001f,
                  "the category row keeps its spacing through options motion");
            audit.calls = 0;
            xmb_draw_icon(&audit, display, &backend, video.dims, false, false,
                  xmb->icon_size, xmb->icon_size, surface.handle,
                  category, xmb->margins_screen_top + xmb->icon_size * 0.5f,
                  1, 0, 1, color, 0, &matrix);
            category = audit.center_x;
            CHECK(audit.calls == 1, "draw the selected category for the cross audit");
            audit.calls = 0;
            xmb_draw_context_parent(xmb, &video, false, &audit, display, &matrix);
            CHECK(audit.calls == 1 && fabsf(category - audit.center_x) <= 1,
                  "category and item icons share one column throughout options transitions");
         }
      }
   }
   display->dispctx = saved;
   free(xmb);
}

static void xmb_test_context_artwork(xmb_handle_t *xmb)
{
   static const unsigned sizes[][2] = {{640,480},{1280,720},{1920,1080},{3840,2160},{1080,1920}};
   video_frame_info_t video = {0};
   unsigned i, step;
   xmb_context_clear(xmb);
   video.menu.flags = VIDEO_MENU_FLAG_XMB_ENTRY_ICONS;
   xmb->x = 0;
   xmb->context_active = true;
   xmb->use_ps3_layout = true;
   xmb->show_fullscreen_thumbnails = false;
   for (i = 0; i < ARRAY_SIZE(sizes); i++)
   {
      float factor = sizes[i][0] / 1920.0f;
      float original_x = 32 * factor, original_y = 357 * factor;
      float original_w = 422 * factor;
      float original_h = MIN(632 * factor, sizes[i][1] * 0.5f);
      xmb->icon_size = 128 * factor;
      xmb->font_size = 32 * factor;
      xmb->margins_screen_left = 192 * factor;
      xmb->icon_spacing_horizontal = 336 * factor;
      xmb->margins_label_left = 85 * factor;
      xmb->margins_title_top = 32 * factor;
      xmb->margins_title_bottom = 48 * factor;
      video.dims = VIDEO_SCALE_PACK(sizes[i][0], sizes[i][1]);
      for (step = 0; step <= 4; step++)
      {
         float x = original_x, y = original_y, w = original_w, h = original_h;
         float icon_left, alpha;
         xmb->context_progress = step * 0.25f;
         xmb_context_artwork_fit(xmb, &video, &x, &y, &w, &h);
         icon_left = xmb->margins_screen_left + xmb->icon_spacing_horizontal
               - xmb->icon_size * 0.5f - xmb_context_offset(xmb, video.dims);
         CHECK(w > 0 && h > 0 && x + w <= icon_left + 0.1f,
               "left artwork stays clear of the moving selected icon");
         CHECK(fabsf(w / h - original_w / original_h) < 0.00001f,
               "artwork fitting preserves its aspect ratio throughout the transition");
         alpha = xmb_context_artwork_alpha(xmb, false);
         CHECK(alpha >= 0 && alpha <= 1,
               "right artwork opacity remains bounded during context motion");
         if (step == 0)
            CHECK(x == original_x && y == original_y && w == original_w && h == original_h,
                  "normal browsing artwork keeps its configured geometry");
         if (step == 4)
            CHECK(alpha == 0 && xmb_context_artwork_alpha(xmb, true) > 0,
                  "open options hide the right artwork while retaining the left preview");
      }
   }
   {
      float x = -100, y = -100, w = 1600, h = 1200;
      xmb->context_progress = 1;
      video.dims = VIDEO_SCALE_PACK(1080,1920);
      xmb_context_artwork_fit(xmb, &video, &x, &y, &w, &h);
      CHECK(x >= 8 && y >= 8 && w > 0 && h > 0
            && x + w < 1080 && y + h < 1920,
            "oversized previews fit the available context lane without clipping");
      xmb->use_ps3_layout = false;
      x = y = 10; w = 300; h = 200;
      xmb_context_artwork_fit(xmb, &video, &x, &y, &w, &h);
      CHECK(x == 10 && y == 10 && w == 300 && h == 200
            && xmb_context_artwork_alpha(xmb, false) == 1,
            "PSP layout retains its existing artwork geometry and opacity");
      xmb->use_ps3_layout = true;
      xmb->show_fullscreen_thumbnails = true;
      xmb_context_artwork_fit(xmb, &video, &x, &y, &w, &h);
      CHECK(x == 10 && y == 10 && w == 300 && h == 200
            && xmb_context_artwork_alpha(xmb, false) == 1,
            "fullscreen artwork is independent of contextual fitting");
   }
   xmb->show_fullscreen_thumbnails = false;
   xmb_context_clear(xmb);
}

static float xmb_test_options_hint_alpha(const xmb_handle_t *xmb,
      const menu_rows_t *list, size_t selection, retro_time_t now)
{
   struct menu_state *menu = menu_state_get_ptr();
   retro_time_t saved = menu->current_time_us;
   float alpha;
   menu->current_time_us = now;
   alpha = xmb_options_hint_alpha(xmb, list, selection);
   menu->current_time_us = saved;
   return alpha;
}

static void xmb_test_options_hint(xmb_handle_t *xmb, menu_rows_t *list)
{
   gfx_display_mesh_vertex_t vertices[7 + 3 * MENU_BUTTON_STROKE_VERTICES];
   xmb_options_hint_mesh_t triangle;
   unsigned i;
   unsigned expected_vertices = 6 + 3 * MENU_BUTTON_STROKE_VERTICES;
   unsigned saved_type = list->list[0].type;
   settings_t *settings = config_get_ptr();
   bool saved_auto = settings->bools.menu_xmb_controls_auto;
   unsigned saved_mode = settings->uints.menu_xmb_controls;
   settings->bools.menu_xmb_controls_auto = false;
   settings->uints.menu_xmb_controls = 0;
   xmb->use_ps3_layout = true;
   xmb->is_playlist = true;
   xmb->context_active = false;
   xmb->show_fullscreen_thumbnails = false;
   xmb->show_screensaver = false;
   xmb->media.mailbox.views[gfx_media_read_slot(&xmb->media.mailbox.slots)].statusbars_hidden = false;
   xmb->action_bar_last_activity = 1000000;
   list->list[0].type = FILE_TYPE_RPL_ENTRY;
   CHECK(xmb_test_options_hint_alpha(xmb, list, 0, 1000000) == 1,
         "playlist options must be discoverable after navigation");
   CHECK(xmb_test_options_hint_alpha(xmb, list, 0, 4750000) == 0.5f
         && xmb_test_options_hint_alpha(xmb, list, 0, 5000000) == 0,
         "options hint fades away after inactivity without reserving a control bar");
   CHECK(xmb_test_options_hint_alpha(xmb, list, 0, 999999) == 0,
         "clock reset cannot revive a stale options hint");
   CHECK(xmb_test_options_hint_alpha(xmb, NULL, 0, 1000000) == 0
         && xmb_test_options_hint_alpha(xmb, list, list->size, 1000000) == 0,
         "empty or replaced lists must not advertise an unavailable action");
   list->list[0].type = FILE_TYPE_PLAIN;
   CHECK(xmb_test_options_hint_alpha(xmb, list, 0, 1000000) == 0,
         "ordinary files do not advertise playlist options");
   {
      menu_file_list_cbs_t folder;
      void *saved_binding = list->list[0].actiondata;
      memset(&folder, 0, sizeof(folder));
      folder.enum_idx = MENU_ENUM_LABEL_PLAYLIST_VIEW_FOLDER;
      list->list[0].type = FILE_TYPE_DIRECTORY;
      list->list[0].actiondata = &folder;
      CHECK(xmb_test_options_hint_alpha(xmb, list, 0, 1000000) == 1,
            "group folders advertise the Options action needed to return to All");
      {
         xmb_action_bar_t bar;
         bool active = xmb->action_bar_active;
         struct menu_state *menu = menu_state_get_ptr();
         retro_time_t saved_time = menu->current_time_us;
         menu->current_time_us = xmb->action_bar_last_activity;
         settings->uints.menu_xmb_controls = 1;
         xmb->action_bar_active = true;
         xmb_action_bar_layout(xmb, VIDEO_SCALE_PACK(1280,720), &bar);
         CHECK(bar.count == 3 && bar.actions[2] == MENU_ACTION_SELECT
               && bar.labels[2] == MSG_OZONE_CONFIRM_OPTIONS,
               "the optional bottom bar exposes folder Options without replacing Search");
         settings->uints.menu_xmb_controls = 0;
         xmb->action_bar_active = active;
         menu->current_time_us = saved_time;
      }
      list->list[0].actiondata = saved_binding;
   }
   list->list[0].type = FILE_TYPE_RPL_ENTRY;
   xmb->context_active = true;
   CHECK(xmb_test_options_hint_alpha(xmb, list, 0, 1000000) == 0,
         "open options suppress the options hint");
   xmb->context_active = false;
   xmb->show_fullscreen_thumbnails = true;
   CHECK(xmb_test_options_hint_alpha(xmb, list, 0, 1000000) == 0,
         "fullscreen artwork retains its own controls");
   xmb->show_fullscreen_thumbnails = false;
   settings->bools.menu_xmb_controls_auto = true;
   xmb->controls_input = 2;
   CHECK(xmb_test_options_hint_alpha(xmb, list, 0, 1000000) == 0,
         "pointer controls must not compete with a controller hint");
   xmb->controls_input = 1;
   CHECK(xmb_test_options_hint_alpha(xmb, list, 0, 1000000) == 1,
         "controller input restores contextual discoverability");
   xmb->use_ps3_layout = false;
   CHECK(xmb_test_options_hint_alpha(xmb, list, 0, 1000000) == 0,
         "PSP layout is independent of the PS3 hint");
   menu_button_glyph_set(&triangle.glyph, "Triangle");
   triangle.glyph.x = 100; triangle.glyph.y = 100; triangle.glyph.size = 12;
   triangle.glyph.width = 1280; triangle.glyph.height = 720;
   triangle.glyph.rgba[0] = 15; triangle.glyph.rgba[1] = 30;
   triangle.glyph.rgba[2] = 45; triangle.glyph.rgba[3] = 128;
   triangle.left = 98; triangle.top = 98; triangle.right = 200; triangle.bottom = 116;
   vertices[expected_vertices].rgba[3] = 37;
   CHECK(xmb_options_hint_mesh_write(&triangle, vertices) == expected_vertices
         && vertices[expected_vertices].rgba[3] == 37,
         "triangle stream writes exactly its promised vertex count");
   for (i = 6; i < expected_vertices; i++)
      CHECK(vertices[i].x >= -1 && vertices[i].x <= 1
            && vertices[i].y >= -1 && vertices[i].y <= 1
            && vertices[i].rgba[0] == 15
            && vertices[i].rgba[3] == ((i - 6) % MENU_BUTTON_STROKE_VERTICES < 2
                  || (i - 6) % MENU_BUTTON_STROKE_VERTICES == 4
                  || (i - 6) % MENU_BUTTON_STROKE_VERTICES == 14
                  || (i - 6) % MENU_BUTTON_STROKE_VERTICES == 15
                  || (i - 6) % MENU_BUTTON_STROKE_VERTICES == 17 ? 0 : 128),
            "triangle stream preserves the menu tint and bounded geometry");
   CHECK(vertices[0].rgba[0] == 255 && vertices[0].rgba[3] == 57,
         "dark text receives a light translucent options backing");
   triangle.glyph.rgba[0] = triangle.glyph.rgba[1] = triangle.glyph.rgba[2] = 240;
   xmb_options_hint_mesh_write(&triangle, vertices);
   CHECK(vertices[0].rgba[0] == 0 && vertices[6].rgba[0] == 240,
         "light text receives a dark backing without losing its tint");
   menu_button_glyph_set(&triangle.glyph, "Custom");
   vertices[6].rgba[3] = 37;
   CHECK(xmb_options_hint_mesh_write(&triangle, vertices) == 6
         && vertices[6].rgba[3] == 37,
         "text legends write only the backing into the vertex lend");
   menu_button_glyph_set(&triangle.glyph, "Triangle");
   triangle.glyph.rgba[3] = 0;
   xmb_options_hint_mesh_write(&triangle, vertices);
   CHECK(vertices[0].rgba[3] == 0 && vertices[6].rgba[3] == 0,
         "options backing and triangle disappear together");
   list->list[0].type = saved_type;
   settings->bools.menu_xmb_controls_auto = saved_auto;
   settings->uints.menu_xmb_controls = saved_mode;
   xmb->use_ps3_layout = true;
}

static void xmb_test_context_footer(xmb_handle_t *xmb)
{
   static const unsigned sizes[][3] = {{320,240,8},{640,480,32},{1280,720,90}};
   settings_t *settings = config_get_ptr();
   bool saved_auto = settings->bools.menu_xmb_controls_auto;
   unsigned saved_mode = settings->uints.menu_xmb_controls;
   float saved_size = xmb->font_size;
   unsigned i;
   xmb_context_layout_t visible, hidden, contextual;
   xmb_context_clear(xmb);
   xmb->context_progress = 1;
   settings->bools.menu_xmb_controls_auto = false;
   for (i = 0; i < ARRAY_SIZE(sizes); i++)
   {
      unsigned dims = VIDEO_SCALE_PACK(sizes[i][0], sizes[i][1]);
      int bar_y, band, bottom;
      xmb->font_size = sizes[i][2];
      settings->uints.menu_xmb_controls = 1;
      xmb->action_bar_active = true;
      xmb_context_layout(xmb, dims, 0, &visible);
      bar_y = sizes[i][1] - XMB_ACTION_BAR_HEIGHT(xmb->font_size, sizes[i][1]);
      band = (int)MAX(24.0f, xmb->font_size * 1.5f);
      bottom = visible.y + visible.rows * visible.row_height;
      CHECK(bottom + band <= bar_y,
            "touch options and their lower paging target stay above the control bar");
      CHECK(xmb_context_scroll_direction(xmb, dims, 0, 100,
               visible.x + 1, bottom + 1, visible.x + 1, bottom + 1,
               MENU_INPUT_GESTURE_TAP) == 1,
            "lower paging remains tappable outside the footer");
      xmb->action_bar_active = false;
      xmb_context_layout(xmb, dims, 0, &hidden);
      CHECK(hidden.rows == visible.rows && hidden.y == visible.y,
            "control-bar inactivity must not reflow the options viewport");
      settings->uints.menu_xmb_controls = 0;
      xmb_context_layout(xmb, dims, 0, &contextual);
      CHECK(contextual.rows >= hidden.rows,
            "controller mode retains its available options space");
   }
   settings->bools.menu_xmb_controls_auto = saved_auto;
   settings->uints.menu_xmb_controls = saved_mode;
   xmb->font_size = saved_size;
   xmb_context_clear(xmb);
}

static void xmb_test_context_ticker(xmb_handle_t *xmb)
{
   gfx_animation_t *animation = anim_get_ptr();
   uint64_t saved_step = animation->ticker_idx;
   uint64_t saved_pixel = animation->ticker_pixel_idx;
   video_frame_info_t video = {0};
   xmb_context_clear(xmb);
   video.dims = VIDEO_SCALE_PACK(640,480);
   xmb->font_size = 20;
   xmb->font_glyph_width = 10;
   animation->ticker_idx = 100;
   animation->ticker_pixel_idx = 10000;
   xmb_context_focus_update(xmb, video.dims, 0, false);
   expected_caption = "A very long options label that must start at its beginning";
   video.menu.flags = VIDEO_MENU_FLAG_TICKER_SMOOTH;
   caption_ticker_index = UINT64_MAX;
   xmb_draw_fitted_label(xmb, &video, false, expected_caption, 8, 120,
         80, 1, 1, false, true, &xmb->context_ticker);
   CHECK(caption_ticker_index == 0, "new option focus starts its smooth ticker at the beginning");
   animation->ticker_idx += 4;
   animation->ticker_pixel_idx += 50;
   xmb_context_focus_update(xmb, video.dims, 0, false);
   xmb_draw_fitted_label(xmb, &video, false, expected_caption, 8, 120,
         80, 1, 1, false, true, &xmb->context_ticker);
   CHECK(caption_ticker_index == 50, "unchanged option focus keeps scrolling without restarting");
   video.menu.flags = 0;
   xmb_draw_fitted_label(xmb, &video, false, expected_caption, 8, 120,
         80, 1, 1, false, true, &xmb->context_ticker);
   CHECK(caption_ticker_index == 4, "character ticker uses the same local focus lifetime");
   xmb_context_focus_update(xmb, video.dims, 1, false);
   xmb_draw_fitted_label(xmb, &video, false, expected_caption, 8, 120,
         80, 1, 1, false, true, &xmb->context_ticker);
   CHECK(caption_ticker_index == 0, "moving to another option restarts its label");
   animation->ticker_idx = animation->ticker_pixel_idx = 0;
   xmb_context_focus_update(xmb, video.dims, 1, false);
   animation->ticker_idx = 2;
   xmb_draw_fitted_label(xmb, &video, false, expected_caption, 8, 120,
         80, 1, 1, false, true, &xmb->context_ticker);
   CHECK(caption_ticker_index == 2, "animation counter reset does not freeze focused text");
   expected_caption = NULL;
   animation->ticker_idx = saved_step;
   animation->ticker_pixel_idx = saved_pixel;
   xmb_context_clear(xmb);
}

static int xmb_test_context_caption_label(menu_rows_t *list,
      unsigned type, unsigned i, const char *label, const char *path,
      char *text, size_t length)
{
   (void)list;
   (void)type;
   (void)i;
   (void)label;
   (void)path;
   strlcpy(text, "Generated options caption", length);
   return 0;
}

static void xmb_test_context_captions(xmb_handle_t *xmb)
{
   video_frame_info_t video = {0};
   menu_rows_t list = {0};
   struct menu_row row = {0};
   menu_file_list_cbs_t cbs = {0};
   bool saved_ps3 = xmb->use_ps3_layout;
   xmb_context_clear(xmb);
   video.dims = VIDEO_SCALE_PACK(1280,720);
   list.list = &row;
   list.size = 1;
   row.path = "Run";
   row.label = "internal-action-name";
   row.type = FILE_TYPE_PLAYLIST_ENTRY;
   row.actiondata = &cbs;
   cbs.enum_idx = MSG_UNKNOWN;
   menu_cbs_init_bind_label(&cbs, row.path, row.label, row.type, 0);
   cbs.action_get_value = xmb_test_value;
   xmb->context_active = true;
   xmb->context_progress = 1;
   xmb->alpha = 1;
   xmb->font_size = 24;
   xmb->font_glyph_width = 12;
   xmb->use_ps3_layout = true;
   expected_caption = row.path;
   caption_draws = value_requests = 0;
   caption_borrowed = false;
   xmb_draw_context_panel(xmb, &video, false, NULL, disp_get_ptr(), &list, 0, NULL);
   CHECK(caption_draws == 1u && caption_borrowed && !*xmb->draw_entry.path,
         "options borrow the live list caption without copying it to entry scratch");
   CHECK(value_requests == 0, "caption-only options do not request unused values");
   CHECK(fabsf(caption_x - 892) < 0.001f,
         "PS3 option captions use the reference inset from the panel edge");
   xmb->use_ps3_layout = saved_ps3;
   MENU_ENTRY_INITIALIZE(xmb->draw_entry);
   xmb->draw_entry.path_buffer = xmb->draw_fields.path;
   xmb->draw_entry.rich_label = xmb->draw_title;
   CHECK(menu_entry_get_draw(&xmb->draw_entry, 0, &list) == xmb->draw_entry.path
         && string_is_equal(xmb->draw_entry.path, row.path) && value_requests == 1,
         "ordinary row draws retain their representation callback fallback");
   cbs.action_label = xmb_test_context_caption_label;
   expected_caption = xmb->draw_entry.rich_label;
   caption_draws = 0;
   caption_borrowed = false;
   xmb_draw_context_panel(xmb, &video, false, NULL, disp_get_ptr(), &list, 0, NULL);
   CHECK(caption_draws == 1u && caption_borrowed
         && string_is_equal(expected_caption, "Generated options caption"),
         "generated options captions still draw from resolver-owned scratch");
   cbs.action_label = NULL;
   row.path = "";
   row.type = MENU_SETTING_ACTION_CORE_OPTIONS;
   cbs.enum_idx = MENU_ENUM_LABEL_CORE_OPTIONS;
   menu_cbs_init_bind_get_string_representation(&cbs, row.path, row.label, row.type, 0);
   expected_caption = xmb->draw_fields.path;
   caption_draws = 0;
   caption_borrowed = false;
   xmb_draw_context_panel(xmb, &video, false, NULL, disp_get_ptr(), &list, 0, NULL);
   CHECK(caption_draws == 1u && caption_borrowed
         && string_is_equal(expected_caption, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CORE_OPTIONS)),
         "empty-path core options retain their generated localized caption");
   row.type = FILE_TYPE_PLAYLIST_ENTRY;
   cbs.enum_idx = MSG_UNKNOWN;
   cbs.action_get_value = xmb_test_value;
   row.path = "A very long options caption that must still scroll when selected";
   expected_caption = row.path;
   video.menu.flags = VIDEO_MENU_FLAG_TICKER_SMOOTH;
   caption_field = 0;
   xmb_draw_context_panel(xmb, &video, false, NULL, disp_get_ptr(), &list, 0, NULL);
   CHECK(caption_field > 0, "long live captions reach the fitted-label ticker by borrow");
   row.path = NULL;
   cbs.action_get_value = NULL;
   caption_draws = 0;
   xmb_draw_context_panel(xmb, &video, false, NULL, disp_get_ptr(), &list, 0, NULL);
   CHECK(caption_draws == 0, "an absent option caption is not drawn");
   expected_caption = NULL;
   xmb_context_clear(xmb);
}

static void xmb_test_text_contrast(void)
{
   static const unsigned cases[][4] = {
      {0, 0, 0, 0}, {255, 255, 255, 1},
      {127, 127, 127, 0}, {128, 128, 128, 1},
      {255, 0, 0, 0}, {0, 0, 255, 0}, {48, 80, 224, 0},
      {0, 255, 0, 1}, {0, 255, 255, 1}, {255, 255, 0, 1},
      {255, 0, 255, 0}
   };
   unsigned i;
   for (i = 0; i < ARRAY_SIZE(cases); i++)
      CHECK(xmb_text_is_light(cases[i][0], cases[i][1], cases[i][2])
            == (bool)cases[i][3],
            "plastic text and its backing share perceived brightness, including saturated colors");
}

static void xmb_test_context_surface(xmb_handle_t *xmb)
{
   video_frame_info_t video = {0};
   float color[16] = {0};
   unsigned i;
   video.dims = VIDEO_SCALE_PACK(1280,720);
   video.menu.font_color_red = video.menu.font_color_green = video.menu.font_color_blue = 255;
   xmb->font_size = 24;
   xmb->use_ps3_layout = false;
   surface_audit = surface_borrowed = true;
   surface_colors = color;
   surface_calls = 0;
   xmb_draw_context_surface(xmb, &video, NULL, disp_get_ptr(), 800, 0,
         VIDEO_SCALE_PACK(480,720), 1, true, color);
   CHECK(surface_calls == 1 && surface_bottom == 0.82f && surface_top == 0.82f,
         "disabled plastic effect preserves the flat context panel");
   video.menu.flags = VIDEO_MENU_FLAG_XMB_PLASTIC_EFFECT_ENABLE;
   surface_calls = 0;
   xmb_draw_context_surface(xmb, &video, NULL, disp_get_ptr(), 800, 0,
         VIDEO_SCALE_PACK(480,720), 1, true, color);
   CHECK(surface_calls == 2 && surface_bottom > surface_top
         && surface_left > surface_right && surface_right == 0,
         "plastic context panel has a shaded face and fading glass lip");
   surface_calls = 0;
   xmb_draw_context_surface(xmb, &video, NULL, disp_get_ptr(), 810, 200,
         VIDEO_SCALE_PACK(460,36), 0.5f, false, color);
   CHECK(surface_calls == 2 && surface_top > surface_bottom
         && fabsf(surface_top - 0.09f) < 0.00001f
         && fabsf(surface_left - 0.10f) < 0.00001f,
         "plastic focus highlight and bevel follow the panel fade");
   surface_calls = 0;
   xmb_draw_context_surface(xmb, &video, NULL, disp_get_ptr(), 810, 200,
         VIDEO_SCALE_PACK(460,36), 0, false, color);
   CHECK(surface_calls == 0 && surface_borrowed,
         "invisible surfaces do not draw and surfaces reuse caller-owned colors");
   video.menu.flags = 0;
   video.menu.font_color_red = video.menu.font_color_green = video.menu.font_color_blue = 0;
   for (i = 0; i < 16; i += 4)
      color[i] = color[i + 1] = color[i + 2] = 1;
   surface_calls = 0;
   xmb_draw_context_surface(xmb, &video, NULL, disp_get_ptr(), 800, 0,
         VIDEO_SCALE_PACK(480,720), 1, true, color);
   CHECK(surface_calls == 1 && color[0] == 1,
         "light context backgrounds retain their contrast with dark text");
   xmb->use_ps3_layout = true;
   surface_calls = 0;
   xmb_draw_context_surface(xmb, &video, NULL, disp_get_ptr(), 800, 0,
         VIDEO_SCALE_PACK(480,720), 1, true, color);
   CHECK(surface_calls == 6 && surface_bottom <= 0.42f && surface_top <= 0.34f
         && surface_bottom > surface_top && surface_left > 0 && surface_right == 0,
         "PS3 panel keeps the background visible with a soft glass boundary even without plastic icons");
   surface_calls = 0;
   xmb_draw_context_surface(xmb, &video, NULL, disp_get_ptr(), 810, 200,
         VIDEO_SCALE_PACK(460,36), 1, false, color);
   CHECK(surface_calls == 0,
         "PS3 selection uses text glow without a rectangular row wash");
   CHECK(invalid_quads == 0, "context surfaces use valid bounded geometry");
   surface_audit = false;
   surface_colors = NULL;
}

static void xmb_test_options_reflection(void)
{
   static xmb_handle_t state;
   static const unsigned widths[] = {40, 100, 400, 600, 1200};
   video_frame_info_t video;
   float color[16];
   unsigned size, step, i;
   memset(&state, 0, sizeof(state));
   memset(&video, 0, sizeof(video));
   video.dims = VIDEO_SCALE_PACK(1280, 720);
   video.menu.font_color_red = video.menu.font_color_green = video.menu.font_color_blue = 255;
   state.use_ps3_layout = true;
   state.font_size = 24;
   reflection_audit = true;
   for (size = 0; size < ARRAY_SIZE(widths); size++)
   for (step = 0; step <= 10; step++)
   {
      float alpha = step * 0.1f;
      reflection_width = widths[size];
      memset(color, 0, sizeof(color));
      memset(reflection_samples, 0, sizeof(reflection_samples));
      xmb_draw_context_surface(&state, &video, NULL, disp_get_ptr(), 0, 0,
            VIDEO_SCALE_PACK(reflection_width, 720), alpha, true, color);
      CHECK(reflection_samples[1] >= 0.18f * alpha
            && reflection_samples[1] <= 0.34f * alpha,
            "PS3 Options reflection extends beyond the narrow edge lip");
      CHECK(reflection_samples[2] >= 0.10f * alpha
            && reflection_samples[2] < reflection_samples[1] + 0.00001f,
            "PS3 Options reflection has a broad fading shoulder");
      CHECK(reflection_samples[3] == 0 && reflection_samples[4] == 0,
            "PS3 Options reflection leaves the far side clear");
      for (i = 0; i < ARRAY_SIZE(reflection_samples); i++)
         CHECK(reflection_samples[i] >= 0 && reflection_samples[i] <= 1,
               "panel reflection remains bounded throughout its fade");
   }
   reflection_audit = false;
}

static bool xmb_test_blur_rect(void *data, unsigned video_dims,
      int x, int y, unsigned dims, float alpha, float dim)
{
   (void)data;
   (void)video_dims;
   blur_calls++;
   blur_x = x; blur_y = y; blur_dims = dims;
   blur_alpha = alpha; blur_dim = dim;
   return blur_available;
}

static void xmb_test_context_blur(xmb_handle_t *xmb)
{
   video_frame_info_t video = {0};
   gfx_display_ctx_driver_t backend = {0};
   gfx_display_t *display = disp_get_ptr();
   gfx_display_ctx_driver_t *saved = display->dispctx;
   xmb_context_layout_t layout;
   video.dims = VIDEO_SCALE_PACK(1280,720);
   video.menu.flags = VIDEO_MENU_FLAG_XMB_PLASTIC_EFFECT_ENABLE;
   video.menu.backdrop_blur = true;
   backend.blur_rect = xmb_test_blur_rect;
   display->dispctx = &backend;
   xmb_context_clear(xmb);
   xmb->alpha = 0.5f;
   xmb->context_progress = 1;
   xmb_context_layout(xmb, video.dims, 0, &layout);
   blur_calls = 0;
   blur_available = true;
   xmb_draw_context_blur(xmb, &video, NULL, display, &layout);
   CHECK(blur_calls == 1 && blur_x == layout.x && blur_y == 0
         && VIDEO_SCALE_W(blur_dims) == (unsigned)layout.width
         && VIDEO_SCALE_H(blur_dims) == 720 && blur_alpha == 0.5f && blur_dim == 0,
         "settled plastic options blur only their backdrop without extra dimming");
   blur_calls = 0;
   xmb->context_progress = 0.5f;
   xmb_draw_context_blur(xmb, &video, NULL, display, &layout);
   xmb->context_progress = 1;
   xmb->context_closing = true;
   xmb_draw_context_blur(xmb, &video, NULL, display, &layout);
   CHECK(blur_calls == 0, "sliding options do not resize blur targets");
   xmb->context_closing = false;
   video.menu.msgbox = "modal";
   xmb_draw_context_blur(xmb, &video, NULL, display, &layout);
   CHECK(blur_calls == 0, "a modal backdrop does not compete with context blur targets");
   video.menu.msgbox = NULL;
   video.menu.backdrop_blur = false;
   xmb_draw_context_blur(xmb, &video, NULL, display, &layout);
   video.menu.backdrop_blur = true;
   video.menu.flags = 0;
   xmb_draw_context_blur(xmb, &video, NULL, display, &layout);
   CHECK(blur_calls == 0, "context blur requires both appearance preferences");
   video.menu.flags = VIDEO_MENU_FLAG_XMB_PLASTIC_EFFECT_ENABLE;
   blur_available = false;
   xmb_draw_context_blur(xmb, &video, NULL, display, &layout);
   CHECK(blur_calls == 1, "unavailable backend blur leaves surface rendering free to continue");
   backend.blur_rect = NULL;
   xmb_draw_context_blur(xmb, &video, NULL, display, &layout);
   CHECK(blur_calls == 1, "drivers without blur keep their ordinary surface path");
   display->dispctx = saved;
   xmb->alpha = 1;
   xmb_context_clear(xmb);
}

static void xmb_test_parent_draw(gfx_display_ctx_draw_t *draw,
      void *data, unsigned dims)
{
   (void)data;
   (void)dims;
   if (draw->texture == 111)
   {
      parent_icon_draws++;
      parent_icon_alpha = draw->coords->color[3];
      parent_icon_x = VIDEO_POS_X(draw->pos) + VIDEO_SCALE_W(draw->dims) * 0.5f;
   }
   else if (draw->texture == 222)
   {
      passive_icon_draws++;
      passive_icon_alpha = draw->coords->color[3];
      passive_icon_x = VIDEO_POS_X(draw->pos) + VIDEO_SCALE_W(draw->dims) * 0.5f;
   }
   else if (draw->texture == 333)
   {
      if (back_arrow_draws < 12)
         back_arrow_halo += draw->coords->color[3];
      back_arrow_draws++;
      back_arrow_alpha = draw->coords->color[3];
   }
}

static const struct font_glyph *xmb_test_triangle_glyph(void *data, uint32_t code)
{
   static struct font_glyph glyph;
   (void)data;
   glyph.dims = VIDEO_SCALE_PACK(20, 24);
   glyph.draw_offset_x = 1; glyph.draw_offset_y = -18;
   return (code == 0x25c0 || code == 0x25b2 || code == 0x25bc)
         && !triangle_missing ? &glyph : NULL;
}

static void xmb_test_options_paging_glyphs(void)
{
   static xmb_handle_t state;
   static struct menu_row rows[40];
   menu_rows_t list = {0};
   video_frame_info_t video = {0};
   font_renderer_t renderer = {0};
   font_data_t font = {0};
   xmb_context_layout_t layout;
   unsigned mode;
   renderer.get_glyph = xmb_test_triangle_glyph;
   font.renderer = &renderer;
   state.font = &font;
   state.font_size = 24;
   state.alpha = 0.8f;
   state.context_active = true;
   state.assets_missing = true;
   list.list = rows; list.size = ARRAY_SIZE(rows);
   video.dims = VIDEO_SCALE_PACK(1280,720);
   for (mode = 0; mode < 4; mode++)
   {
      state.use_ps3_layout = mode != 3;
      triangle_missing = mode == 2;
      state.context_progress = mode == 1 ? 0.5f : 1;
      state.context_first = 1;
      state.context_option = 1;
      xmb_context_layout(&state, video.dims, 1, &layout);
      paging_draws = paging_fallbacks = 0;
      xmb_draw_context_panel(&state, &video, false, NULL, disp_get_ptr(), &list, 1, NULL);
      if (mode < 2)
      {
         float size = state.font_size * layout.font_scale * 0.65f;
         CHECK(paging_draws == 2 && !paging_fallbacks,
               "PS3 Options uses filled triangles for both paging directions");
         CHECK(fabsf(paging_scale * 24 - size) < 0.001f
               && fabsf(paging_x[0] + 11 * paging_scale
                  - (layout.x + 12 + size * 0.5f)) < 0.001f
               && paging_x[0] == paging_x[1],
               "paging ink is small and aligned with the Options text inset throughout the slide");
         CHECK(paging_y[0] < layout.y
               && paging_y[1] > layout.y + layout.rows * layout.row_height
               && fabsf(paging_alpha - state.alpha * state.context_progress * 0.55f) < 0.001f,
               "paging cues surround the visible rows and follow menu and panel opacity");
      }
      else
         CHECK(!paging_draws && paging_fallbacks == 2,
               "missing triangle glyphs and PSP retain functional paging fallbacks");
   }
   triangle_missing = false;
}

static void xmb_test_settings_parent(void)
{
   static xmb_handle_t handle;
   static menu_file_list_cbs_t cbs[2];
   static struct menu_row rows[2];
   menu_rows_t list = {0};
   video_frame_info_t video = {0};
   gfx_display_ctx_driver_t backend = {0};
   gfx_display_t *display = disp_get_ptr();
   gfx_display_ctx_driver_t *saved = display->dispctx;
   gfx_surface_t active = {0}, passive = {0}, arrow = {0};
   math_matrix_4x4 matrix;
   unsigned step, cycle;
   float halo[5];
   memset(&handle, 0, sizeof(handle));
   handle.tabs[0] = XMB_SYSTEM_TAB_SETTINGS;
   handle.use_ps3_layout = true;
   handle.show_horizontal_list = true;
   handle.depth = 1;
   handle.alpha = 1;
   handle.icon_size = 100;
   handle.font_size = 24;
   handle.last_scale_factor = 1;
   handle.margins_screen_left = 200;
   handle.margins_screen_top = 200;
   handle.icon_spacing_horizontal = 200;
   handle.icon_spacing_vertical = 60;
   handle.active_item_factor = 2;
   handle.under_item_offset = 3;
   handle.submenu_from_depth = 1;
   cbs[0].enum_idx = MENU_ENUM_LABEL_VIDEO_SETTINGS;
   cbs[1].enum_idx = MENU_ENUM_LABEL_AUDIO_SETTINGS;
   rows[0].actiondata = &cbs[0]; rows[1].actiondata = &cbs[1];
   list.list = rows; list.size = 2;
   xmb_cache_parent_icons(&handle, &list, 0, 1);
   CHECK(handle.parent_icons[0].count == 2 && !handle.parent_icons[0].selected,
         "outgoing Settings rows retain bounded semantic icon identifiers");
   cbs[0].enum_idx = MSG_UNKNOWN;
   cbs[1].enum_idx = MSG_UNKNOWN;
   active.handle = 111; passive.handle = 222; arrow.handle = 333;
   handle.textures.list[XMB_TEXTURE_VIDEO] = &active;
   handle.textures.list[XMB_TEXTURE_AUDIO] = &passive;
   handle.textures.list[XMB_TEXTURE_ARROW] = &arrow;
   for (step = 0; step < 16; step++)
      handle.item_color_base[step] = 1;
   video.dims = VIDEO_SCALE_PACK(1280,720);
   video.menu.flags = VIDEO_MENU_FLAG_XMB_ENTRY_ICONS;
   video.menu.font_color_red = video.menu.font_color_green = video.menu.font_color_blue = 255;
   backend.draw = xmb_test_parent_draw;
   backend.handles_transform = true;
   display->dispctx = &backend;
   handle.depth = 2;
   handle.system_tab_end = 1;
   handle.tabs[1] = XMB_SYSTEM_TAB_MAIN;
   handle.categories_active_alpha = 1;
   handle.categories_passive_alpha = 0.5f;
   handle.categories_active_zoom = 1;
   handle.categories_passive_zoom = 0.5f;
   xmb_list_open_horizontal_list(&handle, false);
   CHECK(handle.main_menu_node.alpha == 0 && handle.settings_tab_node.alpha == 1,
         "PS3 Settings hides inactive categories while retaining the selected category");
   handle.depth = 3;
   xmb_list_open_horizontal_list(&handle, false);
   CHECK(handle.main_menu_node.alpha == 0, "nested Settings keeps inactive categories hidden");
   handle.depth = 1;
   xmb_list_open_horizontal_list(&handle, false);
   CHECK(handle.main_menu_node.alpha == 0.5f, "returning to the root restores inactive categories");
   handle.depth = 2;
   handle.context_active = true;
   xmb_list_open_horizontal_list(&handle, false);
   CHECK(handle.main_menu_node.alpha == 0.5f, "Options retains its separate category presentation");
   handle.context_active = false;
   xmb_list_open_horizontal_list(&handle, false);
   {
      retro_time_t saved_now = anim_get_ptr()->cur_time;
      retro_time_t saved_old = anim_get_ptr()->old_time;
      retro_time_t now = MAX((retro_time_t)1000000, anim_get_ptr()->cur_time);
      float partial;
      handle.depth = 1;
      xmb_list_open_horizontal_list(&handle, false);
      gfx_animation_update(now, false, 1, video.dims);
      handle.depth = 2;
      xmb_list_open_horizontal_list(&handle, true);
      gfx_animation_update(now += 30000, false, 1, video.dims);
      partial = handle.main_menu_node.alpha;
      CHECK(partial > 0 && partial < 0.5f,
            "inactive categories fade continuously on submenu entry");
      handle.depth = 1;
      xmb_list_open_horizontal_list(&handle, true);
      CHECK(handle.main_menu_node.alpha == partial,
            "reversing submenu entry preserves the visible category opacity");
      gfx_animation_update(now += 1000000, false, 1, video.dims);
      CHECK(handle.main_menu_node.alpha == 0.5f,
            "reversed category fade settles at the root opacity");
      handle.depth = 2;
      xmb_list_open_horizontal_list(&handle, true);
      gfx_animation_update(now += 1000000, false, 1, video.dims);
      CHECK(handle.main_menu_node.alpha == 0 && handle.settings_tab_node.alpha == 1,
            "settled Settings keeps only its selected category visible");
      anim_get_ptr()->cur_time = saved_now;
      anim_get_ptr()->old_time = saved_old;
   }
   for (step = 1; step <= 4; step++)
   {
      float progress = step * 0.25f;
      handle.x = -220 * progress;
      handle.submenu_progress = progress;
      parent_icon_draws = passive_icon_draws = back_arrow_draws = 0;
      xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, true);
      CHECK(xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, false),
            "PS3 Settings uses the retained parent column");
      CHECK(parent_icon_draws == 1 && passive_icon_draws == 1,
            "entry icons stay single crisp draws with no glow");
      CHECK(fabsf(parent_icon_x - (400 - 220 * progress)) <= 1
            && fabsf(passive_icon_x - (400 - 110 * progress)) <= 1,
            "neighboring icons slide into the back arrow column");
      CHECK(back_arrow_draws == 13 && back_arrow_alpha == progress,
            "back arrow has a bounded halo and crisp fading foreground");
   }
   video.menu.xmb_hide_submenu_background_icons = true;
   parent_icon_draws = passive_icon_draws = back_arrow_draws = 0;
   xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, true);
   xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, false);
   CHECK(parent_icon_draws == 1 && !passive_icon_draws && back_arrow_draws == 13,
         "background icon option preserves the selected parent and back cue");
   video.menu.xmb_hide_submenu_background_icons = false;
   parent_icon_draws = passive_icon_draws = 0;
   xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, true);
   xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, false);
   CHECK(parent_icon_draws == 1 && passive_icon_draws == 1,
         "reenabling submenu backgrounds reuses the retained icon cache");
   video.menu.flags = 0;
   parent_icon_draws = passive_icon_draws = back_arrow_draws = 0;
   xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, true);
   xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, false);
   CHECK(!parent_icon_draws && !passive_icon_draws,
         "hidden entry icons stay hidden in the retained Settings parent");
   CHECK(back_arrow_draws == 13 && back_arrow_alpha == 1,
         "hiding entry icons preserves the glowing Settings back cue");
   video.menu.flags = VIDEO_MENU_FLAG_XMB_ENTRY_ICONS;
   for (cycle = 0; cycle < 10; cycle++)
   {
      for (step = 0; step < ARRAY_SIZE(halo); step++)
      {
         video.frame_time = (retro_time_t)cycle * 1200000 + step * 300000;
         back_arrow_draws = parent_icon_draws = 0;
         back_arrow_halo = 0;
         xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, false);
         halo[step] = back_arrow_halo;
         CHECK(back_arrow_draws == 13 && back_arrow_alpha == 1 && parent_icon_draws == 1,
               "idle arrow pulse leaves its crisp foreground and parent icon steady");
         CHECK(fabsf(halo[step] - 0.64f * xmb_focus_pulse(video.frame_time)) < 0.0001f,
               "back arrow halo stays in phase with the selected title");
      }
      CHECK(halo[0] > halo[1] * 1.7f && halo[1] > halo[2] * 5,
            "back arrow halo brightens and dims while idle");
      CHECK(fabsf(halo[3] - halo[1]) < 0.0001f && fabsf(halo[4] - halo[0]) < 0.0001f,
            "back arrow glow repeats beyond its first pulse");
   }
   /* A quick Back/Confirm reversal restarts the tween clock while the
    * existing slide continues from its current position. */
   for (step = 1; step < 4; step++)
   {
      float openness = step * 0.25f;
      handle.x = -220 * openness;
      handle.submenu_progress = 0;
      handle.depth = 1;
      handle.submenu_from_depth = 2;
      back_arrow_draws = 0;
      xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, false);
      CHECK(back_arrow_draws == 13 && fabsf(back_arrow_alpha - openness) < 0.0001f,
            "returning mid-slide keeps the back arrow at its current opacity");
      handle.depth = 2;
      handle.submenu_from_depth = 1;
      back_arrow_draws = 0;
      xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, false);
      CHECK(back_arrow_draws == 13 && fabsf(back_arrow_alpha - openness) < 0.0001f,
            "reopening mid-slide keeps the back arrow at its current opacity");
   }
   handle.x = -220;
   handle.submenu_progress = 1;
   CHECK(fabsf(xmb_category_x(&handle, video.dims, 0) - 130) < 0.0001f
         && fabsf(xmb_category_x(&handle, video.dims, 1) - 528) < 0.0001f,
         "selected category moves left while passive categories stay near their root positions");
   handle.parent_icons[1] = handle.parent_icons[0];
   /* The back cue already exists at both ends of a nested transition. */
   handle.alpha = 0.6f;
   for (cycle = 0; cycle < 2; cycle++)
      for (step = 0; step <= 4; step++)
      {
         handle.depth = cycle ? 2 : 3;
         handle.submenu_from_depth = cycle ? 3 : 2;
         handle.submenu_progress = step * 0.25f;
         back_arrow_draws = 0;
         back_arrow_halo = 0;
         xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, false);
         CHECK(back_arrow_draws == 13 && fabsf(back_arrow_alpha - 0.6f) < 0.0001f,
               "nested Settings keeps its existing back arrow visible through entry and return");
         CHECK(fabsf(back_arrow_halo - 0.6f * 0.64f * xmb_focus_pulse(video.frame_time)) < 0.0001f,
               "nested navigation preserves the shared pulse and menu fade alpha");
      }
   handle.alpha = 1;
   handle.parent_icons[1].selected = 1;
   handle.items_passive_alpha = 0.5f;
   handle.depth = 2;
   handle.submenu_from_depth = 3;
   for (step = 0; step <= 4; step++)
   {
      float progress = step * 0.25f;
      handle.submenu_progress = progress;
      parent_icon_alpha = passive_icon_alpha = 0;
      xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, false);
      CHECK(fabsf(parent_icon_alpha - 0.75f * progress) < 0.0001f,
            "returning parent fades back in from its absent nested state");
      CHECK(fabsf(passive_icon_alpha - 0.75f * (1 - progress)) < 0.0001f,
            "outgoing nested parent fades out as it returns to the list");
      passive_icon_alpha = 0;
      xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, true);
      CHECK(fabsf(passive_icon_alpha - 0.22f * progress) < 0.0001f,
            "returning passive parent rows fade in with their selected parent");
   }
   handle.submenu_progress = 0.5f;
   video.menu.flags = 0;
   parent_icon_draws = passive_icon_draws = back_arrow_draws = 0;
   xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, true);
   xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, false);
   CHECK(!parent_icon_draws && !passive_icon_draws,
         "hidden entry icons suppress the incoming and outgoing nested parents");
   CHECK(back_arrow_draws == 13,
         "hidden nested parent icons retain the glowing back cue");
   video.menu.flags = VIDEO_MENU_FLAG_XMB_ENTRY_ICONS;
   handle.parent_icons[1].selected = 0;
   handle.parent_icons[0].icons[0].enum_idx = MSG_UNKNOWN;
   handle.depth = 3;
   handle.submenu_from_depth = 2;
   handle.submenu_progress = 0.5f;
   parent_icon_draws = 0;
   xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, false);
   CHECK(parent_icon_draws == 1 && fabsf(parent_icon_x - 290) <= 1,
         "nested parent movement has an intermediate position independent of category offset");
   active.handle = 444;
   parent_icon_draws = 0;
   xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, false);
   CHECK(!parent_icon_draws, "retained rows borrow replacement surfaces rather than stale handles");
   active.handle = 111;
   {
      font_renderer_t renderer = {0};
      font_data_t font = {0};
      renderer.get_glyph = xmb_test_triangle_glyph;
      font.renderer = &renderer;
      handle.font = handle.font_bloom = &font;
      for (step = 0; step < 5; step++)
      {
         video.frame_time = step * 300000;
         triangle_draws = back_arrow_draws = 0;
         xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, false);
         CHECK(triangle_draws == 2 && !back_arrow_draws,
               "PS3 back cue uses a filled glyph with one halo and one crisp foreground");
         CHECK(fabsf(triangle_x + 11 * triangle_scale - 290) < 0.001f
               && fabsf(triangle_y - 6 * triangle_scale - 320) < 0.001f,
               "triangle ink is centered on the back cue in both axes");
         CHECK(fabsf(triangle_scale * 24 - handle.font_size * 0.65f) < 0.001f,
               "triangle ink scales with the menu text");
         CHECK(triangle_alpha[1] == handle.alpha
               && fabsf(triangle_alpha[0] - handle.alpha * xmb_focus_pulse(video.frame_time)) < 0.001f,
               "triangle glow repeats in phase with the title without fading its foreground");
      }
      strlcpy(handle.last_font_path, FILE_PATH_UNKNOWN, sizeof(handle.last_font_path));
      video.menu.xmb_hide_selection_glow = true;
      triangle_draws = back_arrow_draws = 0;
      xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, false);
      CHECK(!triangle_draws && back_arrow_draws == 1,
            "bitmap font uses a single themed arrow when glow is disabled");
      video.menu.xmb_hide_selection_glow = false;
      handle.last_font_path[0] = 0;
      triangle_missing = true;
      back_arrow_draws = 0;
      xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, false);
      CHECK(back_arrow_draws == 13, "fonts without a triangle retain the themed back icon");
      triangle_missing = false;
      handle.font = handle.font_bloom = NULL;
   }
   handle.depth = 2;
   handle.submenu_from_depth = 1;
   handle.submenu_progress = 1;
   handle.x = -220;
   handle.parent_icons[0].icons[0].enum_idx = MENU_ENUM_LABEL_VIDEO_SETTINGS;
   handle.font_size = 24;
   video.dims = VIDEO_SCALE_PACK(1280,540);
   config_get_ptr()->bools.menu_xmb_controls_auto = false;
   config_get_ptr()->uints.menu_xmb_controls = 1;
   handle.action_bar_active = true;
   handle.action_bar_last_activity = menu_state_get_ptr()->current_time_us;
   passive_icon_draws = 0;
   xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, true);
   CHECK(!passive_icon_draws,
         "retained ancestor icons stop above the visible controls bar");
   handle.action_bar_active = false;
   passive_icon_draws = 0;
   xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, true);
   CHECK(passive_icon_draws == 1,
         "auto-hidden bar releases its ancestor icon space");
   handle.use_ps3_layout = false;
   CHECK(!xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, false),
         "PSP retains its existing parent rendering");
   display->dispctx = saved;
}

static void xmb_test_submenu_motion(void)
{
   static xmb_handle_t handle;
   struct menu_state *menu = menu_state_get_ptr();
   menu_list_t *saved_list = menu->entries.list;
   size_t saved_selection = menu->selection_ptr, saved_begin = menu->entries.begin;
   menu_rows_t stack = {0}, list = {0};
   menu_rows_t *stacks[] = {&stack}, *selections[] = {&list};
   menu_list_t lists = {0};
   retro_time_t now = MAX((retro_time_t)1000000, anim_get_ptr()->cur_time);
   uintptr_t tag;
   unsigned style;
   xmb_handle_t *retired;
   gfx_animation_ctx_entry_t animation = {0};
   memset(&handle, 0, sizeof(handle));
   lists.menu_stack = stacks; lists.menu_stack_size = 1;
   lists.selection_buf = selections; lists.selection_buf_size = 1;
   menu->entries.list = &lists; menu->selection_ptr = 0;
   handle.tabs[0] = XMB_SYSTEM_TAB_SETTINGS;
   handle.icon_size = 100; handle.use_ps3_layout = true;
   handle.allow_horizontal_animation = true;
   for (style = 0; style < 4; style++)
   {
      handle.depth = handle.old_depth = 2;
      handle.x = -220;
      stack.size = 3;
      gfx_animation_update(now += 1000000, false, 1, VIDEO_SCALE_PACK(1280,720));
      xmb_list_open(&handle, style, true, false);
      CHECK(handle.submenu_from_depth == 2 && !handle.submenu_progress,
            "nested Settings starts a parent tween at the outgoing depth");
      gfx_animation_update(now += 30000, false, 1, VIDEO_SCALE_PACK(1280,720));
      CHECK(handle.submenu_progress > 0 && handle.submenu_progress < 1,
            "nested Settings has a genuine intermediate tween frame");
      stack.size = 2;
      xmb_list_open(&handle, style, false, false);
      CHECK(handle.submenu_progress == 1 && handle.submenu_from_depth == 3,
            "disabled motion settles a reversed parent transition immediately");
      gfx_animation_update(now += 1000000, false, 1, VIDEO_SCALE_PACK(1280,720));
      CHECK(handle.submenu_progress == 1 && handle.x == -220,
            "cancelled transition writers cannot revive after reversal");
   }
   handle.use_ps3_layout = false;
   handle.depth = handle.old_depth = 1; handle.x = 0;
   stack.size = 2;
   xmb_list_open(&handle, 0, true, false);
   gfx_animation_update(now += 30000, false, 1, VIDEO_SCALE_PACK(1280,720));
   {
      float before_slide = handle.x;
      stack.size = 3;
      xmb_list_open(&handle, 0, true, false);
      CHECK(handle.x == before_slide, "PSP deep entry preserves the current slide position");
      gfx_animation_update(now += 30000, false, 1, VIDEO_SCALE_PACK(1280,720));
      CHECK(handle.x < before_slide && handle.x > -140,
            "PSP deep entry lets the unfinished horizontal slide continue");
   }
   stack.size = 4;
   xmb_list_open(&handle, 0, false, false);
   CHECK(handle.x == -140 && handle.submenu_progress == 1,
         "disabled PSP deep navigation settles at the PSP horizontal offset");
   tag = (uintptr_t)&handle.x; gfx_animation_kill_by_tag(&tag);
   tag = (uintptr_t)&handle.submenu_progress; gfx_animation_kill_by_tag(&tag);
   tag = (uintptr_t)&handle.horizontal_list; gfx_animation_kill_by_tag(&tag);
   retired = (xmb_handle_t*)calloc(1, sizeof(*retired));
   CHECK(retired != NULL, "allocate the submenu animation lifetime fixture");
   if (retired)
   {
      animation.subject = &retired->submenu_progress;
      animation.tag = (uintptr_t)&retired->submenu_progress;
      animation.target_value = 1;
      animation.duration = XMB_DELAY;
      animation.easing_enum = EASING_OUT_QUAD;
      gfx_animation_push(&animation);
      xmb_free(retired);
      free(retired);
      gfx_animation_update(now += 1000000, false, 1, VIDEO_SCALE_PACK(1280,720));
   }
   menu->entries.list = saved_list;
   menu->selection_ptr = saved_selection; menu->entries.begin = saved_begin;
}

static float reversal_x[4], reversal_y[4], reversal_alpha[4];

static void xmb_test_reversal_draw(gfx_display_ctx_draw_t *draw,
      void *userdata, unsigned dims)
{
   unsigned i;
   static const uintptr_t textures[] = {111,222,444,555};
   (void)userdata;
   (void)dims;
   for (i = 0; i < ARRAY_SIZE(textures); i++)
      if (draw->texture == textures[i])
      {
         reversal_x[i] = VIDEO_POS_X(draw->pos);
         reversal_y[i] = VIDEO_SCALE_H(dims) - VIDEO_POS_Y(draw->pos)
            - VIDEO_SCALE_H(draw->dims) * 0.5f;
         reversal_alpha[i] = draw->coords->color[3];
      }
}

static void xmb_test_submenu_reversal(void)
{
   static xmb_handle_t handle;
   struct menu_state *menu = menu_state_get_ptr();
   menu_list_t *saved_list = menu->entries.list;
   size_t saved_selection = menu->selection_ptr, saved_begin = menu->entries.begin;
   menu_rows_t stack = {0}, list = {0};
   menu_rows_t *stacks[] = {&stack}, *selections[] = {&list};
   menu_list_t lists = {0};
   video_frame_info_t video = {0};
   gfx_display_ctx_driver_t backend = {0};
   gfx_display_t *display = disp_get_ptr();
   gfx_display_ctx_driver_t *saved_backend = display->dispctx;
   static gfx_surface_t surfaces[4];
   static const unsigned textures[] = {XMB_TEXTURE_VIDEO, XMB_TEXTURE_AUDIO,
      XMB_TEXTURE_FOLDER, XMB_TEXTURE_FILE};
   static const uintptr_t handles[] = {111,222,444,555};
   math_matrix_4x4 matrix;
   retro_time_t now = MAX((retro_time_t)1000000, anim_get_ptr()->cur_time);
   float before_x[4], before_alpha[4];
   unsigned style, turn, i;
   uintptr_t tag;
   lists.menu_stack = stacks; lists.menu_stack_size = 1;
   lists.selection_buf = selections; lists.selection_buf_size = 1;
   menu->entries.list = &lists; menu->selection_ptr = 0;
   backend.draw = xmb_test_reversal_draw;
   backend.handles_transform = true;
   display->dispctx = &backend;
   video.dims = VIDEO_SCALE_PACK(1280,720);
   video.menu.flags = VIDEO_MENU_FLAG_XMB_ENTRY_ICONS;
   for (style = 0; style < 8; style++)
   {
      unsigned base_depth = style < 4 ? 2 : 3;
      memset(&handle, 0, sizeof(handle));
      handle.tabs[0] = XMB_SYSTEM_TAB_SETTINGS;
      handle.use_ps3_layout = handle.allow_horizontal_animation = true;
      handle.depth = handle.old_depth = base_depth;
      handle.submenu_from_depth = base_depth - 1; handle.submenu_progress = 1;
      handle.x = -220; handle.alpha = 0.8f;
      handle.icon_size = 100; handle.icon_spacing_vertical = 60;
      handle.icon_spacing_horizontal = 200; handle.margins_screen_left = 200;
      handle.active_item_factor = 2; handle.under_item_offset = 3;
      handle.items_passive_alpha = 0.5f;
      for (i = 0; i < 4; i++)
      {
         surfaces[i].handle = handles[i];
         handle.textures.list[textures[i]] = &surfaces[i];
      }
      for (i = 0; i < 2; i++)
      {
         handle.parent_icons[base_depth - 2 + i].count = 2;
         handle.parent_icons[base_depth - 2 + i].icons[0].enum_idx = i
            ? MENU_ENUM_LABEL_AUDIO_SETTINGS : MENU_ENUM_LABEL_VIDEO_SETTINGS;
         handle.parent_icons[base_depth - 2 + i].icons[1].type = i ? FILE_TYPE_PLAIN : FILE_TYPE_DIRECTORY;

      }
      gfx_animation_update(now += 1000000, false, 1, video.dims);
      stack.size = base_depth + 1;
      xmb_list_open(&handle, style % 4, true, false);
      for (turn = 0; turn < 8; turn++)
      {
         gfx_animation_update(now += turn % 3 ? 30000 : 0, false, 1, video.dims);
         memset(reversal_alpha, 0, sizeof(reversal_alpha));
         xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, true);
         xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, false);
         for (i = 0; i < 4; i++)
         {
            before_x[i] = reversal_x[i];
            before_alpha[i] = reversal_alpha[i];
         }
         stack.size = stack.size == base_depth + 1 ? base_depth : base_depth + 1;
         xmb_list_open(&handle, style % 4, true, false);
         memset(reversal_alpha, 0, sizeof(reversal_alpha));
         xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, true);
         xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, false);
         for (i = 0; i < 4; i++)
         {
            CHECK(fabsf(reversal_alpha[i] - before_alpha[i]) < 0.0001f,
                  "repeated nested reversals preserve each visible parent row opacity");
            if (before_alpha[i] > 0.0001f)
               CHECK(fabsf(reversal_x[i] - before_x[i]) <= 1,
                     "repeated nested reversals preserve parent and passive row positions");
         }
      }
      gfx_animation_update(now += 1000000, false, 1, video.dims);
      CHECK(handle.submenu_progress == 1, "retargeted parent tween reaches its settled endpoint");
      stack.size = base_depth;
      xmb_list_open(&handle, style % 4, false, false);
      CHECK(handle.submenu_progress == 1 && !handle.submenu_reversing,
            "disabling motion clears reversal origins and settles immediately");
      gfx_animation_update(now += 1000000, false, 1, video.dims);
      CHECK(handle.submenu_progress == 1,
            "retargeted writers cannot revive after motion is disabled");
   }
   tag = (uintptr_t)&handle.x; gfx_animation_kill_by_tag(&tag);
   tag = (uintptr_t)&handle.submenu_progress; gfx_animation_kill_by_tag(&tag);
   tag = (uintptr_t)&handle.horizontal_list; gfx_animation_kill_by_tag(&tag);
   display->dispctx = saved_backend;
   menu->entries.list = saved_list;
   menu->selection_ptr = saved_selection; menu->entries.begin = saved_begin;
}

static void xmb_test_root_parent_reversal(void)
{
   static xmb_handle_t handle;
   static gfx_surface_t active, passive;
   struct menu_state *menu = menu_state_get_ptr();
   menu_list_t *saved_list = menu->entries.list;
   size_t saved_selection = menu->selection_ptr, saved_begin = menu->entries.begin;
   menu_rows_t stack = {0}, list = {0};
   menu_rows_t *stacks[] = {&stack}, *selections[] = {&list};
   menu_list_t lists = {0};
   gfx_display_ctx_driver_t backend = {0};
   gfx_display_t *display = disp_get_ptr();
   gfx_display_ctx_driver_t *saved_backend = display->dispctx;
   video_frame_info_t video = {0};
   math_matrix_4x4 matrix;
   retro_time_t now = MAX((retro_time_t)1000000, anim_get_ptr()->cur_time);
   float before_x[4], before_alpha[4];
   unsigned style, turn, i;
   uintptr_t tag;
   lists.menu_stack = stacks; lists.menu_stack_size = 1;
   lists.selection_buf = selections; lists.selection_buf_size = 1;
   menu->entries.list = &lists; menu->selection_ptr = 0;
   backend.draw = xmb_test_reversal_draw; backend.handles_transform = true;
   display->dispctx = &backend;
   video.dims = VIDEO_SCALE_PACK(1280,720);
   video.menu.flags = VIDEO_MENU_FLAG_XMB_ENTRY_ICONS;
   active.handle = 111; passive.handle = 222;
   for (style = 0; style < 8; style++)
   {
      bool returning = style < 4;
      memset(&handle, 0, sizeof(handle));
      handle.tabs[0] = XMB_SYSTEM_TAB_SETTINGS;
      handle.use_ps3_layout = handle.allow_horizontal_animation = true;
      handle.depth = handle.old_depth = returning ? 2 : 1;
      handle.submenu_from_depth = 1; handle.submenu_progress = 1;
      handle.x = returning ? -220 : 0; handle.alpha = 1; handle.icon_size = 100;
      handle.icon_spacing_horizontal = 200; handle.margins_screen_left = 200;
      handle.items_passive_alpha = 0.75f;
      handle.textures.list[XMB_TEXTURE_VIDEO] = &active;
      handle.textures.list[XMB_TEXTURE_AUDIO] = &passive;
      handle.parent_icons[0].count = 2;
      handle.parent_icons[0].icons[0].enum_idx = MENU_ENUM_LABEL_VIDEO_SETTINGS;
      handle.parent_icons[0].icons[1].enum_idx = MENU_ENUM_LABEL_AUDIO_SETTINGS;
      for (i = 0; i < 16; i++) handle.item_color_base[i] = 1;
      gfx_animation_update(now += 1000000, false, 1, video.dims);
      stack.size = returning ? 1 : 2;
      xmb_list_open(&handle, style % 4, true, false);
      for (turn = 0; turn < 16; turn++)
      {
         gfx_animation_update(now += turn % 3 ? 30000 : 0, false, 1, video.dims);
         memset(reversal_alpha, 0, sizeof(reversal_alpha));
         xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, true);
         xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, false);
         if (turn == 0)
            CHECK(fabsf(reversal_alpha[0] - (returning ? 0.75f : 1)) < 0.0001f,
                  "root transition starts at the settled selected-parent opacity");
         for (i = 0; i < 2; i++)
         {
            before_x[i] = reversal_x[i]; before_alpha[i] = reversal_alpha[i];
         }
         stack.size = stack.size == 1 ? 2 : 1;
         xmb_list_open(&handle, style % 4, true, false);
         memset(reversal_alpha, 0, sizeof(reversal_alpha));
         xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, true);
         xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, false);
         for (i = 0; i < 2; i++)
         {
            CHECK(fabsf(reversal_alpha[i] - before_alpha[i]) < 0.0001f,
                  "root reversals preserve selected and passive parent opacity");
            CHECK(fabsf(reversal_x[i] - before_x[i]) <= 1,
                  "root reversals preserve selected and passive parent positions");
         }
      }
      gfx_animation_update(now += 1000000, false, 1, video.dims);
      CHECK(handle.submenu_progress == 1 && handle.x == (returning ? 0 : -220),
            "repeated root reversals reach their settled endpoint");
      stack.size = returning ? 2 : 1;
      xmb_list_open(&handle, style % 4, false, false);
      CHECK(handle.submenu_progress == 1 && !handle.submenu_reversing
            && handle.x == (returning ? -220 : 0),
            "disabled root motion clears reversal state and settles immediately");
   }
   tag = (uintptr_t)&handle.x; gfx_animation_kill_by_tag(&tag);
   tag = (uintptr_t)&handle.submenu_progress; gfx_animation_kill_by_tag(&tag);
   tag = (uintptr_t)&handle.horizontal_list; gfx_animation_kill_by_tag(&tag);
   display->dispctx = saved_backend;
   menu->entries.list = saved_list;
   menu->selection_ptr = saved_selection; menu->entries.begin = saved_begin;
}

static void xmb_test_context_parent_retirement(void)
{
   static xmb_handle_t handle;
   static struct menu_row rows[4];
   struct menu_state *menu = menu_state_get_ptr();
   menu_list_t *saved_list = menu->entries.list;
   menu_list_t lists = {0};
   menu_rows_t stack = {0};
   menu_rows_t *stacks[] = {&stack};
   gfx_animation_ctx_entry_t entry = {0};
   retro_time_t now = MAX((retro_time_t)1000000, anim_get_ptr()->cur_time);
   bool saved_animation = config_get_ptr()->bools.menu_horizontal_animation;
   unsigned pass;
   memset(&handle, 0, sizeof(handle));
   rows[2].label = (char*)MENU_ENUM_LABEL_DEFERRED_RPL_ENTRY_ACTIONS_STR;
   stack.list = rows; stack.size = 4;
   lists.menu_stack = stacks; lists.menu_stack_size = 1;
   menu->entries.list = &lists;
   handle.context_rows = (xmb_context_row_t*)calloc(1, sizeof(*handle.context_rows));
   CHECK(handle.context_rows != NULL, "allocate context retirement fixture");
   handle.context_depth = 2;
   handle.icon_size = 100;
   handle.use_ps3_layout = handle.allow_horizontal_animation = true;
   config_get_ptr()->bools.menu_horizontal_animation = true;
   for (pass = 0; handle.context_rows && pass < 2; pass++)
   {
      gfx_animation_update(now += 1000000, false, 1, VIDEO_SCALE_PACK(1280,720));
      handle.x = -55;
      handle.submenu_progress = 0.25f;
      handle.submenu_reversing = true;
      entry.subject = &handle.submenu_progress;
      entry.tag = (uintptr_t)&handle.submenu_progress;
      entry.target_value = 1;
      entry.duration = XMB_DELAY;
      entry.easing_enum = EASING_OUT_QUAD;
      gfx_animation_push(&entry);
      xmb_context_sync(&handle, pass ? "chooser"
            : MENU_ENUM_LABEL_DEFERRED_RPL_ENTRY_ACTIONS_STR, pass ? 4 : 3);
      CHECK(handle.x == -220 && handle.submenu_progress == 1 && !handle.submenu_reversing,
            "pinning the context view also settles the Settings parent fade");
      gfx_animation_update(now += 30000, false, 1, VIDEO_SCALE_PACK(1280,720));
      CHECK(handle.submenu_progress == 1,
            "a retired parent writer cannot resume behind the context view");
      if (!pass)
         CHECK(handle.context_progress > 0 && handle.context_progress < 1,
               "parent retirement leaves the independent context opening tween active");
   }
   xmb_context_clear(&handle);
   entry.tag = (uintptr_t)&handle.submenu_progress;
   gfx_animation_kill_by_tag(&entry.tag);
   menu->entries.list = saved_list;
   config_get_ptr()->bools.menu_horizontal_animation = saved_animation;
}

static float chain_x[8], chain_alpha[8];
static unsigned chain_rank[8], chain_count;

static void xmb_test_chain_draw(gfx_display_ctx_draw_t *draw,
      void *userdata, unsigned dims)
{
   unsigned i;
   (void)userdata;
   (void)dims;
   for (i = 0; i < ARRAY_SIZE(chain_x); i++)
      if (draw->texture == 1000 + i)
      {
         chain_x[i] = VIDEO_POS_X(draw->pos);
         chain_alpha[i] = draw->coords->color[3];
         chain_rank[i] = chain_count++;
      }
}

static void xmb_test_parent_chain(void)
{
   static const unsigned depths[] = {3,4,5,4,3,2,3,4,3,2,1,2,3,2,3,4,5,4,3,2};
   static const unsigned textures[] = {XMB_TEXTURE_VIDEO, XMB_TEXTURE_AUDIO,
      XMB_TEXTURE_DRIVERS, XMB_TEXTURE_CORE, XMB_TEXTURE_LATENCY,
      XMB_TEXTURE_PLAYLIST, XMB_TEXTURE_INPUT_SETTINGS, XMB_TEXTURE_SAVING};
   static const enum msg_hash_enums labels[] = {MENU_ENUM_LABEL_VIDEO_SETTINGS,
      MENU_ENUM_LABEL_AUDIO_SETTINGS, MENU_ENUM_LABEL_DRIVER_SETTINGS,
      MENU_ENUM_LABEL_CORE_SETTINGS, MENU_ENUM_LABEL_LATENCY_SETTINGS,
      MENU_ENUM_LABEL_PLAYLIST_SETTINGS, MENU_ENUM_LABEL_INPUT_SETTINGS,
      MENU_ENUM_LABEL_SAVING_SETTINGS};
   static gfx_surface_t surfaces[8];
   static xmb_handle_t handle;
   struct menu_state *menu = menu_state_get_ptr();
   menu_list_t *saved_list = menu->entries.list;
   size_t saved_selection = menu->selection_ptr, saved_begin = menu->entries.begin;
   menu_rows_t stack = {0}, list = {0};
   menu_rows_t *stacks[] = {&stack}, *selections[] = {&list};
   menu_list_t lists = {0};
   video_frame_info_t video = {0};
   gfx_display_ctx_driver_t backend = {0};
   gfx_display_t *display = disp_get_ptr();
   gfx_display_ctx_driver_t *saved_backend = display->dispctx;
   math_matrix_4x4 matrix;
   retro_time_t now = MAX((retro_time_t)1000000, anim_get_ptr()->cur_time);
   float before_x[8], before_alpha[8];
   unsigned before_rank[8], style, turn, i, j;
   uintptr_t tag;
   lists.menu_stack = stacks; lists.menu_stack_size = 1;
   lists.selection_buf = selections; lists.selection_buf_size = 1;
   menu->entries.list = &lists; menu->selection_ptr = 0;
   backend.draw = xmb_test_chain_draw; backend.handles_transform = true;
   display->dispctx = &backend;
   video.dims = VIDEO_SCALE_PACK(1280,720);
   video.menu.flags = VIDEO_MENU_FLAG_XMB_ENTRY_ICONS;
   for (style = 0; style < 4; style++)
   {
      memset(&handle, 0, sizeof(handle));
      handle.tabs[0] = XMB_SYSTEM_TAB_SETTINGS;
      handle.use_ps3_layout = handle.allow_horizontal_animation = true;
      handle.depth = handle.old_depth = 2;
      handle.submenu_from_depth = 1; handle.submenu_progress = 1;
      handle.x = -220; handle.alpha = 1; handle.icon_size = 100;
      handle.icon_spacing_horizontal = 200; handle.margins_screen_left = 200;
      handle.items_passive_alpha = 0.75f;
      for (i = 0; i < ARRAY_SIZE(textures); i++)
      {
         surfaces[i].handle = 1000 + i;
         handle.textures.list[textures[i]] = &surfaces[i];
         handle.parent_icons[i / 2].count = 2;
         handle.parent_icons[i / 2].icons[i % 2].enum_idx = labels[i];
      }
      for (i = 0; i < 16; i++) handle.item_color_base[i] = 1;
      gfx_animation_update(now += 1000000, false, 1, video.dims);
      stack.size = 3;
      xmb_list_open(&handle, style, true, false);
      for (turn = 1; turn < ARRAY_SIZE(depths); turn++)
      {
         gfx_animation_update(now += turn % 3 ? 25000 : 0, false, 1, video.dims);
         memset(chain_alpha, 0, sizeof(chain_alpha)); chain_count = 0;
         xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, true);
         xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, false);
         for (i = 0; i < ARRAY_SIZE(chain_x); i++)
         {
            before_x[i] = chain_x[i]; before_alpha[i] = chain_alpha[i];
            before_rank[i] = chain_rank[i];
         }
         stack.size = depths[turn];
         xmb_list_open(&handle, style, true, false);
         memset(chain_alpha, 0, sizeof(chain_alpha)); chain_count = 0;
         xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, true);
         xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, false);
         for (i = 0; i < ARRAY_SIZE(chain_x); i++)
            if (before_alpha[i] > 0.0001f)
            {
               CHECK(fabsf(chain_alpha[i] - before_alpha[i]) < 0.0001f,
                     "multi-page retargets preserve every visible parent row opacity");
               CHECK(fabsf(chain_x[i] - before_x[i]) <= 1,
                     "multi-page retargets preserve every visible parent row position");
               for (j = i + 1; j < ARRAY_SIZE(chain_x); j++)
                  if (before_alpha[j] > 0.0001f)
                     CHECK((chain_rank[i] < chain_rank[j]) == (before_rank[i] < before_rank[j]),
                           "multi-page retargets preserve the visible parent compositing order");
            }
      }
      gfx_animation_update(now += 1000000, false, 1, video.dims);
      memset(chain_alpha, 0, sizeof(chain_alpha)); chain_count = 0;
      xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, true);
      xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, false);
      CHECK(fabsf(chain_alpha[0] - 0.75f) < 0.0001f
            && fabsf(chain_alpha[1] - 0.22f) < 0.0001f,
            "multi-page navigation settles at the nearest parent column");
      for (i = 2; i < ARRAY_SIZE(chain_alpha); i++)
         CHECK(chain_alpha[i] == 0, "older parent trails disappear after settling");
   }
   for (i = 4; i < ARRAY_SIZE(handle.parent_icons); i++)
   {
      handle.parent_icons[i].count = 2;
      handle.parent_icons[i].icons[0].enum_idx = labels[0];
      handle.parent_icons[i].icons[1].enum_idx = labels[1];
   }
   handle.depth = handle.old_depth = handle.submenu_from_depth = 1;
   handle.submenu_progress = 1; handle.submenu_reversing = false; handle.x = 0;
   for (turn = 2; turn <= ARRAY_SIZE(handle.parent_icons) + 1; turn++)
   {
      float before_slide = handle.x;
      stack.size = turn;
      xmb_list_open(&handle, 0, true, false);
      CHECK(handle.x == before_slide, "deep entry does not snap an unfinished root slide");
      gfx_animation_update(now += 10000, false, 1, video.dims);
      if (turn == 3)
         CHECK(handle.x < before_slide,
               "entering a deeper page lets the unfinished root slide continue");
   }
   chain_count = 0;
   xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, true);
   xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, false);
   CHECK(chain_count == ARRAY_SIZE(handle.parent_icons) * 2,
         "rapid deep entry retains all eight bounded parent columns");
   video.menu.flags = 0; chain_count = 0;
   xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, true);
   xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, false);
   CHECK(chain_count == 0, "hidden entry icons suppress the entire retained trail");
   video.menu.flags = VIDEO_MENU_FLAG_XMB_ENTRY_ICONS;
   for (turn = ARRAY_SIZE(handle.parent_icons); turn > 0; turn--)
   {
      stack.size = turn;
      xmb_list_open(&handle, 0, true, false);
      gfx_animation_update(now += 10000, false, 1, video.dims);
   }
   gfx_animation_update(now += 1000000, false, 1, video.dims);
   chain_count = 0;
   xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, true);
   xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, false);
   CHECK(chain_count == 0, "returning to the root retires the complete parent trail");
   stack.size = 2; xmb_list_open(&handle, 0, true, false);
   stack.size = 3; xmb_list_open(&handle, 0, true, false);
   stack.size = 4; xmb_list_open(&handle, 0, false, false);
   CHECK(handle.submenu_progress == 1 && !handle.submenu_reversing && handle.x == -220,
         "disabled multi-page motion settles both the retained trail and root slide");
   gfx_animation_update(now += 1000000, false, 1, video.dims);
   chain_count = 0;
   xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, true);
   xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, false);
   CHECK(chain_count == 2, "disabled multi-page motion cannot revive older trails");
   tag = (uintptr_t)&handle.x; gfx_animation_kill_by_tag(&tag);
   tag = (uintptr_t)&handle.submenu_progress; gfx_animation_kill_by_tag(&tag);
   tag = (uintptr_t)&handle.horizontal_list; gfx_animation_kill_by_tag(&tag);
   display->dispctx = saved_backend;
   menu->entries.list = saved_list;
   menu->selection_ptr = saved_selection; menu->entries.begin = saved_begin;
}

static void xmb_test_parent_reflow(void)
{
   static xmb_handle_t handle;
   static gfx_surface_t surfaces[3];
   static struct menu_row rows[3];
   static menu_file_list_cbs_t cbs;
   menu_rows_t list = {0};
   gfx_display_ctx_driver_t backend = {0};
   gfx_display_t *display = disp_get_ptr();
   gfx_display_ctx_driver_t *saved = display->dispctx;
   video_frame_info_t video = {0};
   math_matrix_4x4 matrix;
   unsigned depth;
   backend.draw = xmb_test_reversal_draw;
   backend.handles_transform = true;
   display->dispctx = &backend;
   surfaces[0].handle = 111; surfaces[1].handle = 444; surfaces[2].handle = 555;
   cbs.enum_idx = MENU_ENUM_LABEL_VIDEO_SETTINGS;
   rows[0].type = FILE_TYPE_DIRECTORY;
   rows[1].actiondata = &cbs;
   rows[2].type = FILE_TYPE_PLAIN;
   list.list = rows; list.size = 3;
   video.dims = VIDEO_SCALE_PACK(1280,720);
   video.menu.flags = VIDEO_MENU_FLAG_XMB_ENTRY_ICONS;
   for (depth = 1; depth <= 2; depth++)
   {
      memset(&handle, 0, sizeof(handle));
      handle.tabs[0] = XMB_SYSTEM_TAB_SETTINGS;
      handle.use_ps3_layout = handle.show_horizontal_list = true;
      handle.alpha = 1; handle.icon_size = 100;
      handle.icon_spacing_vertical = 64;
      handle.icon_spacing_horizontal = 200; handle.margins_screen_left = 200;
      handle.margins_screen_top = 200;
      handle.active_item_factor = 3; handle.under_item_offset = 5;
      handle.above_item_offset = -1; handle.above_subitem_offset = 1.5f;
      handle.textures.list[XMB_TEXTURE_VIDEO] = &surfaces[0];
      handle.textures.list[XMB_TEXTURE_FOLDER] = &surfaces[1];
      handle.textures.list[XMB_TEXTURE_FILE] = &surfaces[2];
      handle.depth = depth;
      xmb_cache_parent_icons(&handle, &list, 1, depth);
      handle.depth = depth + 1; handle.submenu_from_depth = depth;
      /* The live layout changes without rebuilding the retained semantic rows. */
      handle.active_item_factor = 2; handle.under_item_offset = 3;
      handle.above_item_offset = -0.5f; handle.above_subitem_offset = 1;
      handle.icon_spacing_vertical = 80;
      handle.submenu_reversing = true; handle.submenu_progress = 0.25f;
      xmb_refresh_horizontal_offsets(&handle);
      CHECK(!handle.submenu_reversing && handle.submenu_progress == 1,
            "layout refresh retires interrupted parent motion");
      memset(reversal_alpha, 0, sizeof(reversal_alpha));
      xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, true);
      xmb_draw_settings_parent(&handle, &video, display, NULL, &matrix, false);
      CHECK(reversal_alpha[0] > 0 && fabsf(reversal_y[0] - 360) <= 1,
            "retained selected parent follows the live active-row anchor");
      CHECK(reversal_alpha[2] > 0 && fabsf(reversal_y[2] - (depth == 1 ? 80 : 200)) <= 1,
            "retained rows above selection use the original parent list depth and live spacing");
      CHECK(reversal_alpha[3] > 0 && fabsf(reversal_y[3] - 520) <= 1,
            "retained rows below selection follow the live under-item spacing");
   }
   display->dispctx = saved;
}

static void xmb_test_parent_invalidation(void)
{
   static xmb_handle_t handle;
   struct menu_state *menu = menu_state_get_ptr();
   menu_list_t *saved_list = menu->entries.list;
   size_t saved_selection = menu->selection_ptr;
   menu_rows_t stack = {0}, list = {0};
   menu_rows_t *stacks[] = {&stack}, *selections[] = {&list};
   menu_list_t lists = {0};
   gfx_animation_ctx_entry_t animation = {0};
   retro_time_t now = MAX((retro_time_t)1000000, anim_get_ptr()->cur_time);
   uintptr_t tag;
   unsigned i;
   memset(&handle, 0, sizeof(handle));
   lists.menu_stack = stacks; lists.menu_stack_size = 1;
   lists.selection_buf = selections; lists.selection_buf_size = 1;
   menu->entries.list = &lists; menu->selection_ptr = 0;
   handle.tabs[0] = XMB_SYSTEM_TAB_SETTINGS;
   handle.tabs[1] = XMB_SYSTEM_TAB_MAIN;
   handle.system_tab_end = 1;
   handle.submenu_progress = 0.25f;
   handle.submenu_from_depth = 2;
   handle.submenu_reversing = true;
   for (i = 0; i < ARRAY_SIZE(handle.parent_icons); i++)
      handle.parent_icons[i].count = 1;
   gfx_animation_update(now += 1000000, false, 1, VIDEO_SCALE_PACK(1280,720));
   animation.subject = &handle.submenu_progress;
   animation.tag = (uintptr_t)&handle.submenu_progress;
   animation.target_value = 1;
   animation.duration = XMB_DELAY;
   animation.easing_enum = EASING_OUT_QUAD;
   gfx_animation_push(&animation);
   xmb_list_cache(&handle, MENU_LIST_HORIZONTAL, MENU_ACTION_RIGHT);
   for (i = 0; i < ARRAY_SIZE(handle.parent_icons); i++)
      CHECK(!handle.parent_icons[i].count, "category change invalidates every retained parent list");
   CHECK(handle.submenu_progress == 1 && !handle.submenu_reversing
         && !handle.submenu_from_depth,
         "category invalidation also retires parent transition origins");
   gfx_animation_update(now += 30000, false, 1, VIDEO_SCALE_PACK(1280,720));
   CHECK(handle.submenu_progress == 1,
         "a cleared parent transition cannot be revived by its old writer");
   tag = (uintptr_t)&handle.submenu_progress; gfx_animation_kill_by_tag(&tag);
   menu->entries.list = saved_list; menu->selection_ptr = saved_selection;
}

static void xmb_test_selection_glow(void)
{
   static xmb_handle_t handle;
   video_frame_info_t video = {0};
   static const unsigned cycles[] = {0, 1, 2, 8, 50, 72000, 2147483647};
   float energy[5];
   unsigned theme, ink, cycle, step;
   memset(&handle, 0, sizeof(handle));
   handle.alpha = 0.75f;
   handle.font_size = 48;
   handle.use_ps3_layout = true;
   video.dims = VIDEO_SCALE_PACK(1280,720);
   glow_title = "glow-title";
   glow_alpha = handle.alpha;
   glow_font = handle.font_bloom = (font_data_t*)&video;
   for (theme = 0; theme < 22; theme++)
      for (ink = 0; ink < 2; ink++)
      {
         video.xmb_color_theme = theme;
         glow_red = video.menu.font_color_red = ink ? 255 : 0;
         glow_green = video.menu.font_color_green = ink ? 255 : 0;
         glow_blue = video.menu.font_color_blue = ink ? 255 : 0;
         glow_draws = 0;
         glow_energy = 0;
         glow_audit = true;
         xmb_draw_text_internal(true, &handle, &video, glow_title,
               100, 200, 1, 1, TEXT_ALIGN_LEFT, video.dims, NULL, false, true);
         glow_audit = false;
         CHECK(glow_draws == 2, "selected PS3 title draws one cached halo and one crisp foreground");
         CHECK(glow_energy == glow_alpha, "peak halo uses the original fade alpha");
      }
   /* No input, tween callbacks or menu clock updates between these frames. */
   for (cycle = 0; cycle < ARRAY_SIZE(cycles); cycle++)
   {
      for (step = 0; step < ARRAY_SIZE(energy); step++)
      {
         video.frame_time = (retro_time_t)cycles[cycle] * 1200000 + step * 300000;
         glow_draws = 0;
         glow_energy = 0;
         glow_audit = true;
         xmb_draw_text_internal(true, &handle, &video, glow_title,
               100, 200, 1, 1, TEXT_ALIGN_LEFT, video.dims, NULL, false, true);
         glow_audit = false;
         energy[step] = glow_energy;
         CHECK(glow_draws == 2, "idle pulse needs only the cached halo and crisp foreground");
      }
      CHECK(energy[0] > energy[1] * 1.7f && energy[1] > energy[2] * 5,
            "title bloom brightens and dims while selection stays idle");
      CHECK(fabsf(energy[3] - energy[1]) < 0.0001f
            && fabsf(energy[4] - energy[0]) < 0.0001f,
            "idle bloom repeats smoothly instead of stopping after one pulse");
      CHECK(energy[0] == glow_alpha && energy[2] < 0.2f * glow_alpha,
            "pulse keeps its full range after long idle periods and timestamp wraps");
   }
   glow_total = 0;
   xmb_draw_text_internal(true, &handle, &video, glow_title,
         100, 200, 1, 0, TEXT_ALIGN_LEFT, video.dims, NULL, false, true);
   CHECK(!glow_total, "invisible selected titles do not emit halo draws");
   xmb_draw_text_internal(true, &handle, &video, glow_title,
         100, 200, 1, 1, TEXT_ALIGN_LEFT, video.dims, NULL, false, false);
   CHECK(glow_total == 1 && glow_last_shadow,
         "passive titles retain their single ordinary shadowed draw");
   video.menu.xmb_hide_selection_glow = true;
   glow_total = 0;
   xmb_draw_text_internal(true, &handle, &video, glow_title,
         100, 200, 1, 1, TEXT_ALIGN_LEFT, video.dims, NULL, false, true);
   CHECK(glow_total == 1 && glow_last_shadow,
         "disabling selection glow leaves the configured text shadow");
   video.menu.xmb_hide_selection_glow = false;
   handle.font_bloom = NULL;
   glow_total = 0;
   xmb_draw_text_internal(true, &handle, &video, glow_title,
         100, 200, 1, 1, TEXT_ALIGN_LEFT, video.dims, NULL, false, true);
   CHECK(glow_total == 1, "unavailable bloom retains the ordinary crisp title");
   handle.use_ps3_layout = false;
   glow_total = 0;
   xmb_draw_text_internal(true, &handle, &video, glow_title,
         100, 200, 1, 1, TEXT_ALIGN_LEFT, video.dims, NULL, false, true);
   CHECK(glow_total == 1 && glow_last_shadow,
         "PSP selection retains its single ordinary shadowed draw");
   video.menu.font_color_red = video.menu.font_color_green = video.menu.font_color_blue = 0;
   glow_total = 0;
   xmb_draw_text_internal(true, &handle, &video, glow_title,
         100, 200, 1, 1, TEXT_ALIGN_LEFT, video.dims, NULL, false, false);
   CHECK(glow_total == 1 && glow_last_shadow,
         "PSP dark text keeps its configured shadow treatment");
   handle.use_ps3_layout = true;
   glow_total = 0;
   xmb_draw_text_internal(true, &handle, &video, glow_title,
         100, 200, 1, 1, TEXT_ALIGN_LEFT, video.dims, NULL, false, false);
   CHECK(glow_total == 1 && !glow_last_shadow,
         "dark PS3 text stays crisp without a black offset shadow");
   video.menu.font_color_red = video.menu.font_color_green = video.menu.font_color_blue = 255;
   glow_total = 0;
   xmb_draw_text_internal(false, &handle, &video, glow_title,
         100, 200, 1, 1, TEXT_ALIGN_LEFT, video.dims, NULL, false, false);
   CHECK(glow_total == 1 && !glow_last_shadow,
         "light PS3 text still respects disabled Shadow Effects");
   glow_title = NULL;
}

static void xmb_test_settings_backdrop(void)
{
   static xmb_handle_t handle;
   video_frame_info_t video = {0};
   gfx_display_ctx_driver_t backend = {0};
   gfx_display_t *display = disp_get_ptr();
   gfx_display_ctx_driver_t *saved = display->dispctx;
   unsigned layout;
   memset(&handle, 0, sizeof(handle));
   handle.tabs[0] = XMB_SYSTEM_TAB_SETTINGS;
   handle.alpha = 0.8f;
   handle.icon_size = 100;
   video.menu.backdrop_blur = true;
   video.dims = VIDEO_SCALE_PACK(1280,720);
   backend.blur_rect = xmb_test_blur_rect;
   display->dispctx = &backend;
   blur_available = true;
   for (layout = 0; layout < 2; layout++)
   {
      float distance = layout ? 220.0f : 140.0f;
      handle.use_ps3_layout = layout != 0;
      handle.x = 0;
      blur_calls = 0;
      xmb_draw_settings_backdrop(&handle, &video, NULL, display);
      CHECK(!blur_calls, "Settings root keeps the background sharp");
      handle.x = -distance * 0.5f;
      xmb_draw_settings_backdrop(&handle, &video, NULL, display);
      CHECK(blur_calls == 1 && fabsf(blur_alpha - 0.4f) < 0.0001f
            && !blur_x && !blur_y && blur_dims == video.dims && !blur_dim,
            "Settings blur follows the submenu slide without darkening");
      handle.x = -distance * 2;
      xmb_draw_settings_backdrop(&handle, &video, NULL, display);
      CHECK(blur_calls == 2 && blur_alpha == handle.alpha,
            "deeper Settings lists keep a bounded full-frame blur");
      handle.x = -distance * 0.25f;
      xmb_draw_settings_backdrop(&handle, &video, NULL, display);
      CHECK(blur_calls == 3 && fabsf(blur_alpha - 0.2f) < 0.0001f,
            "returning to Settings root fades the same backdrop out");
   }
   blur_calls = 0;
   video.menu.backdrop_blur = false;
   xmb_draw_settings_backdrop(&handle, &video, NULL, display);
   video.menu.backdrop_blur = true;
   video.menu.msgbox = "modal";
   xmb_draw_settings_backdrop(&handle, &video, NULL, display);
   video.menu.msgbox = NULL;
   handle.context_active = true;
   xmb_draw_settings_backdrop(&handle, &video, NULL, display);
   handle.context_active = false;
   handle.media.mailbox.views[gfx_media_read_slot(&handle.media.mailbox.slots)].settings_preview = true;
   xmb_draw_settings_backdrop(&handle, &video, NULL, display);
   handle.media.mailbox.views[gfx_media_read_slot(&handle.media.mailbox.slots)].settings_preview = false;
   handle.tabs[0] = XMB_SYSTEM_TAB_MAIN;
   xmb_draw_settings_backdrop(&handle, &video, NULL, display);
   handle.categories_selection_ptr = 1;
   xmb_draw_settings_backdrop(&handle, &video, NULL, display);
   CHECK(!blur_calls, "disabled blur, modals, previews and other categories bypass Settings blur");
   handle.categories_selection_ptr = 0;
   handle.tabs[0] = XMB_SYSTEM_TAB_SETTINGS;
   backend.blur_rect = NULL;
   xmb_draw_settings_backdrop(&handle, &video, NULL, display);
   CHECK(!blur_calls, "unsupported drivers retain the ordinary Settings background");
   display->dispctx = saved;
}

static void xmb_test_status(xmb_handle_t *xmb)
{
   static const unsigned sizes[][2] = {{320,240},{1280,720},{1920,1080},{3840,2160}};
   xmb_status_data_t data = {0};
   xmb_status_layout_t layout, no_icon;
   unsigned i;
   float saved_font = xmb->font_size;
   float saved_alpha = xmb->alpha;
   data.timedate = "12/12 0:40";
   data.timedate_width = 132;
   data.clock_icon = 1;
   for (i = 0; i < ARRAY_SIZE(sizes); i++)
   {
      unsigned dims = VIDEO_SCALE_PACK(sizes[i][0], sizes[i][1]);
      xmb->font_size = 32.0f * sizes[i][1] / 1080.0f;
      xmb_status_layout(xmb, dims, &data, &layout);
      CHECK(fabsf(layout.x + layout.width - sizes[i][0]) < 0.1f,
            "clock glass reaches the right screen edge");
      CHECK(sizes[i][0] < 1280 || layout.width < sizes[i][0] * 0.30f,
            "short clock content does not reserve a third of the screen");
      CHECK(layout.y > 0 && layout.y + layout.height < sizes[i][1],
            "clock glass remains within vertical safe bounds");
      CHECK(layout.date_right < layout.clock_x && layout.date_width > 0,
            "date and clock have separate nonoverlapping fields");
      CHECK(layout.date_right - layout.date_width >= layout.x,
            "clock text fits the strip at compact and UHD sizes");
      data.clock_icon = 0;
      xmb_status_layout(xmb, dims, &data, &no_icon);
      CHECK(no_icon.date_right > layout.date_right,
            "hidden title icons release their clock spacing");
      data.clock_icon = 1;
   }
   xmb->font_size = 32;
   data.battery = "100%";
   data.battery_width = 48;
   data.battery_icon = 1;
   data.timedate_width = 1800;
   xmb_status_layout(xmb, VIDEO_SCALE_PACK(320,240), &data, &layout);
   CHECK(layout.date_width < data.timedate_width * layout.scale,
         "long date formats use a bounded field instead of overflowing");
   CHECK(layout.battery_icon_x >= layout.x && layout.battery_right < layout.date_right - layout.date_width,
         "battery remains inside the strip and separate from long dates");
   {
      video_frame_info_t video = {0};
      video.dims = VIDEO_SCALE_PACK(1280,720);
      video.menu.font_color_red = video.menu.font_color_green = video.menu.font_color_blue = 255;
      data.battery = NULL;
      data.battery_icon = data.clock_icon = 0;
      data.timedate_width = 80;
      xmb_status_layout(xmb, video.dims, &data, &layout);
      status_x = (int)layout.x;
      status_y = (int)layout.y;
      status_w = (int)layout.width;
      status_h = (int)layout.height;
      xmb->alpha = 1;
      status_shape_audit = true;
      status_corner = status_top = status_left = false;
      xmb_draw_status_strip(xmb, &video, false, disp_get_ptr(), NULL, &data, NULL);
   }
   CHECK(!status_corner && status_top && status_left,
         "clock glass leaves the sharp corner clear while retaining its top and side");
   status_shape_audit = false;
   xmb->font_size = saved_font;
   xmb->alpha = saved_alpha;
}

static void xmb_test_status_ink(void)
{
   static const unsigned inks[][3] = {{255,255,255}, {0,0,0}, {36,87,192}};
   static xmb_handle_t handle;
   gfx_display_ctx_driver_t backend = {0};
   gfx_display_t *display = disp_get_ptr();
   gfx_display_ctx_driver_t *saved = display->dispctx;
   video_frame_info_t video = {0};
   math_matrix_4x4 matrix;
   xmb_status_data_t data = {0};
   xmb_status_layout_t layout;
   xmb_test_icon_audit_t audit;
   unsigned theme, ink, fade, i;
   backend.draw = xmb_test_icon_draw;
   backend.handles_transform = true;
   display->dispctx = &backend;
   handle.font_size = 32;
   handle.icon_size = 100;
   handle.last_scale_factor = 1;
   data.timedate = "12/12 0:40";
   data.timedate_width = 132;
   data.clock_icon = 1;
   video.dims = VIDEO_SCALE_PACK(1920,1080);
   xmb_status_layout(&handle, video.dims, &data, &layout);
   for (theme = 0; theme < XMB_THEME_LAST; theme++)
   for (ink = 0; ink < ARRAY_SIZE(inks); ink++)
   for (fade = 0; fade < 2; fade++)
   {
      memset(&audit, 0, sizeof(audit));
      video.xmb_color_theme = theme;
      video.menu.font_color_red = inks[ink][0];
      video.menu.font_color_green = inks[ink][1];
      video.menu.font_color_blue = inks[ink][2];
      for (i = 0; i < 3; i++)
         audit.expected[i] = inks[ink][i] / 255.0f;
      handle.alpha = audit.expected[3] = fade ? 0.4f : 1;
      for (i = 0; i < 16; i++)
         handle.item_color_base[i] = i % 4 == 3 ? 1 : (theme & 1) ? 0 : 0.5f;
      xmb_status_icon(&handle, &video, false, display, &audit, &layout,
            101, layout.clock_x, &matrix);
      xmb_status_icon(&handle, &video, false, display, &audit, &layout,
            102, layout.battery_icon_x, &matrix);
      CHECK(audit.calls == 2 && !audit.mismatches,
            "clock and battery icons match status text ink and menu fade independently of artwork tint");
      for (i = 0; i < 16; i++)
         CHECK(handle.item_color_base[i] == (i % 4 == 3 ? 1 : (theme & 1) ? 0 : 0.5f),
               "status icon colors leave the menu artwork tint untouched");
   }
   display->dispctx = saved;
}

static void xmb_test_status_options(void)
{
   static xmb_handle_t handle;
   gfx_display_ctx_driver_t backend = {0};
   gfx_display_t *display = disp_get_ptr();
   gfx_display_ctx_driver_t *saved = display->dispctx;
   video_frame_info_t video = {0};
   math_matrix_4x4 matrix;
   xmb_status_data_t data = {0};
   xmb_test_icon_audit_t audit;
   unsigned style, closing, step, i;
   backend.draw = xmb_test_icon_draw;
   backend.handles_transform = true;
   display->dispctx = &backend;
   handle.font_size = 32; handle.icon_size = 100;
   handle.last_scale_factor = 1; handle.alpha = 0.8f;
   video.dims = VIDEO_SCALE_PACK(1280,720);
   video.menu.font_color_red = video.menu.font_color_green = video.menu.font_color_blue = 255;
   data.timedate = "12/12 0:40"; data.battery = "75%";
   data.battery_width = 48; data.clock_icon = 101; data.battery_icon = 102;
   status_transition_audit = true;
   for (style = 0; style < 2; style++)
   for (closing = 0; closing < 2; closing++)
   for (step = 0; step <= 8; step++)
   {
      float progress = (closing ? 8 - step : step) * 0.125f;
      size_t width;
      handle.use_ps3_layout = style == 0;
      handle.context_active = closing == 0;
      handle.context_closing = closing != 0;
      handle.context_progress = progress;
      data.timedate_width = step & 1 ? 3000 : 132;
      status_transition_expected = handle.alpha * (style ? 1 : 1 - progress);
      memset(&audit, 0, sizeof(audit));
      for (i = 0; i < 3; i++)
         audit.expected[i] = 1;
      audit.expected[3] = status_transition_expected;
      status_transition_quads = status_transition_texts = 0;
      width = xmb_draw_status_strip(&handle, &video, false, display, &audit, &data, &matrix);
      CHECK(!audit.mismatches && handle.alpha == 0.8f,
            "status icons follow the fade without changing the menu alpha");
      if (status_transition_expected > 0)
         CHECK(width > 0 && audit.calls == 2 && status_transition_texts == 2
               && status_transition_quads > 0, "visible status keeps its complete contents during transitions");
      else
         CHECK(!width && !audit.calls && !status_transition_texts && !status_transition_quads,
               "settled PS3 Options leaves no clock, battery or glass over the panel");
   }
   status_transition_audit = false;
   display->dispctx = saved;
}

static unsigned search_edits;

static int xmb_test_edit(unsigned type, const char *label, bool wrap)
{
   (void)type;
   (void)label;
   (void)wrap;
   search_edits++;
   return 0;
}

static void xmb_test_settings_pointer(xmb_handle_t *xmb, menu_rows_t *list,
      menu_rows_t *stack)
{
   struct menu_state *menu = menu_state_get_ptr();
   const menu_ctx_driver_t *saved = menu->driver_ctx;
   menu_search_terms_t search = {0};
   menu_file_list_cbs_t frame = {0}, row = {0};
   struct menu_row_view entry = {0};

   menu->driver_ctx = &menu_ctx_xmb;
   menu->selection_ptr = 0;
   menu_rows_append(stack, "Settings", MENU_ENUM_LABEL_SETTINGS_TAB_STR, 0, 0, 0);
   stack->list[0].actiondata = &frame;
   frame.data.search = &search;
   search.settings_scope = true;
   search.size = 1;
   menu_search_set_term(&search, 0, "Sync");
   row.action_right = row.action_left = xmb_test_edit;
   row.action_select = xmb_test_reset_select;
   list->list[0].actiondata = &row;
   xmb->depth = 1;
   xmb->last_dims = VIDEO_SCALE_PACK(640, 480);
   xmb->margins_screen_top = 80;
   xmb->margins_screen_left = 40;
   xmb->icon_spacing_horizontal = 100;
   xmb->icon_spacing_vertical = 50;
   xmb->icon_size = 40;
   xmb->active_item_factor = 2;
   xmb->under_item_offset = 2;
   xmb->alpha_list = 1;
   xmb->categories_selection_ptr = xmb->system_tab_end;
   xmb->show_horizontal_list = true;
   xmb->show_playlist_tabs = false;
   xmb->drag_mode = XMB_DRAG_NONE;
   config_get_ptr()->bools.menu_navigation_wraparound_enable = false;
   CHECK(menu_settings_search_active(), "active Settings query");
   xmb_pointer_up(xmb, 240, 80, 0, MENU_INPUT_GESTURE_TAP, &row, &entry, 0);
   CHECK(!search_edits, "tapping the tab strip must not change a search result");
   CHECK(xmb_parse_menu_entry_action(xmb, MENU_ACTION_RIGHT) == MENU_ACTION_RIGHT,
         "gamepad Right still adjusts the filtered setting");
   xmb->depth = 2;
   search_edits = 0;
   xmb_pointer_up(xmb, 240, 230, 1, MENU_INPUT_GESTURE_SWIPE_RIGHT, &row, &entry, 0);
   CHECK(!search_edits, "swiping another row must not edit the selected setting");
   xmb_pointer_up(xmb, 240, 180, 0, MENU_INPUT_GESTURE_SWIPE_RIGHT, &row, &entry, 0);
   CHECK(search_edits == 1, "a swipe on the focused row reaches its callback");
   reset_calls = 0;
   xmb_pointer_up(xmb, 240, 380, 0, MENU_INPUT_GESTURE_TAP, &row, &entry, 0);
   CHECK(!reset_calls, "blank space must not activate a stale row");
   /* A few pixels of drift can cross the selected row boundary
    * without starting a drag. The release alone is not a hit. */
   CHECK(!xmb_row_contains_y(xmb, 0, 0, 231) && xmb_row_contains_y(xmb, 0, 0, 229),
         "fixture straddles the focused row edge");
   xmb_pointer_down(xmb, 240, 231, 1, &row, &entry, 0);
   xmb_pointer_up(xmb, 240, 229, 0, MENU_INPUT_GESTURE_TAP, &row, &entry, 0);
   CHECK(!reset_calls, "a tap drifting onto the selected result must not activate it");
   xmb_pointer_down(xmb, 120, 231, 1, &row, &entry, 0);
   xmb_pointer_up(xmb, 240, 229, 0, MENU_INPUT_GESTURE_SWIPE_RIGHT, &row, &entry, 0);
   CHECK(search_edits == 1, "a swipe entering the focused result must not edit it");
   list->list[1].actiondata = &row;
   xmb_pointer_down(xmb, 240, 229, 0, &row, &entry, 0);
   xmb_pointer_up(xmb, 240, 231, 1, MENU_INPUT_GESTURE_SHORT_PRESS, &row, &entry, 0);
   CHECK(!reset_calls && !menu->selection_ptr,
         "a press leaving the focused row must not activate its overlapping neighbour");
   xmb_pointer_down(xmb, 240, 230, 1, &row, &entry, 0);
   xmb_pointer_up(xmb, 240, 230, 1, MENU_INPUT_GESTURE_TAP, &row, &entry, 0);
   CHECK(reset_calls == 1 && menu->selection_ptr == 1,
         "a direct tap activates the other visible result once");
   frame.data.search = NULL;
   list->browser_sortable = true;
   menu->selection_ptr = 0;
   reset_calls = 0;
   xmb_pointer_up(xmb, 240, 380, 0, MENU_INPUT_GESTURE_TAP, &row, &entry, 0);
   xmb_pointer_down(xmb, 240, 231, 1, &row, &entry, 0);
   xmb_pointer_up(xmb, 240, 229, 0, MENU_INPUT_GESTURE_TAP, &row, &entry, 0);
   CHECK(!reset_calls, "blank space and cross-row releases do not open files");
   xmb_pointer_down(xmb, 240, 230, 1, &row, &entry, 0);
   xmb_pointer_up(xmb, 240, 230, 1, MENU_INPUT_GESTURE_TAP, &row, &entry, 0);
   CHECK(reset_calls == 1 && menu->selection_ptr == 1, "tap opens the intended file once");
   list->browser_sortable = false;
   list->list[1].actiondata = NULL;
   list->list[0].actiondata = NULL;
   stack->list[0].actiondata = NULL;
   menu_rows_deinitialize(stack);
   menu->driver_ctx = saved;
}

static void xmb_test_hint_quad(gfx_display_ctx_draw_t *draw,
      void *data, unsigned dims)
{
   unsigned *runs = (unsigned*)data;
   (void)dims;
   CHECK(draw->coords->vertices == 4 && draw->coords->color
         && VIDEO_SCALE_W(draw->dims) && VIDEO_SCALE_H(draw->dims),
         "fixed blitter receives a tinted rectangle");
   (*runs)++;
}

static void xmb_test_hint_remaps(xmb_handle_t *xmb, menu_rows_t *list)
{
   static const unsigned faces[] = {
      RETRO_DEVICE_ID_JOYPAD_X, RETRO_DEVICE_ID_JOYPAD_Y,
      RETRO_DEVICE_ID_JOYPAD_A, RETRO_DEVICE_ID_JOYPAD_B
   };
   static const enum menu_button_symbol symbols[] = {
      MENU_SYMBOL_TRIANGLE, MENU_SYMBOL_SQUARE, MENU_SYMBOL_CIRCLE, MENU_SYMBOL_CROSS
   };
   static video_frame_info_t video;
   static gfx_display_t display;
   struct menu_state *menu = menu_state_get_ptr();
   struct input_bind_label names;
   menu_button_glyph_t expected;
   struct retro_keybind *bind = input_config_bind_edit(0, RETRO_DEVICE_ID_JOYPAD_X);
   font_data_t *saved = xmb->font;
   static font_data_t hint_font;
   static gfx_display_ctx_driver_t quad_ctx;
   unsigned runs = 0;
   unsigned before;
   unsigned i;
   menu->legend_profile = 1;
   menu->legend_family = MENU_BUTTONS_PLAYSTATION;
   menu->current_time_us = 1000000;
   config_get_ptr()->bools.menu_xmb_controls_auto = false;
   config_get_ptr()->uints.menu_xmb_controls = 0;
   xmb->action_bar_last_activity = menu->current_time_us;
   xmb->use_ps3_layout = true;
   xmb->is_playlist = true;
   xmb->context_active = false;
   xmb->show_fullscreen_thumbnails = false;
   hint_font.size = 32;
   hint_font.metrics.ascender = 24;
   hint_font.metrics.descender = 8;
   xmb->font = &hint_font;
   xmb->font_size = 32;
   xmb->alpha = 1;
   video.dims = VIDEO_SCALE_PACK(540, 480);
   hint_ink_center = 480 - MAX(32 * 2.2f, xmb->margins_title_bottom + 32) - 6;
   list->list[0].type = FILE_TYPE_RPL_ENTRY;
   for (i = 0; i < ARRAY_SIZE(faces); i++)
   {
      input_autoconf_bind_edit(0, faces[i])->joykey = faces[i];
      bind->joykey = faces[i];
      hint_vertices = 0;
      xmb_draw_options_hint(xmb, &video, NULL, &display, list, 0);
      menu_button_glyph_set_id(&expected, symbols[i]);
      CHECK(hint_vertices == 6 + expected.strokes * MENU_BUTTON_STROKE_VERTICES, "remapped face button uses its own symbol");
   }
   quad_ctx.draw = xmb_test_hint_quad;
   display.dispctx = &quad_ctx;
   hint_vertices = 0;
   before = quad_calls;
   xmb_draw_options_hint(xmb, &video, &runs, &display, list, 0);
   CHECK(!hint_vertices && quad_calls == before + 1 && runs == 9,
         "fixed blitter draws the backing and remapped Cross");
   display.dispctx = NULL;
   menu->legend_family = MENU_BUTTONS_XBOX;
   xmb_draw_options_hint(xmb, &video, NULL, &display, list, 0);
   menu_button_glyph_set_id(&expected, MENU_SYMBOL_A);
   CHECK(hint_vertices == 6 + expected.strokes * MENU_BUTTON_STROKE_VERTICES, "Xbox bottom button draws a circled A");
   menu->legend_family = MENU_BUTTONS_NINTENDO;
   xmb_draw_options_hint(xmb, &video, NULL, &display, list, 0);
   menu_button_glyph_set_id(&expected, MENU_SYMBOL_B);
   CHECK(hint_vertices == 6 + expected.strokes * MENU_BUTTON_STROKE_VERTICES, "Nintendo bottom button draws a circled B");
   menu->legend_family = MENU_BUTTONS_PLAYSTATION;
   names.joykey = strdup("Action Button Up (4)");
   names.joyaxis = NULL;
   input_autoconf_bind_names_take(0, faces[3], &names);
   hint_name = input_autoconf_bind_names(0, faces[3])->joykey;
   xmb_draw_options_hint(xmb, &video, NULL, &display, list, 0);
   CHECK(hint_vertices == 6 && hint_scale >= 0.5625f && hint_scale < 0.75f,
         "a long profile name is borrowed and scaled alongside the action");
   hint_name = NULL;
   input_autoconf_bind_names_free(0);
   bind->joykey = NO_BTN;
   hint_ink_center = 0;
   xmb->font = saved;
}

static void xmb_test_button_labels(void)
{
   struct menu_state *menu = menu_state_get_ptr();
   settings_t *settings = config_get_ptr();
   input_bits_t held = {{0}};
   input_bits_t pressed = {{0}};
   unsigned search = RETRO_DEVICE_ID_JOYPAD_X;
   unsigned left = RETRO_DEVICE_ID_JOYPAD_Y;

   settings->bools.menu_unified_controls = false;
   settings->bools.input_menu_swap_ok_cancel_buttons = false;
   menu->legend_port = 0;
   menu->legend_pad = 0;
   menu->legend_keyboard = false;
   input_config_set_device_name(0, "DualSense");
   menu_event(settings, &held, &pressed, false);
   CHECK(string_is_equal(menu_button_label(MENU_ACTION_SEARCH), "Triangle"),
         "PlayStation Options uses Triangle");
   input_config_set_device_name(0, "Xbox Controller");
   menu_event(settings, &held, &pressed, false);
   CHECK(string_is_equal(menu_button_label(MENU_ACTION_SEARCH), "Y"),
         "replacement Xbox pad uses Y in the same slot");
   CHECK(string_is_equal(menu_button_label(MENU_ACTION_OK), "B"),
         "Xbox right button confirms");
   settings->bools.input_menu_swap_ok_cancel_buttons = true;
   CHECK(string_is_equal(menu_button_label(MENU_ACTION_OK), "A")
         && string_is_equal(menu_button_label(MENU_ACTION_CANCEL), "B"),
         "swapping confirm and cancel swaps their labels");
   input_config_set_device_name(0, "Nintendo Switch Pro Controller");
   menu_event(settings, &held, &pressed, false);
   CHECK(string_is_equal(menu_button_label(MENU_ACTION_SEARCH), "X"),
         "Nintendo Options uses X");
   {
      static const unsigned hats[] = {
         HAT_UP_MASK, HAT_DOWN_MASK, HAT_LEFT_MASK, HAT_RIGHT_MASK
      };
      struct retro_keybind *bind = input_config_bind_edit(0, search);
      unsigned j;
      for (j = 0; j < ARRAY_SIZE(hats); j++)
      {
         const char *name = msg_hash_to_str((enum msg_hash_enums)
               (MENU_ENUM_LABEL_VALUE_INPUT_JOYPAD_UP + j));
         struct retro_keybind *direction = input_autoconf_bind_edit(0,
               RETRO_DEVICE_ID_JOYPAD_UP + j);
         unsigned saved = direction->joykey;
         bind->joykey = HAT_MAP(0, hats[j]);
         CHECK(menu_button_label(MENU_ACTION_SEARCH) == name,
               "a raw primary hat borrows its translated direction");
         direction->joykey = bind->joykey = 60 + j;
         CHECK(menu_button_label(MENU_ACTION_SEARCH) == name,
               "an unnamed D-pad button borrows its translated direction");
         direction->joykey = saved;
      }
      for (j = 0; j < 2; j++)
      {
         struct retro_keybind *trigger = input_autoconf_bind_edit(0,
               RETRO_DEVICE_ID_JOYPAD_L2 + j);
         unsigned saved = trigger->joykey;
         trigger->joykey = bind->joykey = 64 + j;
         CHECK(string_is_equal(menu_button_label(MENU_ACTION_SEARCH), j ? "ZR" : "ZL"),
               "unnamed Nintendo triggers use the Nintendo legend");
         trigger->joykey = saved;
      }
   }
   input_autoconf_bind_edit(0, left)->joykey = 42;
   input_config_bind_edit(0, search)->joykey = 42;
   CHECK(string_is_equal(menu_button_label(MENU_ACTION_SEARCH), "Y"),
         "rebinding Options follows the physical button");
   {
      struct input_bind_label names;
      unsigned icon;
      const struct input_bind_label *profile;
      struct retro_keybind *bind = input_config_bind_edit(0, search);
      names.joykey  = strdup("L2");
      names.joyaxis = strdup("LT");
      input_autoconf_bind_names_take(0, left, &names);
      profile = input_autoconf_bind_names(0, left);
      input_autoconf_bind_edit(0, left)->joyaxis = AXIS_POS(4);
      CHECK(profile->joykey && menu_button_style_label(MENU_ACTION_SEARCH,
            MENU_BUTTONS_AUTO, &icon) == profile->joykey
            && icon == RARCH_FIRST_CUSTOM_BIND,
            "a custom profile name takes precedence over a family icon");
      CHECK(string_is_equal(menu_button_style_label(MENU_ACTION_SEARCH,
            MENU_BUTTONS_XBOX, &icon), "X") && icon == left,
            "a forced style keeps the physical position");
      bind->joykey = NO_BTN;
      bind->joyaxis = AXIS_POS(4);
      CHECK(profile->joyaxis && menu_button_label(MENU_ACTION_SEARCH) == profile->joyaxis,
            "an axis remap borrows the axis name even when the profile has a button");
      bind->joyaxis = AXIS_NONE;
      input_autoconf_bind_names_free(0);
   }
   input_config_bind_edit(0, search)->joykey = 13;
   CHECK(string_is_equal(menu_button_label(MENU_ACTION_SEARCH), "#13"),
         "an unprofiled physical bind uses its button number");
   {
      struct retro_keybind *bind = input_config_bind_edit(0, search);
      struct input_bind_label names;
      const struct input_bind_label *profile;
      bind->joykey = 22;
      CHECK(string_is_equal(menu_button_label(MENU_ACTION_SEARCH), "#22"),
            "an extra paddle outside the RetroPad mask keeps its number");
      input_autoconf_bind_edit(0, RARCH_MENU_TOGGLE)->joykey = 16;
      names.joykey = strdup("PS");
      names.joyaxis = NULL;
      input_autoconf_bind_names_take(0, RARCH_MENU_TOGGLE, &names);
      profile = input_autoconf_bind_names(0, RARCH_MENU_TOGGLE);
      bind->joykey = 16;
      CHECK(profile->joykey && menu_button_label(MENU_ACTION_SEARCH) == profile->joykey,
            "a remap to the guide button borrows its profile name");
      input_autoconf_bind_edit(0, RARCH_ANALOG_LEFT_X_PLUS)->joyaxis = AXIS_POS(0);
      names.joyaxis = strdup("Left Analog X+");
      input_autoconf_bind_names_take(0, RARCH_ANALOG_LEFT_X_PLUS, &names);
      profile = input_autoconf_bind_names(0, RARCH_ANALOG_LEFT_X_PLUS);
      bind->joykey = NO_BTN;
      bind->joyaxis = AXIS_POS(0);
      CHECK(profile->joyaxis && menu_button_label(MENU_ACTION_SEARCH) == profile->joyaxis,
            "a remap to a stick borrows its signed axis name");
      bind->joyaxis = AXIS_NONE;
      input_autoconf_bind_names_free(0);
   }
   input_config_bind_edit(0, search)->joykey = NO_BTN;
   input_config_set_device_name(0, "Generic Controller");
   menu_event(settings, &held, &pressed, false);
   CHECK(string_is_equal(menu_button_label(MENU_ACTION_SEARCH), "X"),
         "unknown pad uses RetroPad lettering");
   input_config_set_device_display_name(0, "Sony DualSense");
   menu_event(settings, &held, &pressed, false);
   CHECK(string_is_equal(menu_button_label(MENU_ACTION_SEARCH), "Triangle"),
         "a generic device borrows the family from its profile name");
   input_config_set_device_display_name(0, "Xbox Wireless Controller");
   menu_event(settings, &held, &pressed, false);
   CHECK(string_is_equal(menu_button_label(MENU_ACTION_SEARCH), "Y"),
         "a new profile replaces the cached family in the same slot");
   input_config_set_device_vid(0, 0x057e);
   menu_event(settings, &held, &pressed, false);
   CHECK(menu->legend_family == MENU_BUTTONS_NINTENDO,
         "a known vendor takes precedence over a display name");
   input_config_set_device_vid(0, 0);
   input_config_set_device_name(0, "DualShock 4");
   menu_event(settings, &held, &pressed, false);
   CHECK(menu->legend_family == MENU_BUTTONS_PLAYSTATION,
         "a recognized device name takes precedence over profile fallback");
   input_config_set_device_name(0, "Generic Controller");
   menu_event(settings, &held, &pressed, false);
   input_config_clear_device_display_name(0);
   menu_event(settings, &held, &pressed, false);
   CHECK(menu->legend_family == MENU_BUTTONS_AUTO,
         "clearing a profile restores the generic family");
   menu->legend_keyboard = true;
   CHECK(string_is_equal(menu_button_label(MENU_ACTION_SEARCH), "/")
         && string_is_equal(menu_button_label(MENU_ACTION_OK), "Enter"),
         "menu keyboard shortcuts are independent of pad swaps");
   {
      struct retro_keybind *bind = input_config_bind_edit(0, search);
      settings->bools.menu_unified_controls = true;
      RETRO_KEYBIND_SET_KEY(bind, RETROK_a);
      CHECK(string_is_equal(menu_button_label(MENU_ACTION_SEARCH), "A"),
            "unified controls use the bound key");
      RETRO_KEYBIND_SET_KEY(bind, RETROK_s);
      CHECK(string_is_equal(menu_button_label(MENU_ACTION_SEARCH), "S"),
            "a key edit replaces the old label immediately");
      settings->bools.menu_unified_controls = false;
   }
   menu->legend_keyboard = false;
   menu->legend_pointer = true;
   {
      static const uint16_t textures[] = MENU_BUTTON_TEXTURES(
            XMB_TEXTURE_INPUT_, XMB_TEXTURE_LAST);
      CHECK(menu_button_draw_legend(NULL, NULL, NULL, NULL, MENU_ACTION_OK, 0, 0, 0, 20, 0, 0,
            textures) == XMB_TEXTURE_INPUT_BTN_D
            && menu_button_draw_legend(NULL, NULL, NULL, NULL, MENU_ACTION_CANCEL, 0, 0, 0, 20, 0, 0,
                  textures) == XMB_TEXTURE_INPUT_BTN_R,
            "pointer icons follow the swapped confirm and cancel actions");
      menu->legend_pad = MAX_USERS;
      menu->input_state.pointer.type = MENU_POINTER_TOUCHSCREEN;
      CHECK(menu_button_draw_legend(NULL, NULL, NULL, NULL, MENU_ACTION_OK, 0, 0, 0, 20, 0, 0,
            textures) == XMB_TEXTURE_LAST
            && menu_button_draw_legend(NULL, NULL, NULL, NULL, MENU_ACTION_RIGHT, 0, 0, 0, 20, 0, 0,
                  textures) != XMB_TEXTURE_LAST,
            "touch keeps paging arrows without advertising a face button");
   }
   CHECK(!menu_dialog_legend(MENU_DIALOG_ICON_OK),
         "pointer dialogs retain their native controls");
   menu->legend_pointer = false;
   menu->legend_pad = MAX_USERS;
   CHECK(string_is_equal(menu_button_label(MENU_ACTION_SEARCH), "/"),
         "unplugging the last pad restores keyboard hints");
   menu->legend_pointer = true;
   menu->input_state.pointer.type = MENU_POINTER_TOUCHSCREEN;
   CHECK(!menu_button_label(MENU_ACTION_SEARCH),
         "touch without a pad keeps just the Options caption");
   menu->input_state.pointer.type = MENU_POINTER_MOUSE;
   CHECK(string_is_equal(menu_button_label(MENU_ACTION_SEARCH), "/"),
         "mouse movement restores desktop shortcuts");
   menu->legend_pointer = false;
   menu->input_state.pointer.type = MENU_POINTER_DISABLED;
}


static void xmb_test_options_general_group(void)
{
   static xmb_handle_t state;
   xmb_context_layout_t layout;
   size_t selection = 0;
   unsigned dims = VIDEO_SCALE_PACK(1280,720);
   memset(&state, 0, sizeof(state));
   state.context_count = 1;
   state.context_general_rows = 2;
   state.context_progress = 1;
   state.context_active = true;
   state.use_ps3_layout = true;
   state.font_size = 24;
   state.margins_screen_top = 180;
   state.margins_label_top = 8;
   state.icon_spacing_vertical = 43;
   state.active_item_factor = 3;
   xmb_context_layout(&state, dims, 0, &layout);
   CHECK(layout.general_rows == 2 && layout.first == 2,
         "Sort By and Group By occupy a separate upper group");
   CHECK(xmb_context_hit(&state, dims, 0, 20, layout.x + 1,
            layout.general_y + layout.row_height / 2) == 0,
         "Sort By hit target");
   CHECK(xmb_context_hit(&state, dims, 0, 20, layout.x + 1,
            layout.general_y + layout.row_height * 3 / 2) == 1,
         "Group By hit target");
   CHECK(xmb_context_hit(&state, dims, 0, 20, layout.x + 1,
            layout.y + layout.row_height / 2) == 2,
         "first game action retains lower item anchor");
   CHECK(xmb_context_hit(&state, dims, 0, 20, layout.x + 1,
            layout.general_y + layout.row_height * 2 + 1) == SIZE_MAX,
         "the gap between groups cannot activate a row");
   CHECK(xmb_context_scroll_cues(&layout, 2) == 0,
         "folder-only Options has no phantom content scroll arrows");
   xmb_context_focus_update(&state, dims, selection, false);
   CHECK(state.context_focus < 0, "upper group focus follows its own origin");
   selection = 3;
   CHECK(xmb_context_scroll(&state, dims, 40, 1, &selection),
         "lower game actions page independently");
   xmb_context_layout(&state, dims, selection, &layout);
   CHECK(xmb_context_hit(&state, dims, selection, 40, layout.x + 1,
            layout.general_y + layout.row_height / 2) == 0,
         "upper controls remain reachable when game actions are paged");
   state.use_ps3_layout = false;
   xmb_context_layout(&state, dims, 0, &layout);
   CHECK(layout.general_rows == 0 && layout.y == 180,
         "PSP uses a contiguous Options list");
}

static void xmb_test_icon_resolution(void)
{
   const uint64_t mib = 1ULL << 20;
   struct menu_icon_policy policy;
   struct texture_image image = {0};
   uint32_t pixels[] = {0xffff0000, 0x000000ff, 0x000000ff, 0x000000ff};
   uint32_t mask[32];
   unsigned i;
   policy = menu_icon_policy_for(0, 1080, 0, 0, 0, false);
   CHECK(policy.limit == 128, "unknown memory uses a conservative default");
   policy = menu_icon_policy_for(0, 1080, 4096*mib, 1024*mib, 0, false);
   CHECK(policy.limit == 256 && policy.list_kib == 48*1024,
         "unified memory uses the system budget once");
   CHECK(menu_icon_policy_limit(&policy, 192) == 256
         && menu_icon_policy_limit(&policy, 193) == 128
         && menu_icon_policy_limit(&policy, 769) == 64,
         "large icon sets scale down at the texture budget thresholds");
   menu_icon_policy_layout(&policy, 46);
   CHECK(policy.limit == 64 && policy.grid_limit == 256,
         "small menu icons leave the browser grid at display resolution");
   menu_icon_policy_layout(&policy, 92);
   CHECK(policy.limit == 128, "standard DPI sidebar icons have filtering headroom");
   menu_icon_policy_layout(&policy, 184);
   CHECK(policy.limit == 256 && menu_icon_policy_limit(&policy, 193) == 128,
         "high DPI restores resolution within the list budget");
   menu_icon_policy_layout(&policy, 0);
   CHECK(policy.limit == policy.grid_limit, "missing metrics use display size");
   policy = menu_icon_policy_for(0, 1080, 4096*mib, 1024*mib, 0, true);
   CHECK(menu_icon_policy_limit(&policy, 145) == 128,
         "reserve space for mipmaps");
   policy = menu_icon_policy_for(0, 2160, 16384*mib, 4096*mib, 256, false);
   menu_icon_policy_layout(&policy, 256);
   CHECK(policy.limit == 128, "dedicated VRAM limits a high DPI display");
   policy = menu_icon_policy_for(0, 2160, 16384*mib, 64*mib, 8192, false);
   CHECK(policy.limit == 64, "low available RAM limits a large discrete GPU");
   policy = menu_icon_policy_for(0, 480, 4096*mib, 2048*mib, 0, false);
   CHECK(policy.limit == 64, "small displays avoid large textures");
   menu_icon_policy_layout(&policy, 150);
   CHECK(policy.limit == 256 && policy.grid_limit == 64,
         "high DPI can raise the menu tier independently of the short edge");
   for (i = 1; i <= 3; i++)
   {
      policy = menu_icon_policy_for(i, 480, 0, 0, 0, true);
      menu_icon_policy_layout(&policy, i == 1 ? 256 : 32);
      CHECK(menu_icon_policy_limit(&policy, 1000) == (32u << i),
            "explicit resolution overrides automatic sizing");
   }
   image.pixels = pixels;
   image.width = image.height = 2;
   menu_icon_reduce(&image, 1);
   CHECK(image.width == 1 && image.height == 1 && pixels[0] == 0x40ff0000,
         "transparent neighbours preserve edge colour");

   for (i = 0; i < ARRAY_SIZE(mask); i++)
      mask[i] = 0x00123456;
   mask[0] = 0xff123456;
   mask[31] = 0x08123456;
   image.pixels = mask;
   image.width = 8;
   image.height = 4;
   menu_icon_reduce(&image, 2);
   CHECK(image.width == 2 && image.height == 1
         && mask[0] == 0x10123456 && mask[1] == 0x01123456,
         "quarter-size masks round coverage once across all sixteen samples");
   image.width = image.height = 4;
   mask[0] = 0x02123456;
   mask[1] = 0x00123456;
   mask[15] = 0xff123456;
   menu_icon_reduce(&image, 2);
   CHECK(image.width == 2 && image.height == 2
         && mask[0] == 0x01123456 && mask[1] == 0x00123456
         && mask[2] == 0x00123456 && mask[3] == 0x40123456,
         "half-size masks preserve transparent RGB and round partial coverage");

   for (i = 0; i < 18; i++)
      mask[i] = 0x00123456;
   mask[0] = 0x04123456;
   mask[17] = 0x05123456;
   image.width = 6;
   image.height = 3;
   menu_icon_reduce(&image, 2);
   CHECK(image.width == 2 && image.height == 1
         && mask[0] == 0x00123456 && mask[1] == 0x01123456,
         "third-size masks round once across all nine samples");
}

static void xmb_test_translated_edges(void)
{
   /* Two long steps (-512, -8), (+512, +8) in a shared fragment,
    * then a translated copy 1024 units
    * away on both axes. The first low word resembles a reference. */
   static const uint16_t words[] = {
      0xc400, 1024, 0x83fe, 0xfe00, 0x8401, 0x0200,
      0xc400, 1024, 0x8804, 6,
      0xe800, 2048, 4, 0xc000, 0
   };
   const uint16_t *stream = words + 10;
   struct gfx_mono_resume resume = {0};
   uint32_t first = gfx_mono_vertex(&stream, &resume, 0);
   uint32_t next = first, a, b;
   gfx_mono_edge(&stream, &resume, 4, &first, &next, &a, &b);
   CHECK(a == ((2048u << 13) | 2048u) && b == ((2040u << 13) | 1536u),
         "borrowed long delta keeps its translated origin");
   gfx_mono_edge(&stream, &resume, 3, &first, &next, &a, &b);
   CHECK(b == first, "opposite long delta restores the original position");
   gfx_mono_edge(&stream, &resume, 2, &first, &next, &a, &b);
   CHECK(!resume.contour && !resume.end && !next && stream == words + ARRAY_SIZE(words),
         "borrowed run resumes at the following contour");
}

static void xmb_test_shared_icons(xmb_handle_t *xmb)
{
   struct gfx_mono_work *work = (struct gfx_mono_work*)malloc(sizeof(*work));
   uint32_t *pixels = (uint32_t*)malloc(sizeof(work->pixels));
   gfx_surface_t first = {0}, second = {0};
   unsigned i;
   CHECK(work && pixels, "allocate monochrome comparison buffers");
   /* Compare direct output against native rasterization plus the
    * normal upload filter, including dense and detailed fallbacks. */
   for (i = 0; work && pixels && i < ARRAY_SIZE(xmb_mono_icons); i++)
   {
      unsigned side;
      for (side = 64; side <= 128; side *= 2)
      {
         struct texture_image ref = {0}, actual = {0};
         ref.width = ref.height = xmb_mono_draw_icon(work, i, GFX_MONO_SIDE);
         CHECK(ref.width == GFX_MONO_SIDE, "native monochrome icon renders");
         memcpy(pixels, work->pixels, sizeof(work->pixels));
         ref.pixels = pixels;
         menu_icon_reduce(&ref, side);
         actual.width = actual.height = xmb_mono_draw_icon(work, i, side);
         actual.pixels = work->pixels;
         menu_icon_reduce(&actual, side);
         CHECK(actual.width == side && actual.height == side
               && !memcmp(pixels, work->pixels, side * side * sizeof(*pixels)),
               "direct monochrome rendering matches filtered native pixels");
      }
   }
   if (work)
   {
      CHECK(xmb_mono_render(work, "settings.png", 0, 64) == 64
            && xmb_mono_render(work, "settings.png", 0, 128) == 128,
            "named menu artwork uses the requested render size");
      CHECK(xmb_mono_render(work, "key.png", 0, 64) == GFX_MONO_SIDE,
            "multicolour keycaps retain their native canvas before filtering");
   }
   {
      struct xmb_mono_art scratch[8], core = {0};
      menu_rows_t rows = {0};
      menu_rows_append(&rows, "Atari - Jaguar CD.lpl", "", 0, 0, 0);
      menu_rows_append(&rows, "Commodore - CD32.lpl", "", 0, 0, 0);
      menu_rows_append(&rows, "Saved view", "View.lvw", MENU_EXPLORE_TAB, 0, 0);
      CHECK(xmb_playlist_art_count(&rows, scratch, NULL, 0) == 3,
            "budget two systems and their shared CD artwork once");
      core.index = xmb_mono_find("Atari - Jaguar CD-content.png");
      menu_rows_append(&rows, "Custom artwork.lpl", "", 0, 0, 0);
      CHECK(xmb_playlist_art_count(&rows, scratch, &core, 1) == 5,
            "count core artwork once and reserve both unknown playlist slots");
      menu_rows_deinitialize(&rows);
   }
   for (i = 0; work && pixels && i < ARRAY_SIZE(xmb_mono_shared); i++)
   {
      unsigned slot = xmb_mono_shared[i][0];
      unsigned owner = xmb_mono_shared[i][1];
      unsigned side = xmb_mono_render(work, xmb_texture_path(owner), 0, GFX_MONO_SIDE);
      CHECK(owner < slot && side == GFX_MONO_SIDE, "monochrome owner loads first");
      memcpy(pixels, work->pixels, sizeof(work->pixels));
      CHECK(xmb_mono_render(work, xmb_texture_path(slot), 0, GFX_MONO_SIDE) == side &&
            !memcmp(pixels, work->pixels, sizeof(work->pixels)),
            "shared monochrome art must match pixel for pixel");
      xmb->textures.list[owner] = xmb->textures.list[slot] = &first;
      xmb_detach_mono_icons(xmb);
      CHECK(!xmb->textures.list[slot] && xmb->textures.list[owner] == &first,
            "release only the borrowed slot");
      xmb->textures.list[slot] = &second;
      xmb_detach_mono_icons(xmb);
      CHECK(xmb->textures.list[slot] == &second, "preserve independent theme art");
      xmb->textures.list[slot] = xmb->textures.list[owner] = NULL;
   }
   {
      struct xmb_mono_art art = {0};
      xmb_node_t node = {0};
      size_t cd = xmb_mono_find("Commodore - CD32-content.png");
      art.index = xmb_mono_find("Atari - Jaguar CD-content.png");
      art.surface = &first;
      xmb->playlist_art = &art;
      xmb->playlist_art_count = 1;
      CHECK(art.index < ARRAY_SIZE(xmb_mono_icons) && cd < ARRAY_SIZE(xmb_mono_icons)
            && xmb_find_mono_art(xmb, cd, false) == &art,
            "CD playlists share the same built-in content art");
      art.index = xmb_mono_find("Sega - 32X.png");
      cd = xmb_mono_find("Sega - Mega Drive - Genesis.png");
      CHECK(art.index < ARRAY_SIZE(xmb_mono_icons) && cd < ARRAY_SIZE(xmb_mono_icons)
            && !xmb_find_mono_art(xmb, cd, false),
            "keep the Genesis controller detail separate from the 32X");
      cd = xmb_mono_find("Sega - Mega-CD - Sega CD.png");
      CHECK(art.index < ARRAY_SIZE(xmb_mono_icons) && cd < ARRAY_SIZE(xmb_mono_icons)
            && xmb_find_mono_art(xmb, cd, false) == &art,
            "reuse identical 32X and Mega-CD system artwork");
      CHECK(!xmb->mono_core_icons, "playlists need no core icon table");
      first.handle = 1;
      CHECK(xmb_find_mono_art(xmb, cd, true) != NULL
            && !xmb->playlist_art_count
            && xmb->mono_core_count == 1 && xmb->mono_core_icons[0].surface == &first
            && xmb_find_mono_art(xmb, art.index, false) == xmb->mono_core_icons,
            "core owns shared art across playlist rebuilds");
      for (i = 0; i < ARRAY_SIZE(xmb_mono_icons) && xmb->mono_core_count < 17; i++)
         if (i != art.index)
            CHECK(xmb_find_mono_art(xmb, i, true) != NULL,
                  "grow core cache past its first allocation");
      CHECK(xmb->mono_core_count >= 17
            && xmb_find_mono_art(xmb, art.index, true) == xmb->mono_core_icons
            && xmb->mono_core_icons[0].surface == &first,
            "existing core row retains its slot after cache growth");
      xmb->mono_core_count = 0;
      free(xmb->mono_core_icons);
      xmb->mono_core_icons = NULL;
      node.icon = &second;
      node.content_icon = &first;
      node.borrowed_content = true;
      xmb_node_detach_icons(&node);
      CHECK(!node.content_icon && !node.borrowed_content && node.icon == &second,
            "detach content without touching the independent system icon");
      xmb->playlist_art = NULL;
      xmb->playlist_art_count = 0;
   }
   free(pixels);
   free(work);
}

static void test_main_editor(xmb_handle_t *xmb)
{
   static const enum msg_hash_enums ids[] = {
      MENU_ENUM_LABEL_CORE_LIST, MENU_ENUM_LABEL_LOAD_CONTENT_LIST,
      MENU_ENUM_LABEL_VALUE_XMB_EDIT_MAIN
   };
   menu_main_editor_t *e = &xmb->main_editor;
   settings_t *settings = config_get_ptr();
   menu_main_state_t ozone, check, saved;
   menu_rows_t rows = {0};
   unsigned i;
   bool kiosk = settings->bools.kiosk_mode_enable;
   settings->bools.kiosk_mode_enable = false;
   menu_main_read(&ozone, settings, false);
   menu_main_read(&saved, settings, true);
   for (i = 0; i < ARRAY_SIZE(ids); i++)
   {
      menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)calloc(1, sizeof(*cbs));
      cbs->enum_idx = ids[i];
      menu_rows_append(&rows, "Row", "row", MENU_SETTING_ACTION, 0, i);
      rows.list[i].actiondata = cbs;
   }
   e->xmb = e->open = true;
   menu_main_defaults(e->history);
   menu_main_arrange(e, &rows);
   menu_main_index(e);
   CHECK(e->count == 2, "XMB recovery command cannot be hidden");
   menu_main_input(e, MENU_ACTION_RIGHT);
   menu_main_input(e, MENU_ACTION_OK);
   menu_main_input(e, MENU_ACTION_SCAN);
   menu_main_input(e, MENU_ACTION_RIGHT);
   e->selection = menu_main_fields(e) + MENU_MAIN_APPLY;
   menu_main_input(e, MENU_ACTION_OK);
   menu_main_read(e->history, settings, true);
   menu_main_read(&check, settings, false);
   CHECK(!memcmp(&check, &ozone, sizeof(check)), "XMB edits leave Ozone unchanged");
   CHECK(e->history[0].scale[0] == 110 && !e->open && e->refresh,
         "XMB advanced edit saves icon size");
   menu_main_arrange(e, &rows);
   menu_main_index(e);
   CHECK(rows.size == 2 && menu_main_row(&rows, MENU_ENUM_LABEL_LOAD_CONTENT_LIST) == 0
         && menu_main_row(&rows, MENU_ENUM_LABEL_VALUE_XMB_EDIT_MAIN) == 1
         && e->count == 2, "hidden entries remain editable after Apply");
   e->at = e->last = 0;
   e->advanced = false;
   e->selection = 1;
   menu_main_input(e, MENU_ACTION_OK);
   CHECK(!e->history[e->at].hidden, "hidden command can be restored");
   menu_main_input(e, MENU_ACTION_CANCEL);
   CHECK(e->history[0].hidden != 0, "Cancel restores saved visibility");
   menu_main_write(&saved, settings, true);
   settings->bools.kiosk_mode_enable = kiosk;
   memset(e, 0, sizeof(*e));
   menu_rows_deinitialize(&rows);
}

static unsigned launch_count;

static int test_playlist_run(const char *path, const char *label, unsigned type,
      size_t idx, size_t entry_idx)
{
   CHECK(idx == 1 && entry_idx == 42, "launch uses the source playlist index");
   launch_count++;
   return 0;
}

static int test_playlist_open(const char *path, const char *label, unsigned type,
      size_t idx, size_t entry_idx)
{
   menu_list_t *lists = menu_state_get_ptr()->entries.list;
   menu_rows_append(lists->menu_stack[0], "Options", "", 0, 0, 0);
   lists->selection_buf[0] = lists->selection_buf[1];
   return 0;
}

static void test_playlist_action(xmb_handle_t *xmb)
{
   struct menu_state *st = menu_state_get_ptr();
   menu_list_t lists = *st->entries.list;
   menu_list_t *saved = st->entries.list;
   const menu_ctx_driver_t *driver = st->driver_ctx;
   menu_rows_t games = {0}, actions = {0}, stack = {0};
   menu_rows_t *selection[] = {&games, &actions};
   menu_rows_t *stacks[] = {&stack};
   menu_file_list_cbs_t open = {0}, run = {0};
   struct menu_row_view entry;
   unsigned pass;
   MENU_ENTRY_INITIALIZE(entry);
   lists.selection_buf = selection;
   lists.menu_stack = stacks;
   st->entries.list = &lists;
   st->driver_ctx = &menu_ctx_xmb;
   xmb->is_playlist = true;
   menu_rows_append(&games, "Game", "", FILE_TYPE_RPL_ENTRY, 0, 42);
   menu_rows_append(&actions, "Other", "", FILE_TYPE_PLAYLIST_ENTRY, 0, 42);
   menu_rows_append(&actions, "Run", "", FILE_TYPE_PLAYLIST_ENTRY, 0, 42);
   games.list[0].actiondata = &open;
   actions.list[1].actiondata = &run;
   open.action_ok = test_playlist_open;
   open.enum_idx = MENU_ENUM_LABEL_PLAYLIST_ENTRY;
   run.action_ok = test_playlist_run;
   CHECK(menu_playlist_direct_launch(config_get_ptr()), "XMB defaults to Run Content");
   for (pass = 0; pass < 5; pass++)
   {
      selection[0] = &games;
      st->selection_ptr = 0;
      launch_count = 0;
      config_get_ptr()->uints.playlist_entry_action = pass == 2;
      run.enum_idx = pass == 3 ? MENU_ENUM_LABEL_RESUME_CONTENT
            : pass == 4 ? MSG_UNKNOWN : MENU_ENUM_LABEL_RUN;
      xmb_menu_entry_action(xmb, &entry, 0, pass == 1 ? MENU_ACTION_SELECT : MENU_ACTION_OK);
      CHECK(selection[0] == &actions && launch_count == (pass == 0 || pass == 3),
            "confirm runs or resumes once, explicit Options and missing Run stay open");
   }
   games.list[0].actiondata = actions.list[1].actiondata = NULL;
   st->entries.list = saved;
   st->driver_ctx = driver;
   st->selection_ptr = 0;
   xmb->is_playlist = false;
   menu_rows_deinitialize(&games);
   menu_rows_deinitialize(&actions);
   menu_rows_deinitialize(&stack);
}

static void test_quick_menu_detection(menu_rows_t *stack, menu_rows_t *list,
      menu_handle_t *driver)
{
   runloop_state_t *runloop = runloop_state_get_ptr();
   enum rarch_core_type core = runloop->current_core_type;
   char content[PATH_MAX_LENGTH];
   char deferred[sizeof(driver->deferred_path)];
   const char *saved = list->list[0].label;
   strlcpy(content, path_get(RARCH_PATH_CONTENT), sizeof(content));
   strlcpy(deferred, driver->deferred_path, sizeof(deferred));
   list->list[0].label = (char*)MENU_ENUM_LABEL_RESTART_CONTENT_STR;
   menu_rows_append(stack, "", MENU_ENUM_LABEL_MAIN_MENU_STR, 0, 0, 0);
   CHECK(!menu_is_running_quick_menu() && !menu_quick_stack_root(stack, driver),
         "Back to Main leaves no Quick Menu ancestor");
   menu_rows_append(stack, "", MENU_ENUM_LABEL_CONTENT_SETTINGS_STR, 0, 0, 0);
   CHECK(menu_is_running_quick_menu() && menu_quick_stack_root(stack, driver) == 2,
         "Quick Menu with Resume hidden or moved");
#ifdef HAVE_LIBRETRODB
   CHECK(menu_entries_explore_is_quick_menu(), "Explore recognizes reordered Quick Menu");
#endif
   menu_rows_append(stack, "", MENU_ENUM_LABEL_SAVESTATE_LIST_STR, 0, 0, 0);
   CHECK(!menu_is_running_quick_menu() && menu_quick_stack_root(stack, driver) == 2,
         "F1 finds the parent without treating a child as the root");
   list->list[0].label = (char*)MENU_ENUM_LABEL_STATE_SLOT_STR;
   CHECK(menu_is_running_quick_menu(), "State Slot retains driver Quick Menu handling");
   menu_rows_pop(stack, NULL);
   menu_rows_pop(stack, NULL);
   menu_rows_append(stack, "", MENU_ENUM_LABEL_DEFERRED_RPL_ENTRY_ACTIONS_STR, 0, 0, 0);
   runloop->current_core_type = CORE_TYPE_PLAIN;
   path_set(RARCH_PATH_CONTENT, "Alpha.nes");
   strlcpy(driver->deferred_path, "Beta.nes", sizeof(driver->deferred_path));
   list->list[0].label = (char*)MENU_ENUM_LABEL_RUN_STR;
   CHECK(!menu_is_running_quick_menu() && !menu_quick_stack_root(stack, driver),
         "Inactive playlist actions are separate from the running game");
   strlcpy(driver->deferred_path, "Alpha.nes", sizeof(driver->deferred_path));
   list->list[0].label = (char*)MENU_ENUM_LABEL_RESTART_CONTENT_STR;
   CHECK(menu_is_running_quick_menu() && menu_quick_stack_root(stack, driver) == 2,
         "Running History entry is the Quick Menu even with Resume hidden");
   menu_rows_append(stack, "", MENU_ENUM_LABEL_SAVESTATE_LIST_STR, 0, 0, 0);
   CHECK(menu_quick_stack_root(stack, driver) == 2,
         "Reopening History Save States preserves the running entry");
   runloop->current_core_type = CORE_TYPE_DUMMY;
   CHECK(!menu_quick_stack_root(stack, driver),
         "A stale History path cannot identify a game after unload");
   menu_rows_pop(stack, NULL);
   runloop->current_core_type = core;
   path_set(RARCH_PATH_CONTENT, content);
   strlcpy(driver->deferred_path, deferred, sizeof(driver->deferred_path));
   menu_rows_pop(stack, NULL);
   menu_rows_pop(stack, NULL);
   list->list[0].label = (char*)saved;
}

int main(int argc, char **argv)
{
   static menu_handle_t driver;
   static menu_list_t lists;
   static menu_rows_t list;
   static menu_rows_t stack;
   static menu_rows_t *selection[] = {&list};
   static menu_rows_t *stacks[] = {&stack};
   xmb_handle_t *xmb = (xmb_handle_t*)calloc(1, sizeof(*xmb));
   struct menu_state *menu_st = menu_state_get_ptr();

   CHECK(xmb != NULL, "allocate XMB fixture");
   if (!xmb)
      return 1;
   retroarch_config_init();
   config_set_defaults(config_get_ptr());
   strlcpy(config_get_ptr()->arrays.menu_driver, "xmb", sizeof(config_get_ptr()->arrays.menu_driver));
   lists.selection_buf = selection;
   lists.selection_buf_size = 1;
   lists.menu_stack = stacks;
   lists.menu_stack_size = 1;
   menu_st->entries.list = &lists;
   menu_st->driver_data = &driver;
   menu_st->userdata = xmb;
   xmb->system_tab_end = 1;
   xmb->tabs[0] = XMB_SYSTEM_TAB_MAIN;
   xmb->tabs[1] = XMB_SYSTEM_TAB_SETTINGS;
   menu_rows_append(&list, "selected-title", "", FILE_TYPE_PLAIN, 0, 0);
   menu_rows_append(&list, "other-title", "", FILE_TYPE_PLAIN, 0, 0);
   test_quick_menu_detection(&stack, &list, &driver);
   test_main_editor(xmb);
   test_playlist_action(xmb);
   xmb_test_icon_resolution();
   xmb_test_translated_edges();
   xmb_test_shared_icons(xmb);
   xmb_test_description_spacing();
   xmb_test_browser_preview(xmb, &lists);
   xmb_test_group_thumbnail_targets(xmb, &lists);
   xmb_test_settings_parent();
   xmb_test_options_paging_glyphs();
   xmb_test_selection_glow();
   xmb_test_settings_backdrop();
   xmb_test_status(xmb);
   xmb_test_status_ink();
   xmb_test_status_options();
   xmb_test_options_proportions();
   xmb_test_options_item_anchor();
   xmb_test_options_general_group();
   xmb_test_category_caption_visibility();
   xmb_test_options_parent_text_focus();
   xmb_test_context_icons(xmb);
   xmb_test_context(xmb);
   xmb_test_selection_motion();
   xmb_test_playlist_artwork_inset();
   xmb_test_same_depth_refresh();
   xmb_test_category_motion();
   xmb_test_context_navigation(xmb);
   xmb_test_context_hover(xmb);
   xmb_test_context_touch(xmb);
   xmb_test_context_dismissal(xmb);
   xmb_test_dialog_contrast();
   xmb_test_context_theme(xmb);
   xmb_test_context_cross();
   xmb_test_context_artwork(xmb);
   xmb_test_options_hint(xmb, &list);
   xmb_test_context_footer(xmb);
   xmb_test_context_ticker(xmb);
   xmb_test_context_captions(xmb);
   xmb_test_wallpaper_requests(xmb, argc > 0 ? argv[0] : NULL);
   xmb_test_text_contrast();
   xmb_test_context_surface(xmb);
   xmb_test_options_reflection();
   xmb_test_context_blur(xmb);
   xmb_test_controls_setting(argc > 1 ? argv[1] : NULL);
   xmb_test_memory(xmb, &list);
   xmb_test_sparkle_mesh();
   xmb_test_horizontal_names();
   xmb_test_borrowed_paths();
   xmb_test_snapshot_storage(xmb);
   {
      size_t count = list.size;
      unsigned row_type = list.list[0].type;
      char *label = list.list[0].label;
      list.list[0].type = FILE_TYPE_RDB;
      CHECK(menu_entries_get_type(0) == FILE_TYPE_RDB, "Explore row type");
#ifdef HAVE_LIBRETRODB
      list.list[0].label = (char*)MENU_ENUM_LABEL_RESUME_CONTENT_STR;
      CHECK(menu_entries_explore_is_quick_menu(), "Explore resume opens Quick Menu");
      list.list[0].label = NULL;
      CHECK(!menu_entries_explore_is_quick_menu(), "missing Explore label");
#endif
      list.size = 0;
      CHECK(!menu_entries_get_type(0), "selection outlived Explore rows");
#ifdef HAVE_LIBRETRODB
      CHECK(!menu_entries_explore_is_quick_menu(), "empty Explore list");
#endif
      list.size = count;
      list.list[0].type = row_type;
      list.list[0].label = label;
   }
   xmb_test_render(xmb, &list);
   xmb_test_actions(xmb, &list);
   xmb_test_settings_pointer(xmb, &list, &stack);
   xmb_test_hint_remaps(xmb, &list);
   {
      struct menu_state *state = menu_state_get_ptr();
      menu_dialog_buttons_t buttons;
      menu_dialog_confirm_set(state, MSG_PIX16_QUIT_CONFIRM, CMD_EVENT_QUIT);
      menu_dialog_get_buttons(state, &buttons);
      CHECK(buttons.count == 2 && buttons.highlight == 1
            && buttons.label[0] == MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_CANCEL
            && buttons.label[1] == MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_QUIT,
            "quit confirmation names the action and preserves its selection");
      menu_dialog_confirm_clear(state);
   }
   xmb_test_button_labels();
   xmb_test_submenu_motion();
   xmb_test_submenu_reversal();
   xmb_test_root_parent_reversal();
   xmb_test_context_parent_retirement();
   xmb_test_parent_chain();
   xmb_test_parent_reflow();
   xmb_test_parent_invalidation();
   xmb_free(xmb);
   free(xmb);
   menu_rows_deinitialize(&list);
   menu_st->entries.list = NULL;
   menu_st->driver_data = NULL;
   menu_st->userdata = NULL;
   printf("xmb_usability: %u failures\n", failures);
   return failures ? 1 : 0;
}
