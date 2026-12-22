#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include "../../frontend/clipboard.h"

#include <boolean.h>
#include <lists/dir_list.h>
#include <array/array_storage.h>
#include <retro_miscellaneous.h>
#include <file/file_path.h>
#include <compat/strl.h>
#include <retro_environment.h>

#include <streams/file_stream.h>

#if defined(HAVE_RPNG) || defined(HAVE_RJPEG) || defined(HAVE_RTGA) || defined(HAVE_RBMP) || defined(HAVE_RWEBP) || defined(HAVE_RDDS) || defined(HAVE_RGIF)
#define PREFER_NON_STB_IMAGE
#endif

#if defined(HAVE_STB_IMAGE) && !defined(PREFER_NON_STB_IMAGE)
#define STB_IMAGE_IMPLEMENTATION
/* Keep the decoder private to this file: as a shared object the core
 * would otherwise export every stbi_* symbol and bind its own calls to
 * whichever copy the host process already carries. */
#define STB_IMAGE_STATIC

#if 0
#define STBI_NO_PSD
#define STBI_NO_GIF
#define STBI_NO_HDR
#define STBI_NO_PIC
#define STBI_NO_PNM
#endif
#define STBI_SUPPORT_ZLIB
#include "stb_image.h"
#else
#include <formats/image.h>
#ifdef IMAGE_LOADER_HAS_WINDOW
#include <formats/data_transfer.h>
#include <streams/data_transfer_file.h>
#endif
#include <streams/image_texture_file.h>
#endif

#include <libretro.h>
#include <formats/rpdf.h>
#include <compat/posix_string.h>

static rpdf_t *document;
static unsigned document_page;

#ifdef RARCH_INTERNAL
#include "internal_cores.h"
#include "../../gfx/video_driver.h"
#include "../../gfx/gfx_surface.h"
#include "../../gfx/gfx_thumbnail.h"
#define IMAGE_CORE_PREFIX(s) libretro_imageviewer_##s
#else
#define IMAGE_CORE_PREFIX(s) s
#endif

static retro_log_printf_t IMAGE_CORE_PREFIX(log_cb);
static retro_video_refresh_t IMAGE_CORE_PREFIX(video_cb);
static retro_input_poll_t IMAGE_CORE_PREFIX(input_poll_cb);
static retro_input_state_t IMAGE_CORE_PREFIX(input_state_cb);
static retro_audio_sample_batch_t IMAGE_CORE_PREFIX(audio_batch_cb);
static retro_environment_t IMAGE_CORE_PREFIX(environ_cb);

static bool      process_new_image;
static uint32_t* image_buffer;
#ifndef STB_IMAGE_IMPLEMENTATION
static struct texture_image image_texture;
#endif
static int       image_width;
static int       image_height;
static bool      image_uploaded;
static bool      can_dupe;
static bool      slideshow_enable;
/* All siblings share the directory. Store each basename once and sort
 * offsets so moving or growing the name buffer cannot invalidate them. */
static char *image_names;
static uint32_t *image_offsets;
static struct retro_array_size names_size;
static struct retro_array_size offsets_size;
static char *image_path;
static size_t image_prefix_len;
static int image_index;

static bool imageviewer_add_name(void *ctx, const char *name, int type)
{
   size_t len = strlen(name) + 1;
   size_t offset = names_size.count;
   size_t *longest = (size_t *)ctx;
   (void)type;
   if (len > PATH_MAX_LENGTH - image_prefix_len)
      return true;
   /* Keep offset and buffer growth representable on 32-bit hosts. */
   if (len > UINT32_MAX - offset || offsets_size.count >= INT_MAX ||
         !RETRO_ARRAY_RESERVE(uint32_t, image_offsets, offsets_size,
            offsets_size.count + 1) ||
         !RETRO_ARRAY_RESERVE(char, image_names, names_size, offset + len))
      return false;
   if (len > *longest)
      *longest = len;
   names_size.count += len;
   memcpy(image_names + offset, name, len);
   image_offsets[offsets_size.count++] = (uint32_t)offset;
   return true;
}

static int imageviewer_compare_names(const void *a, const void *b)
{
   return dir_list_compare_paths(image_names + *(const uint32_t *)a,
         image_names + *(const uint32_t *)b, false);
}

