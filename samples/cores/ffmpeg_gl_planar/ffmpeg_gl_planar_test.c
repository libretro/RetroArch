/* ffmpeg_gl_planar_test: the ffmpeg core's GL video path shows 8-bit
 * 4:2:0 frames from their own planes.
 *
 * The real core runs in a GL context of its own on an EGL surfaceless
 * display (Mesa's software rasteriser), as a libretro host gives it.
 * Each clip is one smooth picture held for a second, encoded in the
 * layout under test: I420 (FFV1), I420 at an odd size, NV12 (raw),
 * full-range I420, BT.709 I420 at a size that would read as
 * BT.601, and a 4:4:4 clip that must still take the scaler. What the
 * core draws is read back and held against the clip's first frame put
 * through swscale with the core's own colourspace rule; sws_scale()
 * is counted (--wrap), so a planar clip that took the scaler fails
 * even where its picture would match. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdarg.h>
#include <signal.h>
#include <unistd.h>

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GL/gl.h>

#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libswscale/swscale.h>
#include <libavutil/imgutils.h>

#include <libretro.h>
#include <retro_atomic.h>
#include <formats/image_yuv_blit.h>

/* the core's GL framebuffer object entry points, resolved here */
typedef void (*fn_gen_fb_t)(GLsizei, GLuint*);
typedef void (*fn_bind_fb_t)(GLenum, GLuint);
typedef void (*fn_fb_tex_t)(GLenum, GLenum, GLenum, GLuint, GLint);
typedef GLenum (*fn_fb_status_t)(GLenum);
typedef void (*fn_del_fb_t)(GLsizei, const GLuint*);
#ifndef GL_FRAMEBUFFER
#define GL_FRAMEBUFFER           0x8D40
#define GL_COLOR_ATTACHMENT0     0x8CE0
#define GL_FRAMEBUFFER_COMPLETE  0x8CD5
#endif

static unsigned failures;
static const char *current = "";

#define CHECK(cond, ...) do { if (!(cond)) { printf("      FAIL [%s]: ", current); \
      printf(__VA_ARGS__); printf("\n"); failures++; } } while (0)

/* ---- sws_scale, counted ------------------------------------------ */

int __real_sws_scale(struct SwsContext *c, const uint8_t *const src[],
      const int src_stride[], int y, int h, uint8_t *const dst[],
      const int dst_stride[]);
/* the scaling pool's workers count, the main thread reads */
static retro_atomic_int_t scaled;
int __wrap_sws_scale(struct SwsContext *c, const uint8_t *const src[],
      const int src_stride[], int y, int h, uint8_t *const dst[],
      const int dst_stride[])
{
   retro_atomic_fetch_add_int(&scaled, 1);
   return __real_sws_scale(c, src, src_stride, y, h, dst, dst_stride);
}

/* ---- the GL context ----------------------------------------------- */

static EGLDisplay dpy = EGL_NO_DISPLAY;
static EGLContext glc = EGL_NO_CONTEXT;
static GLuint fbo, fbo_tex;
static unsigned fbo_w, fbo_h;
static fn_gen_fb_t    p_gen_fb;
static fn_bind_fb_t   p_bind_fb;
static fn_fb_tex_t    p_fb_tex;
static fn_fb_status_t p_fb_status;
static fn_del_fb_t    p_del_fb;

