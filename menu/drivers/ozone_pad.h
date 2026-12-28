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

/* Four vertical samples per pixel, with horizontal coverage in
 * sixteenths. Decode each contour once, independent of output size.
 * The generated shells stay inside the 256 x 208 visible canvas. */
struct ozone_pad_row
{
   uint16_t hits[24];
   unsigned count;
};

static bool ozone_pad_raster(const struct menu_pad_layout *layout,
      uint32_t *pixels, unsigned factor)
{
   const uint16_t *points = menu_pad_points + layout->start;
   struct gfx_mono_resume resume = {0};
   unsigned width = 256 * factor;
   unsigned height = 208 * factor;
   struct ozone_pad_row *rows = (struct ozone_pad_row*)calloc(
         height * 4, sizeof(*rows));
   uint32_t first, next;
   unsigned i, y;
   if (!rows)
      return false;
   first = next = gfx_mono_vertex(&points, &resume, 0);
   for (i = 0; i < layout->count; i++)
   {
      uint32_t a, b;
      int x0, x1, y0, y1, sample;
      gfx_mono_edge(&points, &resume, layout->count - i, &first, &next, &a, &b);
      if (a > b)
      {
         uint32_t tmp = a;
         a = b;
         b = tmp;
      }
      x0 = (a & 8191) * factor;
      x1 = (b & 8191) * factor;
      y0 = (a >> 13) * factor;
      y1 = (b >> 13) * factor;
      if (y0 == y1)
         continue;
      if (y1 > (int)height * 16 || MAX(x0, x1) > (int)width * 16)
         goto error;
      for (sample = (y0 + 1) / 4; sample * 4 + 2 < y1; sample++)
      {
         struct ozone_pad_row *row = rows + sample;
         unsigned j = row->count;
         int x = (x0 * (y1 - y0) + (sample * 4 + 2 - y0) * (x1 - x0)
               + (y1 - y0) / 2) / (y1 - y0);
         if (j == ARRAY_SIZE(row->hits))
            goto error;
         while (j && row->hits[j - 1] > x)
         {
            row->hits[j] = row->hits[j - 1];
            j--;
         }
         row->hits[j] = (uint16_t)x;
         row->count++;
      }
   }
   for (y = 0; y < height; y++, pixels += width)
   {
      unsigned x, sub;
      memset(pixels, 0, width * sizeof(*pixels));
      for (sub = 0; sub < 4; sub++)
      {
         const struct ozone_pad_row *row = rows + y * 4 + sub;
         for (i = 1; i < row->count; i += 2)
         {
            unsigned start = row->hits[i - 1], end = row->hits[i];
            for (x = start / 16; x * 16 < end; x++)
               pixels[x] += MIN(end, x * 16 + 16) - MAX(start, x * 16);
         }
      }
      for (x = 0; x < width; x++)
         pixels[x] = (((pixels[x] * 255u + 32) / 64) << 24) | 0xffffffu;
   }
   free(rows);
   return true;

error:
   free(rows);
   return false;
}

static uintptr_t ozone_pad_shell(ozone_handle_t *ozone, unsigned model, float scale)
{
   gfx_surface_t **slot = &ozone->pad_preview.shell;
   unsigned factor = scale <= 1 ? 1 : scale <= 2 ? 2 : scale <= 4.5f ? 4 : 6;
   if (*slot && (ozone->pad_preview.model != model
            || ozone->pad_preview.factor != factor))
   {
      gfx_surface_free(*slot);
      *slot = NULL;
   }
   if (!*slot && gfx_surface_still(slot, gfx_display_texture_filter()))
   {
      struct texture_image img = {0};
      ozone->pad_preview.model = model;
      ozone->pad_preview.factor = factor;
      img.supports_rgba = gfx_surface_wants_rgba();
      /* Fall back on devices with smaller texture or memory limits. */
      for (; factor; factor /= 2)
      {
         bool uploaded;
         img.width = GFX_MONO_SIDE * factor;
         img.height = 208 * factor;
         img.pixels = (uint32_t*)malloc(img.width * img.height * sizeof(*img.pixels));
         if (!img.pixels)
            continue;
         uploaded = ozone_pad_raster(&menu_pad_layouts[model], img.pixels, factor)
               && gfx_surface_submit_image_now_borrowed(*slot, &img);
         free(img.pixels);
         if (uploaded)
            break;
      }
   }
   return GFX_SURFACE_HANDLE(*slot);
}

