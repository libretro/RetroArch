/* RetroArch - GPLv3 or later. Included by ozone.c.
 * The layout uses a 400 x 240 canvas. Inputs are RetroPad positions,
 * independent of menu navigation bindings and the last menu device. */
static void ozone_pad_draw(ozone_handle_t *ozone, gfx_display_t *disp,
      void *userdata, unsigned dims, math_matrix_4x4 *matrix, int top, int bottom)
{
   static const unsigned face[] = { RETRO_DEVICE_ID_JOYPAD_B,
      RETRO_DEVICE_ID_JOYPAD_Y, RETRO_DEVICE_ID_JOYPAD_A, RETRO_DEVICE_ID_JOYPAD_X };
   static const uint32_t xbox_ink[] = {0x87E46AFF, 0x55BFFFFF, 0xFF6868FF, 0xFFCB47FF};
   static const uint32_t ps_ink[] = {0x80BFFFFF, 0xFFA8DCFF, 0xFF8585FF, 0x62E4CCFF};
   static const int dx[] = {0, -30, 30, 0};
   static const int dy[] = {30, 0, 0, -30};
   unsigned family = ozone->pad_preview.family;
   bool ps = family == MENU_BUTTONS_PLAYSTATION;
   bool xbox = family == MENU_BUTTONS_XBOX;
   bool nintendo = family == MENU_BUTTONS_NINTENDO;
   bool offset = xbox || nintendo;
   int cross_x = offset ? 144 : 83;
   int cross_y = offset ? 149 : 97;
   int width = VIDEO_SCALE_W(dims);
   float scale = MIN(width / 420.0f, (bottom - top) / 260.0f);
   int cx = width / 2;
   int cy = (top + bottom) / 2;
   float shell[16] = COLOR_HEX_TO_FLOAT(0x697686, 1.0f);
   float light[16] = COLOR_HEX_TO_FLOAT(0xCED5E0, 1.0f);
   float dark[16] = COLOR_HEX_TO_FLOAT(0x323944, 1.0f);
   float key[16] = COLOR_HEX_TO_FLOAT(0x171C24, 1.0f);
   float on[16] = COLOR_HEX_TO_FLOAT(0x35E6DE, 1.0f);
   float *body = ozone->pad_preview.dualsense ? light : shell;
   font_data_t *font = ozone->fonts.footer.font;
   unsigned i;
   if (scale < 0.5f || !disp->dispctx || !font)
      return;

#define PAD_X(x) (cx + (int)(((x) - 200) * scale))
#define PAD_Y(y) (cy + (int)(((y) - 120) * scale))
#define PAD_DOWN(id) (ozone->pad_preview.buttons & (1u << (id)))
#define PAD_COLOR(id) (PAD_DOWN(id) ? on : key)
#define PAD_INK(id) (PAD_DOWN(id) ? 0x111722FFu : 0xFFFFFFFFu)
#define PAD_BOX(x,y,w,h,c) gfx_display_draw_quad(disp, userdata, dims, \
      PAD_X(x) - (int)((w)*scale/2), PAD_Y(y) - (int)((h)*scale/2), \
      VIDEO_SCALE_PACK((int)((w)*scale), (int)((h)*scale)), dims, c, NULL)