static bool imageviewer_list_images(const char *dir, const char *extensions)
{
   dir_list_iter_t *iter;
   int result;
   size_t longest = 1;
   size_t dir_len = strlen(dir);
   bool add_slash = dir_len && dir[dir_len - 1] != '/' && dir[dir_len - 1] != '\\';
   image_prefix_len = dir_len + add_slash;
   if (image_prefix_len >= PATH_MAX_LENGTH)
      return false;
   iter = dir_list_iter_new_sink(dir, extensions, false, true, false,
         imageviewer_add_name, &longest);
   if (!iter)
      return false;
   result = dir_list_iter_step(iter, NULL, NULL);
   dir_list_iter_free(iter);
   if (result <= 0 || !(image_path = (char *)malloc(image_prefix_len + longest)))
      return false;
   memcpy(image_path, dir, dir_len);
   if (add_slash)
      image_path[dir_len] = '/';
   if (offsets_size.count > 1)
      qsort(image_offsets, offsets_size.count, sizeof(*image_offsets),
            imageviewer_compare_names);
   return true;
}

static const char *imageviewer_path_at(size_t index)
{
   /* The walk reserved room for the longest name, including its NUL. */
   const char *name = image_names + image_offsets[index];
   memcpy(image_path + image_prefix_len, name, strlen(name) + 1);
   return image_path;
}

#ifdef STB_IMAGE_IMPLEMENTATION
static const char* IMAGE_CORE_PREFIX(valid_extensions) =
#if HAVE_RPDF
   "pdf|"
#endif
   "jpg|jpeg|png|bmp|psd|tga|gif|hdr|pic|ppm|pgm";
#else

static const char image_formats[] = ""
#if HAVE_RPDF
"|pdf"
#endif

#ifdef HAVE_RJPEG
"|jpg|jpeg"
#endif

#ifdef HAVE_RPNG
"|png"
#endif

#ifdef HAVE_RBMP
"|bmp"
#endif

#ifdef HAVE_RTGA
"|tga"
#endif

#ifdef HAVE_RGIF
"|gif"
#endif

#ifdef HAVE_RWEBP
"|webp"
#endif

#ifdef HAVE_RDDS
"|dds"
#endif

;

/* to remove the first |, the alternative is 25 extra lines of ifdef/etc */
static const char* IMAGE_CORE_PREFIX(valid_extensions) = image_formats + (sizeof(image_formats) > 1);

#endif

void IMAGE_CORE_PREFIX(retro_get_system_info)(struct retro_system_info *info)
{
   info->library_name     = "Image Viewer";
   info->library_version  = "";
   info->need_fullpath    = true;
   info->block_extract    = false;
   info->valid_extensions = IMAGE_CORE_PREFIX(valid_extensions);
}

void IMAGE_CORE_PREFIX(retro_get_system_av_info)(struct retro_system_av_info *info)
{
   info->geometry.base_width   = image_width;
   info->geometry.base_height  = image_height;
   info->geometry.max_width    = image_width;
   info->geometry.max_height   = image_height;
   info->geometry.aspect_ratio = 0;
   info->timing.fps            = 60.0;
   info->timing.sample_rate    = 44100.0;
}

static void imageviewer_reset(void)
{
   image_buffer = NULL;
   image_width  = 0;
   image_height = 0;
}

void IMAGE_CORE_PREFIX(retro_init)(void)
{
   struct retro_log_callback log;

   if (IMAGE_CORE_PREFIX(environ_cb)(RETRO_ENVIRONMENT_GET_LOG_INTERFACE, &log))
      IMAGE_CORE_PREFIX(log_cb) = log.log;
   else
      IMAGE_CORE_PREFIX(log_cb) = NULL;

   imageviewer_reset();

}

static void imageviewer_free_image(void)
{
   if (document)
   {
      rpdf_close(document);
      document = NULL;
      free(image_buffer);
      image_buffer = NULL;
   }
#ifdef STB_IMAGE_IMPLEMENTATION
   if (image_buffer)
      free(image_buffer);
#else
   image_texture_free(&image_texture);
#endif
   image_buffer = NULL;
}