static bool gl_up(void)
{
   PFNEGLGETPLATFORMDISPLAYEXTPROC get_display =
      (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
   if (!get_display)
      return false;
   dpy = get_display(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
   if (dpy == EGL_NO_DISPLAY || !eglInitialize(dpy, NULL, NULL)
         || !eglBindAPI(EGL_OPENGL_API))
      return false;
   if ((glc = eglCreateContext(dpy, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT,
               NULL)) == EGL_NO_CONTEXT)
      return false;
   if (!eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, glc))
      return false;
   p_gen_fb    = (fn_gen_fb_t)eglGetProcAddress("glGenFramebuffers");
   p_bind_fb   = (fn_bind_fb_t)eglGetProcAddress("glBindFramebuffer");
   p_fb_tex    = (fn_fb_tex_t)eglGetProcAddress("glFramebufferTexture2D");
   p_fb_status = (fn_fb_status_t)eglGetProcAddress("glCheckFramebufferStatus");
   p_del_fb    = (fn_del_fb_t)eglGetProcAddress("glDeleteFramebuffers");
   return p_gen_fb && p_bind_fb && p_fb_tex && p_fb_status && p_del_fb;
}

static bool fbo_make(unsigned w, unsigned h)
{
   glGenTextures(1, &fbo_tex);
   glBindTexture(GL_TEXTURE_2D, fbo_tex);
   glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA,
         GL_UNSIGNED_BYTE, NULL);
   glBindTexture(GL_TEXTURE_2D, 0);
   p_gen_fb(1, &fbo);
   p_bind_fb(GL_FRAMEBUFFER, fbo);
   p_fb_tex(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, fbo_tex, 0);
   fbo_w = w;
   fbo_h = h;
   return p_fb_status(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
}

static void fbo_drop(void)
{
   if (fbo)
      p_del_fb(1, &fbo);
   if (fbo_tex)
      glDeleteTextures(1, &fbo_tex);
   fbo = fbo_tex = 0;
}

/* ---- the host ----------------------------------------------------- */

static struct retro_hw_render_callback hw;
static unsigned hw_frames;

static uintptr_t get_fb(void) { return fbo; }
static retro_proc_address_t get_proc(const char *sym)
{
   return (retro_proc_address_t)eglGetProcAddress(sym);
}

static void log_cb(enum retro_log_level level, const char *fmt, ...)
{
   va_list ap;
   if (level < RETRO_LOG_ERROR)
      return;
   va_start(ap, fmt);
   vfprintf(stderr, fmt, ap);
   va_end(ap);
}

static bool env_cb(unsigned cmd, void *data)
{
   switch (cmd)
   {
      case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
         ((struct retro_log_callback*)data)->log = log_cb;
         return true;
      case RETRO_ENVIRONMENT_SET_HW_RENDER:
         hw                        = *(struct retro_hw_render_callback*)data;
         ((struct retro_hw_render_callback*)data)->get_current_framebuffer = get_fb;
         ((struct retro_hw_render_callback*)data)->get_proc_address        = get_proc;
         hw.get_current_framebuffer = get_fb;
         hw.get_proc_address        = get_proc;
         return hw.context_type == RETRO_HW_CONTEXT_OPENGL;
      case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
      case RETRO_ENVIRONMENT_SET_VARIABLES:
      case RETRO_ENVIRONMENT_SET_CONTROLLER_INFO:
      case RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME:
      case RETRO_ENVIRONMENT_SET_HW_SHARED_CONTEXT:
      case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2:
      case RETRO_ENVIRONMENT_SET_CORE_OPTIONS:
         return true;
      case RETRO_ENVIRONMENT_GET_CAN_DUPE:
         *(bool*)data = true;
         return true;
      case RETRO_ENVIRONMENT_GET_VARIABLE:
         /* Decoded in software: the picture held against the reference
          * is the GL path's, and a hardware decoder on the runner (Mesa's
          * Vulkan FFV1, wrong at odd sizes in either path) is not */
         if (!strcmp(((struct retro_variable*)data)->key,
                  "ffmpeg_hw_decoder"))
         {
            ((struct retro_variable*)data)->value = "off";
            return true;
         }
         ((struct retro_variable*)data)->value = NULL;
         return false;
      case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
         *(bool*)data = false;
         return true;
      case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
      case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
         *(const char**)data = "/tmp";
         return true;
      default:
         break;
   }
   return false;
}

static void video_cb(const void *d, unsigned w, unsigned h, size_t p)
{
   (void)w; (void)h; (void)p;
   if (d == RETRO_HW_FRAME_BUFFER_VALID)
      hw_frames++;
}
static size_t audio_batch_cb(const int16_t *d, size_t f) { (void)d; return f; }
static void audio_cb(int16_t l, int16_t r) { (void)l; (void)r; }
static void input_poll_cb(void) { }
static int16_t input_state_cb(unsigned p, unsigned d, unsigned i, unsigned id)
{ (void)p; (void)d; (void)i; (void)id; return 0; }

static void watchdog(int sig)
{
   (void)sig;
   fprintf(stderr, "[FAIL] watchdog: the core did not come back (%s)\n", current);
   _exit(70);
}

/* ---- the reference ------------------------------------------------ */

/* The clip's first frame through swscale to XRGB, read with the matrix
 * and range the core's scaler is given (set_colorspace()). With @blit,
 * an I420 frame goes through image_yuv_420_to_rgb32() instead, which
 * takes an odd last column and row from the chroma sample they share
 * with their neighbour, as the planes are laid out; swscale stretches
 * the chroma over the picture there. */
static uint32_t *reference(const char *path, unsigned *w, unsigned *h,
      bool blit)
{
   AVFormatContext *fmt = NULL;
   AVCodecContext *dec  = NULL;
   const AVCodec *codec = NULL;
   AVPacket *pkt        = av_packet_alloc();
   AVFrame *frame       = av_frame_alloc();
   uint32_t *out        = NULL;
   int stream;

   if (     avformat_open_input(&fmt, path, NULL, NULL) < 0
         || avformat_find_stream_info(fmt, NULL) < 0
         || (stream = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1,
               &codec, 0)) < 0
         || !(dec = avcodec_alloc_context3(codec))
         || avcodec_parameters_to_context(dec,
               fmt->streams[stream]->codecpar) < 0
         || avcodec_open2(dec, codec, NULL) < 0)
      goto done;
   while (av_read_frame(fmt, pkt) >= 0)
   {
      int got = 0;
      if (pkt->stream_index == stream && avcodec_send_packet(dec, pkt) >= 0)
         got = avcodec_receive_frame(dec, frame) >= 0;
      av_packet_unref(pkt);
      if (got)
         break;
   }
   if (frame->width > 0)
   {
      struct SwsContext *sws;
      const int *coeffs;
      int *inv_table, *table, in_full, out_full, br, co, sa;
      int space = frame->colorspace;
      uint8_t *dst[4];
      int dst_stride[4];
      *w  = (unsigned)frame->width;
      *h  = (unsigned)frame->height;
      out = (uint32_t*)malloc((size_t)*w * *h * 4);
      sws = sws_getContext(frame->width, frame->height,
            (enum AVPixelFormat)frame->format, frame->width, frame->height,
            AV_PIX_FMT_RGB32, SWS_POINT, NULL, NULL, NULL);
      if (space == AVCOL_SPC_UNSPECIFIED)
         space = (*w >= 1280 || *h > 576) ? AVCOL_SPC_BT709 : AVCOL_SPC_BT470BG;
      coeffs = sws_getCoefficients(space);
      sws_getColorspaceDetails(sws, &inv_table, &in_full, &table, &out_full,
            &br, &co, &sa);
      if (frame->color_range != AVCOL_RANGE_UNSPECIFIED)
         in_full = frame->color_range == AVCOL_RANGE_JPEG;
      sws_setColorspaceDetails(sws, coeffs, in_full, table, out_full,
            br, co, sa);
      dst[0] = (uint8_t*)out; dst[1] = dst[2] = dst[3] = NULL;
      dst_stride[0] = (int)(*w * 4); dst_stride[1] = dst_stride[2] = dst_stride[3] = 0;
      if (blit && frame->format == AV_PIX_FMT_YUV420P)
         image_yuv_420_to_rgb32(out, *w,
               frame->data[0], (unsigned)frame->linesize[0],
               frame->data[1], (unsigned)frame->linesize[1],
               frame->data[2], (unsigned)frame->linesize[2], 1, *w, *h,
               (space == AVCOL_SPC_BT709 ? IMAGE_YUV_FLAG_BT709 : 0)
               | (in_full ? IMAGE_YUV_FLAG_FULL_RANGE : 0));
      else
         __real_sws_scale(sws, (const uint8_t *const*)frame->data,
               frame->linesize, 0, frame->height, dst, dst_stride);
      sws_freeContext(sws);
   }
done:
   av_frame_free(&frame);
   av_packet_free(&pkt);
   avcodec_free_context(&dec);
   avformat_close_input(&fmt);
   return out;
}

