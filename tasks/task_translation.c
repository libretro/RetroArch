/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2021 - Daniel De Matteis
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with RetroArch.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

#include <limits.h>
#include <stdint.h>
#include <string.h>

#include <boolean.h>
#include <compat/strl.h>
#include <string/stdstring.h>

#ifdef HAVE_CONFIG_H
#include "../config.h"
#endif

#include <encodings/base64.h>
#include <formats/rpng.h>
#include <formats/rjson.h>
#include <gfx/scaler/pixconv.h>
#include <gfx/scaler/scaler.h>
#include <gfx/video_frame.h>
#include "../translation_defines.h"

#ifdef HAVE_GFX_WIDGETS
#include "../gfx/gfx_widgets.h"
#endif

#include "../accessibility.h"
#include "../audio/audio_driver.h"
#include "../gfx/video_driver.h"
#include "../frontend/frontend_driver.h"
#include "../input/input_driver.h"
#include "../command.h"
#include "../paths.h"
#include "../runloop.h"
#include "../verbosity.h"

#include "tasks_internal.h"

#ifdef HAVE_TRANSLATE_APPLE
#include "../ui/drivers/cocoa/translation_driver_apple.h"
#endif

/* ============================================================
 * AI SERVICE BACKEND CONFIGURATION
 * ============================================================ */

const char *config_get_ai_service_backend_options(void)
{
#ifdef HAVE_TRANSLATE_APPLE
   return "http|apple";
#else
   return "http";
#endif
}

const char *config_get_default_ai_service_backend(void)
{
   return "http";
}

/* ============================================================
 * TRANSLATION DRIVER INTERFACE
 * ============================================================
 * Abstraction layer for translation backends (HTTP, local, etc.)
 */

/* A little-endian 32-bit field of an image header. */
#define TRANSLATION_LE32(p) \
   (  (uint32_t)(p)[0]        | ((uint32_t)(p)[1] << 8) \
   | ((uint32_t)(p)[2] << 16) | ((uint32_t)(p)[3] << 24))

/* The largest side a server's image may have: past it the decode is
 * refused rather than sized from untrusted fields. */
#define TRANSLATION_IMAGE_DIM_MAX 16384

typedef struct translation_response
{
   /* Decoded image data (BMP/PNG file bytes, NOT base64) */
   void *image_data;
   size_t image_size;
   size_t image_capacity; /* writable HTTP image field, zero for other backends */

   /* Decoded audio data (WAV bytes, NOT base64) */
   void *sound_data;
   size_t sound_size;

   /* Text for accessibility/TTS */
   char *text;

   /* Error message (NULL on success) */
   char *error;

   /* Auto-translate: if true, trigger another translation */
   bool auto_translate;

   /* Key presses to simulate (space/comma separated) */
   char *key_presses;
} translation_response_t;

typedef void (*translation_response_cb_t)(
      translation_response_t *response,
      void *userdata);

typedef struct translation_driver
{
   /* Human-readable identifier */
   const char *ident;

   /* Initialize the driver */
   bool (*init)(void);

   /* Free driver resources */
   void (*free)(void);

   /* Perform translation (async - results via callback)
    *
    * bgr24_data: Frame data in BGR24 format
    * dims: Frame size, one packed word (VIDEO_SCALE_PACK)
    * source_lang: Source language code or NULL for auto-detect
    * target_lang: Target language code
    * mode: 0=image, 1=speech, 2=narrator, 3=image+speech
    * paused: Current pause state
    * callback: Function to call with results
    * userdata: Passed to callback
    */
   bool (*translate)(
         const uint8_t *bgr24_data,
         unsigned dims,
         const char *source_lang,
         const char *target_lang,
         unsigned mode,
         bool paused,
         translation_response_cb_t callback,
         void *userdata);
} translation_driver_t;

/* Driver declarations */
static bool http_translate(
      const uint8_t *bit24_image,
      unsigned dims,
      const char *source_lang,
      const char *target_lang,
      unsigned mode,
      bool paused,
      translation_response_cb_t callback,
      void *userdata);
static translation_driver_t http_translation_driver = {
   "http",
   NULL,  /* init */
   NULL,  /* free */
   http_translate
};

#ifdef HAVE_TRANSLATE_APPLE
static translation_driver_t apple_translation_driver;
#endif

static translation_driver_t *translation_drivers[] = {
   &http_translation_driver,
#ifdef HAVE_TRANSLATE_APPLE
   &apple_translation_driver,
#endif
   NULL
};

static translation_driver_t *translation_driver_find(const char *ident)
{
   int i;
   for (i = 0; translation_drivers[i]; i++)
   {
      if (string_is_equal(translation_drivers[i]->ident, ident))
         return translation_drivers[i];
   }
   return NULL;
}

/* ============================================================
 * GENERIC RESPONSE HANDLER
 * ============================================================
 * Processes translation results from any backend.
 * Handles: image overlay, audio playback, key presses, TTS
 */

#ifdef HAVE_ACCESSIBILITY
bool is_narrator_running(bool accessibility_enable)
{
   access_state_t *access_st = access_state_get_ptr();
   if (is_accessibility_enabled(
            accessibility_enable,
            access_st->enabled))
   {
      frontend_ctx_driver_t *frontend =
         frontend_state_get_ptr()->current_frontend_ctx;
      if (frontend && frontend->is_narrator_running)
         return frontend->is_narrator_running();
   }
   return true;
}
#endif

/* Between looks at whether the speech or the narration has ended. */
#define AUTO_TRANSLATE_PARK_USEC 50000

static void task_auto_translate_handler(retro_task_t *task)
{
   int mode = *(const int*)task->state;
   uint32_t runloop_flags      = runloop_get_flags();
   access_state_t *access_st   = access_state_get_ptr();
#ifdef HAVE_ACCESSIBILITY
   bool accessibility_enable   = config_get_ptr()->bools.accessibility_enable;
#endif
   uint8_t flg                 = task_get_flags(task);

   if ((flg & RETRO_TASK_FLG_CANCELLED) > 0)
      goto task_finished;

   switch (mode)
   {
      case 1: /* Speech   Mode */
#ifdef HAVE_AUDIOMIXER
         if (!audio_driver_is_ai_service_speech_running())
            goto task_finished;
#endif
         break;
      case 2: /* Narrator Mode */
#ifdef HAVE_ACCESSIBILITY
         if (!is_narrator_running(accessibility_enable))
            goto task_finished;
#endif
         break;
      default:
         break;
   }

   /* Nothing signals the end of the speech or the narration, so look
    * again shortly. */
   task_queue_park(task, AUTO_TRANSLATE_PARK_USEC);
   return;

task_finished:
   if (access_st->ai_service_auto == 1)
      access_st->ai_service_auto = 2;

   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);

   if (mode == 1 || mode == 2)
   {
      bool was_paused = (runloop_flags & RUNLOOP_FLAG_PAUSED) ? true : false;
      command_event(CMD_EVENT_AI_SERVICE_CALL, &was_paused);
   }
}

static void ai_service_call_auto_translate_task(access_state_t *access_st,
      int ai_service_mode, bool *was_paused)
{
   /*Image Mode*/
   if (ai_service_mode == 0)
   {
      if (access_st->ai_service_auto == 1)
         access_st->ai_service_auto = 2;

      command_event(CMD_EVENT_AI_SERVICE_CALL, was_paused);
   }
   else /* Speech or Narrator Mode */
   {
      retro_task_t *t = task_init_with_state(sizeof(int));
      if (!t)
         return;
      *(int*)t->state = ai_service_mode;
      t->handler         = task_auto_translate_handler;
      /* It waits on the mixer and the narrator, then sets the next
       * request off: the frontend's state, read and written where the
       * frontend runs. */
      t->flags          |= RETRO_TASK_FLG_MUTE | RETRO_TASK_FLG_MAIN_THREAD;

      task_queue_push(t);
   }
}