#ifndef STB_IMAGE_IMPLEMENTATION
/* The next image, read and decoded a frame's worth at a time while the
 * current one stays up: moving through a folder of photos used to
 * stop the frame for the whole read and decode of each.
 *
 * A frame's worth is counted in work, never in time - libretro paces
 * a core, not the host's clock: up to IV_READ_PER_FRAME bytes read,
 * and decoder steps until about IV_PX_PER_FRAME pixels have been
 * decoded (the rows the downscale sink is shown, plus IV_ITER_PX for
 * every step, which is all a decode that makes no rows - an image no
 * larger than the display - is charged).  A lossy WebP's pixel costs
 * about twice a JPEG's or a PNG's to make (a VP8 macroblock decode,
 * loop filter and upsample against an inverse DCT or an inflate and
 * unfilter), so its rows count double: the frame's share of work is
 * the same whatever the format. */
#define IV_READ_PER_FRAME (1u << 20)
#define IV_PX_PER_FRAME   ((int64_t)1 << 20)
#define IV_ITER_PX        ((int64_t)1 << 10)

typedef struct
{
#ifdef IMAGE_LOADER_HAS_WINDOW
   data_transfer_t *window;
#endif
   RFILE           *f;
   uint8_t         *buf;
   image_loader_t  *l;
   enum image_type_enum type;
   size_t           len;
   size_t           avail;
   unsigned         cap;
   bool             rgba;
   bool             started;
} imageviewer_pending_t;

static imageviewer_pending_t iv_pend;
static int64_t  iv_work;    /* the work clock: pixels decoded */
static int64_t  iv_steps;
static unsigned iv_row_w;
static unsigned iv_row_cost;   /* work a row's pixel is charged */

static int64_t imageviewer_work_now(void)
{
   return iv_work + (++iv_steps) * IV_ITER_PX;
}

/* image_texture_downscale_sink, with each row it is shown counted */
static void *iv_sink_begin(unsigned w, unsigned h, unsigned cap)
{
   iv_row_w = w;
   return image_texture_downscale_sink.begin(w, h, cap);
}

static void iv_sink_put(void *st, unsigned y, const uint8_t *px)
{
   image_texture_downscale_sink.put(st, y, px);
   iv_work += (int64_t)iv_row_w * iv_row_cost;
}

static bool iv_sink_finish(void *st, uint32_t **pixels, unsigned *w,
      unsigned *h)
{
   return image_texture_downscale_sink.finish(st, pixels, w, h);
}

static void iv_sink_release(void *st)
{
   image_texture_downscale_sink.release(st);
}

static const struct image_row_sink iv_sink = {
   iv_sink_begin, iv_sink_put, iv_sink_finish, iv_sink_release
};

static void imageviewer_pending_free(void)
{
   if (iv_pend.l)
      image_loader_free(iv_pend.l);
#ifdef IMAGE_LOADER_HAS_WINDOW
   if (iv_pend.window)
      data_transfer_free(iv_pend.window);
#endif
   if (iv_pend.f)
      filestream_close(iv_pend.f);
   free(iv_pend.buf);
   memset(&iv_pend, 0, sizeof(iv_pend));
}
#endif

void IMAGE_CORE_PREFIX(retro_deinit)(void)
{
#ifndef STB_IMAGE_IMPLEMENTATION
   imageviewer_pending_free();
#endif
   imageviewer_free_image();
   imageviewer_reset();
}

void IMAGE_CORE_PREFIX(retro_set_environment)(retro_environment_t cb)
{
   static const struct retro_variable vars[] = {
      { NULL, NULL },
   };
#ifndef RARCH_INTERNAL
   struct retro_vfs_interface_info vfs_iface_info = { 1, NULL };
#endif

   IMAGE_CORE_PREFIX(environ_cb) = cb;

   cb(RETRO_ENVIRONMENT_SET_VARIABLES, (void*)vars);

#ifndef RARCH_INTERNAL
   /* I don't trust filestream_vfs_init to work inside rarch */
   if (environ_cb(RETRO_ENVIRONMENT_GET_VFS_INTERFACE, &vfs_iface_info))
      filestream_vfs_init(&vfs_iface_info);
#endif
}

