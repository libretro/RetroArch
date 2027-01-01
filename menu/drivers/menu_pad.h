/* RetroArch - GPLv3 or later. Included by menu_driver.c. */
static void menu_pad_texture(gfx_display_t *disp, void *userdata, unsigned dims,
      unsigned w, unsigned h, uintptr_t texture, int x, int y,
      float *color, math_matrix_4x4 *matrix)
{
   gfx_display_ctx_draw_t draw = {0};
   struct video_coords coords = {0};
   if (!texture || !w || !h)
      return;
   coords.vertices = 4;
   coords.color = color;
   draw.pos = VIDEO_POS_PACK(x, VIDEO_SCALE_H(dims) - y - h);
   draw.dims = VIDEO_SCALE_PACK(w, h);
   draw.scale_factor = 1.0f;
   draw.coords = &coords;
   draw.matrix_data = matrix;
   draw.texture = texture;
   gfx_display_draw(disp->dispctx, &draw, userdata, dims);
}

/* A single alpha mask for the current annulus. Rebuild only on a
 * setting change, never for movement. The circle texture handles
 * filled deadzones and the two live markers. */
static uintptr_t menu_pad_mask(float ratio)
{
   static float last_ratio;
   gfx_surface_t **surface = ratio > 0.0f ? &pad_zone : &pad_disc;
   if (!*surface || (ratio > 0.0f && last_ratio != ratio))
   {
      struct texture_image img = {0};
      unsigned i;
      if (!*surface && !gfx_surface_still(surface, TEXTURE_FILTER_LINEAR))
         return 0;
      img.width = img.height = 128;
      img.pixels = (uint32_t*)malloc(128 * 128 * sizeof(*img.pixels));
      if (!img.pixels)
         return 0;
      for (i = 0; i < 128 * 128; i++)
      {
         float x = (int)(i % 128) - 63.5f;
         float y = (int)(i / 128) - 63.5f;
         float r = sqrtf(x*x + y*y);
         float coverage = ratio > 0.0f ? MIN(64.5f - r, r - ratio * 64 + 0.5f) : 64.5f - r;
         unsigned alpha = (unsigned)(255 * MIN(1.0f, MAX(0.0f, coverage)));
         img.pixels[i] = (alpha << 24) | 0xffffffu;
      }
      img.supports_rgba = gfx_surface_wants_rgba();
      if (!gfx_surface_submit_image_now_borrowed(*surface, &img))
      {
         free(img.pixels);
         gfx_surface_free(*surface);
         *surface = NULL;
         return 0;
      }
      free(img.pixels);
      if (ratio > 0.0f)
         last_ratio = ratio;
   }
   return GFX_SURFACE_HANDLE(*surface);
}

/* Software menus share the contour mask. Emit solid runs through the
 * driver's clipped rectangle callback so pixel formats stay local. */
static void menu_pad_circle(void *ctx, unsigned dims, menu_grid_rect_t rect,
      int x, int y, int radius, uint32_t color)
{
   int j;
   for (j = -radius; j <= radius; j++)
   {
      int span = (int)sqrt((double)(radius * radius - j * j));
      rect(ctx, dims, x - span, y + j, 2 * span + 1, 1, color);
   }
}

/* Keep the cap inside its well even for square-gate diagonals. */
static void menu_stick_offset(const int16_t *axes, int travel, int *x, int *y)
{
   float a = axes[0], b = axes[1];
   float length = sqrtf(a*a + b*b);
   float scale = travel / MAX(32767.0f, length);
   *x += (int)(a * scale);
   *y += (int)(b * scale);
}

static void menu_stick_gpu(gfx_display_t *disp, void *ctx, unsigned dims,
      int x, int y, int diameter, const int16_t *axes, bool clicked)
{
   float dark[16] = COLOR_HEX_TO_FLOAT(0x323944, 1.0f);
   float key[16]  = COLOR_HEX_TO_FLOAT(0x171C24, 1.0f);
   float on[16]   = COLOR_HEX_TO_FLOAT(0x35E6DE, 1.0f);
   math_matrix_4x4 *matrix = gfx_display_icon_mvp(disp, ctx);
   uintptr_t disc = menu_pad_mask(0.0f);
   int cap = diameter * 25 / 35;
   int face = diameter * 19 / 35;
   menu_pad_texture(disp, ctx, dims, diameter, diameter, disc,
         x - diameter/2, y - diameter/2, dark, matrix);
   menu_stick_offset(axes, (diameter - cap)/2, &x, &y);
   menu_pad_texture(disp, ctx, dims, cap, cap, disc,
         x - cap/2, y - cap/2, clicked ? on : key, matrix);
   menu_pad_texture(disp, ctx, dims, face, face, disc,
         x - face/2, y - face/2, clicked ? on : dark, matrix);
}

static void menu_stick_sw(void *ctx, unsigned dims, menu_grid_rect_t rect,
      int x, int y, int radius, const int16_t *axes, bool clicked)
{
   int cap = radius * 12 / 17;
   menu_pad_circle(ctx, dims, rect, x, y, radius, 0xff364254);
   menu_stick_offset(axes, radius - cap, &x, &y);
   menu_pad_circle(ctx, dims, rect, x, y, cap, clicked ? 0xff35e6de : 0xff171c24);
   if (!clicked)
      menu_pad_circle(ctx, dims, rect, x, y, radius * 9 / 17, 0xff364254);
}

/* Paired trigger wells with a sliding cap. The lit travel above
 * the cap shows the pressure left after applying the deadzone. */
