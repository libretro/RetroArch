#include "../../input/overlay_v2_art.h"

/* Composite straight-alpha artwork at thumbnail resolution. Both pixel
 * formats store alpha in the high byte and use the same channel order
 * for the source and destination. */
static bool ozone_pad_stamp(struct texture_image *dst, const char *art,
      float x, float y, float w, float h, float opacity)
{
   struct texture_image src = {0};
   unsigned u, v;
   unsigned bw = MAX(1, (int)(w * dst->width * 2 + 0.5f));
   unsigned bh = MAX(1, (int)(h * dst->height * 2 + 0.5f));
   int left = (int)(x * dst->width + 0.5f) - (int)bw / 2;
   int top = (int)(y * dst->height + 0.5f) - (int)bh / 2;
   src.supports_rgba = dst->supports_rgba;
   if (!input_overlay_v2_render_art_sized(&src, art, bw, bh))
      return false;
   for (v = 0; v < src.height; v++)
   {
      int dy = top + (int)v;
      if (dy < 0 || dy >= (int)dst->height)
         continue;
      for (u = 0; u < src.width; u++)
      {
         int dx = left + (int)u;
         uint32_t pixel = src.pixels[v * src.width + u];
         unsigned a = (unsigned)((pixel >> 24) * opacity + 0.5f);
         uint32_t *out, result;
         unsigned b, shift;
         if (!a || dx < 0 || dx >= (int)dst->width)
            continue;
         out = dst->pixels + dy * dst->width + dx;
         b = ((*out >> 24) * (255 - a) + 127) / 255;
         result = (a + b) << 24;
         for (shift = 0; shift < 24; shift += 8)
            result |= ((((pixel >> shift) & 255) * a
                     + ((*out >> shift) & 255) * b) / (a + b)) << shift;
         *out = result;
      }
   }
   image_texture_free(&src);
   return true;
}

/* Prefer a populated page in the window orientation. Some pointer
 * layouts start with only the reveal button visible. */
static unsigned ozone_pad_page(config_file_t *cfg, bool portrait,
      unsigned *count, float *aspect)
{
   unsigned pages = 1, i, best = 0, page = 0;
   config_get_uint(cfg, "overlays", &pages);
   for (i = 0; i < pages && i < 64; i++)
   {
      char key[64], name[128];
      unsigned n, score;
      float ratio = 0;
      snprintf(key, sizeof(key), "overlay%u_descs", i);
      if (!config_get_uint(cfg, key, &n) || !n)
         continue;
      snprintf(key, sizeof(key), "overlay%u_aspect_ratio", i);
      if (!config_get_float(cfg, key, &ratio) || !(ratio >= 0.2f && ratio <= 5.0f))
      {
         snprintf(key, sizeof(key), "overlay%u_name", i);
         ratio = config_get_array(cfg, key, name, sizeof(name)) && strstr(name, "portrait")
               ? 9.0f / 16 : 16.0f / 9;
      }
      score = 1 + (n > 1) + ((ratio < 1) == portrait ? 2 : 0);
      if (score > best)
      {
         *aspect = ratio;
         *count = n;
         best = score;
         page = i;
         if (score == 4)
            break;
      }
   }
   return page;
}

/* Cache visible cells only. Saved rows use a list-relative key and
 * are invalidated when the picker is populated again. */
static void ozone_pad_preview_load(ozone_pad_preview_t *preview, unsigned index,
      const char *saved, bool portrait, bool enlarged)
{
   config_file_t *cfg;
   struct texture_image image = {0};
   bool complete = true;
   unsigned i, count = 0, page = 0;
   unsigned edge = enlarged ? 768 : 384;
   preview->enlarged = enlarged;
   preview->key = 0;
   preview->portrait = portrait;
   preview->rendered = false;
   preview->count = 0;
   if (saved)
   {
      int64_t size = path_get_size(saved);
      if (size <= 0 || size > 1024 * 1024)
         return;
      cfg = config_file_new_from_path_to_string(saved);
   }
   else
      cfg = overlay_builtin_load(overlay_builtin_pads[index].path);
   if (!cfg)
      return;
   page = ozone_pad_page(cfg, portrait, &count, &preview->aspect);
   if (!count)
   {
      config_file_free(cfg);
      return;
   }
   image.width = MIN(edge, (unsigned)(edge * preview->aspect));
   image.height = MIN(edge, (unsigned)(edge / preview->aspect));
   image.supports_rgba = gfx_surface_wants_rgba();
   image.pixels = (uint32_t*)calloc(image.width * image.height, sizeof(uint32_t));
   complete = image.pixels != NULL;
   for (i = 0; i < count && i < 512 && preview->count < ARRAY_SIZE(preview->buttons); i++)
   {
      char key[64], desc[256], shape[16];
      float x, y, w, h, opacity = 1.0f;
      struct config_entry_list *art;
      struct ozone_pad_button *b;
      snprintf(key, sizeof(key), "overlay%u_desc%u_overlay", page, i);
      if (!(art = config_get_entry(cfg, key)) || !art->value || !*art->value)
         continue;
      snprintf(key, sizeof(key), "overlay%u_desc%u", page, i);
      if (!config_get_array(cfg, key, desc, sizeof(desc))
            || sscanf(desc, "%*[^,],%f,%f,%15[^,],%f,%f", &x, &y, shape, &w, &h) != 5
            || !(x >= 0 && y >= 0 && x <= 1 && y <= 1 && w > 0 && h > 0))
         continue;
      snprintf(key, sizeof(key), "overlay%u_desc%u_alpha_mod", page, i);
      if (!config_get_float(cfg, key, &opacity) || !(opacity >= 0 && opacity <= 1))
         opacity = 1;
      if (!opacity)
         continue;
      if (complete && (w > 0.5f || h > 0.5f || strncmp(art->value, "@shape/", 7)
               || !ozone_pad_stamp(&image, art->value, x, y, w, h, opacity)))
         complete = false;
      b = &preview->buttons[preview->count++];
      b->x = (uint8_t)(x * 255 + 0.5f);
      b->y = (uint8_t)(y * 255 + 0.5f);
      b->w = (uint8_t)(MIN(1.0f, w * 2) * 255 + 0.5f);
      b->h = (uint8_t)(MIN(1.0f, h * 2) * 255 + 0.5f);
      b->round = string_is_equal(shape, "radial");
   }
   config_file_free(cfg);
   if (complete && preview->count)
      preview->rendered = gfx_surface_take_image(gfx_surface_still(
               &preview->surface, TEXTURE_FILTER_LINEAR), &image);
   image_texture_free(&image);
}