/* BMP rows may be padded, bottom-up and unaligned. Read only the
 * selected BGR triples and write the final display format directly. */
static void translation_scale_bmp(uint8_t *out, const uint8_t *pixels,
      unsigned iw, unsigned ih, int stride, unsigned ow, unsigned oh,
      bool rgb565)
{
   unsigned dx = (iw << 16) / ow, dy = (ih << 16) / oh;
   unsigned x0 = (iw << 15) / ow, yp = (ih << 15) / oh;
   unsigned pitch = ow * (rgb565 ? 2 : 4);
   unsigned x, y, last = ih;
   if (iw == ow && ih == oh)
   {
      if (rgb565)
         conv_bgr24_rgb565(out, pixels, ow, oh, pitch, stride);
      else
         conv_bgr24_argb8888(out, pixels, ow, oh, pitch, stride);
      return;
   }
   for (y = 0; y < oh; y++, yp += dy, out += pitch)
   {
      unsigned sy = yp >> 16;
      const uint8_t *row = pixels + (ptrdiff_t)sy * stride;
      unsigned xp = x0;
      if (sy == last)
         memmove(out, out - pitch, pitch);
      else if (rgb565)
      {
         uint16_t *dst = (uint16_t*)out;
         for (x = 0; x < ow; x++, xp += dx)
         {
            const uint8_t *p = row + (xp >> 16) * 3;
            dst[x] = (uint16_t)(((p[2] & 0xf8) << 8)
                  | ((p[1] & 0xfc) << 3) | (p[0] >> 3));
         }
      }
      else
      {
         uint32_t *dst = (uint32_t*)out;
         for (x = 0; x < ow; x++, xp += dx)
         {
            const uint8_t *p = row + (xp >> 16) * 3;
            dst[x] = 0xff000000u | (p[2] << 16) | (p[1] << 8) | p[0];
         }
      }
      last = sy;
   }
}

/* Match the point scaler's fixed-point pixel centres. When neither
 * dimension grows, each write ends at or before the sampled pixel's
 * end, so the decoded PNG can also be the destination. */
static void translation_scale_png(uint8_t *out, const uint32_t *pixels,
      unsigned iw, unsigned ih, unsigned ow, unsigned oh, bool rgb565)
{
   unsigned dx = (iw << 16) / ow, dy = (ih << 16) / oh;
   unsigned x0 = (iw << 15) / ow, yp = (ih << 15) / oh;
   size_t pitch = (size_t)ow * (rgb565 ? 2 : 4);
   unsigned x, y, last = ih;
   for (y = 0; y < oh; y++, yp += dy, out += pitch)
   {
      unsigned sy = yp >> 16;
      const uint32_t *row = pixels + (size_t)sy * iw;
      unsigned xp = x0;
      if (sy == last)
         memmove(out, out - pitch, pitch);
      else if (rgb565)
      {
         for (x = 0; x < ow; x++, xp += dx)
         {
            uint32_t p = row[xp >> 16];
            uint16_t color = (uint16_t)(((p >> 8) & 0xf800)
                  | ((p >> 5) & 0x07e0) | ((p >> 3) & 0x001f));
            memcpy(out + x * 2, &color, sizeof(color));
         }
      }
      else
      {
         uint32_t *dst = (uint32_t*)out;
         for (x = 0; x < ow; x++, xp += dx)
            dst[x] = row[xp >> 16] | 0xff000000u;
      }
      last = sy;
   }
}

/* Separate the contiguous loop from the point sampler so GCC can
 * vectorize the native-size path. */
#if defined(__GNUC__) && !defined(__clang__)
__attribute__((noinline))
#endif
static void translation_opaque_png(uint32_t *pixels, size_t count)
{
   size_t i;
   for (i = 0; i < count; i++)
      pixels[i] |= 0xff000000u;
}

/* 8 bits a channel to 10, the top ones again below */
static void translation_widen_xrgb2101010(uint32_t *pixels, size_t count)
{
   size_t i;
   for (i = 0; i < count; i++)
   {
      uint32_t p = pixels[i];
      pixels[i]  = ((p & 0xff0000) << 6) | ((p & 0xc00000) >> 2)
                 | ((p & 0x00ff00) << 4) | ((p & 0x00c000) >> 4)
                 | ((p & 0x0000ff) << 2) | ((p & 0x0000c0) >> 6);
   }
}