static void menu_trigger_draw(void *ctx, unsigned dims, menu_grid_rect_t rect,
      int x, int y, int d, unsigned pressure, float zone, bool right)
{
   int w = d * 2 / 5;
   int h = d / 4;
   int inset = MAX(1, d / 32);
   int top = y - d / 2;
   int travel = d - h - 2 * inset;
   int pull = (int)(pressure * travel / 32767);
   int cap = top + inset + pull;
   int left = x - w / 2;
   int u = MAX(1, h / 8);
   uint32_t ink = 0xffced5e0;
   rect(ctx, dims, left, top + inset, w, d - 2 * inset, 0xff323944);
   rect(ctx, dims, left + inset, top, w - 2 * inset, d, 0xff323944);
   if (pull)
      rect(ctx, dims, left + inset, top + inset, w - 2 * inset, pull, 0xff35e6de);
   rect(ctx, dims, left + inset, cap, w - 2 * inset, h, 0xff171c24);
   /* Keep the ignored part of the track visible beside the cap. */
   if (zone > 0.0f)
      rect(ctx, dims, left, top + inset, inset, MAX(1, (int)(travel * zone + 0.5f)),
            0xffedf1f6);
   if (h < 7)
      return;
   /* Bitmap L/R marks also work with the software menus. */
   cap += (h - 5 * u) / 2;
   rect(ctx, dims, x - 2*u, cap, u, 5*u, ink);
   if (right)
   {
      rect(ctx, dims, x - u, cap, 2*u, u, ink);
      rect(ctx, dims, x + u, cap + u, u, u, ink);
      rect(ctx, dims, x - u, cap + 2*u, 2*u, u, ink);
      rect(ctx, dims, x, cap + 3*u, u, u, ink);
      rect(ctx, dims, x + u, cap + 4*u, u, u, ink);
   }
   else
      rect(ctx, dims, x - u, cap + 4*u, 3*u, u, ink);
}

static void menu_zone_draw(gfx_display_t *disp, void *ctx, unsigned dims,
      menu_grid_rect_t rect, int x, int y, int inner, int outer, uint32_t color)
{
   if (rect)
   {
      int j;
      if (!inner)
      {
         menu_pad_circle(ctx, dims, rect, x, y, outer, color);
         return;
      }
      for (j = -outer; j <= outer; j++)
      {
         int end = (int)sqrt((double)(outer * outer - j * j));
         if (abs(j) < inner)
         {
            int start = (int)sqrt((double)(inner * inner - j * j));
            rect(ctx, dims, x - end, y + j, end - start + 1, 1, color);
            rect(ctx, dims, x + start, y + j, end - start + 1, 1, color);
         }
         else
            rect(ctx, dims, x - end, y + j, 2 * end + 1, 1, color);
      }
   }
   else
   {
      float rgba[16];
      menu_grid_rgba(rgba, color);
      menu_pad_texture(disp, ctx, dims, 2 * outer, 2 * outer,
            menu_pad_mask((float)inner / outer),
            x - outer, y - outer, rgba, gfx_display_icon_mvp(disp, ctx));
   }
}

/* Input above, cleaned output below. The moving example carries
 * a play mark which disappears as soon as the user takes over. */
static void menu_socd_draw(void *ctx, unsigned dims, menu_grid_rect_t rect,
      const struct menu_state *menu, int x, int y, int d)
{
   static const int dx[] = {0, 0, -1, 1};
   static const int dy[] = {-1, 1, 0, 0};
   int u = MAX(1, d / 12);
   int arm = 4 * u;
   int t = MAX(1, u / 2);
   unsigned row, i;
   for (row = 0; row < 2; row++)
   {
      int cy = y + (row ? 8 : -8) * u;
      unsigned bits = row ? menu->socd_preview.output : menu->socd_preview.held;
      uint32_t on = row ? 0xff35e6de : 0xffffffff;
      rect(ctx, dims, x - 2*u, cy - 2*u, arm, arm, 0xff323944);
      for (i = 0; i < 4; i++)
      {
         int cx = x + dx[i] * arm;
         int ay = cy + dy[i] * arm;
         bool down = (bits & (1u << (RETRO_DEVICE_ID_JOYPAD_UP + i))) != 0;
         int j;
         rect(ctx, dims, cx - 2*u, ay - 2*u, arm, arm, down ? on : 0xff455266);
         for (j = 0; u >= 2 && j < 3; j++)
         {
            int strip = MAX(1, u / 3);
            int span = (3 - j) * strip;
            int along = (j - 1) * strip;
            rect(ctx, dims, cx + dx[i] * along - (i < 2 ? span : strip/2),
                  ay + dy[i] * along - (i < 2 ? strip/2 : span),
                  i < 2 ? 2*span : strip, i < 2 ? strip : 2*span,
                  down ? 0xff171c24 : 0xffced5e0);
         }
      }
   }
   for (i = 0; i < 3; i++)
   {
      int n = (3 - (int)i) * t;
      rect(ctx, dims, x - n, y - t + (int)i*t, 2*n, t, 0xffced5e0);
      if (menu->socd_preview.demo)
         rect(ctx, dims, x - 6*u + (int)i*t, y - n, t, 2*n, 0xffced5e0);
   }
}

