/* overlay_compose_test.c -- a two-frame overlay image composed at load.
 *
 * input_overlay_loaded_move_images() as it ships (cut out of
 * input/input_driver.c by overlay_compose.py), over the real APNG
 * decoder. A two-frame APNG becomes the stacked pressed/unpressed pair
 * the presses upload from:
 *
 *   - where every frame replaces the canvas, the decoder writes each
 *     frame straight into its place in the stack: nothing but the two
 *     shared rows is copied;
 *   - where a frame blends over the one before, it is composed on the
 *     stream's canvas and copied in, with the same result;
 *   - a pair needs neither its stream nor its file bytes again, so
 *     both go at load; an image of three frames keeps them to loop.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <formats/rpng.h>
#include <lists/string_list.h>
#include <streams/file_stream.h>

#include "input/input_overlay.h"

static unsigned failures;
#define CHECK(cond, ...) do { \
   if (!(cond)) { printf("[FAIL] "); printf(__VA_ARGS__); printf("\n"); failures++; } \
} while (0)

void image_texture_free(struct texture_image *img)
{
   if (!img)
      return;
   free(img->pixels);
   img->pixels = NULL;
}

/* Copies a whole frame or more made by the function under test */
static unsigned frame_copies;
static size_t   frame_bytes;
static void *compose_copy(void *d, const void *s, size_t n)
{
   if (n >= frame_bytes)
      frame_copies++;
   return memcpy(d, s, n);
}

#define RARCH_ERR(...) ((void)0)
#define memcpy(d, s, n) compose_copy((d), (s), (n))
SHIPPING_FUNCTION
#undef memcpy

#define W 4
#define H 4

static uint32_t rgba(unsigned r, unsigned g, unsigned b)
{
   /* memory R,G,B,A: the order an RGBA driver asks for */
   return 0xff000000u | ((uint32_t)b << 16) | ((uint32_t)g << 8) | r;
}

static void pack_free(input_overlay_t *ol)
{
   size_t i;
   for (i = 0; i < ol->num_images; i++)
   {
      if (ol->anim_stream && ol->anim_stream[i])
         rpng_apng_stream_close((rpng_apng_stream_t*)ol->anim_stream[i]);
      if (ol->anim_data)
         free(ol->anim_data[i]);
      if (ol->anim_2frame_pix)
         free(ol->anim_2frame_pix[i]);
      image_texture_free(ol->images[i]);
      free(ol->images[i]);
   }
   free(ol->images);
   free(ol->anim_data);
   free(ol);
}

static void add_animation(struct string_list *images, const char *path)
{
   union string_list_elem_attr attr;
   struct texture_image *img  = (struct texture_image*)calloc(1, sizeof(*img));
   overlay_anim_src_t *src    = (overlay_anim_src_t*)calloc(1, sizeof(*src));
   int64_t len                = 0;
   void *buf                  = NULL;

   if (!images || !img || !src
         || !filestream_read_file(path, &buf, &len))
   {
      printf("[FAIL] %s: fixture\n", path);
      exit(1);
   }
   /* the decode's first frame, as the loader keeps it */
   img->width         = W;
   img->height        = H;
   img->supports_rgba = true;
   img->pixels        = (uint32_t*)calloc(W * H, sizeof(uint32_t));
   src->data          = buf;
   src->len           = (size_t)len;
   attr.p = img;
   if (!string_list_append(images, path, attr))
      exit(1);
   images->elems[images->size - 1].userdata = src;
}