/* Rasterization, file reads and surface submission belong on the main
 * thread. Bound new work when paging through a large collection. */
static void ozone_pad_preview_prepare(ozone_handle_t *ozone, unsigned dims)
{
   struct menu_state *st = menu_state_get_ptr();
   menu_rows_t *rows = MENU_LIST_GET_SELECTION(st->entries.list, 0);
   ozone_net_grid_t g = ozone_net_layout(ozone, dims);
   bool portrait = VIDEO_SCALE_H(dims) > VIDEO_SCALE_W(dims);
   unsigned budget = 2;
   int i;
   for (i = g.first; budget && i < g.count && i < g.first + g.page; i++)
   {
      const struct menu_row *row = &rows->list[i];
      const menu_file_list_cbs_t *cbs = (const menu_file_list_cbs_t*)row->actiondata;
      ozone_pad_preview_t *preview;
      size_t key = row->entry_idx;
      const char *saved = NULL;
      bool detail = ozone->more_open && ozone->layout_menu == MSG_OZONE_LAYOUT_MANAGE
            && ozone->detail_width && i == (int)ozone->more_target_selection;
      if ((unsigned)(i - g.first) >= ARRAY_SIZE(ozone->pad_previews))
         break;
      if (cbs && cbs->enum_idx == MSG_REMOTE_PAD_CURRENT && key >= 2)
         key -= 2;
      else if (row->type != FILE_TYPE_OVERLAY_BUILTIN)
         continue;
      if (key > ARRAY_SIZE(overlay_builtin_pads))
         continue;
      if (key == ARRAY_SIZE(overlay_builtin_pads))
      {
         key += i;
         saved = row->path;
      }
      preview = &ozone->pad_previews[i - g.first];
      if (preview->key == key + 1 && preview->portrait == portrait
            && (!detail || preview->enlarged))
         continue;
      /* Publish the key only once the geometry is complete. */
      ozone_pad_preview_load(preview, (unsigned)key, saved, portrait, detail);
      preview->key = (unsigned)key + 1;
      budget--;
   }
}

static void ozone_pad_preview_draw(ozone_handle_t *ozone,
      const ozone_pad_preview_t *preview, gfx_display_t *disp, void *userdata,
      unsigned dims, math_matrix_4x4 *matrix, int cx, int cy, int width, int height,
      float *tint)
{
   float screen[16] = COLOR_HEX_TO_FLOAT(0x101822, 0.90f);
   float white[16] = COLOR_HEX_TO_FLOAT(0xFFFFFF, 0.88f);
   int scale = MIN(110, (int)(ozone->more_open && ozone->layout_menu == MSG_OZONE_LAYOUT_MANAGE
         && ozone->detail_width ? ozone->detail_scale[0] : ozone->net_scale[0]));
   int w = MIN(width * 4 / 5, (int)(height * preview->aspect)) * scale / 100;
   int h;
   unsigned i;
   w = MIN(w, (int)((height + height / 20) * preview->aspect));
   h = (int)(w / preview->aspect);
   if (w < 8)
      return;
   ozone_grid_panel(ozone, disp, userdata, dims, matrix,
         cx - w / 2, cy - h / 2, w, h, screen);
   w = w * 9 / 10;
   h = h * 9 / 10;
   if (preview->rendered && GFX_SURFACE_HANDLE(preview->surface) && !preview->surface->inflight)
   {
      gfx_display_set_alpha(white, 1.0f);
      ozone_draw_icon(disp, userdata, dims, w, h, GFX_SURFACE_HANDLE(preview->surface),
            cx - w / 2, cy - h / 2, 0.0f, 1.0f, white, matrix);
      return;
   }
   for (i = 0; i < preview->count; i++)
   {
      const struct ozone_pad_button *b = &preview->buttons[i];
      int x = cx - w / 2 + b->x * w / 255;
      int y = cy - h / 2 + b->y * h / 255;
      int bw = MAX(2, b->w * w / 255);
      int bh = MAX(2, b->h * h / 255);
      float *color = b->x > 153 ? tint : white;
      if (b->round)
         ozone_home_glyph(ozone, disp, userdata, dims, matrix, OZ_HOME_CIRCLE,
               x, y, MIN(bw, bh), color);
      else
         ozone_grid_panel(ozone, disp, userdata, dims, matrix,
               x - bw / 2, y - bh / 2, bw, bh, color);
   }
}