/* Four outward-facing marks on the Pro controller's cross. */
struct ozone_pad_arrows
{
   int x, y, radius, height;
   unsigned dims, buttons;
};

static unsigned ozone_pad_arrow_vertices(void *data, gfx_display_mesh_vertex_t *out)
{
   const struct ozone_pad_arrows *a = (const struct ozone_pad_arrows*)data;
   static const int dx[] = {0, 0, -1, 1};
   static const int dy[] = {-1, 1, 0, 0};
   static const uint8_t idle[] = {204, 214, 224, 255};
   static const uint8_t pressed[] = {15, 32, 45, 255};
   unsigned i, j;
   for (i = 0; i < 4; i++)
   {
      bool down = (a->buttons & (1u << (RETRO_DEVICE_ID_JOYPAD_UP + i))) != 0;
      for (j = 0; j < 3; j++, out++)
      {
         float along = a->radius + (j ? -0.5f : 0.5f) * a->height;
         float across = (j == 0 ? 0 : j == 1 ? 1 : -1) * 0.58f * a->height;
         float x = a->x + dx[i] * along - dy[i] * across;
         float y = a->y + dy[i] * along + dx[i] * across;
         out->x = 2 * x / VIDEO_SCALE_W(a->dims) - 1;
         out->y = 1 - 2 * y / VIDEO_SCALE_H(a->dims);
         out->z = 0;
         out->u = out->v = 0;
         memcpy(out->rgba, down ? pressed : idle, 4);
      }
   }
   return 12;
}