static input_overlay_t *load(const char *path, const char *extra)
{
   union string_list_elem_attr attr;
   struct string_list *images = string_list_new();
   input_overlay_t *ol = (input_overlay_t*)calloc(1, sizeof(*ol));
   if (!ol)
      exit(1);
   add_animation(images, path);

   /* Include a still so a one-element stride cannot pass unnoticed. */
   attr.p = calloc(1, sizeof(struct texture_image));
   if (!attr.p || !string_list_append(images, "still.png", attr))
      exit(1);
   if (extra)
      add_animation(images, extra);
   ol->num_images = images->size;
   frame_copies   = 0;
   input_overlay_loaded_move_images(ol, images);
   string_list_free(images);
   CHECK(ol->anim_data && !ol->anim_data[1] && !ol->anim_stream[1]
         && !ol->anim_player[1] && !ol->anim_2frame_pix[1]
         && !ol->anim_resend[1] && !ol->anim_2frame[1]
         && !ol->anim_2frame_pressed[1] && !ol->anim_2frame_cur[1],
         "still image acquired animation state");
   return ol;
}

static void lane_pair(const char *path, unsigned copies, const char *lane)
{
   unsigned before = failures, i;
   input_overlay_t *ol = load(path, NULL);
   const uint32_t *pix = ol->anim_2frame_pix ? ol->anim_2frame_pix[0] : NULL;
   uint32_t red = rgba(255, 0, 0), green = rgba(0, 255, 0);
   bool frames_ok = pix != NULL;

   CHECK((ol->flags & INPUT_OVERLAY_HAS_PAIRS)
         && !(ol->flags & INPUT_OVERLAY_HAS_LOOPS),
         "%s: wrong playback flags", lane);
   CHECK(ol->anim_2frame && ol->anim_2frame[0] == INPUT_OVERLAY_2FRAME_PAIR
         && pix, "%s: not composed as a pair", lane);
   for (i = 0; pix && i < W * H; i++)
      if (pix[i] != red || pix[W * H + 2 * W + i] != green)
         frames_ok = false;
   for (i = 0; pix && i < W; i++)
      if (pix[W * H + i] != red || pix[W * H + W + i] != green)
         frames_ok = false;
   CHECK(frames_ok, "%s: the stack is not frame, its last row, the next "
         "frame's first row, the next frame", lane);
   CHECK(frame_copies == copies, "%s: %u whole frames copied, wanted %u",
         lane, frame_copies, copies);
   CHECK(!ol->anim_stream[0] && !ol->anim_data[0],
         "%s: the stream or the file bytes outlived the pair", lane);
   pack_free(ol);
   printf("[%s] %s lane\n", failures == before ? "pass" : "fail", lane);
}

static void lane_loop(const char *path)
{
   unsigned before = failures;
   input_overlay_t *ol = load(path, NULL);
   CHECK((ol->flags & INPUT_OVERLAY_HAS_LOOPS)
         && !(ol->flags & INPUT_OVERLAY_HAS_PAIRS),
         "three frames: wrong playback flags");
   CHECK(ol->anim_stream && ol->anim_stream[0] && ol->anim_data[0],
         "three frames: the stream and the bytes it loops from are gone");
   CHECK(!ol->anim_2frame[0] && !ol->anim_2frame_pix[0],
         "three frames: composed as a pair");
   pack_free(ol);
   printf("[%s] three-frame loop lane\n", failures == before ? "pass" : "fail");
}

int main(int argc, char **argv)
{
   if (argc != 4)
   {
      printf("usage: %s replace.png blend.png loop.png\n", argv[0]);
      return 2;
   }
   frame_bytes = W * H * sizeof(uint32_t);
   lane_pair(argv[1], 0, "two frames, each replacing the canvas");
   lane_pair(argv[2], 2, "two frames, the second blended");
   lane_loop(argv[3]);
   {
      input_overlay_t *ol = load(argv[1], argv[3]);
      CHECK((ol->flags & INPUT_OVERLAY_HAS_PAIRS)
            && (ol->flags & INPUT_OVERLAY_HAS_LOOPS)
            && ol->anim_2frame[0] && ol->anim_stream[2],
            "mixed pack lost a playback mode");
      pack_free(ol);
   }
   printf("%s overlay_compose_test\n", failures ? "FAIL" : "PASS");
   return failures ? 1 : 0;
}
