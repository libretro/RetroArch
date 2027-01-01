/* ffmpeg_pipeline_test: the record_ffmpeg driver end to end, without
 * RetroArch.  Opens the driver on the lossless preset, pushes a run
 * of frames whose pixels encode the frame number, plus audio, from
 * this thread while the driver's encoder thread drains, finalizes,
 * and then decodes the file back with libavcodec and checks that
 * every frame came out in order with the pixels it was given.
 *
 * What it exercises: the queues between the pushing thread and
 * the encoder thread - video descriptors and audio - under real contention
 * (frames are pushed as fast as they are taken), the blocking wait
 * when the queues are full, and the drain after the encoder thread
 * is joined.  A frame out of order, torn, or from the wrong slot
 * fails the pixel check.  Every other frame is pushed with a padded
 * pitch, every other pair has a negative bottom-up pitch, and a
 * PLAIN_RING build uses eleven slots to exercise non-power-of-two wrap.
 *
 * A second pass runs in drop mode (allow_frame_drop, the smallest
 * video queue): frames the encoder can't take in time are dropped,
 * so it checks the survivors come out in order, pixel-exact, at the
 * timestamp of the frame they were pushed as, that frames were in
 * fact dropped, and that the frontend was told nothing while it
 * recorded: no log line and no on-screen message from the pushes.
 * On Linux, drop mode also has the encoder's own threads run at a
 * lower priority than the thread that opened the recording.
 *
 * A geometry lane checks the output size and display aspect of a raw
 * recording of a frame the display turns a quarter.
 *
 * An open-only lane checks two choices made at init: a video queue
 * deeper than the ring's byte ceiling is shortened to fit under it,
 * and the frontend's Debug log level asks libav* for no more than
 * AV_LOG_VERBOSE, below which encoders log every frame. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <boolean.h>
#include <retro_spsc.h>
#include <rthreads/rthreads.h>
#include <retro_atomic.h>

#include "../../../record/record_driver.h"
#include "../../../record/drivers/record_ffmpeg.h"

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>

#if defined(__linux__)
#include <dirent.h>
#include <errno.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

extern unsigned stub_warn_calls;
extern unsigned stub_msg_calls;
extern char     stub_last_log[512];
extern bool     stub_verbose;
extern unsigned stub_log_level;

#include <libavutil/log.h>

#define W        160
#define H        120
#define FRAMES   240
#define FPS      60.0
#define RATE     48000.0
#define OUT      "ffmpeg_pipeline_test.mkv"

/* Frame n: a solid colour derived from n in the top half, the pattern
 * inverted in the bottom half, so a frame's number can be read back
 * from any pixel and a torn frame (rows from two frames) is caught. */
static void paint(uint32_t *fb, ptrdiff_t stride, unsigned n)
{
   unsigned x, y;
   uint32_t c = 0xff000000u | ((n * 37u) & 0xffu) << 16
              | ((n * 91u) & 0xffu) << 8 | ((n * 13u) & 0xffu);
   for (y = 0; y < H; y++)
   {
      uint32_t *row = fb + (ptrdiff_t)y * stride;
      for (x = 0; x < W; x++)
         row[x] = (y < H / 2) ? c : (c ^ 0x00ffffffu);
   }
}

static bool paint_readback(void *data, uint8_t *dst, bool idle, bool *bottom_up)
{
   unsigned n = *(unsigned*)data;
   *bottom_up = (n & 2) != 0;
   paint((uint32_t*)dst + (*bottom_up ? (H - 1) * W : 0),
         *bottom_up ? -(ptrdiff_t)W : W, n);
   return !idle; /* simulate a written but unavailable frame */
}

/* Exercise both row packing and whole-frame copies in either orientation. */
#define PAD 24

static int check_frame(const AVFrame *f, unsigned n, bool half_turn)
{
   uint32_t want = 0xff000000u | ((n * 37u) & 0xffu) << 16
                 | ((n * 91u) & 0xffu) << 8 | ((n * 13u) & 0xffu);
   unsigned x, y;
   for (y = 0; y < (unsigned)f->height; y++)
   {
      uint32_t exp = ((y < H / 2) != half_turn) ? want : (want ^ 0x00ffffffu);
      for (x = 0; x < (unsigned)f->width; x++)
      {
         uint32_t px;
         if (f->format == AV_PIX_FMT_GBRP)
         {
            /* libx264rgb decodes to planar G, B, R. */
            uint8_t g = f->data[0][y * f->linesize[0] + x];
            uint8_t b = f->data[1][y * f->linesize[1] + x];
            uint8_t r = f->data[2][y * f->linesize[2] + x];
            px = 0xff000000u | (r << 16) | (g << 8) | b;
         }
         else if (f->format == AV_PIX_FMT_BGR24)
         {
            const uint8_t *p = f->data[0] + y * f->linesize[0] + x * 3;
            px = 0xff000000u | (p[2] << 16) | (p[1] << 8) | p[0];
         }
         else
         {
            fprintf(stderr, "unexpected pix_fmt %d\n", f->format);
            return 0;
         }
         if (px != exp)
         {
            fprintf(stderr, "frame %u row %u col %u: got %06x want %06x\n",
                  n, y, x, px & 0xffffff, exp & 0xffffff);
            return 0;
         }
      }
   }
   return 1;
}