#define PAD_DISC(x,y,d,c) ozone_home_glyph(ozone, disp, userdata, dims, matrix, \
      OZ_HOME_CIRCLE, PAD_X(x), PAD_Y(y), (int)((d)*scale), c)

   /* The centre bridge joins two round shoulders. Taper each grip
    * towards the wrist, with a wider flare on the Xbox controller. */
   PAD_BOX(200, 101, 236, xbox ? 142 : 130, body);
   gfx_display_blend_begin(disp->dispctx, userdata);
   for (i = 0; i < 2; i++)
   {
      int side = i ? 1 : -1;
      int j;
      PAD_DISC(200 + side * 117, 101, xbox ? 142 : 130, body);
      for (j = 1; j <= 7; j++)
         PAD_DISC(200 + side * (117 + j * (xbox ? 5 : nintendo ? 3 : 4)),
               101 + j * (ps ? 14 : 13), 130 - j * (nintendo ? 7 : 8), body);
   }
   gfx_display_blend_end(disp->dispctx, userdata);
   if (ps)
   {
      PAD_BOX(200, 67, 102, 52, dark);
      PAD_BOX(200, 93, 92, 3, on);
   }
   if (nintendo)
   {
      PAD_BOX(172, 58, 13, 13, dark);
      gfx_display_blend_begin(disp->dispctx, userdata);
      PAD_DISC(228, 58, 18, dark);
      PAD_DISC(228, 58, 12, key);
      gfx_display_blend_end(disp->dispctx, userdata);
   }
   if (xbox)
   {
      gfx_display_blend_begin(disp->dispctx, userdata);
      PAD_DISC(200, 56, 32, dark);
      PAD_DISC(200, 56, 20, light);
      gfx_display_blend_end(disp->dispctx, userdata);
   }
   PAD_BOX(cross_x, cross_y, 24, 24, key);
   for (i = 0; i < 4; i++)
   {
      unsigned id = RETRO_DEVICE_ID_JOYPAD_UP + i;
      int side = (i & 1) ? 1 : -1;
      unsigned shoulder = RETRO_DEVICE_ID_JOYPAD_L + i;
      const char *label = menu_button_default_label(shoulder, family);
      int x = 200 + side * 117;
      int y = i < 2 ? 40 : 16;
      float size = MIN(1.0f, 15 * scale / MAX(1, ozone->fonts.footer.line_height));
      PAD_BOX(cross_x + (i >= 2 ? side * 25 : 0),
            cross_y + (i < 2 ? side * 25 : 0), i < 2 ? 23 : 27,
            i < 2 ? 27 : 23, PAD_COLOR(id));
      PAD_BOX(x, y, i < 2 ? 80 : 54, 21, PAD_COLOR(shoulder));
      gfx_display_draw_text(font, label, PAD_X(x),
            PAD_Y(y) + ozone->fonts.footer.line_centre_offset * size,
            dims, PAD_INK(shoulder), TEXT_ALIGN_CENTER, size, false, 1.0f, false);
   }
   for (i = 0; i < 2; i++)
   {
      int side = i ? 1 : -1;
      int x = 200 + side * (ps ? 65 : 28);
      int y = ps ? 65 : 86;
      unsigned id = RETRO_DEVICE_ID_JOYPAD_SELECT + i;
      const char *label = ps ? (i ? "OPTIONS" : ozone->pad_preview.dualsense
            ? "CREATE" : "SHARE") : menu_button_default_label(id, family);
      float size = MIN(1.0f, (ps ? 28 : 40) * scale /
            MAX(1, font_driver_get_message_width(font, label, strlen(label), 1.0f)));
      size = MIN(size, 15 * scale / MAX(1, ozone->fonts.footer.line_height));
      PAD_BOX(x, y, ps ? 34 : 46, 20, PAD_COLOR(id));
      gfx_display_draw_text(font, label, PAD_X(x),
            PAD_Y(y) + ozone->fonts.footer.line_centre_offset * size,
            dims, PAD_INK(id), TEXT_ALIGN_CENTER, size, false, 1.0f, false);
   }
   gfx_display_blend_begin(disp->dispctx, userdata);
   for (i = 0; i < 2; i++)
   {
      int x = i ? 256 : offset ? 83 : 144;
      int y = !i && offset ? 97 : 149;
      unsigned id = RETRO_DEVICE_ID_JOYPAD_L3 + i;
      PAD_DISC(x, y, 72, dark);
      x += ozone->pad_preview.axes[2*i] * 11 / 32768;
      y += ozone->pad_preview.axes[2*i+1] * 11 / 32768;
      PAD_DISC(x, y, 50, PAD_COLOR(id));
      PAD_DISC(x, y, 39, PAD_DOWN(id) ? on : dark);
      if (ozone->pad_preview.testing)
      {
         float size = MIN(1.0f, 16 * scale / MAX(1, ozone->fonts.footer.line_height));
         gfx_display_draw_text(font, menu_button_default_label(id, family),
               PAD_X(x), PAD_Y(y) + ozone->fonts.footer.line_centre_offset * size,
               dims, PAD_INK(id), TEXT_ALIGN_CENTER, size, false, 1.0f, false);
      }
   }
   for (i = 0; i < 4; i++)
      PAD_DISC(317 + dx[i], 97 + dy[i], 37, PAD_COLOR(face[i]));
   gfx_display_blend_end(disp->dispctx, userdata);
   for (i = 0; i < 4; i++)
      menu_button_draw_face(disp, userdata, font,
            menu_button_default_label(face[i], family),
            PAD_X(317 + dx[i]), PAD_Y(97 + dy[i]), 35 * scale, dims,
            PAD_DOWN(face[i]) ? 0x111722FFu : xbox ? xbox_ink[i]
            : ps && !ozone->pad_preview.dualsense ? ps_ink[i] : 0xFFFFFFFFu);
#undef PAD_DISC
#undef PAD_BOX
#undef PAD_INK
#undef PAD_COLOR
#undef PAD_DOWN
#undef PAD_Y
#undef PAD_X
}