static void handle_translation_response(
      translation_response_t *response,
      void *user_data)
{
   bool has_image;
   uint8_t* owned_output             = NULL;
   const void* raw_image_data        = NULL;
   void* raw_image_data_alpha        = NULL;
   settings_t* settings              = config_get_ptr();
   uint32_t runloop_flags            = runloop_get_flags();
#ifdef HAVE_ACCESSIBILITY
#endif
   video_driver_state_t
      *video_st                      = video_state_get_ptr();
   access_state_t *access_st         = access_state_get_ptr();
#ifdef HAVE_GFX_WIDGETS
   bool replace_overlay              = false;
   bool gfx_widgets_paused           = (video_st->main_flags &
      VIDEO_FLAG_WIDGETS_PAUSED) ? true : false;
#endif
   bool ai_service_pause             = settings->bools.ai_service_pause;
   unsigned ai_service_mode          = settings->uints.ai_service_mode;
#ifdef HAVE_ACCESSIBILITY
   bool accessibility_enable         = settings->bools.accessibility_enable;
   unsigned accessibility_narrator_speech_speed = settings->uints.accessibility_narrator_speech_speed;
#endif

   if (!response)
      goto finish;

   has_image = response->image_data && response->image_size >= 8
         && response->image_size <= INT_MAX;
#ifdef HAVE_GFX_WIDGETS
#ifdef HAVE_ACCESSIBILITY
   if (access_st->ai_service_auto == 2
         && gfx_widgets_ai_service_overlay_get_state() == 1)
   {
      replace_overlay = !response->error && has_image
            && video_st->poke && video_st->poke->load_texture
            && video_st->poke->unload_texture;
      if (!replace_overlay)
         gfx_widgets_ai_service_overlay_unload();
   }
#endif
#endif

   if (response->error)
   {
      RARCH_ERR("[Translation] %s\n", response->error);
#ifdef HAVE_GFX_WIDGETS
      if (   string_is_equal(response->error, "No text found.") 
          && gfx_widgets_paused)
      {
         /* In this case we have to unpause and then repause for a frame */
         gfx_widgets_ai_service_overlay_set_state(2);
         command_event(CMD_EVENT_UNPAUSE, NULL);
      }
#endif
   }

   /* Handle image overlay */
   /* Shorter than a PNG signature is no image at all, and both paths
    * below read the first bytes to tell the format. */
   if (has_image)
   {
      char *raw_image_file_data = (char*)response->image_data;
      int new_image_size        = (int)response->image_size;
      /* The widget surface draws the reply at viewport size. */
#ifdef HAVE_GFX_WIDGETS
      if (   video_st->poke
          && video_st->poke->load_texture
          && video_st->poke->unload_texture)
      {
         enum image_type_enum image_type;
         /* Write to overlay */
         if (     raw_image_file_data[0]    == 'B'
               && raw_image_file_data[1]    == 'M')
             image_type = IMAGE_TYPE_BMP;
         else if (   raw_image_file_data[1] == 'P'
                  && raw_image_file_data[2] == 'N'
                  && raw_image_file_data[3] == 'G')
            image_type = IMAGE_TYPE_PNG;
         else
         {
            if (replace_overlay)
               gfx_widgets_ai_service_overlay_unload();
            RARCH_LOG("[Translation] Invalid image type.\n");
            goto finish;
         }

         if (!gfx_widgets_ai_service_overlay_load(
               raw_image_file_data, (unsigned)new_image_size,
               image_type, replace_overlay))
         {
            /* TODO/FIXME - localize */
            const char *_msg = "Video driver not supported.";
            RARCH_LOG("[Translation] %s\n", _msg);
            runloop_msg_queue_push(_msg, strlen(_msg), 1, 180, true, NULL,
                  MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
         }
         else if (gfx_widgets_paused)
         {
            /* In this case we have to unpause and then repause for a frame */
            /* Unpausing state */
            gfx_widgets_ai_service_overlay_set_state(2);
            command_event(CMD_EVENT_UNPAUSE, NULL);
         }
      }
      else
#endif
      /* Can't use display widget overlays, so try writing to video buffer */
      {
         unsigned image_width, image_height;
         /* Bytes from one row of raw_image_data to the next, and whether
          * the first row in memory is the top of the image. */
         size_t   image_row        = 0;
         bool     image_top_down   = false;
         enum scaler_pix_fmt image_fmt = SCALER_FMT_BGR24;
         size_t pitch;
         uint8_t *raw_output_data;
         unsigned dims = 0, w, h;
         bool rgb565 = video_st->pix_fmt == RETRO_PIXEL_FORMAT_RGB565
               || video_st->pix_fmt == RETRO_PIXEL_FORMAT_0RGB1555;
         bool png_opaque = false;
         if (!video_driver_cached_frame_info(&dims, NULL, NULL))
            goto finish;
         w = VIDEO_SCALE_W(dims);
         h = VIDEO_SCALE_H(dims);
         if (!w || !h)
            goto finish;
         if (video_driver_cached_frame_is_hw_render()
               || video_st->pix_fmt == RETRO_PIXEL_FORMAT_HDR10_2101010
               || video_st->pix_fmt == RETRO_PIXEL_FORMAT_SCRGB_RGBA16F)
         {
            RARCH_LOG("[Translation] Hardware frame buffer core, but selected video driver isn't supported.\n");
            goto finish;
         }

         /* This is a BMP file coming back: a 54-byte header and 24-bit
          * rows padded to four bytes, bottom-up unless the height is
          * negative. Every field comes from the server's reply, so the
          * pixels it describes must be in that reply. */
         if (     new_image_size >= 54
               && raw_image_file_data[0] == 'B'
               && raw_image_file_data[1] == 'M')
         {
            const uint8_t *hdr = (const uint8_t*)raw_image_file_data;
            uint32_t offset    = TRANSLATION_LE32(hdr + 10);
            int32_t  width     = (int32_t)TRANSLATION_LE32(hdr + 18);
            int32_t  height    = (int32_t)TRANSLATION_LE32(hdr + 22);
            unsigned bpp       = hdr[28] | ((unsigned)hdr[29] << 8);

            image_top_down     = height < 0;
            image_width        = width  > 0 ? (unsigned)width : 0;
            image_height       = height < 0 ? (unsigned)-(int64_t)height
                                            : (unsigned)height;
            image_row          = ((size_t)image_width * 3 + 3) & ~(size_t)3;

            if (     bpp != 24
                  || !image_width
                  || !image_height
                  || image_width  > TRANSLATION_IMAGE_DIM_MAX
                  || image_height > TRANSLATION_IMAGE_DIM_MAX
                  || offset < 54
                  || offset > (uint32_t)new_image_size
                  || (uint64_t)image_row * image_height
                     > (uint64_t)new_image_size - offset)
            {
               RARCH_LOG("[Translation] BMP size does not match its data.\n");
               goto finish;
            }

            raw_image_data = raw_image_file_data + offset;
         }
         else if (   new_image_size >= 24
                  && raw_image_file_data[1] == 'P'
                  && raw_image_file_data[2] == 'N'
                  && raw_image_file_data[3] == 'G')
         {
            /* PNG file */
#ifdef HAVE_RPNG
            struct rpng_info info;
            int retval   = 0;
            rpng_t *rpng = rpng_alloc();
            if (!rpng)
               goto finish;

            if (!rpng_set_buf_ptr(rpng, raw_image_file_data, (size_t)new_image_size)
                  || !rpng_start(rpng))
            {
               rpng_free(rpng);
               goto finish;
            }
            while (rpng_iterate_image(rpng));

            /* Reject oversized replies before allocating decoded pixels.
             * A plain grayscale or RGB source already decodes opaque. */
            if (!rpng_get_info(rpng, &info) || !info.width || !info.height
                  || info.width > TRANSLATION_IMAGE_DIM_MAX
                  || info.height > TRANSLATION_IMAGE_DIM_MAX)
            {
               rpng_free(rpng);
               goto finish;
            }
            image_width  = info.width;
            image_height = info.height;
            png_opaque = !info.has_trns
                  && (info.color_type == 0 || info.color_type == 2);

            do
            {
               retval = rpng_process_image(rpng, &raw_image_data_alpha,
                     (size_t)new_image_size, &image_width, &image_height,
                     false);
            } while (retval == IMAGE_PROCESS_NEXT);

            if (     retval == IMAGE_PROCESS_ERROR
                  || retval == IMAGE_PROCESS_ERROR_END
                  || !raw_image_data_alpha
                  || !image_width
                  || !image_height
                  || image_width  > TRANSLATION_IMAGE_DIM_MAX
                  || image_height > TRANSLATION_IMAGE_DIM_MAX)
            {
               RARCH_LOG("[Translation] PNG reply did not decode.\n");
               rpng_free(rpng);
               goto finish;
            }
            raw_image_data = raw_image_data_alpha;
            image_row      = (size_t)image_width * sizeof(uint32_t);
            image_top_down = true;
            image_fmt      = SCALER_FMT_ARGB8888;
            rpng_free(rpng);
#else
            /* PNG decoding requires RPNG; without it we cannot handle this
             * screenshot format, so fail the request cleanly. */
            goto finish;
#endif
         }
         else
         {
            RARCH_LOG("[Translation] Unsupported image format.\n");
            goto finish;
         }

         pitch = (size_t)w * (rgb565 ? 2 : 4);
         if (raw_image_data_alpha && w <= image_width && h <= image_height)
         {
            raw_output_data = (uint8_t*)raw_image_data_alpha;
         }
         else
         {
            /* Base64 was decoded in place. BMP sampling still needs the
             * file, but after PNG decode the entire field is available.
             * The HTTP callback owns the storage through presentation. */
            size_t used = raw_image_data_alpha ? 0 : response->image_size;
            size_t capacity = response->image_capacity;
            size_t bytes;
            if (pitch > SIZE_MAX / h)
               goto finish;
            bytes = pitch * h;
            raw_output_data = NULL;
            if (capacity >= used && capacity - used >= bytes)
            {
               uint8_t *start = (uint8_t*)response->image_data + used;
               size_t pad = (16 - ((uintptr_t)start & 15)) & 15;
               if (pad <= capacity - used - bytes)
                  raw_output_data = start + pad;
            }
            if (!raw_output_data)
            {
               owned_output = (uint8_t*)malloc(bytes);
               if (!owned_output)
                  goto finish;
               raw_output_data = owned_output;
            }
         }

         if (image_fmt == SCALER_FMT_ARGB8888)
         {
            if (w != image_width || h != image_height)
               translation_scale_png(raw_output_data, (const uint32_t*)raw_image_data,
                     image_width, image_height, w, h, rgb565);
            else if (rgb565)
               conv_argb8888_rgb565(raw_output_data, raw_output_data,
                     w, h, (int)pitch, (int)image_row);
            else if (!png_opaque)
               translation_opaque_png((uint32_t*)raw_output_data,
                     VIDEO_SCALE_AREA(dims));
         }
         else
         {
            const uint8_t *top = (const uint8_t*)raw_image_data;
            if (!image_top_down)
               top += (image_height - 1) * image_row;
            translation_scale_bmp(raw_output_data, top, image_width, image_height,
                  image_top_down ? (int)image_row : -(int)image_row, w, h, rgb565);
         }
         /* It goes where the core's frames do, in their format */
         if (video_st->pix_fmt == RETRO_PIXEL_FORMAT_0RGB1555)
            conv_rgb565_0rgb1555(raw_output_data, raw_output_data,
                  w, h, (int)pitch, (int)pitch);
         else if (video_st->pix_fmt == RETRO_PIXEL_FORMAT_XRGB2101010)
            translation_widen_xrgb2101010((uint32_t*)raw_output_data,
                  VIDEO_SCALE_AREA(dims));
         video_driver_frame_transient(raw_output_data,
               VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims), pitch);
      }
   }

#ifdef HAVE_AUDIOMIXER
   if (response->sound_data && response->sound_size > 0)
   {
      audio_mixer_stream_params_t params;

      params.volume               = 1.0f;
      params.slot_selection_type  = AUDIO_MIXER_SLOT_SELECTION_MANUAL; /* user->slot_selection_type; */
      params.slot_selection_idx   = 10;
      params.stream_type          = AUDIO_STREAM_TYPE_SYSTEM; /* user->stream_type; */
      params.type                 = AUDIO_MIXER_TYPE_WAV;
      params.state                = AUDIO_STREAM_STATE_PLAYING;
      params.buf                  = response->sound_data;
      params.bufsize              = response->sound_size;
      params.cb                   = NULL;
      params.buf_owner            = NULL;
      params.buf_owner_free       = NULL;
      params.out_slot             = NULL;
      params.end_granule          = 0;
      params.avail                = 0;
      params.basename             = NULL;

      audio_driver_mixer_add_stream(&params);
   }
#endif

   if (response->key_presses)
   {
      size_t i;
      char key[8];
      size_t _len   = strlen(response->key_presses);
      size_t start  = 0;

      for (i = 1; i < _len; i++)
      {
         char t = response->key_presses[i];
         if (i == _len - 1 || t == ' ' || t == ',')
         {
            size_t key_len;
            if (i == _len - 1 && t != ' ' && t!= ',')
               i++;

            key_len = i - start;
            if (key_len > 7)
            {
               start = i;
               continue;
            }

            memcpy(key, response->key_presses + start, key_len);
            key[key_len] = '\0';

            switch (key_len)
            {
               case 1:
#ifdef HAVE_ACCESSIBILITY
                  if (key[0] == 'b')
                     input_driver_ai_gamepad_press(0);
                  else if (key[0] == 'y')
                     input_driver_ai_gamepad_press(1);
                  else if (key[0] == 'a')
                     input_driver_ai_gamepad_press(8);
                  else if (key[0] == 'x')
                     input_driver_ai_gamepad_press(9);
                  else if (key[0] == 'l')
                     input_driver_ai_gamepad_press(10);
                  else if (key[0] == 'r')
                     input_driver_ai_gamepad_press(11);
#endif
                  break;
               case 2:
#ifdef HAVE_ACCESSIBILITY
                  if (memcmp(key, "up", 2) == 0)
                     input_driver_ai_gamepad_press(4);
                  else if (memcmp(key, "l2", 2) == 0)
                     input_driver_ai_gamepad_press(12);
                  else if (memcmp(key, "r2", 2) == 0)
                     input_driver_ai_gamepad_press(13);
                  else if (memcmp(key, "l3", 2) == 0)
                     input_driver_ai_gamepad_press(14);
                  else if (memcmp(key, "r3", 2) == 0)
                     input_driver_ai_gamepad_press(15);
#endif
                  break;
               case 4:
#ifdef HAVE_ACCESSIBILITY
                  if (memcmp(key, "down", 4) == 0)
                     input_driver_ai_gamepad_press(5);
                  else if (memcmp(key, "left", 4) == 0)
                     input_driver_ai_gamepad_press(6);
#endif
                  break;
               case 5:
#ifdef HAVE_ACCESSIBILITY
                  if (memcmp(key, "start", 5) == 0)
                     input_driver_ai_gamepad_press(3);
                  else if (memcmp(key, "right", 5) == 0)
                     input_driver_ai_gamepad_press(7);
                  else
#endif
                  if (memcmp(key, "pause", 5) == 0)
                     command_event(CMD_EVENT_PAUSE, NULL);
                  break;
               case 6:
#ifdef HAVE_ACCESSIBILITY
                  if (memcmp(key, "select", 6) == 0)
                     input_driver_ai_gamepad_press(2);
#endif
                  break;
               case 7:
                  if (memcmp(key, "unpause", 7) == 0)
                     command_event(CMD_EVENT_UNPAUSE, NULL);
                  break;
            }

            start = i+1;
         }
      }
   }

#ifdef HAVE_ACCESSIBILITY
   if (   response->text
         && is_accessibility_enabled(
            accessibility_enable, access_st->enabled))
      accessibility_speak_priority(
            accessibility_enable,
            accessibility_narrator_speech_speed,
            response->text, 10);
#endif

finish:
   if (raw_image_data_alpha)
       free(raw_image_data_alpha);
   if (owned_output)
      free(owned_output);

   /* Handle auto-translate */
   if (response->auto_translate)
   {
      bool was_paused = (runloop_flags & RUNLOOP_FLAG_PAUSED) ? true : false;
      if (access_st->ai_service_auto != 0 && !ai_service_pause)
         ai_service_call_auto_translate_task(access_st, ai_service_mode,
               &was_paused);
   }
}