/* Which frame this is, from its top-left pixel. */
static int frame_number(const AVFrame *f)
{
   unsigned n;
   for (n = 0; n < FRAMES; n++)
   {
      uint32_t want = ((n * 37u) & 0xffu) << 16
                    | ((n * 91u) & 0xffu) << 8 | ((n * 13u) & 0xffu);
      uint32_t px;
      if (f->format == AV_PIX_FMT_GBRP)
         px = (f->data[2][0] << 16) | (f->data[0][0] << 8) | f->data[1][0];
      else
         px = (f->data[0][2] << 16) | (f->data[0][1] << 8) | f->data[0][0];
      if (px == want)
         return (int)n;
   }
   return -1;
}

#if defined(__linux__)
/* Threads of this process running at a higher nice value than the
 * calling thread. */
static unsigned threads_lowered(void)
{
   struct dirent *ent;
   unsigned n = 0;
   int me     = getpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid));
   DIR *dir   = opendir("/proc/self/task");
   if (!dir)
      return 0;
   while ((ent = readdir(dir)))
   {
      long tid = strtol(ent->d_name, NULL, 10);
      int  nice;
      if (tid <= 0)
         continue;
      errno = 0;
      nice  = getpriority(PRIO_PROCESS, (id_t)tid);
      if (!errno && nice > me)
         n++;
   }
   closedir(dir);
   return n;
}
#endif

static unsigned fault_mode, fault_writes, fault_closes;
static bool fault_closed;
#if LIBAVFORMAT_VERSION_MAJOR >= 61
static int fail_write(void *opaque, const uint8_t *buf, int size)
#else
static int fail_write(void *opaque, uint8_t *buf, int size)
#endif
{
   (void)opaque; (void)buf; (void)size;
   fault_writes++;
   return AVERROR(EIO);
}
int __real_av_write_trailer(AVFormatContext *ctx);
int __wrap_av_write_trailer(AVFormatContext *ctx)
{
   int result;
   if (fault_mode == 1)
      ctx->pb->write_packet = fail_write;
   result = __real_av_write_trailer(ctx);
   if (fault_mode == 3)
      ctx->pb->error = AVERROR(EIO);
   return result;
}
int __real_avio_closep(AVIOContext **ctx);
int __wrap_avio_closep(AVIOContext **ctx)
{
   int result = __real_avio_closep(ctx);
   if (fault_mode)
   {
      fault_closes++;
      fault_closed = *ctx == NULL;
   }
   return fault_mode == 2 ? AVERROR(EIO) : result;
}

static unsigned planar_channels, planar_samples;
static bool planar_mismatch, planar_signal_seen;
int __real_avcodec_send_frame(AVCodecContext *ctx, const AVFrame *frame);
int __wrap_avcodec_send_frame(AVCodecContext *ctx, const AVFrame *frame)
{
   /* Without a reference to take, FFmpeg allocates and copies */
   if (frame && (!frame->buf[0]
         || frame->data[0] < frame->buf[0]->data
         || frame->data[0] >= frame->buf[0]->data + frame->buf[0]->size))
   {
      fprintf(stderr, "FAIL: a frame the encoder has to copy\n");
      exit(1);
   }
   if (planar_channels && frame && ctx->codec_type == AVMEDIA_TYPE_AUDIO)
   {
      unsigned ch, i;
#if LIBAVUTIL_VERSION_MAJOR >= 57
      unsigned channels = frame->ch_layout.nb_channels;
#else
      unsigned channels = frame->channels;
#endif
      if (frame->format != AV_SAMPLE_FMT_FLTP || channels != planar_channels)
         planar_mismatch = true;
      else for (ch = 0; ch < planar_channels; ch++)
      {
         const float *plane = (const float*)frame->extended_data[ch];
         if (!plane) { planar_mismatch = true; break; }
         if (ch == 0 && frame->nb_samples > 0
               && plane[frame->nb_samples - 1] > 1.0f / 128.0f)
            planar_signal_seen = true;
         for (i = 0; i < (unsigned)frame->nb_samples; i++)
         {
            float expected = ((const float*)frame->extended_data[0])[i] * (ch + 1);
            float difference = plane[i] - expected;
            if (difference < -0.00001f || difference > 0.00001f)
               planar_mismatch = true;
         }
      }
      planar_samples += frame->nb_samples;
   }
   if (!fault_writes
         && ((frame && fault_mode == 4 && ctx->codec_type == AVMEDIA_TYPE_VIDEO)
            || (frame && fault_mode == 6 && ctx->codec_type == AVMEDIA_TYPE_AUDIO)
            || (!frame && fault_mode == 10 && ctx->codec_type == AVMEDIA_TYPE_VIDEO)
            || (!frame && fault_mode == 11 && ctx->codec_type == AVMEDIA_TYPE_AUDIO)))
   {
      fault_writes++;
      return AVERROR(ENOMEM);
   }
   return __real_avcodec_send_frame(ctx, frame);
}
int __real_avcodec_receive_packet(AVCodecContext *ctx, AVPacket *pkt);
int __wrap_avcodec_receive_packet(AVCodecContext *ctx, AVPacket *pkt)
{
   if (!fault_writes
         && ((fault_mode == 8 && ctx->codec_type == AVMEDIA_TYPE_VIDEO)
            || (fault_mode == 9 && ctx->codec_type == AVMEDIA_TYPE_AUDIO)))
   {
      fault_writes++;
      return AVERROR(ENOMEM);
   }
   return __real_avcodec_receive_packet(ctx, pkt);
}
int __real_av_interleaved_write_frame(AVFormatContext *ctx, AVPacket *pkt);
int __wrap_av_interleaved_write_frame(AVFormatContext *ctx, AVPacket *pkt)
{
   if (pkt && !fault_writes
         && ((fault_mode == 5 && ctx->streams[pkt->stream_index]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO)
            || (fault_mode == 7 && ctx->streams[pkt->stream_index]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO)))
   {
      fault_writes++;
      return AVERROR(EIO);
   }
   return __real_av_interleaved_write_frame(ctx, pkt);
}

