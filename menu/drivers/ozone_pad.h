/* RetroArch - GPLv3 or later. Included by ozone.c.
 * Monochrome controllers use a 256-unit canvas. Keep the shell in
 * the video context and draw the port state independently over it. */
#include "../../gfx/gfx_monochrome.h"

struct menu_pad_layout
{
   unsigned start, count;
   int cross_x, cross_y, face_x, face_y, pitch_x, pitch_y;
   int left_x, left_y, right_x, right_y, select_x, select_y;
};

#include "menu_pad.inc"

static uintptr_t ozone_pad_shell(ozone_handle_t *ozone, unsigned model)
{
   gfx_surface_t **slot = &ozone->pad_preview.shell;
   if (*slot && ozone->pad_preview.model != model)
   {
      gfx_surface_free(*slot);
      *slot = NULL;
   }
   if (!*slot)
   {
      const struct menu_pad_layout *layout = &menu_pad_layouts[model];
      struct gfx_mono_work *work = (struct gfx_mono_work*)malloc(sizeof(*work));
      struct texture_image img = {0};
      if (!work)
         return 0;
      ozone->pad_preview.model = model;
      if (gfx_mono_outline(work, menu_pad_points + layout->start, layout->count)
            && gfx_surface_still(slot, gfx_display_texture_filter()))
      {
         img.width = GFX_MONO_SIDE;
         img.height = 208; /* omit the transparent lower margin */
         img.pixels = work->pixels;
         img.supports_rgba = gfx_surface_wants_rgba();
         gfx_surface_submit_image_now_borrowed(*slot, &img);
      }
      free(work);
   }
   return GFX_SURFACE_HANDLE(*slot);
}

static void ozone_pad_draw(ozone_handle_t *ozone, gfx_display_t *disp,
      void *userdata, unsigned dims, math_matrix_4x4 *matrix, int top, int bottom)
{
   static const unsigned face[] = { RETRO_DEVICE_ID_JOYPAD_B,
      RETRO_DEVICE_ID_JOYPAD_Y, RETRO_DEVICE_ID_JOYPAD_A, RETRO_DEVICE_ID_JOYPAD_X };
   static const uint32_t xbox_ink[] = {0x87E46AFF, 0x55BFFFFF, 0xFF6868FF, 0xFFCB47FF};
   static const uint32_t ps_ink[] = {0x80BFFFFF, 0xFFA8DCFF, 0xFF8585FF, 0x62E4CCFF};
   static const int dx[] = {0, -1, 1, 0};
   static const int dy[] = {1, 0, 0, -1};
   unsigned family = ozone->pad_preview.family;
   bool ps = family == MENU_BUTTONS_PLAYSTATION;
   bool xbox = family == MENU_BUTTONS_XBOX;
   bool nintendo = family == MENU_BUTTONS_NINTENDO;
   unsigned model = xbox ? MENU_PAD_XBOX : nintendo ? MENU_PAD_PRO
         : ozone->pad_preview.dualsense ? MENU_PAD_PS5 : MENU_PAD_PS4;
   const struct menu_pad_layout *layout = &menu_pad_layouts[model];
   int cross_x = layout->cross_x;
   int cross_y = layout->cross_y;
   uintptr_t texture;
   int width = VIDEO_SCALE_W(dims);
   float scale = MIN(width / 264.0f, (bottom - top) / 224.0f);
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

#define PAD_X(x) (cx + (int)(((x) - 128) * scale))
#define PAD_Y(y) (cy + (int)(((y) - 112) * scale))
#define PAD_DOWN(id) (ozone->pad_preview.buttons & (1u << (id)))
#define PAD_COLOR(id) (PAD_DOWN(id) ? on : key)
#define PAD_INK(id) (PAD_DOWN(id) ? 0x111722FFu : 0xFFFFFFFFu)
#define PAD_BOX(x,y,w,h,c) gfx_display_draw_quad(disp, userdata, dims, \
      PAD_X(x) - (int)((w)*scale/2), PAD_Y(y) - (int)((h)*scale/2), \
      VIDEO_SCALE_PACK((int)((w)*scale), (int)((h)*scale)), dims, c, NULL)