/* ---- clips -------------------------------------------------------- */

static bool make_clip(const char *path, const char *size, const char *args)
{
   char cmd[1024];
   snprintf(cmd, sizeof(cmd), "ffmpeg -nostdin -v error -y -f lavfi "
         "-i gradients=s=%s:seed=7:n=3:r=25 -vf loop=loop=-1:size=1 "
         "-frames:v 25 %s %s",
         size, args, path);
   return system(cmd) == 0;
}

/* Runs @path through the core and holds its picture against the
 * reference; @planar: whether it must have come without the scaler. */
static void clip(const char *name, const char *size, const char *ext,
      const char *args, bool planar, bool odd)
{
   char path[256];
   struct retro_game_info info;
   struct retro_system_av_info av;
   uint32_t *ref, *got;
   unsigned w = 0, h = 0, i, x, y, worst = 0;
   uint64_t sum = 0;
   int n_scaled;

   current = name;
   snprintf(path, sizeof(path), "ffmpeg_gl_planar_%s.%s", name, ext);
   if (!make_clip(path, size, args))
   {
      CHECK(0, "could not make the clip");
      return;
   }
   if (!(ref = reference(path, &w, &h, odd)))
   {
      CHECK(0, "no reference frame");
      return;
   }

   memset(&info, 0, sizeof(info));
   info.path = path;
   retro_atomic_store_release_int(&scaled, 0);
   hw_frames = 0;
   alarm(120);
   /* A load between an init and a deinit, as a frontend runs it */
   retro_init();
   if (!retro_load_game(&info))
   {
      CHECK(0, "the core did not load it");
      retro_deinit();
      free(ref);
      return;
   }
   retro_get_system_av_info(&av);
   CHECK(av.geometry.base_width == w && av.geometry.base_height == h,
         "the core sized it %ux%u, not %ux%u",
         av.geometry.base_width, av.geometry.base_height, w, h);
   CHECK(fbo_make(av.geometry.max_width, av.geometry.max_height),
         "no framebuffer");
   if (hw.context_reset)
      hw.context_reset();
   for (i = 0; i < 12; i++)
      retro_run();
   CHECK(hw_frames > 0, "no frame drawn");

   got = (uint32_t*)malloc((size_t)w * h * 4);
   p_bind_fb(GL_FRAMEBUFFER, fbo);
   glPixelStorei(GL_PACK_ALIGNMENT, 1);
   glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, got);
   for (y = 0; y < h; y++)
      for (x = 0; x < w; x++)
      {
         /* RGBA bytes against XRGB words */
         const uint8_t *g = (const uint8_t*)&got[y * w + x];
         uint32_t       r = ref[y * w + x];
         int d[3];
         unsigned c;
         d[0] = (int)g[0] - (int)((r >> 16) & 0xff);
         d[1] = (int)g[1] - (int)((r >>  8) & 0xff);
         d[2] = (int)g[2] - (int)( r        & 0xff);
         for (c = 0; c < 3; c++)
         {
            unsigned a = (unsigned)(d[c] < 0 ? -d[c] : d[c]);
            sum += a;
            /* An odd last column and row sit between two chroma
             * samples where the reference repeats one: the mean
             * covers them, the worst does not */
            if (a > worst && (!odd || (x + 2 < w && y + 2 < h)))
               worst = a;
         }
      }
   /* The shader filters chroma where the scaler repeats it, and works
    * in float where the scaler rounds: a few levels at most on a
    * smooth picture. A flipped, swapped or mis-ranged picture is tens. */
   CHECK(sum * 10 < (uint64_t)w * h * 3 * 25 && worst <= 12,
         "picture off: mean %.2f, worst %u",
         (double)sum / ((double)w * h * 3), worst);
   n_scaled = retro_atomic_load_acquire_int(&scaled);
   if (planar)
      CHECK(!n_scaled, "took the scaler %d times", n_scaled);
   else
      CHECK(n_scaled > 0, "did not take the scaler");
   printf("   %-12s %ux%u mean %.2f worst %u, scaled %d\n", name, w, h,
         (double)sum / ((double)w * h * 3), worst, n_scaled);

   if (hw.context_destroy)
      hw.context_destroy();
   retro_unload_game();
   retro_deinit();
   alarm(0);
   fbo_drop();
   free(got);
   free(ref);
   unlink(path);
}