void IMAGE_CORE_PREFIX(retro_set_video_refresh)(retro_video_refresh_t cb)
{
   IMAGE_CORE_PREFIX(video_cb) = cb;
}

void IMAGE_CORE_PREFIX(retro_set_audio_sample_batch)(retro_audio_sample_batch_t cb)
{
   IMAGE_CORE_PREFIX(audio_batch_cb) = cb;
}

void IMAGE_CORE_PREFIX(retro_set_input_poll)(retro_input_poll_t cb)
{
   IMAGE_CORE_PREFIX(input_poll_cb) = cb;
}

void IMAGE_CORE_PREFIX(retro_set_input_state)(retro_input_state_t cb)
{
   IMAGE_CORE_PREFIX(input_state_cb) = cb;
}

void IMAGE_CORE_PREFIX(retro_set_audio_sample)(retro_audio_sample_t unused) { }
void IMAGE_CORE_PREFIX(retro_set_controller_port_device)(unsigned a, unsigned b) { }
void IMAGE_CORE_PREFIX(retro_reset)(void) { image_uploaded = false; }
size_t IMAGE_CORE_PREFIX(retro_serialize_size)(void) { return 0; }
bool IMAGE_CORE_PREFIX(retro_serialize)(void *data, size_t len) { return false; }
bool IMAGE_CORE_PREFIX(retro_unserialize)(const void *s, size_t len) { return false; }
void IMAGE_CORE_PREFIX(retro_cheat_reset)(void) { }
void IMAGE_CORE_PREFIX(retro_cheat_set)(unsigned a, bool b, const char * c) { }

#ifndef STB_IMAGE_IMPLEMENTATION
/* What this core asks of a decode, and the size it is decoded to */
static unsigned imageviewer_request(image_texture_request_t *req)
{
   unsigned cap = 0;
   /* This core hands the frontend XRGB8888 frames: never 10-bit, half
    * floats or a compressed payload, which it could not pass on (a DDS
    * file is decoded, not left compressed with no pixels) */
   req->rgba            = false;
   req->want_10bit      = false;
   req->want_fp16       = false;
   req->want_compressed = false;
   req->jpeg_thumbnail  = false;
#ifdef RARCH_INTERNAL
   {
      gfx_surface_requirements_t want;
      if (gfx_surface_query_requirements(0, &want))
         req->rgba = want.rgba;
   }
   /* No more of an image than the display can show: one larger is
    * decoded straight to the display's size where its decoder can (the
    * full-size image never made), and reduced the ordinary way where
    * not - a sinc reduction the GPU's bilinear minification, past 2:1,
    * cannot match, and a frame the size of the display, not of the
    * photo, to upload.  0 (no display size known) takes the image
    * whole. */
   cap = gfx_thumbnail_downscale_cap();
#endif
   return cap;
}

/* The image the core now shows */
static void imageviewer_take(struct texture_image *img, unsigned cap)
{
   if (cap)
      image_texture_scale(img, 0, cap);
   imageviewer_free_image();
   image_texture      = *img;
   image_buffer       = (uint32_t*)image_texture.pixels;
   image_width        = image_texture.width;
   image_height       = image_texture.height;
   if (image_buffer)
      process_new_image = true;
}

/* Begin the next image; it replaces the current one when decoded
 * (imageviewer_pump), which stays up until then.  A new request
 * abandons the one before. */
