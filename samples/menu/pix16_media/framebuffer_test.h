/* Run after the pointer checks on the null driver. The loan is narrower
 * than the logical screen, with padding the renderer must leave alone. */
#define PIX16_TEST_WIDTH 256
#define PIX16_TEST_HEIGHT 224
#define PIX16_TEST_STRIDE 272
static uint16_t pix16_test_pixels[PIX16_TEST_HEIGHT][PIX16_TEST_STRIDE];
static const void *pix16_test_frame;
static unsigned pix16_test_submits;

static void *pix16_test_lend(void *data, bool rgb32, unsigned dims, size_t *pitch)
{
   if (rgb32 || dims != VIDEO_SCALE_PACK(PIX16_TEST_WIDTH, PIX16_TEST_HEIGHT))
      return NULL;
   *pitch = sizeof(pix16_test_pixels[0]);
   return pix16_test_pixels;
}

static void pix16_test_submit(void *data, const void *frame, bool rgb32,
      unsigned dims, float alpha)
{
   pix16_test_frame = frame;
   pix16_test_submits++;
}

static void pix16_test_pause_loan(pix16_t *pix)
{
   video_driver_state_t *video = video_state_get_ptr();
   const video_poke_interface_t *saved = video->poke;
   video_poke_interface_t poke = *saved;
   gfx_display_t *disp = disp_get_ptr();
   uint16_t *original = pix->fb;
   uint16_t *own;
   int x, y;
   bool same = true;
   bool padded = true;

   pix->reduced_motion = true;
   pix->qm_slot_valid = true;
   pix->mouse_cursor = true;
   pix->view_w = PIX16_TEST_WIDTH;
   pix->view_h = PIX16_TEST_HEIGHT;
   pix->view_x = (PIX16_FB_WIDTH - pix->view_w) / 2;
   pix->view_y = (PIX16_FB_HEIGHT - pix->view_h) / 2;
   pix->pointer_x = pix->view_x;
   pix->pointer_y = pix->view_y;
   disp->framebuf_dims = VIDEO_SCALE_PACK(pix->view_w, pix->view_h);
   pix16_clip_reset(pix);
   pix16_draw_pause(pix, true);
   pix16_mouse_draw(pix);

   memset(pix16_test_pixels, 0xab, sizeof(pix16_test_pixels));
   poke.get_menu_framebuffer = pix16_test_lend;
   poke.set_texture_frame = pix16_test_submit;
   video->poke = &poke;
   own = pix16_begin_view(pix, disp);
   /* Clip the panel on the left, leaving both shadow edges visible. */
   pix16_panel(pix, pix->fb_x - 2, pix->fb_y, 6, 4, 0x1234);
   CHECK("clipped panel keeps its shadow outside the face",
         pix16_test_pixels[2][0] == 0x1234
         && pix16_test_pixels[3][3] == 0x1234
         && pix16_test_pixels[2][4] == pix->colors[PIX16_C_SHADOW]
         && pix16_test_pixels[4][0] == pix->colors[PIX16_C_SHADOW]
         && pix16_test_pixels[5][5] == pix->colors[PIX16_C_SHADOW]
         && pix16_test_pixels[5][6] == 0xabab);
   memset(pix16_test_pixels, 0xab, sizeof(pix16_test_pixels));
   pix16_draw_pause(pix, true);
   pix16_mouse_draw(pix);
   pix16_finish_view(pix, disp, own);
   pix16_set_texture(pix);
   video->poke = saved;

   CHECK("pause publishes the loan once", pix16_test_submits == 1
         && pix16_test_frame == pix16_test_pixels);
   CHECK("pause restores private drawing storage", pix->fb == original
         && pix->fb_stride == (size_t)PIX16_FB_WIDTH && !pix->fb_x && !pix->fb_y);
   for (y = 0; y < pix->view_h; y++)
   {
      const uint16_t *row = original + (y + pix->view_y) * PIX16_FB_WIDTH
            + pix->view_x;
      if (memcmp(row, pix16_test_pixels[y], pix->view_w * sizeof(*row)))
         same = false;
      for (x = pix->view_w; x < PIX16_TEST_STRIDE; x++)
         if (pix16_test_pixels[y][x] != 0xabab)
            padded = false;
   }
   CHECK("pause loan matches the centred crop", same);
   CHECK("pause leaves driver row padding untouched", padded);
}