static bool drain_oom_requested, drain_oom_armed;
static uintptr_t producer_thread_id;
void __real_sthread_join(sthread_t *thread);
void __wrap_sthread_join(sthread_t *thread)
{
   __real_sthread_join(thread);
   if (drain_oom_requested)
   {
      drain_oom_requested = false;
      drain_oom_armed = true;
   }
}
void *__real_av_malloc(size_t size);
void *__wrap_av_malloc(size_t size)
{
   size_t video_size = 2 * W * H * sizeof(uint32_t);
   if ((drain_oom_armed
            && ((fault_mode == 12 && size != video_size)
               || (fault_mode == 13 && size == video_size)))
         || (fault_mode >= 14
            && sthread_get_current_thread_id() != producer_thread_id
            && !fault_writes
            && ((fault_mode == 14 && size != video_size)
               || (fault_mode == 15 && size == video_size))))
   {
      drain_oom_armed = false;
      fault_writes++;
      return NULL;
   }
   return __real_av_malloc(size);
}

/* Frames lent rather than copied: a few buffers that the encoder reads
 * where they lie. One is written over the moment it is back, so a read
 * past that is a wrong frame, and none may come back twice. */
#define LENDS 3
/* Rows wider than the picture, as a GPU has them */
#define LEND_W (W + 24)
static bool lend_frames;
static uint32_t *lend_buf[LENDS];
static retro_atomic_int_t lend_free, lend_faults;
static unsigned lend_made;
static retro_atomic_int_t lend_back;

static void lend_done(void *owner, unsigned slot)
{
   if (     owner != (void*)lend_buf || slot >= LENDS
         || (retro_atomic_load_acquire_int(&lend_free) & (1 << slot)))
   {
      retro_atomic_fetch_add_int(&lend_faults, 1);
      return;
   }
   memset(lend_buf[slot], 0x55, LEND_W * H * sizeof(uint32_t));
   retro_atomic_fetch_add_int(&lend_back, 1);
   retro_atomic_fetch_or_int(&lend_free, 1 << slot);
}

static bool lend_start(void)
{
   unsigned i;
   lend_made = 0;
   retro_atomic_int_init(&lend_free, (1 << LENDS) - 1);
   retro_atomic_int_init(&lend_faults, 0);
   retro_atomic_int_init(&lend_back, 0);
   for (i = 0; i < LENDS; i++)
      if (!(lend_buf[i] = (uint32_t*)malloc(LEND_W * H * sizeof(uint32_t) + 64)))
         return false;
   return true;
}

/* False: none free, the frame goes by copy */
static bool lend_push(void *rec, unsigned n)
{
   struct record_video_data vid;
   struct record_video_lease lease;
   unsigned slot = 0;
   bool up       = (n & 2) != 0;
   int mask      = retro_atomic_load_acquire_int(&lend_free);
   if (!mask)
      return false;
   while (!(mask & (1 << slot)))
      slot++;
   retro_atomic_fetch_and_int(&lend_free, ~(1 << slot));
   paint(lend_buf[slot] + (up ? (H - 1) * LEND_W : 0),
         up ? -(ptrdiff_t)LEND_W : LEND_W, n);
   vid.data    = lend_buf[slot] + (up ? (H - 1) * LEND_W : 0);
   vid.rgba    = (n & 4) != 0;
   if (vid.rgba)
   {
      unsigned i;
      uint8_t *px = (uint8_t*)lend_buf[slot];
      for (i = 0; i < LEND_W * H; i++, px += 4)
      {
         uint8_t b = px[0];
         px[0]     = px[2];
         px[2]     = b;
      }
   }
   vid.dims    = VIDEO_SCALE_PACK(W, H);
   vid.pitch   = (up ? -4 : 4) * LEND_W;
   vid.is_dupe = false;
   lease.done  = lend_done;
   lease.owner = (void*)lend_buf;
   lease.slot  = slot;
   lend_made++;
   if (!record_ffmpeg.push_video_lend(rec, &vid, &lease))
      retro_atomic_fetch_add_int(&lend_faults, 1);
   return true;
}

static bool lend_end(void)
{
   unsigned i;
   bool ok = !retro_atomic_load_acquire_int(&lend_faults) && lend_made
      && retro_atomic_load_acquire_int(&lend_back) == (int)lend_made;
   for (i = 0; i < LENDS; i++)
      free(lend_buf[i]);
   if (!ok)
      fprintf(stderr, "lent frames: %u lent, %d back, %d faults\n", lend_made,
            retro_atomic_load_acquire_int(&lend_back),
            retro_atomic_load_acquire_int(&lend_faults));
   return ok;
}