static bool imageviewer_begin(const char *path)
{
   image_texture_request_t req;
   int64_t size;

   imageviewer_pending_free();
   iv_pend.cap  = imageviewer_request(&req);
   iv_pend.rgba = req.rgba;
   iv_pend.type = image_texture_get_type(path);
#ifdef IMAGE_LOADER_HAS_WINDOW
   if (image_loader_window_supported(iv_pend.type)
         && data_transfer_reserve_supported()
         && (iv_pend.window = data_transfer_open_window(path, 0)))
   {
      iv_pend.l = image_loader_new(iv_pend.type, &req);
      if (!iv_pend.l)
      {
         imageviewer_pending_free();
         return false;
      }
#ifdef HAVE_RJPEG
      data_transfer_window_base(iv_pend.window, &iv_pend.len);
      if (iv_pend.len > 65536)
         image_loader_enable_jpeg_previews(iv_pend.l);
#endif
      iv_row_cost = 1;
      if (iv_pend.cap)
         image_loader_set_row_sink(iv_pend.l, iv_pend.cap, &iv_sink);
      return true;
   }
#endif
   if (!(iv_pend.f = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ,
               RETRO_VFS_FILE_ACCESS_HINT_NONE)))
      return false;
   size = filestream_get_size(iv_pend.f);
   if (     size <= 0 || (uint64_t)size > (uint64_t)((size_t)-1)
         || !(iv_pend.buf = (uint8_t*)malloc((size_t)size))
         || !(iv_pend.l   = image_loader_new(iv_pend.type, &req)))
   {
      imageviewer_pending_free();
      return false;
   }
   iv_pend.len  = (size_t)size;
#ifdef HAVE_RJPEG
   if (iv_pend.len > 65536)
      image_loader_enable_jpeg_previews(iv_pend.l);
#endif
   iv_row_cost  = (iv_pend.type == IMAGE_TYPE_WEBP) ? 2 : 1;
   if (iv_pend.cap)
      image_loader_set_row_sink(iv_pend.l, iv_pend.cap, &iv_sink);
   return true;
}

#ifdef HAVE_RJPEG
static bool imageviewer_preview(void)
{
   struct texture_image preview;
   if (!image_loader_jpeg_preview(iv_pend.l, &preview))
      return false;
   imageviewer_take(&preview, iv_pend.cap);
   return true;
}
#endif

/* A frame's worth of the next image: false when it failed */
static bool imageviewer_pump(void)
{
   enum image_loader_state st;
   int64_t deadline;

   if (!iv_pend.l)
      return true;

#ifdef IMAGE_LOADER_HAS_WINDOW
   if (iv_pend.window)
   {
      unsigned reads = IV_READ_PER_FRAME / 65536;
      deadline = iv_work + iv_steps * IV_ITER_PX + IV_PX_PER_FRAME;
      do
      {
         st = image_loader_step_window(iv_pend.l, iv_pend.window,
               imageviewer_work_now, deadline);
         if (st != IMAGE_LOADER_RUNNING)
            goto result;
#ifdef HAVE_RJPEG
         if (imageviewer_preview())
            return true;
#endif
      } while (--reads && imageviewer_work_now() < deadline);
      return true;
   }
#endif
   if (iv_pend.f)
   {
      size_t  want = iv_pend.len - iv_pend.avail;
      int64_t got;
      if (want > IV_READ_PER_FRAME)
         want = IV_READ_PER_FRAME;
      got = filestream_read(iv_pend.f, iv_pend.buf + iv_pend.avail,
            (int64_t)want);
      if (got <= 0)
         return false;
      iv_pend.avail += (size_t)got;
      if (iv_pend.avail == iv_pend.len)
      {
         filestream_close(iv_pend.f);
         iv_pend.f = NULL;
      }
      if (iv_pend.started)
         image_loader_set_avail(iv_pend.l, iv_pend.f
               ? iv_pend.avail : (size_t)-1);
   }

   if (!iv_pend.started)
   {
      /* a decoder that paints from a prefix starts on its header; the
       * others on the whole file */
      if (     iv_pend.f
            && !image_loader_ready(iv_pend.type, iv_pend.buf, iv_pend.avail))
         return true;
      if (!image_loader_start(iv_pend.l, iv_pend.buf, iv_pend.len,
               iv_pend.f ? iv_pend.avail : iv_pend.len))
         return false;
      iv_pend.started = true;
   }

   deadline = iv_work + iv_steps * IV_ITER_PX + IV_PX_PER_FRAME;
   st       = image_loader_step(iv_pend.l, imageviewer_work_now, deadline);
#ifdef HAVE_RJPEG
   if (st == IMAGE_LOADER_RUNNING || st == IMAGE_LOADER_WAIT)
      imageviewer_preview();
#endif
#ifdef IMAGE_LOADER_HAS_WINDOW
result:
#endif
   switch (st)
   {
      case IMAGE_LOADER_RUNNING:
         return true;
      case IMAGE_LOADER_WAIT:
         return iv_pend.f != NULL;   /* bytes still to come */
      case IMAGE_LOADER_DONE:
      {
         struct texture_image img;
         unsigned cap = iv_pend.cap;
         memset(&img, 0, sizeof(img));
         img.supports_rgba = iv_pend.rgba;
         if (!image_loader_finish(iv_pend.l, &img))
            return false;
         imageviewer_pending_free();
         imageviewer_take(&img, cap);
         return image_buffer != NULL;
      }
      case IMAGE_LOADER_ERROR:
      default:
         break;
   }
   return false;
}
#endif