static void ozone_pad_draw_arrows(gfx_display_t *disp, void *userdata,
      unsigned dims, int x, int y, float scale, unsigned buttons)
{
   struct ozone_pad_arrows a;
   a.x = x;
   a.y = y;
   a.dims = dims;
   a.buttons = buttons;
   a.radius = VIDEO_PX(12 * scale);
   a.height = MAX(3, VIDEO_PX(3 * scale));
   if (menu_button_quads_only(disp))
   {
      float idle[16] = COLOR_HEX_TO_FLOAT(0xCCD6E0, 1.0f);
      float pressed[16] = COLOR_HEX_TO_FLOAT(0x0F202D, 1.0f);
      unsigned i;
      for (i = 0; i < 4; i++)
      {
         int row, side = (i & 1) ? 1 : -1;
         bool down = (buttons & (1u << (RETRO_DEVICE_ID_JOYPAD_UP + i))) != 0;
         for (row = 0; row < a.height; row++)
         {
            int offset = side * (a.radius + a.height / 2 - row);
            int half_width = VIDEO_PX(row * 0.58f);
            int width = 2 * half_width + 1;
            gfx_display_draw_quad(disp, userdata, dims,
                  x + (i < 2 ? -half_width : offset),
                  y + (i < 2 ? offset : -half_width),
                  VIDEO_SCALE_PACK(i < 2 ? width : 1, i < 2 ? 1 : width),
                  dims, down ? pressed : idle, NULL);
         }
      }
   }
   else
   {
      gfx_display_mesh_stream_t stream;
      gfx_display_mesh_draw_t draw = {0};
      stream.write = ozone_pad_arrow_vertices;
      stream.user = &a;
      stream.vertex_count = 12;
      draw.program = GFX_MESH_PROGRAM_COLORED;
      gfx_display_mesh_stream_draw(disp, userdata, dims, &stream, &draw);
   }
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

#define PAD_PILL(x,y,w,h,c) do { \
      int half = ((w) - (h)) / 2; \
      PAD_BOX(x, y, 2 * half, h, c); \
      gfx_display_blend_begin(disp->dispctx, userdata); \
      PAD_DISC((x) - half, y, h, c); \
      PAD_DISC((x) + half, y, h, c); \
      gfx_display_blend_end(disp->dispctx, userdata); \
   } while (0)

   texture = ozone_pad_shell(ozone, model, scale);
   if (texture && !xbox && !nintendo)
   {
      /* Paint behind the shaped D-pad cutouts. */
      PAD_BOX(cross_x, cross_y, 36, 36, key);
      for (i = 0; i < 4; i++)
      {
         int side = (i & 1) ? 1 : -1;
         if (PAD_DOWN(RETRO_DEVICE_ID_JOYPAD_UP + i))
         {
            /* Widen the fill towards the outer end of the key. A full
             * rectangle at the tip shows through both adjacent keys.
             * Round shared edges once in the shell's pixel coordinates. */
            int axis = i < 2 ? cross_y : cross_x;
            int across = i < 2 ? cross_x : cross_y;
            int origin = i < 2 ? PAD_Y(0) : PAD_X(0);
            int other = i < 2 ? PAD_X(0) : PAD_Y(0);
            int start = origin + VIDEO_PX((axis + side) * scale);
            int span;
            for (span = 2; span <= 8; span += 2)
            {
               int end = origin + VIDEO_PX((axis + side * (span == 8 ? 18 : span + 1)) * scale);
               int lo = other + VIDEO_PX((across - span) * scale);
               int hi = other + VIDEO_PX((across + span) * scale);
               int pos = MIN(start, end);
               int len = MAX(start, end) - pos;
               if (len && hi > lo)
                  gfx_display_draw_quad(disp, userdata, dims,
                        i < 2 ? lo : pos, i < 2 ? pos : lo,
                        VIDEO_SCALE_PACK(i < 2 ? hi - lo : len,
                           i < 2 ? len : hi - lo), dims, on, NULL);
               start = end;
            }
         }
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
      PAD_PILL(x, y, i < 2 ? 44 : 32, 14, PAD_COLOR(shoulder));
      gfx_display_draw_text(font, label, PAD_X(x),
            PAD_Y(y) + ozone->fonts.footer.line_centre_offset * size,
            dims, PAD_INK(shoulder), TEXT_ALIGN_CENTER, size, false, 1.0f, false);
   }
   if (nintendo)
      ozone_pad_draw_arrows(disp, userdata, dims, PAD_X(cross_x),
            PAD_Y(cross_y), scale, ozone->pad_preview.buttons);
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
      PAD_PILL(x, y, ps ? 18 : 26, 10, PAD_COLOR(id));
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
   for (i = 0; i < 4; i++)
   {
      int x = PAD_X(layout->face_x + dx[i] * layout->pitch_x);
      int y = PAD_Y(layout->face_y + dy[i] * layout->pitch_y);
      const char *label = menu_button_default_label(face[i], family);
      if (nintendo)
      {
         float size = 12 * scale / MAX(1, ozone->fonts.footer.line_height);
         gfx_display_draw_text(font, label, x,
               y + ozone->fonts.footer.line_centre_offset * size, dims,
               PAD_INK(face[i]), TEXT_ALIGN_CENTER, size, false, 1.0f, false);
      }
      else
         menu_button_draw_face(disp, userdata, font, label, x, y,
               (ps ? 14 : 16) * scale, dims,
               PAD_DOWN(face[i]) ? 0x111722FFu : xbox ? xbox_ink[i]
               : ps && !ozone->pad_preview.dualsense ? ps_ink[i] : 0xFFFFFFFFu);
   }
   gfx_display_blend_end(disp->dispctx, userdata);
#undef PAD_DISC
#undef PAD_PILL
#undef PAD_BOX
#undef PAD_INK
#undef PAD_COLOR
#undef PAD_DOWN
#undef PAD_Y
#undef PAD_X
}