void menu_stick_preview_draw(gfx_display_t *disp, void *ctx, unsigned dims,
      int right, int top, int bottom, int selected_y, int gutter,
      menu_grid_rect_t rect)
{
   const struct menu_state *menu = menu_state_get_ptr();
   int d, x, y;
   float zone = menu->stick_preview.zone;
   unsigned i = 0;
   const int16_t *l = menu->stick_preview.raw[0];
   const int16_t *r = menu->stick_preview.raw[1];
   if (!menu_setting_has_input_preview(menu->stick_preview.id))
      return;
   if (!(zone >= 0.0f && zone <= 1.0f))
      zone = 0.0f;
   /* Prefer a click, then the stick with the most physical travel. */
   if (menu->stick_preview.clicked[1] || (!menu->stick_preview.clicked[0]
         && (float)r[0]*r[0] + (float)r[1]*r[1] > (float)l[0]*l[0] + (float)l[1]*l[1]))
      i = 1;
   d = MIN(right / 5, (bottom - top) / 4);
   if (d < 12)
      return;
   /* Only draw in space reserved by the list layout. */
   d = MIN(d, gutter * 4 / 5);
   if (d < 12)
      return;
   x = right - gutter / 2;
   y = MAX(top + d/2, MIN(bottom - d/2, selected_y));
   if (menu_setting_is_socd(menu->stick_preview.id)
         || menu_analog_label(menu->stick_preview.id) == MENU_ENUM_LABEL_INPUT_ANALOG_TRIGGER_DEADZONE)
   {
      struct grid_gpu_ctx gpu;
      if (!rect)
      {
         if (!disp || !disp->dispctx)
            return;
         gpu.disp = disp;
         gpu.userdata = ctx;
         gpu.font = NULL;
         ctx = &gpu;
         rect = grid_gpu_rect;
      }
      if (menu_setting_is_socd(menu->stick_preview.id))
      {
         int half = 14 * (d / 12);
         menu_socd_draw(ctx, dims, rect, menu, x,
               MAX(top + half, MIN(bottom - half, y)), d);
         return;
      }
      for (i = 0; i < 2; i++)
         menu_trigger_draw(ctx, dims, rect, x + (i ? d/4 : -d/4), y,
               d, menu->stick_preview.triggers[i], zone, i != 0);
      return;
   }
   if (rect)
      menu_stick_sw(ctx, dims, rect, x, y, d/2,
            menu->stick_preview.output[i], menu->stick_preview.clicked[i]);
   else if (disp && disp->dispctx)
   {
      gfx_display_blend_begin(disp->dispctx, ctx);
      menu_stick_gpu(disp, ctx, dims, x, y, d,
            menu->stick_preview.output[i], menu->stick_preview.clicked[i]);
   }
   else
      return;

   {
      int dot = MAX(1, d / 55);
      int radius = d / 2 - dot - 1;
      int px = x, py = y, ox = x, oy = y;
      if (zone > 0.0f)
      {
         int outer = MAX(1, (int)(radius * zone + 0.5f));
         int inner = 0;
         enum msg_hash_enums label = menu_analog_label(menu->stick_preview.id);
         if (label == MENU_ENUM_LABEL_INPUT_ANALOG_OUTER_DEADZONE)
         {
            inner = radius - outer;
            outer = radius;
         }
         else if (label == MENU_ENUM_LABEL_INPUT_ANALOG_ANTI_DEADZONE)
            inner = MAX(0, outer - dot);
         menu_zone_draw(disp, ctx, dims, rect, x, y, inner, outer,
               rect ? 0xffaeb9c7 : 0x88ffffff);
      }
      /* Plot physical and adjusted axes on the same stationary scale. */
      menu_stick_offset(menu->stick_preview.raw[i], radius, &px, &py);
      menu_stick_offset(menu->stick_preview.output[i], radius, &ox, &oy);
      if (px != x || py != y)
      {
         menu_zone_draw(disp, ctx, dims, rect, px, py, 0, dot + 1, 0xff171c24);
         menu_zone_draw(disp, ctx, dims, rect, px, py, 0, dot, 0xffffffff);
      }
      if (ox != x || oy != y)
         menu_zone_draw(disp, ctx, dims, rect, ox, oy, 0, MAX(1, dot * 2 / 3), 0xff35e6de);
   }
   if (!rect)
      gfx_display_blend_end(disp->dispctx, ctx);
}

#ifdef HAVE_REMOTE_RETROPAD
#include "menu_pad_raster.h"

static bool menu_pad_stick_focus(unsigned stick, int *x, int *y, bool accepted)
{
   unsigned direction = (accepted ? pad_preview.accepted_direction : pad_preview.direction) - 1;
   if (direction / 4 == stick)
   {
      int sign = (direction & 1) ? -16 : 16;
      if (direction & 2)
         *y += sign;
      else
         *x += sign;
      return true;
   }
   return ((accepted ? pad_preview.accepted : pad_preview.focus)
         & (1u << (RETRO_DEVICE_ID_JOYPAD_L3 + stick))) != 0;
}

bool menu_pad_column(void)
{
   return pad_preview.column;
}

bool menu_pad_binding(void)
{
   return pad_preview.binding;
}

bool menu_pad_visible(void)
{
   return pad_preview.visible;
}

bool menu_pad_testing(void)
{
   return pad_preview.testing;
}

static unsigned menu_pad_model_for_port(void)
{
   return pad_preview.family == MENU_BUTTONS_XBOX ? MENU_PAD_XBOX
        : pad_preview.family == MENU_BUTTONS_NINTENDO ? MENU_PAD_PRO
        : pad_preview.dualsense ? MENU_PAD_PS5 : MENU_PAD_PS4;
}

static uintptr_t menu_pad_shell(unsigned model, float scale)
{
   gfx_surface_t **slot = &pad_preview.shell;
   unsigned factor = scale <= 1 ? 1 : scale <= 2 ? 2 : scale <= 4.5f ? 4 : 6;
   if (*slot && (pad_preview.model != model
            || pad_preview.factor != factor))
   {
      unsigned i;
      for (i = 0; i < 4; i++)
      {
         gfx_surface_free(pad_preview.touch[i]);
         pad_preview.touch[i] = NULL;
      }
      gfx_surface_free(*slot);
      *slot = NULL;
   }
   if (!*slot && gfx_surface_still(slot, gfx_display_texture_filter()))
   {
      struct texture_image img = {0};
      pad_preview.model = model;
      pad_preview.factor = factor;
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
         uploaded = menu_pad_raster(&menu_pad_layouts[model], img.pixels, factor)
               && gfx_surface_submit_image_now_borrowed(*slot, &img);
         if (uploaded && (model == MENU_PAD_PS4 || model == MENU_PAD_PS5))
         {
            /* The synchronous upload has finished borrowing the shell. */
            menu_pad_touch_mask(img.pixels, factor);
            {
               unsigned i;
               struct texture_image tile = img;
               tile.width = 44 * factor;
               tile.height = 26 * factor;
               for (i = 0; i < 4; i++, tile.pixels += tile.width * tile.height)
                  if (gfx_surface_still(&pad_preview.touch[i], gfx_display_texture_filter()))
                     gfx_surface_submit_image_now_borrowed(pad_preview.touch[i], &tile);
            }
         }
         free(img.pixels);
         if (uploaded)
            break;
      }
   }
   return GFX_SURFACE_HANDLE(*slot);
}

/* Four outward-facing marks on the Pro controller's cross. */
struct menu_pad_arrows
{
   int x, y, radius, height;
   unsigned dims, buttons;
};

static unsigned menu_pad_arrow_vertices(void *data, gfx_display_mesh_vertex_t *out)
{
   const struct menu_pad_arrows *a = (const struct menu_pad_arrows*)data;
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

static void menu_pad_draw_arrows(gfx_display_t *disp, void *userdata,
      unsigned dims, int x, int y, float scale, unsigned buttons)
{
   struct menu_pad_arrows a;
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
      stream.write = menu_pad_arrow_vertices;
      stream.user = &a;
      stream.vertex_count = 12;
      draw.program = GFX_MESH_PROGRAM_COLORED;
      gfx_display_mesh_stream_draw(disp, userdata, dims, &stream, &draw);
   }
}