static int run(bool drop, bool rotated_dupes)
{
   struct record_params params;
   struct record_video_data vid;
   struct record_audio_data aud;
   uint32_t *fb  = (uint32_t*)malloc(W * H * sizeof(uint32_t));
   uint32_t *fbp = (uint32_t*)malloc((W + PAD) * H * sizeof(uint32_t));
   int16_t   pcm[800 * 3];
   void     *rec;
   unsigned  n;
   bool finalized;
   bool producer_failed = false;

   memset(&params, 0, sizeof(params));
   params.fps                        = FPS;
   params.samplerate                 = RATE;
   params.filename                   = OUT;
   params.audio_resampler            = "sinc";
   params.out_dims                   = VIDEO_SCALE_PACK(W, H);
   params.fb_dims                    = VIDEO_SCALE_PACK(W, H);
   params.channels                   = 2;
   params.video_record_scale_factor  = 1;
   params.video_stream_scale_factor  = 1;
   /* Drop mode with encoder threads of its own, to see them lowered */
   params.video_record_threads       = drop ? 2 : 1;
   params.aspect_ratio               = (float)W / H;
   params.preset                     = RECORD_CONFIG_TYPE_RECORDING_LOSSLESS_QUALITY;
   /* Rate conversion reads the queue in place, but for a block that
    * wraps: two channels never do, three do. */
   if (fault_mode == 12 || fault_mode == 14)
   {
      if (fault_mode == 14)
         params.channels = 3;
      params.samplerate = 47999;
      params.preset = RECORD_CONFIG_TYPE_RECORDING_MED_QUALITY;
   }
   params.pix_fmt                    = FFEMU_PIX_ARGB8888;
   params.allow_frame_drop           = drop;
   params.rotation                   = rotated_dupes ? 2 : 0;
   params.video_fifo_frames          = drop ? 8 : 32;
#ifdef PLAIN_RING
   if (!drop)
      params.video_fifo_frames = 11;
#endif

   remove(OUT);
   if (lend_frames && !lend_start())
      return 1;
   rec = record_ffmpeg.init(&params);
   if (!rec)
   {
      fprintf(stderr, "init failed (is libx264rgb available?)\n");
      return 1;
   }

#if defined(__linux__)
   if (drop && !threads_lowered())
   {
      fprintf(stderr, "drop mode: no encoder thread runs lowered\n");
      return 1;
   }
#endif

   stub_warn_calls = 0;
   stub_msg_calls  = 0;
   memset(pcm, 0, sizeof(pcm));
   for (n = 0; n < FRAMES; n++)
   {
      bool handled = false;
      {
         unsigned stride = (n & 1) ? W + PAD : W;
         uint32_t *pixels = (n & 1) ? fbp : fb;
         ptrdiff_t step = (ptrdiff_t)stride;
         if (n & 2)
         {
            pixels += (H - 1) * stride;
            step = -step;
         }
         paint(pixels, step, n);
         vid.data = pixels;
         vid.pitch = (int)(step * (ptrdiff_t)sizeof(uint32_t));
      }
      vid.dims    = VIDEO_SCALE_PACK(W, H);
      vid.is_dupe = rotated_dupes && n % 3 == 2;
      vid.rgba    = false;
      if (vid.is_dupe)
         vid.data = NULL;
      if (!fault_mode && !rotated_dupes && !drop && !n
            && !record_ffmpeg.push_video_readback(rec, vid.dims, &n,
               paint_readback, true))
         return 1;
      if (lend_frames && !vid.is_dupe)
         handled = lend_push(rec, n);
      else if (!fault_mode && !vid.is_dupe && !(n & 1))
         handled = record_ffmpeg.push_video_readback(rec, vid.dims, &n,
               paint_readback, false);
      if (!handled && !record_ffmpeg.push_video(rec, &vid))
      {
         if (fault_mode >= 14)
         {
            producer_failed = true;
            break;
         }
         fprintf(stderr, "push_video %u failed\n", n);
         return 1;
      }
      aud.data   = pcm;
      aud.frames = 800;
      if (!record_ffmpeg.push_audio(rec, &aud))
      {
         if (fault_mode >= 14)
         {
            producer_failed = true;
            break;
         }
         fprintf(stderr, "push_audio %u failed\n", n);
         return 1;
      }
   }
   if (drop && (stub_warn_calls || stub_msg_calls))
   {
      fprintf(stderr, "drop mode: %u warnings and %u on-screen messages"
            " while recording\n", stub_warn_calls, stub_msg_calls);
      return 1;
   }
   drain_oom_requested = fault_mode == 12 || fault_mode == 13;
   finalized = record_ffmpeg.finalize(rec);
   record_ffmpeg.free(rec);
   free(fb);
   free(fbp);
   if (lend_frames)
   {
      if (!lend_end())
         return 1;
      printf("[pass] %u of %u frames lent, all of them back\n", lend_made,
            FRAMES);
   }
   if (fault_mode == 12 || fault_mode == 13 || fault_mode == 15)
   {
      /* Neither the worker nor the drain needs a frame copy, nor the
       * drain one of the audio. */
      if ((fault_mode != 15 && !drain_oom_armed) || fault_writes || !finalized
            || fault_closes != 1 || !fault_closed)
      {
         fprintf(stderr, "fault %u: unexpected scratch allocation or finalize failure\n",
               fault_mode);
         return 1;
      }
      drain_oom_armed = false;
      if (fault_mode == 12)
      {
         remove(OUT);
         printf("[pass] draining resampled audio allocates nothing\n");
         return 0;
      }
   }
   else if (fault_mode)
   {
      remove(OUT);
      if (finalized || fault_closes != 1 || !fault_closed
            || (fault_mode >= 14 && !producer_failed)
            || ((fault_mode == 1 || fault_mode >= 4) && !fault_writes))
      {
         fprintf(stderr, "finalize fault %u: success=%d writes=%u closes=%u\n",
               fault_mode, finalized, fault_writes, fault_closes);
         return 1;
      }
      printf("[pass] finalize fault %u reported failure and closed output\n", fault_mode);
      return 0;
   }
   if (!finalized)
   {
      fprintf(stderr, "finalize failed\n");
      return 1;
   }

   /* Decode it back. */
   {
      AVFormatContext *fmt = NULL;
      AVCodecContext  *dec = NULL;
      const AVCodec   *codec;
      AVPacket        *pkt = av_packet_alloc();
      AVFrame         *frm = av_frame_alloc();
      int vstream = -1, i;
      int last = -1;
      unsigned got = 0;

      if (avformat_open_input(&fmt, OUT, NULL, NULL) < 0
            || avformat_find_stream_info(fmt, NULL) < 0)
      {
         fprintf(stderr, "cannot open %s\n", OUT);
         return 1;
      }
      for (i = 0; i < (int)fmt->nb_streams; i++)
         if (fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO)
            vstream = i;
      if (vstream < 0)
      {
         fprintf(stderr, "no video stream\n");
         return 1;
      }
      codec = avcodec_find_decoder(fmt->streams[vstream]->codecpar->codec_id);
      dec   = avcodec_alloc_context3(codec);
      avcodec_parameters_to_context(dec, fmt->streams[vstream]->codecpar);
      if (avcodec_open2(dec, codec, NULL) < 0)
      {
         fprintf(stderr, "cannot open decoder\n");
         return 1;
      }
      while (av_read_frame(fmt, pkt) >= 0 || (avcodec_send_packet(dec, NULL), 1))
      {
         int flushing = pkt->size == 0 && pkt->data == NULL;
         if (!flushing)
         {
            if (pkt->stream_index != vstream)
            {
               av_packet_unref(pkt);
               continue;
            }
            avcodec_send_packet(dec, pkt);
            av_packet_unref(pkt);
         }
         while (avcodec_receive_frame(dec, frm) == 0)
         {
            int n = drop ? frame_number(frm) : (int)got;
            if (drop)
            {
               /* In order, and at the pushed frame's own time. */
               double t = frm->best_effort_timestamp
                  * av_q2d(fmt->streams[vstream]->time_base);
               if (n <= last)
               {
                  fprintf(stderr, "frame %d after %d\n", n, last);
                  return 1;
               }
               if (t < n / FPS - 0.002 || t > n / FPS + 0.002)
               {
                  fprintf(stderr, "frame %d at %.4f s, want %.4f s\n",
                        n, t, n / FPS);
                  return 1;
               }
               last = n;
            }
            if (rotated_dupes && n % 3 == 2)
               n--;
            if (n < 0 || !check_frame(frm, (unsigned)n, rotated_dupes))
               return 1;
            got++;
            av_frame_unref(frm);
         }
         if (flushing)
            break;
      }
      if (drop ? (got == 0 || got >= FRAMES) : got != FRAMES)
      {
         fprintf(stderr, "decoded %u frames, pushed %u\n", got, FRAMES);
         return 1;
      }
      avcodec_free_context(&dec);
      avformat_close_input(&fmt);
      av_packet_free(&pkt);
      av_frame_free(&frm);
      if (drop)
         printf("[pass] drop mode: %u of %u frames kept, in order, "
               "pixel-exact, on time\n", got, FRAMES);
      else
         printf("[pass] %u frames through record_ffmpeg, all in order "
               "and pixel-exact\n", FRAMES);
   }
   remove(OUT);
   return 0;
}