static bool imageviewer_load(const char *path, int image_index)
{
#ifdef STB_IMAGE_IMPLEMENTATION
   int comp, info_width, info_height;
   int64_t file_size, decoded_height;
   RFILE* f;
   size_t len;
   void* buf;
#endif
#ifdef RARCH_INTERNAL
   extern uint32_t video_driver_get_disp_flags(void);
#endif

   imageviewer_free_image();

#ifdef STB_IMAGE_IMPLEMENTATION
   f = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
   if (!f)
      return false;

   file_size = filestream_get_size(f);
   if (file_size <= 0 || file_size > INT_MAX)
   {
      filestream_close(f);
      return false;
   }
   len = (size_t)file_size;
   buf = malloc(len);
   if (!buf || filestream_read(f, buf, file_size) != file_size)
   {
      free(buf);
      filestream_close(f);
      return false;
   }
   filestream_close(f);

   /* The bundled stb_image uses signed int for pixel offsets and
    * performs several allocation products at that width. Preflight the
    * dimensions before decoding so those products cannot wrap. A
    * negative height is valid for a top-down BMP. */
   if (!stbi_info_from_memory(buf, (int)len,
            &info_width, &info_height, &comp))
   {
      free(buf);
      return false;
   }
   decoded_height = info_height;
   if (decoded_height < 0)
      decoded_height = -decoded_height;
   if (info_width <= 0 || decoded_height <= 0
         || (int64_t)info_width * decoded_height > INT_MAX / 4)
   {
      free(buf);
      return false;
   }

   image_buffer           = (uint32_t*)stbi_load_from_memory(
         buf, (int)len,
         &image_width, &image_height,
         &comp, 4);
   free(buf);
#else
   {
      /* The first image, which the geometry the core reports is the
       * size of, all at once */
      image_texture_request_t req;
      struct texture_image img;
      unsigned cap = imageviewer_request(&req);
      memset(&img, 0, sizeof(img));
      img.supports_rgba = req.rgba;
      if (!(cap
               ? image_texture_load_request_sink(&img, path, &req,
                  cap, &image_texture_downscale_sink)
               : image_texture_load_request(&img, path, &req,
                  NULL, NULL)))
         return false;
      imageviewer_take(&img, cap);
   }
#endif
   if (!image_buffer)
      return false;

   process_new_image = true;

   return true;
}

static bool imageviewer_load_game(const struct retro_game_info *info, struct clipboard_image *image)
{
   enum retro_pixel_format fmt = RETRO_PIXEL_FORMAT_XRGB8888;


   slideshow_enable            = false;

   if (!IMAGE_CORE_PREFIX(environ_cb)(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &fmt))
   {
      if (IMAGE_CORE_PREFIX(log_cb))
         IMAGE_CORE_PREFIX(log_cb)(RETRO_LOG_INFO, "XRGB8888 is not supported.\n");
      goto error;
   }

   /* The image goes to the frontend once; the frames after it are
    * dupes, rather than the whole image uploaded again every frame */
   can_dupe = false;
   if (!IMAGE_CORE_PREFIX(environ_cb)(RETRO_ENVIRONMENT_GET_CAN_DUPE,
            &can_dupe))
      can_dupe = false;

   if (image)
   {
      image_width  = image->width;
      image_height = image->height;
      image_buffer = image->pixels;
#ifndef STB_IMAGE_IMPLEMENTATION
      image_texture.pixels = image_buffer;
#endif
      image->pixels = NULL;
      process_new_image = true;
      return true;
   }
   if (!info || !info->path)
      goto error;
#if HAVE_RPDF
   if (strcasecmp(path_get_extension(info->path), "pdf") == 0)
   {
      document = rpdf_open(info->path);
      document_page = 0;
      if (!document || !(image_buffer = rpdf_render(document, 0, &image_width, &image_height)))
      {
         rpdf_close(document);
         document = NULL;
         goto error;
      }
      process_new_image = true;
   }
   else
#endif
   {
      const char *extensions = IMAGE_CORE_PREFIX(valid_extensions);
      char *dir;
#if HAVE_RPDF
      /* Skip the leading PDF entry when browsing adjacent images. */
      extensions = strchr(extensions, '|');
      if (!extensions)
         goto error;
      extensions++;
#endif
      if (!*extensions || !(dir = strdup(info->path)))
         goto error;
      path_basedir(dir);
      if (!imageviewer_list_images(dir, extensions))
      {
         free(dir);
         goto error;
      }
      free(dir);
      if (!imageviewer_load(info->path, 0))
         goto error;
   }

   return true;

error:
   image_index = 0;
   free(image_path);
   image_path = NULL;
   RETRO_ARRAY_FREE(image_offsets, offsets_size);
   RETRO_ARRAY_FREE(image_names, names_size);
   return false;
}