/* The roof and doorway use the same pixel grid on software and GPU menus. */
static void menu_pad_home(void *ctx, unsigned dims, menu_grid_rect_t rect,
      int x, int y, float scale)
{
   bool down = (pad_preview.switch_buttons & INPUT_SWITCH_HOME) != 0;
   uint32_t ink = down ? 0xff171c24 : 0xffced5e0;
   uint32_t base = down ? 0xff35e6de : 0xff171c24;
   int row;
   int size = MAX(2, VIDEO_PX(3 * scale));
   int door = MAX(1, size / 3);
   for (row = 0; row < size; row++)
      rect(ctx, dims, x - row, y - size + row, 2 * row + 1, 1, ink);
   rect(ctx, dims, x - size, y, 2 * size + 1, 1, ink);
   rect(ctx, dims, x - size + door, y + 1,
         2 * (size - door) + 1, size - 1, ink);
   rect(ctx, dims, x - door, y + size - door, 2 * door + 1, door, base);
}

/* The three rays on Create/Share and the stacked lines on Options. */
static void menu_pad_ps_symbol(void *ctx, unsigned dims, menu_grid_rect_t rect,
      int x, int y, float scale, bool options, bool down)
{
   uint32_t ink = down ? 0xff171c24 : 0xffffffff;
   int stroke = MAX(1, VIDEO_PX(scale));
   int radius = MAX(2, VIDEO_PX(3 * scale));
   int i;
   if (options)
   {
      int gap = MAX(1, VIDEO_PX(2 * scale));
      for (i = -1; i <= 1; i++)
         rect(ctx, dims, x - radius, y + i * gap - stroke / 2,
               2 * radius, stroke, ink);
   }
   else
   {
      rect(ctx, dims, x - stroke / 2, y - radius, stroke, radius, ink);
      for (i = 0; i < radius; i++)
      {
         int offset = radius - i / 2;
         int row = y - radius / 2 + i;
         rect(ctx, dims, x - offset - stroke / 2, row, stroke, 1, ink);
         rect(ctx, dims, x + offset - stroke / 2, row, stroke, 1, ink);
      }
   }
}

static int menu_pad_draw_test_footer(void *ctx, unsigned dims, int cx,
      int bottom, int line, menu_grid_label_t label)
{
   int i;
   bottom -= line / 2;
   label(ctx, dims, cx, bottom - line / 2, line,
         msg_hash_to_str(MSG_INPUT_TEST_EXIT_HINT), 0xffced5e0);
   bottom -= line;
   if (!pad_preview.sensors) return bottom;
   for (i = 2; i >= 0; i--)
   {
      label(ctx, dims, cx, bottom - line / 2, line, pad_preview.sensor_text[i],
            pad_preview.sensor_enabled[i] ? 0xff64edcd : 0xffced5e0);
      bottom -= line;
   }
   return bottom;
}

void menu_pad_draw(gfx_display_t *disp, void *userdata, unsigned dims,
      font_data_t *font, int left, int right, int top, int bottom)
{
   static const unsigned face[] = { RETRO_DEVICE_ID_JOYPAD_B,
      RETRO_DEVICE_ID_JOYPAD_Y, RETRO_DEVICE_ID_JOYPAD_A, RETRO_DEVICE_ID_JOYPAD_X };
   static const uint32_t xbox_ink[] = {0x87E46AFF, 0x55BFFFFF, 0xFF6868FF, 0xFFCB47FF};
   static const uint32_t ps_ink[] = {0x80BFFFFF, 0xFFA8DCFF, 0xFF8585FF, 0x62E4CCFF};
   static const int dx[] = {0, -1, 1, 0};
   static const int dy[] = {1, 0, 0, -1};
   unsigned family = pad_preview.family;
   bool ps = family == MENU_BUTTONS_PLAYSTATION;
   bool xbox = family == MENU_BUTTONS_XBOX;
   bool nintendo = family == MENU_BUTTONS_NINTENDO;
   unsigned model = menu_pad_model_for_port();
   const struct menu_pad_layout *layout = &menu_pad_layouts[model];
   int cross_x = layout->cross_x;
   int cross_y = layout->cross_y;
   uintptr_t texture;
   int width = right - left;
   float scale = MIN(width / 264.0f, (bottom - top) / 224.0f);
   int cx = left + width / 2;
   int cy = (top + bottom) / 2;
   float shell[16] = COLOR_HEX_TO_FLOAT(0x697686, 1.0f);
   float light[16] = COLOR_HEX_TO_FLOAT(0xCED5E0, 1.0f);
   float dark[16] = COLOR_HEX_TO_FLOAT(0x323944, 1.0f);
   float key[16] = COLOR_HEX_TO_FLOAT(0x171C24, 1.0f);
   float on[16] = COLOR_HEX_TO_FLOAT(0x35E6DE, 1.0f);
   float success[16] = COLOR_HEX_TO_FLOAT(0x64ED97, 1.0f);
   float accent[16] = COLOR_HEX_TO_FLOAT(pad_preview.accent, 1.0f);
   float dim[16] = COLOR_HEX_TO_FLOAT(0x505966, 1.0f);
   float *body = pad_preview.dualsense ? light : shell;
   math_matrix_4x4 *matrix;
   uintptr_t disc;
   int line_height, centre;
   unsigned i;
   if (scale < 0.35f || !disp->dispctx || !font || !pad_preview.visible)
      return;
   if (pad_preview.testing)
   {
      struct grid_gpu_ctx gpu;
      gpu.font = font;
      bottom = menu_pad_draw_test_footer(&gpu, dims, cx, bottom,
            MIN(width / 24, (bottom - top) / 18), grid_gpu_label);
      cy = (top + bottom) / 2;
      scale = MIN(width / 264.0f, (bottom - top) / 224.0f);
   }
   line_height = font->metrics.height;
   centre = (font->metrics.ascender - font->metrics.descender) / 2;
   matrix = gfx_display_icon_mvp(disp, userdata);
   disc = menu_pad_mask(0.0f);

#define PAD_X(x) (cx + (int)(((x) - 128) * scale))
#define PAD_Y(y) (cy + (int)(((y) - 112) * scale))
#define PAD_DOWN(id) (pad_preview.buttons & (1u << (id)))
#define PAD_COLOR(id) ((pad_preview.accepted & (1u << (id))) ? success : PAD_DOWN(id) ? on : (pad_preview.focus & (1u << (id))) \
      ? accent : (pad_preview.dim & (1u << (id))) ? dim : key)