/* A raw recording of frames the display turns a quarter: the output
 * is turned, and its aspect is the display's, which is already the
 * turned picture's - not that inverted again. */
static int geometry(void)
{
   unsigned dims;
   float aspect;

   /* 320x240 core frame, shown turned on a 3:4 display */
   dims = VIDEO_SCALE_PACK(320, 240);
   record_raw_geometry(&dims, &aspect, 1, 0.75f, false);
   if (dims != VIDEO_SCALE_PACK(240, 320) || aspect != 0.75f)
   {
      fprintf(stderr, "geometry: turned frame recorded %ux%u at %.3f,"
            " want 240x320 at 0.750\n", VIDEO_SCALE_W(dims),
            VIDEO_SCALE_H(dims), aspect);
      return 1;
   }
   /* No display aspect: the turned size decides */
   dims = VIDEO_SCALE_PACK(320, 240);
   record_raw_geometry(&dims, &aspect, 3, 0.0f, false);
   if (dims != VIDEO_SCALE_PACK(240, 320) || aspect != 0.75f)
   {
      fprintf(stderr, "geometry: turned size gives %ux%u at %.3f\n",
            VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims), aspect);
      return 1;
   }
   /* --size is kept as given, and its own shape is its aspect */
   dims = VIDEO_SCALE_PACK(640, 480);
   record_raw_geometry(&dims, &aspect, 1, 0.0f, true);
   if (dims != VIDEO_SCALE_PACK(640, 480) || aspect < 1.333f
         || aspect > 1.334f)
   {
      fprintf(stderr, "geometry: --size became %ux%u at %.3f\n",
            VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims), aspect);
      return 1;
   }
   /* Unturned: as it was */
   dims = VIDEO_SCALE_PACK(320, 240);
   record_raw_geometry(&dims, &aspect, 2, 1.25f, false);
   if (dims != VIDEO_SCALE_PACK(320, 240) || aspect != 1.25f)
   {
      fprintf(stderr, "geometry: half turn gives %ux%u at %.3f\n",
            VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims), aspect);
      return 1;
   }
   printf("[pass] raw recording geometry under rotation\n");
   return 0;
}