static const char *ai_service_get_str(enum translation_lang id)
{
   switch (id)
   {
      case TRANSLATION_LANG_EN:
         return "en";
      case TRANSLATION_LANG_ES:
         return "es";
      case TRANSLATION_LANG_FR:
         return "fr";
      case TRANSLATION_LANG_IT:
         return "it";
      case TRANSLATION_LANG_DE:
         return "de";
      case TRANSLATION_LANG_JP:
         return "ja";
      case TRANSLATION_LANG_NL:
         return "nl";
      case TRANSLATION_LANG_CS:
         return "cs";
      case TRANSLATION_LANG_DA:
         return "da";
      case TRANSLATION_LANG_SV:
         return "sv";
      case TRANSLATION_LANG_HR:
         return "hr";
      case TRANSLATION_LANG_KO:
         return "ko";
      case TRANSLATION_LANG_ZH_CN:
         return "zh-CN";
      case TRANSLATION_LANG_ZH_TW:
         return "zh-TW";
      case TRANSLATION_LANG_CA:
         return "ca";
      case TRANSLATION_LANG_BE:
         return "be";
      case TRANSLATION_LANG_BG:
         return "bg";
      case TRANSLATION_LANG_BN:
         return "bn";
      case TRANSLATION_LANG_EU:
         return "eu";
      case TRANSLATION_LANG_AZ:
         return "az";
      case TRANSLATION_LANG_AR:
         return "ar";
      case TRANSLATION_LANG_AST:
         return "ast";
      case TRANSLATION_LANG_SQ:
         return "sq";
      case TRANSLATION_LANG_AF:
         return "af";
      case TRANSLATION_LANG_EO:
         return "eo";
      case TRANSLATION_LANG_ET:
         return "et";
      case TRANSLATION_LANG_TL:
         return "tl";
      case TRANSLATION_LANG_FI:
         return "fi";
      case TRANSLATION_LANG_GL:
         return "gl";
      case TRANSLATION_LANG_KA:
         return "ka";
      case TRANSLATION_LANG_EL:
         return "el";
      case TRANSLATION_LANG_GU:
         return "gu";
      case TRANSLATION_LANG_HT:
         return "ht";
      case TRANSLATION_LANG_HE:
         return "he";
      case TRANSLATION_LANG_HI:
         return "hi";
      case TRANSLATION_LANG_HU:
         return "hu";
      case TRANSLATION_LANG_IS:
         return "is";
      case TRANSLATION_LANG_ID:
         return "id";
      case TRANSLATION_LANG_GA:
         return "ga";
      case TRANSLATION_LANG_KN:
         return "kn";
      case TRANSLATION_LANG_LA:
         return "la";
      case TRANSLATION_LANG_LV:
         return "lv";
      case TRANSLATION_LANG_LT:
         return "lt";
      case TRANSLATION_LANG_MK:
         return "mk";
      case TRANSLATION_LANG_MS:
         return "ms";
      case TRANSLATION_LANG_MT:
         return "mt";
      case TRANSLATION_LANG_NO:
         return "no";
      case TRANSLATION_LANG_FA:
         return "fa";
      case TRANSLATION_LANG_PL:
         return "pl";
      case TRANSLATION_LANG_PT:
         return "pt";
      case TRANSLATION_LANG_RO:
         return "ro";
      case TRANSLATION_LANG_RU:
         return "ru";
      case TRANSLATION_LANG_SR:
         return "sr";
      case TRANSLATION_LANG_SK:
         return "sk";
      case TRANSLATION_LANG_SL:
         return "sl";
      case TRANSLATION_LANG_SW:
         return "sw";
      case TRANSLATION_LANG_TA:
         return "ta";
      case TRANSLATION_LANG_TE:
         return "te";
      case TRANSLATION_LANG_TH:
         return "th";
      case TRANSLATION_LANG_TR:
         return "tr";
      case TRANSLATION_LANG_UK:
         return "uk";
      case TRANSLATION_LANG_UR:
         return "ur";
      case TRANSLATION_LANG_VI:
         return "vi";
      case TRANSLATION_LANG_CY:
         return "cy";
      case TRANSLATION_LANG_YI:
         return "yi";
      case TRANSLATION_LANG_DONT_CARE:
      case TRANSLATION_LANG_LAST:
         break;
   }

   return "";
}