int main(void)
{
   setvbuf(stdout, NULL, _IONBF, 0);
   signal(SIGALRM, watchdog);
   if (!gl_up())
   {
      printf("SKIP ffmpeg_gl_planar_test: no EGL surfaceless GL context\n");
      return 0;
   }
   retro_set_environment(env_cb);
   retro_set_video_refresh(video_cb);
   retro_set_audio_sample(audio_cb);
   retro_set_audio_sample_batch(audio_batch_cb);
   retro_set_input_poll(input_poll_cb);
   retro_set_input_state(input_state_cb);

   clip("i420",     "320x240", "mkv", "-c:v ffv1 -pix_fmt yuv420p", true, false);
   clip("i420_odd", "321x241", "mkv", "-c:v ffv1 -pix_fmt yuv420p", true, true);
   clip("nv12",     "320x240", "nut", "-c:v rawvideo -pix_fmt nv12", true, false);
   clip("full",     "320x240", "mkv", "-c:v ffv1 -pix_fmt yuv420p "
         "-color_range pc", true, false);
   clip("bt709",    "320x240", "mkv", "-c:v ffv1 -pix_fmt yuv420p "
         "-colorspace bt709 -color_primaries bt709 -color_trc bt709", true, false);
   clip("yuv444",   "320x240", "mkv", "-c:v ffv1 -pix_fmt yuv444p", false, false);

   eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
   eglDestroyContext(dpy, glc);
   eglTerminate(dpy);
   if (failures)
   {
      printf("%u check(s) failed\n", failures);
      return 1;
   }
   printf("PASS ffmpeg_gl_planar_test\n");
   return 0;
}