/* Opens and frees the driver: the choices made at init */
static int open_only(void)
{
   struct record_params params;
   void    *rec;
   unsigned frames = 0;
   double   mib    = 0.0;
   /* 16 MiB frames: 128 of them is twice the ceiling */
   const unsigned fw = 2048, fh = 2048;

   memset(&params, 0, sizeof(params));
   params.fps                        = FPS;
   params.samplerate                 = RATE;
   params.filename                   = OUT;
   params.audio_resampler            = "sinc";
   params.out_dims                   = VIDEO_SCALE_PACK(W, H);
   params.fb_dims                    = VIDEO_SCALE_PACK(fw, fh);
   params.channels                   = 2;
   params.video_record_scale_factor  = 1;
   params.video_stream_scale_factor  = 1;
   params.video_record_threads       = 1;
   params.aspect_ratio               = (float)W / H;
   params.preset                     = RECORD_CONFIG_TYPE_RECORDING_LOSSLESS_QUALITY;
   params.pix_fmt                    = FFEMU_PIX_ARGB8888;
   params.allow_frame_drop           = true;
   params.video_fifo_frames          = 128;

   stub_verbose   = true;
   stub_log_level = 0;
   remove(OUT);
   if (!(rec = record_ffmpeg.init(&params)))
   {
      fprintf(stderr, "open-only: init failed\n");
      return 1;
   }
   if (av_log_get_level() > AV_LOG_VERBOSE)
   {
      fprintf(stderr, "open-only: Debug logging asks libav* for level %d,"
            " past AV_LOG_VERBOSE\n", av_log_get_level());
      return 1;
   }
   if (     sscanf(stub_last_log, "[FFmpeg] Video queue: %u frames (%lf MiB)",
               &frames, &mib) != 2
         || mib > (sizeof(void*) > 4 ? 1024.0 : 256.0))
   {
      fprintf(stderr, "open-only: video queue %u frames, %.1f MiB, over"
            " the ceiling (%s)\n", frames, mib, stub_last_log);
      return 1;
   }
   record_ffmpeg.free(rec);
   stub_verbose   = false;
   stub_log_level = 1;
   remove(OUT);
   printf("[pass] open-only: a 128-frame queue of 16 MiB frames is %u"
         " frames (%.0f MiB); Debug logging stops at AV_LOG_VERBOSE\n",
         frames, mib);
   return 0;
}

/* The log lane: libav* lines built from several av_log() calls on
 * several threads at once come out whole, each from one thread. */
#define LOG_THREADS 6
#define LOG_LINES   400
#define LOG_PIECES  8
extern void (*stub_log_line)(const char *line);
static retro_atomic_int_t log_lines, log_bad;

static void log_capture(const char *line)
{
   const char *p = strstr(line, "] ");
   unsigned    k = 0, j, kk, jj;
   int         n;
   bool        ok = p != NULL;
   if (ok)
      p += 2;
   for (j = 0; ok && j < LOG_PIECES; j++)
   {
      if (sscanf(p, "%u.%u %n", &kk, &jj, &n) != 2 || jj != j
            || (j && kk != k))
         ok = false;
      else
      {
         k  = kk;
         p += n;
      }
   }
   if (!ok || *p)
      retro_atomic_fetch_add_int(&log_bad, 1);
   retro_atomic_fetch_add_int(&log_lines, 1);
}

static void log_thread(void *arg)
{
   unsigned k = (unsigned)(size_t)arg, i, j;
   for (i = 0; i < LOG_LINES; i++)
   {
      for (j = 0; j < LOG_PIECES; j++)
         av_log(NULL, AV_LOG_INFO, "%u.%u ", k, j);
      av_log(NULL, AV_LOG_INFO, "\n");
   }
}

static int log_lines_whole(void)
{
   struct record_params params;
   sthread_t *th[LOG_THREADS];
   void      *rec;
   unsigned   i;

   memset(&params, 0, sizeof(params));
   params.fps                        = FPS;
   params.samplerate                 = RATE;
   params.filename                   = OUT;
   params.audio_resampler            = "sinc";
   params.out_dims                   = VIDEO_SCALE_PACK(W, H);
   params.fb_dims                    = VIDEO_SCALE_PACK(W, H);
   params.channels                   = 2;
   params.video_record_scale_factor  = 1;
   params.video_stream_scale_factor  = 1;
   params.video_record_threads       = 1;
   params.aspect_ratio               = (float)W / H;
   params.preset                     = RECORD_CONFIG_TYPE_RECORDING_LOSSLESS_QUALITY;
   params.pix_fmt                    = FFEMU_PIX_ARGB8888;

   stub_verbose   = true;
   stub_log_level = 1;
   remove(OUT);
   if (!(rec = record_ffmpeg.init(&params)))
   {
      fprintf(stderr, "log lines: init failed\n");
      return 1;
   }
   retro_atomic_store_release_int(&log_lines, 0);
   retro_atomic_store_release_int(&log_bad, 0);
   stub_log_line = log_capture;
   for (i = 0; i < LOG_THREADS; i++)
      th[i] = sthread_create(log_thread, (void*)(size_t)i);
   for (i = 0; i < LOG_THREADS; i++)
      if (th[i])
         sthread_join(th[i]);
   stub_log_line = NULL;
   record_ffmpeg.free(rec);
   stub_verbose   = false;
   remove(OUT);
   if (     retro_atomic_load_acquire_int(&log_bad)
         || retro_atomic_load_acquire_int(&log_lines)
            != LOG_THREADS * LOG_LINES)
   {
      fprintf(stderr, "log lines: %d of %d lines spliced or cut, %d out\n",
            retro_atomic_load_acquire_int(&log_bad), LOG_THREADS * LOG_LINES,
            retro_atomic_load_acquire_int(&log_lines));
      return 1;
   }
   printf("[pass] log lines: %u threads' av_log() pieces come out as"
         " whole lines, each from one thread\n", LOG_THREADS);
   return 0;
}