/* A caller of run_translation_service_notify(), told after the usual
 * handling. */
typedef struct
{
   retro_task_callback_t cb;
   void *user_data;
} translation_notify_t;

static void translation_notify(void *userdata, const char *text,
      const char *error)
{
   translation_notify_t *n = (translation_notify_t*)userdata;
   n->cb(NULL, (void*)text, n->user_data, error);
   free(n);
}

static void handle_translation_response_notify(
      translation_response_t *response, void *userdata)
{
   handle_translation_response(response, NULL);
   translation_notify(userdata, response->text, response->error);
}

/* Read-side callback used by run_translation_service for the SW
 * core path: convert the cached frame's pixels to BGR24 in-place
 * into a pre-allocated heap buffer.  The callback runs inside
 * video_driver_cached_frame_read's lifetime envelope so the
 * source pointer is guaranteed valid for the duration. */
struct translation_sw_ctx
{
   struct scaler_ctx *scaler;
   uint8_t           *dst;
   unsigned           dims;
   bool               xrgb2101010;  /* which the scaler has no way from */
   bool               success;
};

static void translation_sw_convert_cb(void *userdata,
      const void *data,
      unsigned dims, size_t pitch)
{
   unsigned width = VIDEO_SCALE_W(dims);
   unsigned height = VIDEO_SCALE_H(dims);
   struct translation_sw_ctx *ctx = (struct translation_sw_ctx*)userdata;
   if (!data || !ctx || !ctx->dst)
      return;
   /* The destination was allocated for the earlier snapshot. */
   if (dims != ctx->dims)
      return;
   if (ctx->xrgb2101010)
   {
      unsigned x, y;
      uint8_t *dst = ctx->dst;
      for (y = height; y-- > 0; )
      {
         const uint32_t *src = (const uint32_t*)((const uint8_t*)data
               + y * pitch);
         for (x = 0; x < width; x++, dst += 3)
         {
            dst[0] = (uint8_t)(src[x] >> 2);
            dst[1] = (uint8_t)(src[x] >> 12);
            dst[2] = (uint8_t)(src[x] >> 22);
         }
      }
      ctx->success = true;
      return;
   }
   ctx->success = video_frame_convert_to_bgr24(
         ctx->scaler,
         ctx->dst,
         (const uint8_t*)data + ((int)height - 1) * pitch,
         width, height,
         (int)-pitch,
         width, height,
         width * 3);
}

/* The readback allocation fits the larger of the input and output.
 * Reduce first so even a mixed resize needs no intermediate frame.
 * Point sampling is separable, so the two axes keep their original
 * centre samples regardless of the order in which we resize them. */
#if defined(__GNUC__) && !defined(__clang__)
/* Inlining at the allocation site can turn each fixed-size pixel
 * store into a call to __memcpy_chk on fortified GCC builds. */
__attribute__((noinline))
#endif
static bool translation_resize_viewport(struct scaler_ctx *scaler,
      uint8_t *pixels, unsigned src_dims, unsigned dst_dims)
{
   unsigned iw = VIDEO_SCALE_W(src_dims), ih = VIDEO_SCALE_H(src_dims);
   unsigned ow = VIDEO_SCALE_W(dst_dims), oh = VIDEO_SCALE_H(dst_dims);
   unsigned w = iw < ow ? iw : ow, h = ih < oh ? ih : oh;
   uint64_t dx, dy, x0, y0;
   unsigned y, last = h;
   if (!w || !h)
      return false;
   if (w != iw || h != ih)
   {
      scaler->in_fmt = SCALER_FMT_BGR24;
      if (!video_frame_convert_to_bgr24(scaler, pixels, pixels,
               iw, ih, iw * 3, w, h, w * 3))
         return false;
   }
   if (w == ow && h == oh)
      return true;

   /* During expansion each source pixel is at or before its target.
    * Walk backwards and load the complete triplet before overwriting. */
   dx = ((uint64_t)w << 16) / ow;
   dy = ((uint64_t)h << 16) / oh;
   x0 = ((uint64_t)w << 15) / ow;
   y0 = ((uint64_t)h << 15) / oh;
   for (y = oh; y-- > 0; )
   {
      unsigned sy = (unsigned)((y0 + y * dy) >> 16);
      uint8_t *dst = pixels + (size_t)y * ow * 3;
      const uint8_t *src = pixels + (size_t)sy * w * 3;
      if (sy == last)
         memmove(dst, dst + ow * 3, ow * 3);
      else if (w == ow)
      {
         if (dst != src)
            memmove(dst, src, ow * 3);
      }
      else
      {
         unsigned x;
         uint64_t pos = x0 + (ow - 1) * dx;
         dst += ow * 3;
         for (x = ow; x-- > 0; pos -= dx)
         {
            const uint8_t *sample = src + (pos >> 16) * 3;
            uint16_t bg;
            uint8_t r = sample[2];
            memcpy(&bg, sample, sizeof(bg));
            dst -= 3;
            memcpy(dst, &bg, sizeof(bg));
            dst[2] = r;
         }
      }
      last = sy;
   }
   return true;
}

