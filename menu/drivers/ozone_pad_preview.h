/* Cache visible cells only. Saved rows use a list-relative key and
 * are invalidated when the picker is populated again. */
static void ozone_pad_preview_load(ozone_pad_preview_t *preview, unsigned index,
      const char *saved)
{
   config_file_t *cfg;
   unsigned i, count = 0, page = 0;
   if (preview->key == index + 1)
      return;
   preview->key = index + 1;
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
   config_get_uint(cfg, "overlay0_descs", &count);
   /* Some pointer layouts start with only the reveal button visible. */
   if (count == 1 && config_get_entry(cfg, "overlay2_descs")
         && config_get_uint(cfg, "overlay2_descs", &count))
      page = 2;
   for (i = 0; i < count && i < 512 && preview->count < ARRAY_SIZE(preview->buttons); i++)
   {
      char key[64], desc[256], shape[16];
      float x, y, w, h;
      struct ozone_pad_button *b;
      snprintf(key, sizeof(key), "overlay%u_desc%u_overlay", page, i);
      if (!config_get_array(cfg, key, desc, sizeof(desc)) || !*desc)
         continue;
      snprintf(key, sizeof(key), "overlay%u_desc%u", page, i);
      if (!config_get_array(cfg, key, desc, sizeof(desc))
            || sscanf(desc, "%*[^,],%f,%f,%15[^,],%f,%f", &x, &y, shape, &w, &h) != 5
            || !(x >= 0 && y >= 0 && x <= 1 && y <= 1 && w > 0 && h > 0))
         continue;
      b = &preview->buttons[preview->count++];
      b->x = (uint8_t)(x * 255 + 0.5f);
      b->y = (uint8_t)(y * 255 + 0.5f);
      b->w = (uint8_t)(MIN(1.0f, w * 2) * 255 + 0.5f);
      b->h = (uint8_t)(MIN(1.0f, h * 2) * 255 + 0.5f);
      b->round = string_is_equal(shape, "radial");
   }
   config_file_free(cfg);
}

static void ozone_pad_preview_draw(ozone_handle_t *ozone,
      const ozone_pad_preview_t *preview, gfx_display_t *disp, void *userdata,
      unsigned dims, math_matrix_4x4 *matrix, int cx, int cy, int width, int height,
      float *tint)
{
   float screen[16] = COLOR_HEX_TO_FLOAT(0x101822, 0.90f);
   float white[16] = COLOR_HEX_TO_FLOAT(0xFFFFFF, 0.88f);
   int scale = MIN(110, (int)ozone->net_scale[0]);
   int w = MIN(width * 4 / 5, height * 16 / 9) * scale / 100;
   int h = w * 9 / 16;
   unsigned i;
   if (w < 8)
      return;
   ozone_grid_panel(ozone, disp, userdata, dims, matrix,
         cx - w / 2, cy - h / 2, w, h, screen);
   w = w * 9 / 10;
   h = h * 9 / 10;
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