#ifdef PLAIN_RING
/* Recording must also work without a double mapping. */
bool __wrap_retro_spsc_init_mirrored(retro_spsc_t *q, size_t min_capacity)
{
   return retro_spsc_init(q, min_capacity);
}
#endif

static int planar_recording(unsigned channels)
{
   struct record_params params = {0};
   struct record_audio_data aud;
   struct record_video_data vid;
   int16_t *pcm = (int16_t*)malloc(800 * channels * sizeof(int16_t));
   uint32_t *pixels = (uint32_t*)calloc(W * H, sizeof(uint32_t));
   void *rec;
   unsigned i, ch, n;
   bool ok = true;
   if (!pixels || !pcm) { free(pixels); free(pcm); return 1; }
   params.fps = FPS;
   params.samplerate = RATE;
   params.filename = OUT;
   params.audio_resampler = "sinc";
   params.out_dims = params.fb_dims = VIDEO_SCALE_PACK(W, H);
   params.channels = channels;
   params.video_record_scale_factor = params.video_stream_scale_factor = 1;
   params.video_record_threads = 1;
   params.video_fifo_frames = 8;
   params.aspect_ratio = (float)W / H;
   params.preset = RECORD_CONFIG_TYPE_RECORDING_MED_QUALITY;
   params.pix_fmt = FFEMU_PIX_ARGB8888;
   planar_channels = channels;
   planar_samples = 0;
   planar_mismatch = planar_signal_seen = false;
   rec = record_ffmpeg.init(&params);
   if (!rec) { free(pixels); free(pcm); planar_channels = 0; return 1; }
   for (i = 0; i < 800; i++)
      for (ch = 0; ch < channels; ch++)
         pcm[i * channels + ch] = (int16_t)((ch + 1) * 512);
   aud.data = pcm; aud.frames = 800;
   vid.data = pixels; vid.pitch = W * sizeof(uint32_t);
   vid.dims = VIDEO_SCALE_PACK(W, H); vid.is_dupe = false; vid.rgba = false;
   for (n = 0; n < 20; n++)
      if (!record_ffmpeg.push_video(rec, &vid) || !record_ffmpeg.push_audio(rec, &aud))
      { ok = false; break; }
   if (!record_ffmpeg.finalize(rec)) ok = false;
   record_ffmpeg.free(rec);
   if (planar_mismatch || !planar_signal_seen || (planar_samples < 15999 || planar_samples > 16001)) ok = false;
   planar_channels = 0;
   free(pixels);
   free(pcm);
   remove(OUT);
   if (!ok)
   {
      fprintf(stderr, "AAC planar recording: channels=%u samples=%u mismatch=%d\n", channels, planar_samples, planar_mismatch);
      return 1;
   }
   printf("[pass] AAC recording input: %u channels, %u samples per channel, correct planar proportions\n", channels, planar_samples);
   return 0;
}

int record_finalize_test_run(void);
int record_audio_growth_test_run(void);
int record_video_stride_test_run(void);

/* A recording freed with no finalize: its frames come back all the same */
static int lend_abandoned(void)
{
   struct record_params params;
   void *rec;
   unsigned n;
   memset(&params, 0, sizeof(params));
   params.fps                       = FPS;
   params.samplerate                = RATE;
   params.filename                  = OUT;
   params.audio_resampler           = "sinc";
   params.out_dims                  = VIDEO_SCALE_PACK(W, H);
   params.fb_dims                   = VIDEO_SCALE_PACK(W, H);
   params.channels                  = 2;
   params.video_record_scale_factor = 1;
   params.video_stream_scale_factor = 1;
   params.video_record_threads      = 1;
   params.aspect_ratio              = (float)W / H;
   params.preset                    = RECORD_CONFIG_TYPE_RECORDING_LOSSLESS_QUALITY;
   params.pix_fmt                   = FFEMU_PIX_ARGB8888;
   params.video_fifo_frames         = 8;
   if (!lend_start() || !(rec = record_ffmpeg.init(&params)))
      return 1;
   for (n = 0; n < LENDS; n++)
      if (!lend_push(rec, n))
         break;
   record_ffmpeg.free(rec);
   remove(OUT);
   if (!lend_end())
      return 1;
   printf("[pass] an abandoned recording hands its frames back\n");
   return 0;
}

#ifdef __linux__
/* A file that can grow no further, as on a full disk: the recorder says
 * that it is over while frames still come, and what was written plays */