bool run_translation_service(settings_t *settings, bool paused)
{
   return run_translation_service_notify(settings, paused, NULL, NULL);
}

bool run_translation_service_notify(settings_t *settings, bool paused,
      retro_task_callback_t cb, void *user_data)
{
   translation_notify_t *notify      = NULL;
   struct video_viewport vp;
   size_t pitch;
   unsigned dims                     = 0;
   uint8_t *bit24_image              = NULL;
   struct scaler_ctx scaler_storage  = {0};
   struct scaler_ctx *scaler         = &scaler_storage;
   bool success                      = false;
   video_driver_state_t *video_st    = video_state_get_ptr();
#ifdef HAVE_GFX_WIDGETS
   access_state_t *access_st         = access_state_get_ptr();
   /* For the case when ai service pause is disabled. */
   if (     (gfx_widgets_ai_service_overlay_get_state() != 0)
         && (access_st->ai_service_auto == 1))
   {
      gfx_widgets_ai_service_overlay_unload();
      goto finish;
   }
#endif

   {
      bool has_cpu_pixels = false;
      if (!video_driver_cached_frame_info(&dims, &pitch,
               &has_cpu_pixels))
         goto finish;

      if (!has_cpu_pixels
            || video_st->pix_fmt == RETRO_PIXEL_FORMAT_HDR10_2101010
            || video_st->pix_fmt == RETRO_PIXEL_FORMAT_SCRGB_RGBA16F)
      {
         size_t area;
         /* HW render core, or a frame whose memory the driver lent the
          * core and has taken back.  Fall back to
          * read_viewport for OCR -- not ideal (the viewport may
          * have shaders applied that degrade OCR quality), but
          * better than nothing.
          *
          * In both cases there are no CPU-side pixels to read
          * directly. */
         vp.pos                         = VIDEO_POS_PACK(0, 0);
         vp.dims                        = 0;
         vp.full_dims                   = 0;

         video_driver_get_viewport_info(&vp);

         area = VIDEO_SCALE_AREA(vp.dims);
         if (!area || !VIDEO_SCALE_W(dims) || !VIDEO_SCALE_H(dims))
            goto finish;
         if (area < VIDEO_SCALE_AREA(dims))
            area = VIDEO_SCALE_AREA(dims);
         if (area > SIZE_MAX / 3
               || !(bit24_image = (uint8_t*)malloc(area * 3)))
            goto finish;

         if (!(      video_st->current_video->read_viewport
                  && video_st->current_video->read_viewport(
                     video_st->data, bit24_image, false)))
         {
            RARCH_LOG("[Translation] Could not read viewport for translation service.\n");
            goto finish;
         }

         if (vp.dims != dims && !translation_resize_viewport(
                  scaler, bit24_image, vp.dims, dims))
            goto finish;
      }
      else
      {
         /* SW core path: convert the cached frame to BGR24 inside
          * the cached_frame_read callback.  The conversion fully
          * consumes the cached frame's pointer before the call
          * returns, so the heap-owned bit24_image is the only
          * thing that escapes the read API's lifetime envelope.
          *
          * Pre-stage everything the conversion needs (scaler
          * settings, output buffer) before invoking the read --
          * the callback should be as short as possible to keep
          * the lifetime lock (once enforced in the final commit)
          * held briefly. */
         const enum retro_pixel_format
            video_driver_pix_fmt           = video_st->pix_fmt;

         if (VIDEO_SCALE_AREA(dims) > SIZE_MAX / 3
               || !(bit24_image = (uint8_t*)malloc(VIDEO_SCALE_AREA(dims) * 3)))
            goto finish;

         if (video_driver_pix_fmt == RETRO_PIXEL_FORMAT_XRGB8888)
            scaler->in_fmt = SCALER_FMT_ARGB8888;
         else if (video_driver_pix_fmt == RETRO_PIXEL_FORMAT_0RGB1555)
            scaler->in_fmt = SCALER_FMT_0RGB1555;
         else
            scaler->in_fmt = SCALER_FMT_RGB565;

         {
            struct translation_sw_ctx ctx;
            ctx.scaler = scaler;
            ctx.dst    = bit24_image;
            ctx.dims   = dims;
            ctx.xrgb2101010 = video_driver_pix_fmt
                  == RETRO_PIXEL_FORMAT_XRGB2101010;
            ctx.success = false;
            video_driver_cached_frame_read(&ctx,
                  translation_sw_convert_cb);
            if (!ctx.success)
               goto finish;
         }
      }
   }
   scaler_ctx_gen_reset(scaler);
   scaler = NULL;

   if (!bit24_image)
      goto finish;

   /* Dispatch to the appropriate backend */
   {
      translation_driver_t *driver = translation_driver_find(
            settings->arrays.ai_service_backend);
      if (!driver || (driver->init && !driver->init()))
         driver = &http_translation_driver; /* fallback */

      if (driver->translate)
      {
         unsigned ai_service_source_lang = settings->uints.ai_service_source_lang;
         unsigned ai_service_target_lang = settings->uints.ai_service_target_lang;
         unsigned ai_service_mode        = settings->uints.ai_service_mode;
         const char *source_lang         = NULL;
         const char *target_lang         = NULL;

         if (ai_service_source_lang != TRANSLATION_LANG_DONT_CARE)
            source_lang = ai_service_get_str(
                  (enum translation_lang)ai_service_source_lang);

         if (ai_service_target_lang != TRANSLATION_LANG_DONT_CARE)
            target_lang = ai_service_get_str(
                  (enum translation_lang)ai_service_target_lang);

         if (cb)
         {
            if (!(notify = (translation_notify_t*)malloc(sizeof(*notify))))
               goto finish;
            notify->cb        = cb;
            notify->user_data = user_data;
         }
         if (!(success = driver->translate(
               bit24_image, dims,
               source_lang, target_lang,
               ai_service_mode,
               paused,
               notify ? handle_translation_response_notify
                      : handle_translation_response, notify)))
            free(notify);
      }
   }

finish:
   if (scaler)
      scaler_ctx_gen_reset(scaler);
   if (bit24_image)
      free(bit24_image);
   return success;
}

/* ============================================================
 * HTTP TRANSLATION DRIVER
 * ============================================================
 * Handles server-based translation via HTTP POST with JSON.
 */

/* Context passed through HTTP task for callback */
typedef struct
{
   translation_response_cb_t callback;
   void *userdata;
} http_translate_ctx_t;