#define PAD_INK(id) (((pad_preview.accepted & (1u << (id))) || PAD_DOWN(id) || (pad_preview.focus & (1u << (id)))) ? 0x111722FFu : 0xFFFFFFFFu)
#define PAD_BOX(x,y,w,h,c) gfx_display_draw_quad(disp, userdata, dims, \
      PAD_X(x) - (int)((w)*scale/2), PAD_Y(y) - (int)((h)*scale/2), \
      VIDEO_SCALE_PACK((int)((w)*scale), (int)((h)*scale)), dims, c, NULL)
#define PAD_DISC(x,y,d,c) menu_pad_texture(disp, userdata, dims, \
      (int)((d)*scale), (int)((d)*scale), disc, PAD_X(x) - (int)((d)*scale/2), \
      PAD_Y(y) - (int)((d)*scale/2), c, matrix)

#define PAD_PILL(x,y,w,h,c) do { \
      int half = ((w) - (h)) / 2; \
      PAD_BOX(x, y, 2 * half, h, c); \
      gfx_display_blend_begin(disp->dispctx, userdata); \
      PAD_DISC((x) - half, y, h, c); \
      PAD_DISC((x) + half, y, h, c); \
      gfx_display_blend_end(disp->dispctx, userdata); \
   } while (0)

   texture = menu_pad_shell(model, scale);
   if (texture && !xbox && !nintendo)
   {
      /* Paint behind the shaped D-pad cutouts. */
      PAD_BOX(cross_x, cross_y, 36, 36, key);
      for (i = 0; i < 4; i++)
      {
         int side = (i & 1) ? 1 : -1;
         if (PAD_COLOR(RETRO_DEVICE_ID_JOYPAD_UP + i) != &key[0])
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
                           i < 2 ? len : hi - lo), dims, PAD_COLOR(RETRO_DEVICE_ID_JOYPAD_UP + i), NULL);
               start = end;
            }
         }
      }
   }
   gfx_display_blend_begin(disp->dispctx, userdata);
   if (texture)
      menu_pad_texture(disp, userdata, dims, VIDEO_PX(256 * scale),
            VIDEO_PX(208 * scale), texture, PAD_X(0), PAD_Y(0), body, matrix);
   else
   {
      PAD_DISC(68, 109, 112, body);
      PAD_DISC(188, 109, 112, body);
   }
   if (ps && (pad_preview.ps_buttons & 15))
      for (i = 0; i < 4; i++)
         if ((pad_preview.ps_buttons & (1u << i)) && pad_preview.touch[i])
         {
            int x = (i & 1) ? 128 : 84;
            int y = (i & 2) ? 84 : 58;
            menu_pad_texture(disp, userdata, dims,
                  PAD_X(x + 44) - PAD_X(x), PAD_Y(y + 26) - PAD_Y(y),
                  GFX_SURFACE_HANDLE(pad_preview.touch[i]), PAD_X(x), PAD_Y(y), on, matrix);
         }
   if (xbox)
   {
      PAD_DISC(128, 71, 20, dark);
      PAD_DISC(128, 71, 12, light);
   }
   else if (nintendo)
      PAD_DISC(147, 101, 12, (pad_preview.switch_buttons & INPUT_SWITCH_HOME) ? on : key);
   else if (ps)
      PAD_DISC(128, 119, 10, (pad_preview.ps_buttons & INPUT_PREVIEW_PS) ? on : dark);
   gfx_display_blend_end(disp->dispctx, userdata);
   if (nintendo)
   {
      bool capture = (pad_preview.switch_buttons & INPUT_SWITCH_CAPTURE) != 0;
      bool chat = (pad_preview.switch_buttons & INPUT_SWITCH_CHAT) != 0;
      struct grid_gpu_ctx gpu;
      gpu.font = font;
      gpu.disp = disp;
      gpu.userdata = userdata;
      menu_pad_home(&gpu, dims, grid_gpu_rect, PAD_X(147), PAD_Y(101), scale);
      PAD_BOX(109, 101, 10, 10, capture ? on : key);
      if (pad_preview.switch2)
         PAD_BOX(128, 143, 10, 10, chat ? on : key);
      gfx_display_blend_begin(disp->dispctx, userdata);
      PAD_DISC(109, 101, 7, capture ? key : light);
      PAD_DISC(109, 101, 5, capture ? on : key);
      if (pad_preview.switch2)
      {
         PAD_DISC(128, 143, 7, chat ? key : light);
         PAD_DISC(128, 143, 4, chat ? on : key);
      }
      gfx_display_blend_end(disp->dispctx, userdata);
      /* Open the right side of the ring to form the C. */
      if (pad_preview.switch2)
         PAD_BOX(131, 143, 4, 3, chat ? on : key);
   }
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
      float size = MIN(1.0f, 10 * scale / MAX(1, line_height));
      if (!texture || xbox || nintendo)
         PAD_BOX(cross_x + (i >= 2 ? side * 12 : 0),
               cross_y + (i < 2 ? side * 12 : 0), i < 2 ? 11 : 14,
               i < 2 ? 14 : 11, PAD_COLOR(id));
      PAD_PILL(x, y, i < 2 ? 44 : 32, 14, PAD_COLOR(shoulder));
      if (i >= 2)
      {
         int w = MAX(1, (int)(32 * scale));
         int h = MAX(1, (int)(4 * scale));
         int fill = (w * pad_preview.triggers[i - 2] + 16383) / 32767;
         gfx_display_draw_quad(disp, userdata, dims, PAD_X(x) - w / 2, PAD_Y(16),
               VIDEO_SCALE_PACK(w, h), dims, dark, NULL);
         if (fill)
            gfx_display_draw_quad(disp, userdata, dims, PAD_X(x) - w / 2, PAD_Y(16),
                  VIDEO_SCALE_PACK(fill, h), dims, on, NULL);
      }
      gfx_display_draw_text(font, label, PAD_X(x),
            PAD_Y(y) + centre * size,
            dims, PAD_INK(shoulder), TEXT_ALIGN_CENTER, size, false, 1.0f, false);
   }
   if (nintendo)
      menu_pad_draw_arrows(disp, userdata, dims, PAD_X(cross_x),
            PAD_Y(cross_y), scale, pad_preview.buttons | pad_preview.accepted | pad_preview.focus);
   for (i = 0; i < 2; i++)
   {
      int x = i ? 256 - layout->select_x : layout->select_x;
      int y = layout->select_y;
      unsigned id = RETRO_DEVICE_ID_JOYPAD_SELECT + i;
      const char *label;
      float size;
      if (ps)
      {
         struct grid_gpu_ctx gpu;
         gpu.font = font;
         gpu.disp = disp;
         gpu.userdata = userdata;
         PAD_PILL(x, y, 14, 10, PAD_COLOR(id));
         menu_pad_ps_symbol(&gpu, dims, grid_gpu_rect, PAD_X(x), PAD_Y(y),
               scale, i != 0, PAD_DOWN(id) != 0);
         continue;
      }
      label = menu_button_default_label(id, family);
      size = MIN(1.0f, 22 * scale /
            MAX(1, font_driver_get_message_width(font, label, strlen(label), 1.0f)));
      size = MIN(size, 10 * scale / MAX(1, line_height));
      PAD_PILL(x, y, 26, 10, PAD_COLOR(id));
      gfx_display_draw_text(font, label, PAD_X(x),
            PAD_Y(y) + centre * size,
            dims, PAD_INK(id), TEXT_ALIGN_CENTER, size, false, 1.0f, false);
   }
   gfx_display_blend_begin(disp->dispctx, userdata);
   for (i = 0; i < 2; i++)
   {
      int x = i ? layout->right_x : layout->left_x;
      int y = i ? layout->right_y : layout->left_y;
      unsigned id = RETRO_DEVICE_ID_JOYPAD_L3 + i;
      menu_stick_gpu(disp, userdata, dims, PAD_X(x), PAD_Y(y),
            (int)(35 * scale), pad_preview.axes + 2*i, PAD_DOWN(id) != 0);
      {
         int sx = x, sy = y;
         if (menu_pad_stick_focus(i, &x, &y, false))
            PAD_DISC(x, y, 8, accent);
         if (menu_pad_stick_focus(i, &sx, &sy, true))
            PAD_DISC(sx, sy, 8, success);
      }
      if (pad_preview.testing)
      {
         float size = MIN(1.0f, 10 * scale / MAX(1, line_height));
         gfx_display_draw_text(font, menu_button_default_label(id, family),
               PAD_X(x), PAD_Y(y) + centre * size,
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
         float size = 12 * scale / MAX(1, line_height);
         gfx_display_draw_text(font, label, x,
               y + centre * size, dims,
               PAD_INK(face[i]), TEXT_ALIGN_CENTER, size, false, 1.0f, false);
      }
      else
         menu_button_draw_face(disp, userdata, font, label, x, y,
               (ps ? 14 : 16) * scale, dims,
               PAD_INK(face[i]) == 0x111722FFu ? 0x111722FFu : xbox ? xbox_ink[i]
               : ps && !pad_preview.dualsense ? ps_ink[i] : 0xFFFFFFFFu);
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

void menu_pad_software(void *ctx, unsigned dims, int left, int right,
      int top, int bottom,
      menu_grid_rect_t rect, menu_grid_label_t label)
{
   static const unsigned face[] = { RETRO_DEVICE_ID_JOYPAD_B,
      RETRO_DEVICE_ID_JOYPAD_Y, RETRO_DEVICE_ID_JOYPAD_A, RETRO_DEVICE_ID_JOYPAD_X };
   static const int dx[] = {0, -1, 1, 0}, dy[] = {1, 0, 0, -1};
   unsigned model = menu_pad_model_for_port();
   const struct menu_pad_layout *p = &menu_pad_layouts[model];
   int width = right - left;
   int height = VIDEO_SCALE_H(dims);
   uint32_t shell = pad_preview.dualsense ? 0xffced5e0 : 0xff829ab1;
   uint32_t key = 0xff171c24, on = 0xff35e6de;
   int x, y, i, ox, oy;
   float scale;

   if (pad_preview.testing)
   {
      top = 0;
      bottom = height;
      rect(ctx, dims, 0, 0, width, height, 0xff22262c);
      bottom = menu_pad_draw_test_footer(ctx, dims, width / 2, bottom,
            MAX(12, height / 18), label);
   }
   scale = MIN(width / 264.0f, (bottom - top) / 224.0f);
   if (scale < 0.20f)
      return;
   if (!pad_preview.mask || pad_preview.mask_model != model)
   {
      free(pad_preview.mask);
      pad_preview.mask = (uint32_t*)calloc(256 * 208, sizeof(uint32_t));
      if (!pad_preview.mask || !menu_pad_raster(p, pad_preview.mask, 1))
      {
         free(pad_preview.mask);
         pad_preview.mask = NULL;
         return;
      }
      pad_preview.mask_model = model;
   }
   ox = left + (width - (int)(256 * scale)) / 2;
   oy = (top + bottom - (int)(224 * scale)) / 2;
#define SW_X(v) (ox + (int)((v) * scale))
#define SW_Y(v) (oy + (int)((v) * scale))
#define SW_COLOR(id) ((pad_preview.accepted & (1u << (id))) ? 0xff64ed97u : \
      (pad_preview.buttons & (1u << (id))) ? on : \
      (pad_preview.focus & (1u << (id))) ? pad_preview.accent : \
      (pad_preview.dim & (1u << (id))) ? 0xff505966 : key)
#define SW_BOX(a,b,w,h,c) rect(ctx, dims, SW_X(a) - (int)((w)*scale/2),       SW_Y(b) - (int)((h)*scale/2), MAX(1, (int)((w)*scale)), MAX(1, (int)((h)*scale)), c)
#define SW_DISC(a,b,r,c) menu_pad_circle(ctx, dims, rect, SW_X(a), SW_Y(b), (int)((r)*scale), c)
   for (y = 0; y < (int)(208 * scale); y++)
   {
      const uint32_t *row = pad_preview.mask + (int)(y / scale) * 256;
      int start = -1;
      for (x = 0; x <= (int)(256 * scale); x++)
      {
         if (x < (int)(256 * scale) && (row[(int)(x / scale)] >> 24) >= 128)
         {
            if (start < 0)
               start = x;
         }
         else if (start >= 0)
         {
            int mid = (int)(128 * scale);
            if ((pad_preview.ps_buttons & 15) && start < mid && x > mid
                  && menu_pad_touch_row(model, (unsigned)(y / scale)))
            {
               unsigned bits = pad_preview.ps_buttons >> (y >= (int)(84 * scale) ? 2 : 0);
               rect(ctx, dims, ox + start, oy + y, mid - start, 1, (bits & 1) ? on : shell);
               rect(ctx, dims, ox + mid, oy + y, x - mid, 1, (bits & 2) ? on : shell);
            }
            else
               rect(ctx, dims, ox + start, oy + y, x - start, 1, shell);
            start = -1;
         }
      }
   }
   if (pad_preview.family == MENU_BUTTONS_PLAYSTATION)
      SW_DISC(128, 119, 5, (pad_preview.ps_buttons & INPUT_PREVIEW_PS) ? on : 0xff364254);
   if (pad_preview.family == MENU_BUTTONS_NINTENDO)
   {
      int radius = MAX(2, VIDEO_PX(3.5f * scale));
      int inner = radius - MAX(1, VIDEO_PX(scale));
      bool capture = (pad_preview.switch_buttons & INPUT_SWITCH_CAPTURE) != 0;
      bool chat = (pad_preview.switch_buttons & INPUT_SWITCH_CHAT) != 0;
      SW_DISC(147, 101, 6, (pad_preview.switch_buttons & INPUT_SWITCH_HOME) ? on : key);
      menu_pad_home(ctx, dims, rect, SW_X(147), SW_Y(101), scale);
      SW_BOX(109, 101, 10, 10, capture ? on : key);
      menu_pad_circle(ctx, dims, rect, SW_X(109), SW_Y(101), radius, capture ? key : 0xffced5e0);
      menu_pad_circle(ctx, dims, rect, SW_X(109), SW_Y(101), inner, capture ? on : key);
      if (pad_preview.switch2)
      {
         SW_BOX(128, 143, 10, 10, chat ? on : key);
         menu_pad_circle(ctx, dims, rect, SW_X(128), SW_Y(143), radius, chat ? key : 0xffced5e0);
         menu_pad_circle(ctx, dims, rect, SW_X(128), SW_Y(143), inner, chat ? on : key);
         SW_BOX(131, 143, 4, 3, chat ? on : key);
      }
   }
   SW_BOX(p->cross_x, p->cross_y, 11, 11, key);
   for (i = 0; i < 4; i++)
   {
      int side = i & 1 ? 1 : -1;
      unsigned id = RETRO_DEVICE_ID_JOYPAD_L + i;
      const uint8_t *glyph = menu_button_pixels(menu_button_symbol_id(
               menu_button_default_label(face[i], pad_preview.family)));
      int unit = (int)(scale * 1.8f);
      int r, c;
      x = p->cross_x + (i < 2 ? 0 : side * 12);
      y = p->cross_y + (i < 2 ? side * 12 : 0);
      SW_BOX(x, y, i < 2 ? 11 : 14, i < 2 ? 14 : 11, SW_COLOR(RETRO_DEVICE_ID_JOYPAD_UP + i));
      if (pad_preview.family == MENU_BUTTONS_NINTENDO && scale >= 0.5f)
         for (r = 0; r < 3; r++)
            rect(ctx, dims, SW_X(x) - (i < 2 ? r : side * (r - 1)),
                  SW_Y(y) - (i < 2 ? side * (r - 1) : r),
                  i < 2 ? 2*r+1 : 1, i < 2 ? 1 : 2*r+1,
                  ((pad_preview.buttons | pad_preview.accepted | pad_preview.focus)
                   & (1u << (RETRO_DEVICE_ID_JOYPAD_UP + i))) ? key : 0xffffffff);
      x = 128 + side * 63;
      y = i < 2 ? 48 : 31;
      SW_BOX(x, y, i < 2 ? 44 : 32, 14, SW_COLOR(id));
      if (i >= 2)
      {
         int w = MAX(1, (int)(32 * scale));
         int h = MAX(1, (int)(4 * scale));
         int fill = (w * pad_preview.triggers[i - 2] + 16383) / 32767;
         rect(ctx, dims, SW_X(x) - w / 2, SW_Y(16), w, h, 0xff364254);
         if (fill)
            rect(ctx, dims, SW_X(x) - w / 2, SW_Y(16), fill, h, on);
      }
      if (scale >= 0.7f)
         label(ctx, dims, SW_X(x), SW_Y(y), (int)(14 * scale),
               menu_button_default_label(id, pad_preview.family), 0xffffffff);
      x = p->face_x + dx[i] * p->pitch_x;
      y = p->face_y + dy[i] * p->pitch_y;
      SW_DISC(x, y, 9, SW_COLOR(face[i]));
      if (glyph && unit)
         for (r = 0; r < 6; r++)
            for (c = 0; c < 6; c++)
               if (glyph[r] & (1u << (5 - c)))
                  rect(ctx, dims, SW_X(x) + (c - 3)*unit, SW_Y(y) + (r - 3)*unit,
                        unit, unit, ((pad_preview.buttons | pad_preview.focus | pad_preview.accepted) & (1u << face[i])) ? key : 0xffffffff);
   }
   for (i = 0; i < 2; i++)
   {
      unsigned id = RETRO_DEVICE_ID_JOYPAD_SELECT + i;
      bool ps = pad_preview.family == MENU_BUTTONS_PLAYSTATION;
      x = i ? 256 - p->select_x : p->select_x;
      SW_BOX(x, p->select_y, ps ? 14 : 18, 10, SW_COLOR(id));
      if (ps && scale >= 0.5f)
         menu_pad_ps_symbol(ctx, dims, rect, SW_X(x), SW_Y(p->select_y),
               scale, i != 0, ((pad_preview.buttons | pad_preview.focus | pad_preview.accepted) & (1u << id)) != 0);
      x = i ? p->right_x : p->left_x;
      y = i ? p->right_y : p->left_y;
      menu_stick_sw(ctx, dims, rect, SW_X(x), SW_Y(y), (int)(17 * scale),
            pad_preview.axes + 2*i, SW_COLOR(RETRO_DEVICE_ID_JOYPAD_L3 + i) == on);
      {
         int sx = x, sy = y;
         if (menu_pad_stick_focus(i, &x, &y, false))
            SW_DISC(x, y, 4, pad_preview.accent);
         if (menu_pad_stick_focus(i, &sx, &sy, true))
            SW_DISC(sx, sy, 4, 0xff64ed97u);
      }
   }
#undef SW_X
#undef SW_Y
#undef SW_BOX
#undef SW_DISC
#undef SW_COLOR
}

/* One layout for the binding dialog, in framebuffer pixels. The software
 * menus use fixed cells, while GPU fonts can scale to the available width. */
static void menu_pad_prompt_layout(void *ctx, unsigned dims,
      int stride, int line, menu_grid_rect_t rect, menu_grid_label_t label)
{
   int w = VIDEO_SCALE_W(dims);
   int h = VIDEO_SCALE_H(dims);
   bool stacked = w < h;
   int edge = MIN(w, h) / 20;
   int inset = stacked ? edge : MIN(h / 6, w / 8);
   int split = stacked ? w : w * 54 / 100;
   int width = split - 4 * edge;
   int cx = split / 2;
   int cy = h / 2;
   int left = split;
   int right = w - 2 * edge;
   int top = inset + edge;
   int bottom = h - top;
   int bar_y = cy + line * 3 / 2;
   int row_y[4];
   int bar = MAX(2, line / 7);
   int fill = (int)(width * pad_preview.progress + 0.5f);
   unsigned i;
   const char *rows[4];
   static const uint32_t colors[] = {0xffb5c5d5, 0xffffc363, 0xffffffff, 0xffb5c5d5};
   static const int offsets[] = {-5, -2, 1, 5};
   rows[0] = pad_preview.prompt;
   rows[1] = pad_preview.target;
   rows[2] = pad_preview.hold[0] ? pad_preview.hold : pad_preview.assignment;
   rows[3] = pad_preview.step;
   if (stacked)
   {
      /* Reserve the same space for every step, including a two-line
       * instruction. The pad stays put as labels and bindings change. */
      int pad_h;
      /* The shell itself spans 216-218 of the 264 layout units. */
      left = 0;
      right = w;
      pad_h = MIN(w * 224 / 264, h - 2 * inset - 9 * line);
      top = (h - pad_h - 5 * line) / 2;
      bottom = top + pad_h;
      row_y[3] = top - line;
      row_y[1] = bottom + line;
      row_y[2] = bottom + 5 * line / 2;
      row_y[0] = bottom + 5 * line;
      bar_y = bottom + 6 * line;
   }
   else
      for (i = 0; i < 4; i++)
         row_y[i] = cy + offsets[i] * line / 2;
   rect(ctx, dims, edge, inset, w - edge * 2, h - inset * 2, 0xff22262c);
   rect(ctx, dims, cx - width / 2, bar_y,
         width, bar, 0xff46515d);
   if (fill > 0)
      rect(ctx, dims, cx - width / 2, bar_y,
            fill, bar, pad_preview.accepted_frames ? 0xff64ed97 : 0xff35e6de);
   for (i = 0; i < 4; i++)
   {
      int y = row_y[i];
      const char *text = rows[i];
      if (string_is_empty(text))
         continue;
      if (stride)
      {
         char buf[256];
         int cells = MIN((int)sizeof(buf) - 1, width / stride);
         if (cells < 4)
            continue;
         if (i == 0 && (int)strlen(text) > cells && y - line >= inset + line / 2)
         {
            char *next;
            word_wrap(buf, sizeof(buf), text, strlen(text), cells, 100, 0);
            if ((next = strchr(buf, '\n')) != NULL)
            {
               *next++ = '\0';
               label(ctx, dims, cx, y - line, line, buf, colors[i]);
               text = next;
               if ((next = strchr(next, '\n')) != NULL)
                  *next = '\0';
            }
         }
         if ((int)strlen(text) > cells)
         {
            int n = cells - 3;
            while (n && ((unsigned char)text[n] & 0xc0) == 0x80)
               n--;
            memmove(buf, text, n);
            memcpy(buf + n, "...", 4);
            text = buf;
         }
         label(ctx, dims, cx, y, line, text, colors[i]);
      }
      else
      {
         font_data_t *font = ((struct grid_gpu_ctx*)ctx)->font;
         size_t len = strlen(text);
         int pixels = font_driver_get_message_width(font, text, len, 1.0f);
         float scale = (i == 1 ? 1.25f : 0.82f) * line / MAX(1, font->metrics.height);
         if (pixels * scale > width)
            scale = (float)width / pixels;
         gfx_display_draw_text_len(font, text, len, cx,
               y + (font->metrics.ascender - font->metrics.descender) * scale * 0.5f,
               dims, (colors[i] << 8) | 255, TEXT_ALIGN_CENTER, scale, false, 0, false);
      }
   }
   if (stride)
      menu_pad_software(ctx, dims, left, right, top, bottom, rect, label);
   else
   {
      struct grid_gpu_ctx *gpu = (struct grid_gpu_ctx*)ctx;
      menu_pad_draw(gpu->disp, gpu->userdata, dims, gpu->font,
            left, right, top, bottom);
   }
}

void menu_pad_prompt(gfx_display_t *disp, void *userdata, unsigned dims,
      font_data_t *font)
{
   struct grid_gpu_ctx gpu;
   if (!font)
      return;
   gpu.disp = disp;
   gpu.userdata = userdata;
   gpu.font = font;
   menu_pad_prompt_layout(&gpu, dims, 0, MAX(1, (int)VIDEO_SCALE_H(dims) / 24),
         grid_gpu_rect, grid_gpu_label);
}

void menu_pad_prompt_software(void *ctx, unsigned dims, int stride, int line,
      menu_grid_rect_t rect, menu_grid_label_t label, menu_grid_span_t span)
{
   unsigned y;
   if (span)
      for (y = 0; y < VIDEO_SCALE_H(dims); y++)
         span(ctx, dims, 0, y, VIDEO_SCALE_W(dims), 0xb0000000);
   menu_pad_prompt_layout(ctx, dims, stride, line, rect, label);
}

#endif