#define PAD_DISC(x,y,d,c) ozone_home_glyph(ozone, disp, userdata, dims, matrix, \
      OZ_HOME_CIRCLE, PAD_X(x), PAD_Y(y), (int)((d)*scale), c)

   texture = ozone_pad_shell(ozone, model);
   if (texture && !xbox && !nintendo)
   {
      /* Paint behind the shaped D-pad cutouts. */
      PAD_BOX(cross_x, cross_y, 36, 36, key);
      for (i = 0; i < 4; i++)
      {
         int side = (i & 1) ? 1 : -1;
         if (PAD_DOWN(RETRO_DEVICE_ID_JOYPAD_UP + i))
            PAD_BOX(cross_x + (i >= 2 ? side * 10 : 0),
                  cross_y + (i < 2 ? side * 10 : 0), i < 2 ? 14 : 16,
                  i < 2 ? 16 : 14, on);
      }
   }
   gfx_display_blend_begin(disp->dispctx, userdata);
   if (texture)
      ozone_draw_icon(disp, userdata, dims, VIDEO_PX(256 * scale),
            VIDEO_PX(208 * scale), texture, PAD_X(0), PAD_Y(0), 0, 1, body, matrix);
   else
   {
      PAD_DISC(68, 109, 112, body);
      PAD_DISC(188, 109, 112, body);
   }
   if (xbox)
   {
      PAD_DISC(128, 71, 20, dark);
      PAD_DISC(128, 71, 12, light);
   }
   else if (nintendo)
      PAD_DISC(147, 101, 10, dark);
   else if (ps)
      PAD_DISC(128, 119, 10, dark);
   gfx_display_blend_end(disp->dispctx, userdata);
   if (nintendo)
      PAD_BOX(109, 101, 8, 8, dark);
   if (!texture || xbox || nintendo)
      PAD_BOX(cross_x, cross_y, 11, 11, key);
   for (i = 0; i < 4; i++)
   {
      unsigned id = RETRO_DEVICE_ID_JOYPAD_UP + i;
      int side = (i & 1) ? 1 : -1;
      unsigned shoulder = RETRO_DEVICE_ID_JOYPAD_L + i;
      const char *label = menu_button_default_label(shoulder, family);
      int x = 128 + side * 63;
      int y = i < 2 ? 48 : 31;
      float size = MIN(1.0f, 10 * scale / MAX(1, ozone->fonts.footer.line_height));
      if (!texture || xbox || nintendo)
         PAD_BOX(cross_x + (i >= 2 ? side * 12 : 0),
               cross_y + (i < 2 ? side * 12 : 0), i < 2 ? 11 : 14,
               i < 2 ? 14 : 11, PAD_COLOR(id));
      PAD_BOX(x, y, i < 2 ? 44 : 31, 14, PAD_COLOR(shoulder));
      gfx_display_draw_text(font, label, PAD_X(x),
            PAD_Y(y) + ozone->fonts.footer.line_centre_offset * size,
            dims, PAD_INK(shoulder), TEXT_ALIGN_CENTER, size, false, 1.0f, false);
   }
   for (i = 0; i < 2; i++)
   {
      int x = i ? 256 - layout->select_x : layout->select_x;
      int y = layout->select_y;
      unsigned id = RETRO_DEVICE_ID_JOYPAD_SELECT + i;
      const char *label = ps ? (i ? "OPTIONS" : ozone->pad_preview.dualsense
            ? "CREATE" : "SHARE") : menu_button_default_label(id, family);
      float size = MIN(1.0f, (ps ? 15 : 22) * scale /
            MAX(1, font_driver_get_message_width(font, label, strlen(label), 1.0f)));
      size = MIN(size, 10 * scale / MAX(1, ozone->fonts.footer.line_height));
      PAD_BOX(x, y, ps ? 17 : 24, 11, PAD_COLOR(id));
      gfx_display_draw_text(font, label, PAD_X(x),
            PAD_Y(y) + ozone->fonts.footer.line_centre_offset * size,
            dims, PAD_INK(id), TEXT_ALIGN_CENTER, size, false, 1.0f, false);
   }
   gfx_display_blend_begin(disp->dispctx, userdata);
   for (i = 0; i < 2; i++)
   {
      int x = i ? layout->right_x : layout->left_x;
      int y = i ? layout->right_y : layout->left_y;
      unsigned id = RETRO_DEVICE_ID_JOYPAD_L3 + i;
      PAD_DISC(x, y, 35, dark);
      x += ozone->pad_preview.axes[2*i] * 5 / 32768;
      y += ozone->pad_preview.axes[2*i+1] * 5 / 32768;
      PAD_DISC(x, y, 25, PAD_COLOR(id));
      PAD_DISC(x, y, 19, PAD_DOWN(id) ? on : dark);
      if (ozone->pad_preview.testing)
      {
         float size = MIN(1.0f, 10 * scale / MAX(1, ozone->fonts.footer.line_height));
         gfx_display_draw_text(font, menu_button_default_label(id, family),
               PAD_X(x), PAD_Y(y) + ozone->fonts.footer.line_centre_offset * size,
               dims, PAD_INK(id), TEXT_ALIGN_CENTER, size, false, 1.0f, false);
      }
   }
   for (i = 0; i < 4; i++)
      PAD_DISC(layout->face_x + dx[i] * layout->pitch_x,
            layout->face_y + dy[i] * layout->pitch_y, 18, PAD_COLOR(face[i]));
   gfx_display_blend_end(disp->dispctx, userdata);
   for (i = 0; i < 4; i++)
      menu_button_draw_face(disp, userdata, font,
            menu_button_default_label(face[i], family),
            PAD_X(layout->face_x + dx[i] * layout->pitch_x),
            PAD_Y(layout->face_y + dy[i] * layout->pitch_y), 18 * scale, dims,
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