static void handle_translation_cb(
      retro_task_t *task, void *task_data,
      void *user_data, const char *error)
{
   http_transfer_data_t *data     = (http_transfer_data_t*)task_data;
   http_translate_ctx_t *ctx      = (http_translate_ctx_t*)user_data;
   rjson_t *json                  = NULL;
   int json_current_key           = 0;
   translation_response_t response;
   const char *err_str            = NULL;
   access_state_t *access_st      = access_state_get_ptr();

   /* Initialize response */
   memset(&response, 0, sizeof(response));

#ifdef DEBUG
   if (access_st->ai_service_auto != 2)
      RARCH_LOG("[Translation] HTTP: Response received\n");
#endif

   if (!data || error || !data->data)
   {
      if (error)
         RARCH_ERR("[Translation] HTTP error: %s\n", error);
      err_str = error ? error : "The AI service did not answer.";
      goto failed;
   }

   if (!(json = rjson_open_lent(data->data, data->len)))
   {
      err_str = "Invalid JSON body.";
      goto failed;
   }

   /* Parse JSON body for the image and sound data */
   for (;;)
   {
      static const char *keys[] = {
         "image", "sound", "text", "error", "auto", "press"
      };
      char *str                 = NULL;
      size_t str_len            = 0;
      enum rjson_type json_type = rjson_next(json);

      if (json_type == RJSON_DONE || json_type == RJSON_ERROR)
         break;
      if (json_type != RJSON_STRING)
         continue;
      if (rjson_get_context_type(json) != RJSON_OBJECT)
         continue;
      /* HTTP retains the writable body through the callback. Keep each
       * value in its own consumed token, including escaped strings. */
      if (!(str = rjson_get_lent_string(json, &str_len)))
      {
         err_str = "Invalid JSON body.";
         goto failed;
      }

      if ((rjson_get_context_count(json) & 1) == 1)
      {
         int i;
         json_current_key = -1;
         for (i = 0; i < (int)ARRAY_SIZE(keys); i++)
         {
            if (string_is_equal(str, keys[i]))
            {
               json_current_key = i;
               break;
            }
         }
      }
      else
      {
         switch (json_current_key)
         {
            case 0: /* image - base64 encoded */
               response.image_capacity = str_len;
               response.image_size = unbase64_inplace(str, str_len);
               response.image_data = response.image_size ? str : NULL;
               break;
            case 1: /* sound - base64 encoded */
               response.sound_size = unbase64_inplace(str, str_len);
               response.sound_data = response.sound_size ? str : NULL;
               break;
            case 2: /* text */
               response.text = str;
               break;
            case 3: /* error */
               response.error = str;
               break;
            case 4: /* auto */
               response.auto_translate = string_is_equal(str, "auto");
               break;
            case 5: /* press */
               response.key_presses = str;
               break;
         }
         json_current_key = -1;
      }
   }

   /* Validate we have something to process */
   if (   !response.image_data
       && !response.sound_data
       && !response.text
       && !response.key_presses
       && !response.error
       && access_st->ai_service_auto != 2)
   {
      RARCH_ERR("[Translation] Invalid JSON body.\n");
      err_str = "Invalid JSON body.";
      goto failed;
   }

   /* Hand off to caller's response handler */
   if (ctx && ctx->callback)
      ctx->callback(&response, ctx->userdata);
   goto finish;

failed:
   /* Only a notified caller hears of a request that came to nothing;
    * the usual handling never did. */
   if (ctx && ctx->callback == handle_translation_response_notify)
      translation_notify(ctx->userdata, NULL, err_str);

finish:
   if (ctx)
      free(ctx);
   if (json)
      rjson_free(json);
}

/* ============================================================
 * HTTP TRANSLATION BACKEND
 * ============================================================
 * Sends frame data to a remote translation service via HTTP POST.
 */

/* Appends "<sep><key><value>" to the URL at @_len and returns its
 * new length: whatever does not fit is cut at the buffer's end, and
 * nothing is written past it however long the URL already is. A
 * '\0' @sep appends no separator; a NULL @value appends @key alone. */
static size_t translation_url_append(char *s, size_t size, size_t _len,
      char sep, const char *key, const char *value)
{
   if (_len + 2 > size)
      return _len;
   if (sep)
   {
      s[_len++] = sep;
      s[_len]   = '\0';
   }
   if ((_len += strlcpy(s + _len, key, size - _len)) >= size)
      return size - 1;
   if (value && (_len += strlcpy(s + _len, value, size - _len)) >= size)
      return size - 1;
   return _len;
}

static const char translation_prefix[] = "{ \"image\": \"";

/* Consume the prefixed PNG allocation on both success and failure. */
static char *translation_request_body(uint8_t *storage, size_t capacity,
      uint64_t bytes,
      const char *system_id, const char *label, bool paused, uint16_t held,
      size_t *body_len)
{
   const size_t prefix_len = sizeof(translation_prefix) - 1;
   static const char label_key[] = ", \"label\": ";
   static const char state[] = ", \"state\": { \"paused\": 0"
      ", \"b\": 0, \"y\": 0, \"select\": 0, \"start\": 0"
      ", \"up\": 0, \"down\": 0, \"left\": 0, \"right\": 0"
      ", \"a\": 0, \"x\": 0, \"l\": 0, \"r\": 0"
      ", \"l2\": 0, \"r2\": 0, \"l3\": 0, \"r3\": 0 } }";
   const char *parts[2];
   size_t encoded, total, raw[2], escaped[2];
   unsigned i;
   unsigned flags = ((unsigned)held << 1) | (paused ? 1u : 0u);
   char *body = (char*)storage, *p;

   if (!storage || capacity < prefix_len || bytes > capacity - prefix_len
         || !bytes || bytes > INT_MAX / 4 * 3)
      goto error;
   encoded = (bytes + 2) / 3 * 4;
   total = prefix_len + encoded + sizeof(state);
   if (system_id && label)
   {
      if (total >= INT_MAX - sizeof(label_key) - 3)
         goto error;
      parts[0] = system_id;
      parts[1] = label;
      total += sizeof(label_key) - 1 + 4; /* quotes and "__" */
      for (i = 0; i < 2; i++)
      {
         raw[i] = strlen(parts[i]);
         escaped[i] = rjson_escape_string_into(NULL, INT_MAX - total - 1,
               parts[i], raw[i]);
         if (escaped[i] == (size_t)-1)
            goto error;
         total += escaped[i];
      }
   }
   if (total >= INT_MAX)
      goto error;
   if (capacity >= total + 1)
   {
      /* Trim spare capacity before queuing the asynchronous upload.
       * Keep the original allocation if the optional shrink fails. */
      if (capacity - (total + 1) >= 64)
      {
         char *trimmed = (char*)realloc(body, total + 1);
         if (trimmed)
            body = trimmed;
      }
      p = body + prefix_len;
      if (base64_inplace((unsigned char*)p, (size_t)bytes, encoded + 1)
            != encoded)
         goto error;
   }
   else
   {
      /* A growing realloc could copy the entire PNG. Encode directly
       * into the new allocation instead. */
      char *expanded = (char*)malloc(total + 1);
      if (!expanded)
         goto error;
      p = expanded + prefix_len;
      if (base64_into(p, encoded + 1, body + prefix_len, (size_t)bytes)
            != encoded)
      {
         free(expanded);
         goto error;
      }
      free(body);
      body = expanded;
   }
   memcpy(body, translation_prefix, prefix_len);
   p += encoded;
   *p++ = '"';
   if (system_id && label)
   {
      memcpy(p, label_key, sizeof(label_key) - 1);
      p += sizeof(label_key) - 1;
      *p++ = '"';
      for (i = 0; i < 2; i++)
      {
         if (i)
         {
            *p++ = '_';
            *p++ = '_';
         }
         if (escaped[i] == raw[i])
            memcpy(p, parts[i], raw[i]);
         else if (rjson_escape_string_into(p, escaped[i], parts[i], raw[i])
               != escaped[i])
            goto error;
         p += escaped[i];
      }
      *p++ = '"';
   }
   memcpy(p, state, sizeof(state));
   /* Only the values contain zeroes, in pause then RetroPad order. */
   while (flags && *p)
   {
      if (*p == '0')
      {
         *p = (char)('0' + (flags & 1));
         flags >>= 1;
      }
      p++;
   }
   *body_len = total;
   return body;

error:
   free(body);
   return NULL;
}