bool IMAGE_CORE_PREFIX(retro_load_game)(const struct retro_game_info *info)
{
   return imageviewer_load_game(info, NULL);
}

#ifdef RARCH_INTERNAL
bool libretro_imageviewer_load_memory(struct clipboard_image *image)
{
   return imageviewer_load_game(NULL, image);
}
#endif

bool IMAGE_CORE_PREFIX(retro_load_game_special)(unsigned a,
      const struct retro_game_info *b, size_t c) { return false; }
unsigned IMAGE_CORE_PREFIX(retro_get_region)(void) { return RETRO_REGION_NTSC; }
void *IMAGE_CORE_PREFIX(retro_get_memory_data)(unsigned id) { return NULL; }
size_t IMAGE_CORE_PREFIX(retro_get_memory_size)(unsigned id) { return 0; }


void IMAGE_CORE_PREFIX(retro_unload_game)(void)
{
#ifndef STB_IMAGE_IMPLEMENTATION
   imageviewer_pending_free();
#endif
   imageviewer_free_image();
   image_index = 0;
   free(image_path);
   image_path = NULL;
   RETRO_ARRAY_FREE(image_offsets, offsets_size);
   RETRO_ARRAY_FREE(image_names, names_size);
   image_width  = 0;
   image_height = 0;
}

