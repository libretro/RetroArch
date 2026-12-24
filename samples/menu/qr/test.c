/* Windows menu smoke test. Never touches the system clipboard or camera. */
#include <assert.h>
#include <string.h>
#include "../../../menu/menu_qr.c"

static uint32_t dib[768*768];
static uint8_t y_plane[768*768];
static unsigned side, copies, draws;
static retro_time_t now;
static const char *text;
static char copied[64];

retro_time_t cpu_features_get_time_usec(void)
{
   return now;
}

void runloop_msg_queue_push(const char *msg, size_t len, unsigned prio,
      unsigned duration, bool flush, char *title,
      enum message_queue_icon icon, enum message_queue_category category)
{
   assert(msg && strlen(msg) == len);
   (void)prio;
   (void)duration;
   (void)flush;
   (void)title;
   (void)icon;
   (void)category;
}

gfx_display_t *disp_get_ptr(void)
{
   return NULL;
}

video_driver_state_t *video_state_get_ptr(void)
{
   static video_driver_state_t video;
   return &video;
}

void gfx_display_flush_batch(gfx_display_t *disp)
{
   (void)disp;
}

unsigned gfx_display_draw_qr(gfx_display_t *display, void *userdata,
      unsigned dims, int x, int y, unsigned limit, const struct rqr_grid *grid)
{
   assert(grid && limit && x >= 0 && y >= 0);
   draws++;
   (void)display;
   (void)userdata;
   (void)dims;
   return limit;
}

size_t frontend_clipboard_read_utf8_into(uint8_t *dst, size_t capacity)
{
   size_t len = text ? strlen(text) : 0;
   if (!len || len >= capacity)
      return 0;
   memcpy(dst, text, len+1);
   return len;
}

bool frontend_clipboard_set_text(const char *s)
{
   assert(strlen(s) < sizeof(copied));
   memcpy(copied, s, strlen(s)+1);
   copies++;
   return true;
}

bool frontend_clipboard_draw_square(unsigned width,
      void (*paint)(uint32_t*, unsigned))
{
   assert(width <= 768);
   side = width;
   paint(dib, width);
   return true;
}

bool frontend_clipboard_visit_bgrx(void (*visit)(const void*, unsigned,
      unsigned, void*), void *ctx)
{
   visit(dib, side, side, ctx);
   return true;
}

bool frontend_clipboard_get_image(struct clipboard_image *image)
{
   (void)image;
   assert(0);
   return false;
}

static void key(unsigned code, bool shift)
{
   assert(menu_qr_key(true, code, true, shift));
   assert(menu_qr_key(true, code, true, shift));
   menu_qr_poll();
   assert(menu_qr_key(false, code, false, false));
}

int main(void)
{
   static video_frame_info_t info;
   unsigned i;
   const char *payload = "test \xe2\x98\x83";
   menu_qr_enable(true);
   assert(!menu_qr_key(true, RETROK_v, true, false));
   key(RETROK_k, true);
   assert(menu_qr_active());
   text = payload;
   key(RETROK_v, false);
   assert(!copies);
   info.dims = VIDEO_SCALE_PACK(800, 600);
   menu_qr_draw(&info);
   assert(draws == 1);
   key(RETROK_c, true);
   assert(side);
   text = NULL;
   assert(menu_qr_begin_drop());
   menu_qr_text("other", 5);
   key(RETROK_v, false);
   key(RETROK_c, false);
   assert(copies == 1 && !strcmp(copied, payload));
   assert(menu_qr_begin_drop());
   menu_qr_text("a\0b", 3);
   key(RETROK_c, false);
   assert(menu_qr_begin_drop());
   menu_qr_text("\xed\xa0\x80", 3);
   key(RETROK_c, false);
   assert(copies == 1);
   assert(menu_qr_begin_drop());
   menu_qr_image(dib, side, side);
   key(RETROK_c, false);
   assert(copies == 2 && !strcmp(copied, payload));
   key(RETROK_v, true);
   for (i = 0; i < side*side; i++)
      y_plane[i] = (uint8_t)dib[i];
   menu_qr_preview(y_plane, side, side, side, true);
   key(RETROK_c, false);
   assert(copies == 3 && !strcmp(copied, payload));
   key(RETROK_v, true);
   now += 11000000;
   menu_qr_preview(dib, side, side, side*4, false);
   menu_qr_poll();
   key(RETROK_c, false);
   assert(copies == 3);
   key(RETROK_v, true);
   menu_qr_preview(dib, side, side, side*4, false);
   key(RETROK_c, false);
   assert(copies == 4 && !strcmp(copied, payload));
   key(RETROK_k, true);
   assert(!menu_qr_active());
   menu_qr_enable(false);
   assert(!menu_qr_key(true, RETROK_k, true, true));
   return 0;
}