static bool http_translate(
      const uint8_t *bit24_image,
      unsigned dims,
      const char *source_lang,
      const char *target_lang,
      unsigned mode,
      bool paused,
      translation_response_cb_t callback,
      void *userdata)
{
   uint8_t *storage                  = NULL;
   size_t capacity                   = 0;
   uint64_t buffer_bytes             = 0;
   core_info_t *core_info            = NULL;
   const char *sys_id                = NULL;
   const char *lbl                   = NULL;
   uint16_t held                     = 0;
   size_t body_len                   = 0;
   char *json_buffer                 = NULL;
   http_translate_ctx_t *ctx         = NULL;
   bool success                      = false;
   settings_t *settings              = config_get_ptr();
#ifdef HAVE_GFX_WIDGETS
   video_driver_state_t *video_st    = video_state_get_ptr();
#endif
#ifdef DEBUG
   access_state_t *access_st         = access_state_get_ptr();
#endif

#ifdef HAVE_RPNG
   /* Flip by stride and leave room for the JSON image key. */
   {
      int pitch = VIDEO_SCALE_W(dims) * 3;
      storage = rpng_save_image_bgr24_prefixed(
            bit24_image + (size_t)pitch * (VIDEO_SCALE_H(dims) - 1),
            VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims), -pitch,
            sizeof(translation_prefix) - 1, &buffer_bytes, &capacity);
   }
#endif
   if (!storage)
      return false;
   /* Borrow both strings only while building the owned HTTP body. */
   core_info_get_current_core(&core_info);

   if (core_info)
   {
      const struct playlist_entry *entry  = NULL;
      playlist_t *current_playlist        = playlist_get_cached();

      sys_id = core_info->system_id ? core_info->system_id : "core";
      if (current_playlist)
      {
         playlist_get_index_by_path(
            current_playlist, path_get(RARCH_PATH_CONTENT), &entry);

         if (entry && entry->label && *entry->label)
            lbl = entry->label;
      }

      if (!lbl)
         lbl = path_basename(path_get(RARCH_PATH_BASENAME));
   }
#ifdef HAVE_ACCESSIBILITY
   held = input_driver_ai_gamepad_held();
#endif
   json_buffer = translation_request_body(storage, capacity, buffer_bytes,
         sys_id, lbl, paused, held, &body_len);
   if (json_buffer)
   {
#ifdef DEBUG
      if (access_st->ai_service_auto != 2)
         RARCH_LOG("[Translation] Request size: %d\n", (int)body_len);
#endif

      {
         char new_ai_service_url[PATH_MAX_LENGTH];
         char separator                  = '?';
         const char *ai_service_url      = settings->arrays.ai_service_url;
         size_t _len                     = strlcpy(new_ai_service_url,
               ai_service_url, sizeof(new_ai_service_url));

         /* strlcpy() returns the URL's own length; a URL filling the
          * buffer is cut there and gets no query appended */
         if (_len >= sizeof(new_ai_service_url))
            _len = sizeof(new_ai_service_url) - 1;

         /* if query already exists in url, then use &'s instead */
         if (strrchr(new_ai_service_url, '?'))
            separator = '&';

         /* source lang */
         if (source_lang && *source_lang)
         {
            _len = translation_url_append(new_ai_service_url,
                  sizeof(new_ai_service_url), _len, separator,
                  "source_lang=", source_lang);
            separator = '&';
         }

         /* target lang */
         if (target_lang && *target_lang)
         {
            _len = translation_url_append(new_ai_service_url,
                  sizeof(new_ai_service_url), _len, separator,
                  "target_lang=", target_lang);
            separator = '&';
         }

         /* mode */
         {
            /*"image" is included for backwards compatibility with
             * vgtranslate < 1.04 */
            const char *output = NULL;
            switch (mode)
            {
               case 2:
                  output = "text";
                  break;
               case 1:
                  output = "sound,wav";
                  break;
               case 3:
                  /* As it always was: "sound,wav" then "image,png"
                   * with no comma between them */
                  output = "sound,wavimage,png";
                  break;
               case 0:
                  output = "image,png";
                  break;
               default:
                  break;
            }

            _len = translation_url_append(new_ai_service_url,
                  sizeof(new_ai_service_url), _len, separator,
                  "output=", output);
#ifdef HAVE_GFX_WIDGETS
            if (     (mode == 0 || mode == 3)
                  && video_st->poke
                  && video_st->poke->load_texture
                  && video_st->poke->unload_texture)
               _len = translation_url_append(new_ai_service_url,
                     sizeof(new_ai_service_url), _len, '\0',
                     ",png-a", NULL);
#endif
         }
#ifdef DEBUG
         if (access_st->ai_service_auto != 2)
            RARCH_LOG("[Translation] SENDING... %s\n", new_ai_service_url);
#endif
         /* Allocate context to pass callback through task system */
         ctx = (http_translate_ctx_t*)malloc(sizeof(*ctx));
         if (ctx)
         {
            ctx->callback = callback;
            ctx->userdata = userdata;
            success = task_push_http_post_transfer_owned(new_ai_service_url,
                  json_buffer, body_len, true, handle_translation_cb, ctx) != NULL;
            json_buffer = NULL;
            if (!success)
               free(ctx);
         }
      }
   }

   free(json_buffer);
   return success;
}

/* ============================================================
 * APPLE TRANSLATION DRIVER (Vision OCR)
 * ============================================================
 * On-device OCR using Apple's Vision framework.
 * Available on macOS 10.15+ and iOS 13+.
 */

#ifdef HAVE_TRANSLATE_APPLE

/* Log function callable from Swift */
void apple_translate_log(const char *message)
{
   RARCH_LOG("%s\n", message);
}

/* Context for async Apple translation callback */
static struct
{
   translation_response_cb_t callback;
   void *userdata;
} apple_translate_ctx;

/* Callback for async Apple translation */
static void handle_apple_translation_cb(
      char *text,
      void *image_data,
      size_t image_size,
      void *sound_data,
      size_t sound_size,
      const char *error,
      void *userdata)
{
   if (text || image_data || sound_data)
   {
      translation_response_t response;
      memset(&response, 0, sizeof(response));
      response.text          = text;
      response.image_data    = image_data;
      response.image_size    = image_size;
      response.sound_data    = sound_data;
      response.sound_size    = sound_size;
      response.auto_translate = true;
      if (apple_translate_ctx.callback)
         apple_translate_ctx.callback(&response, apple_translate_ctx.userdata);
      if (text)
         apple_translate_free_string(text);
      if (image_data)
         apple_translate_free_data(image_data);
      if (sound_data)
         apple_translate_free_data(sound_data);
   }
   else
   {
      RARCH_ERR("[Translation] Apple translation failed: %s\n",
            error ? error : "unknown error");
      /* as for the HTTP backend: only a notified caller hears of it */
      if (apple_translate_ctx.callback == handle_translation_response_notify)
         translation_notify(apple_translate_ctx.userdata, NULL,
               error ? error : "Apple translation failed.");
   }
}

static bool apple_translate(
      const uint8_t *bgr24_data,
      unsigned dims,
      const char *source_lang,
      const char *target_lang,
      unsigned mode,
      bool paused,
      translation_response_cb_t callback,
      void *userdata)
{
   (void)paused;

   apple_translate_ctx.callback = callback;
   apple_translate_ctx.userdata = userdata;

   /* Async: callback will be invoked on main thread when done */
   apple_translate_image(
         bgr24_data, VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims),
         VIDEO_SCALE_W(dims) * 3,
         source_lang, target_lang,
         mode,
         handle_apple_translation_cb, NULL);

   return true;
}

static translation_driver_t apple_translation_driver = {
   "apple",
   apple_translate_init,
   NULL,
   apple_translate
};

#endif /* HAVE_TRANSLATE_APPLE */