static int full_disk(void)
{
   struct record_params params;
   struct record_video_data vid;
   struct rlimit old, now;
   AVFormatContext *fmt = NULL;
   AVPacket *pkt;
   uint32_t *fb         = (uint32_t*)malloc(W * H * sizeof(uint32_t));
   unsigned i, n, tries = 0, packets = 0;
   uint32_t noise       = 1;
   bool finalized;
   void *rec;

   memset(&params, 0, sizeof(params));
   memset(&vid, 0, sizeof(vid));
   params.fps                       = FPS;
   params.samplerate                = RATE;
   params.filename                  = OUT;
   params.audio_resampler           = "sinc";
   params.out_dims                  = VIDEO_SCALE_PACK(W, H);
   params.fb_dims                   = VIDEO_SCALE_PACK(W, H);
   params.channels                  = 2;
   params.video_record_scale_factor = 1;
   params.video_stream_scale_factor = 1;
   params.video_record_threads      = 1;
   params.aspect_ratio              = (float)W / H;
   params.preset                    = RECORD_CONFIG_TYPE_RECORDING_LOSSLESS_QUALITY;
   params.pix_fmt                   = FFEMU_PIX_ARGB8888;
   params.video_fifo_frames         = 8;
   signal(SIGXFSZ, SIG_IGN);
   getrlimit(RLIMIT_FSIZE, &old);
   now                              = old;
   now.rlim_cur                     = 400000;
   remove(OUT);
   if (!fb || !(rec = record_ffmpeg.init(&params)))
      return 1;
   setrlimit(RLIMIT_FSIZE, &now);
   vid.data  = fb;
   vid.dims  = VIDEO_SCALE_PACK(W, H);
   vid.pitch = W * sizeof(uint32_t);
   if (record_ffmpeg.ended(rec))
      return 1;
   for (n = 0; n < 2000 && !record_ffmpeg.ended(rec); n++)
   {
      struct record_audio_data aud;
      static const int16_t silence[2 * 800];
      for (i = 0; i < W * H; i++)
         fb[i] = (noise = noise * 1664525u + 1013904223u) >> 8;
      record_ffmpeg.push_video(rec, &vid);
      aud.data   = silence;
      aud.frames = 800;
      record_ffmpeg.push_audio(rec, &aud);
   }
   finalized = record_ffmpeg.finalize(rec);
   record_ffmpeg.free(rec);
   setrlimit(RLIMIT_FSIZE, &old);
   free(fb);
   if (n == 2000 || finalized)
   {
      fprintf(stderr, "full disk: %u frames taken, finalized=%d\n", n, finalized);
      return 1;
   }
   pkt = av_packet_alloc();
   if (avformat_open_input(&fmt, OUT, NULL, NULL) < 0)
      return 1;
   while (tries++ < 2000 && av_read_frame(fmt, pkt) >= 0)
   {
      packets++;
      av_packet_unref(pkt);
   }
   av_packet_free(&pkt);
   avformat_close_input(&fmt);
   remove(OUT);
   if (packets < 3)
   {
      fprintf(stderr, "full disk: only %u packets left\n", packets);
      return 1;
   }
   printf("[pass] a full disk ends the recording at frame %u, %u packets play\n",
         n, packets);
   return 0;
}
#endif

/* A codec that takes no interleaved 16-bit samples, at the core's own
 * rate: its format is not to be replaced once it is resolved. */
static int planar_codec_opens(void)
{
   struct record_params params;
   void *rec;
   FILE *f = fopen("planar_codec.cfg", "w");
   if (!f)
      return 1;
   fputs("vcodec = \"libx264rgb\"\nacodec = \"alac\"\n"
         "format = \"matroska\"\npix_fmt = \"bgr24\"\n", f);
   fclose(f);
   memset(&params, 0, sizeof(params));
   params.fps                       = FPS;
   params.samplerate                = RATE;
   params.filename                  = OUT;
   params.config                    = "planar_codec.cfg";
   params.audio_resampler           = "sinc";
   params.out_dims                  = VIDEO_SCALE_PACK(W, H);
   params.fb_dims                   = VIDEO_SCALE_PACK(W, H);
   params.channels                  = 2;
   params.video_record_scale_factor = 1;
   params.video_stream_scale_factor = 1;
   params.aspect_ratio              = (float)W / H;
   params.pix_fmt                   = FFEMU_PIX_ARGB8888;
   params.video_fifo_frames         = 8;
   rec = record_ffmpeg.init(&params);
   if (rec)
   {
      record_ffmpeg.finalize(rec);
      record_ffmpeg.free(rec);
   }
   remove("planar_codec.cfg");
   remove(OUT);
   if (!rec)
      return 1;
   printf("[pass] a planar 16-bit codec opens at the core's rate\n");
   return 0;
}

int main(void)
{
   producer_thread_id = sthread_get_current_thread_id();
   if (record_video_stride_test_run() || record_audio_growth_test_run()
         || record_finalize_test_run())
      return 1;
   if (     geometry() || open_only() || log_lines_whole()
         || run(false, false) || run(true, false) || run(false, true))
      return 1;
   lend_frames = true;
   if (     run(false, false) || run(true, false) || run(false, true)
         || lend_abandoned())
      return 1;
   lend_frames = false;
   for (fault_mode = 1; fault_mode <= 15; fault_mode++)
   {
#ifndef PLAIN_RING
      if (fault_mode == 13 || fault_mode == 15)
         continue;
#endif
      fault_writes = fault_closes = 0;
      fault_closed = false;
      if (run(false, false))
         return 1;
   }
   fault_mode = 0;
#ifdef __linux__
   if (full_disk())
      return 1;
#endif
   if (planar_codec_opens())
      return 1;
   if (planar_recording(1) || planar_recording(2)
         || planar_recording(3) || planar_recording(6))
      return 1;
   printf("ALL OK\n");
   return 0;
}