void IMAGE_CORE_PREFIX(retro_run)(void)
{
   bool first_image       = false;
   bool last_image        = false;
   bool backwards_image   = false;
   bool forward_image     = false;
   bool load_image        = false;
   bool next_image        = false;
   bool prev_image        = false;
   static int frames      = 0;
   uint16_t input         = 0;
   static uint16_t previnput;
   uint16_t realinput     = 0;
   int i;

   IMAGE_CORE_PREFIX(input_poll_cb)();

   if (!offsets_size.count && !document)
      goto display;

   if (slideshow_enable && offsets_size.count)
   {
      if ((frames % 120 == 0) && image_index < (signed)(offsets_size.count - 1))
         next_image = true;
   }

   for (i=0;i<16;i++)
   {
      if (IMAGE_CORE_PREFIX(input_state_cb)(0, RETRO_DEVICE_JOYPAD, 0, i))
         realinput |= 1<<i;
   }

   input     = realinput & ~previnput;
   previnput = realinput;

   if (document)
   {
      unsigned page = document_page;
      if ((input & (1<<RETRO_DEVICE_ID_JOYPAD_LEFT)) && page)
         page--;
      else if ((input & (1<<RETRO_DEVICE_ID_JOYPAD_RIGHT)) && page+1 < rpdf_pages(document))
         page++;
      if (page != document_page)
      {
         uint32_t *pixels = rpdf_render(document,page,&image_width,&image_height);
         if (pixels)
         {
            free(image_buffer);
            image_buffer = pixels;
            document_page = page;
            process_new_image = true;
         }
      }
      goto display;
   }

   if (input & (1<<RETRO_DEVICE_ID_JOYPAD_UP))
   {
      if (image_index < (int)offsets_size.count - 6)
         forward_image   = true;
      else
         last_image      = true;
   }

   if (input & (1<<RETRO_DEVICE_ID_JOYPAD_DOWN))
   {
      if ((image_index - 5) > 0)
         backwards_image = true;
      else
         first_image     = true;
   }

   if (input & (1<<RETRO_DEVICE_ID_JOYPAD_LEFT))
   {
      if (image_index > 0)
         prev_image = true;
   }
   if (input & (1<<RETRO_DEVICE_ID_JOYPAD_RIGHT))
   {
      if (image_index < (signed)(offsets_size.count - 1))
         next_image = true;
   }

   if (input & (1<<RETRO_DEVICE_ID_JOYPAD_Y))
   {
      slideshow_enable = !slideshow_enable;
   }

   if (prev_image)
   {
      image_index--;
      load_image = true;
   }
   else if (next_image)
   {
      image_index++;
      load_image = true;
   }
   else if (backwards_image)
   {
      image_index -= 5;
      load_image = true;
   }
   else if (forward_image)
   {
      image_index += 5;
      load_image = true;
   }
   else if (first_image)
   {
      image_index = 0;
      load_image = true;
   }
   else if (last_image)
   {
      image_index = (int)(offsets_size.count - 1);
      load_image  = true;
   }

#ifdef STB_IMAGE_IMPLEMENTATION
   if (load_image)
   {
      if (!imageviewer_load(imageviewer_path_at(image_index), image_index))
      {
         IMAGE_CORE_PREFIX(environ_cb)(RETRO_ENVIRONMENT_SHUTDOWN, NULL);
      }
   }
#else
   /* The next image comes in over the frames that follow, the current
    * one shown meanwhile; a failed one ends the core, as a failed load
    * always has */
   if (     (load_image
            && !imageviewer_begin(imageviewer_path_at(image_index)))
         || !imageviewer_pump())
   {
      imageviewer_pending_free();
      IMAGE_CORE_PREFIX(environ_cb)(RETRO_ENVIRONMENT_SHUTDOWN, NULL);
   }
#endif

display:
   if (process_new_image)
   {
      /* RGBA > XRGB8888 */
      struct retro_system_av_info info;

#ifdef STB_IMAGE_IMPLEMENTATION
      int x, y;
      uint32_t *buf = &image_buffer[0];

      for (y = 0; image_path && !document && y < image_height; y++)
      {
         for (x = 0; x < image_width; x++, buf++)
         {
            uint32_t pixel = *buf;
            uint32_t a = pixel >> 24;

            if (a == 255)
               *buf = (pixel & 0x0000ff00) | ((pixel << 16) & 0x00ff0000) | ((pixel >> 16) & 0x000000ff);
            else
            {
               uint32_t r = pixel & 0x0000ff;
               uint32_t g = (pixel & 0x00ff00) >> 8;
               uint32_t b = (pixel & 0xff0000) >> 16;
               uint32_t bg = ((x & 8) ^ (y & 8)) ? 0x66 : 0x99;

               r = a * r / 255 + (255 - a) * bg / 255;
               g = a * g / 255 + (255 - a) * bg / 255;
               b = a * b / 255 + (255 - a) * bg / 255;

               *buf = r << 16 | g << 8 | b;
            }
         }
      }
#endif

      IMAGE_CORE_PREFIX(retro_get_system_av_info)(&info);

      IMAGE_CORE_PREFIX(environ_cb)(RETRO_ENVIRONMENT_SET_GEOMETRY, &info.geometry);

      process_new_image = false;
      image_uploaded    = false;   /* a new image goes up */
   }

   if (can_dupe && image_uploaded)
      IMAGE_CORE_PREFIX(video_cb)(NULL, image_width, image_height,
            image_width * sizeof(uint32_t));
   else
   {
      IMAGE_CORE_PREFIX(video_cb)(image_buffer, image_width, image_height,
            image_width * sizeof(uint32_t));
      image_uploaded = true;
   }
   frames++;
}

unsigned IMAGE_CORE_PREFIX(retro_api_version)(void)
{
   return RETRO_API_VERSION;
}
