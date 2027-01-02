/* media_core -- built-in media player core (WebM/MP4).
 *
 * A dependency-free movie player built entirely on libretro-common.
 * WebM files decode through rwebm (demuxer), rvp9 and, when
 * available, rvp8; MP4 files (when rmp4 is built in) play through the
 * rmp4_video stream glue, which drives H.264 (rh264), VP9 and VP8
 * tracks with display-order reordering and colr-driven conversion.
 * Intended for builds without FFmpeg or MPV -- consoles and other
 * minimal targets -- where it acts as the built-in media player.
 *
 * Audio tracks (Opus via ropus, Vorbis via rvorbis, AAC via raac, and
 * Matroska DTS core via the optional native decoder) play through the
 * audio_transfer demuxed path when the decoders are built in;
 * emission is paced by the presented video
 * frame's timestamp, which keeps A/V in sync without a separate
 * clock.  Files without a supported audio track fall back to silence
 * to keep frame pacing driven by the audio callback.  VP9 superframes
 * and invisible (non-shown) VP8/VP9 frames are handled.
 */

#include <stdio.h>
#include <stdint.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include <libretro.h>
#include <retro_miscellaneous.h>
#include <streams/file_stream.h>
#include <formats/data_transfer.h>
#include <streams/data_transfer_file.h>
#include <streams/file_stream.h>
#include <formats/rwebm.h>
#include <formats/rwebm_video.h>
#include <formats/rvp9.h>
#include <formats/image.h>
#include <formats/image_yuv_blit.h>
#ifdef HAVE_RAV1
#include <formats/rav1_frame.h>
#endif
#include <features/features_cpu.h>
#ifdef HAVE_RWMA
#include <file/file_path.h>
#include <string/stdstring.h>
#include <audio/conversion/float_to_s16.h>
#endif

#ifdef HAVE_RMP4
#include <formats/rmp4.h>
#include <formats/rmp4_video.h>
/* rh264 is built as part of the mp4 stack; with it present, Matroska
 * H.264 tracks (V_MPEG4/ISO/AVC) decode too. */
#define MEDIA_HAVE_H264 1
#include <formats/rh264.h>
#endif

#if defined(HAVE_ROPUS) || defined(HAVE_RVORBIS) || defined(HAVE_RAAC) || defined(HAVE_RWMA) || defined(HAVE_RDTS_DECODER) || defined(HAVE_RMP3) || defined(HAVE_RLPCM)
#define MEDIA_HAVE_AUDIO 1
#include <formats/audio.h>
#endif

/* Keep a residency margin behind the earliest unread packet. */
#define MEDIA_DISCARD_MARGIN (4 * 1024 * 1024)

/* How far the progressive fill is allowed to run ahead of the
 * consumed position.  Together with the discard margin this is the
 * playback residency bound: fill stalls at the lookahead, discard
 * trims behind the margin, and a file of any size plays inside the
 * window.  Seeks lift the gate (the pending-seek machinery must
 * reach its target). */
#define MEDIA_FILL_LOOKAHEAD (16 * 1024 * 1024)

#ifdef RARCH_INTERNAL
#include "internal_cores.h"
#define MEDIA_CORE_PREFIX(s) libretro_media_##s
#else
#define MEDIA_CORE_PREFIX(s) s
#endif

#ifdef HAVE_RWEBP
#include <formats/rvp8.h>
#endif

#include "media_hw.h"
#ifdef HAVE_RAVI
#include <formats/ravi.h>
#include <formats/rmp3.h>
#include <formats/rmpeg4_video.h>
#endif
#ifdef HAVE_RDVDPLAYER
#include <media/dvd_media.h>
#include <file/file_path.h>
#include <string/stdstring.h>
#endif

#define MEDIA_AUDIO_RATE 48000
#define MEDIA_AUDIO_CHUNK 256

#ifdef HAVE_RMP4
enum media_mp4_seek_state
{
   MEDIA_MP4_SEEK_NONE,
   MEDIA_MP4_SEEK_SCAN,
   MEDIA_MP4_SEEK_DECODE,
   MEDIA_MP4_SEEK_PRESENT,
   MEDIA_MP4_SEEK_BLANK
};
#endif

#ifdef MEDIA_HAVE_AUDIO
/* Opus packet duration in 48 kHz frames from the TOC (RFC 6716 s3):
 * used to compute the exact decodable total so container end trimming
 * (DiscardPadding) can clamp emission. */
static int64_t media_opus_pkt_frames(const uint8_t *d, size_t n)
{
   static const int16_t fs[32] = {
      480, 960, 1920, 2880, 480, 960, 1920, 2880,   /* SILK NB/MB      */
      480, 960, 1920, 2880,                         /* SILK WB         */
      480, 960, 480, 960,                           /* hybrid          */
      120, 240, 480, 960, 120, 240, 480, 960,       /* CELT NB/WB      */
      120, 240, 480, 960, 120, 240, 480, 960        /* CELT SWB/FB     */
   };
   int count;
   if (!n)
      return 0;
   switch (d[0] & 3)
   {
      case 0: count = 1; break;
      case 3: count = n >= 2 ? (d[1] & 0x3F) : 0; break;
      default: count = 2; break;
   }
   return (int64_t)fs[d[0] >> 3] * count;
}
#endif

static retro_log_printf_t MEDIA_CORE_PREFIX(log_cb);
static retro_video_refresh_t MEDIA_CORE_PREFIX(video_cb);
static retro_audio_sample_t MEDIA_CORE_PREFIX(audio_cb);
static retro_audio_sample_batch_t MEDIA_CORE_PREFIX(audio_batch_cb);
static retro_input_poll_t MEDIA_CORE_PREFIX(input_poll_cb);
static retro_input_state_t MEDIA_CORE_PREFIX(input_state_cb);
static retro_environment_t MEDIA_CORE_PREFIX(environ_cb);

#ifdef MEDIA_HAVE_AUDIO
struct media_audio_time
{
   int64_t pts, source, end, media, prior_end;
   int continued;
};
#endif

typedef struct
{
   uint8_t     *file_buf;
   int64_t      file_len;
   /* Progressive source: the file arrives through a data_transfer
    * while playback runs (MP4 today; the native WebM path fills it to
    * completion at load).  file_buf borrows the transfer's stable
    * buffer. */
   data_transfer_t *dt;
   int discarded;             /* pages were released behind playback */
   int          fill_warned;         /* short-read logged once          */
   rwebm_t     *webm;
   rwebm_video_stream_t *webmvs;
#ifdef HAVE_RAV1
   rav1_sequence_t av1_sequence;
#endif
   int          webm_hw_required;
   int64_t      webm_hw_shown;
   int64_t      webm_seek_slot;
   int          webm_step;
   int          webm_restore_clock;
   int          webm_cpu_resume;
   int          webm_prefetched;
   video_hw_frame_t hw_frame;
   int          hw_video;
   int64_t      hw_restart_ns;
   int          hw_started;
   int          hw_restart;
#ifdef HAVE_RMP4
   int64_t      mp4_prefetch_ns, mp4_prefetch_start_ns;
   int mp4_audio_only;
   rmp4_video_stream_t *mp4vs;       /* video stream when playing MP4   */
   int          mp4_hw_required;
   int          mp4_restoring, mp4_cpu_resume;
   int          mp4_prefetched, mp4_prefetching, mp4_prefetch_count;
   int          mp4_prefetch_discard, mp4_prefetch_last;
#endif
   int          vtrack;              /* video track index               */
   enum rwebm_codec codec;
   rvp9_dec    *vp9;
#ifdef HAVE_RWEBP
   rvp8_video  *vp8;
#endif
#ifdef MEDIA_HAVE_H264
   rh264_video *h264;
   int          wait_key;            /* prediction chain broken: hold  */
#endif
#ifdef HAVE_RAVI
   ravi_movie avi_start, avi_cursor;
   rmpeg4_video_t *avi_decoder;
   const uint8_t *avi_packet;
   size_t avi_remaining;
   rmp3 *avi_mp3;
   uint8_t *avi_audio;
   double avi_phase;
#endif
   uint32_t    *fb;                  /* XRGB8888 output                 */
   unsigned     width, height;
   double       fps;
   int          eof;
   int16_t     *silence;
   size_t       silence_frames;
#ifdef MEDIA_HAVE_AUDIO
   void        *actx;                /* audio_transfer context          */
   enum audio_type_enum atype;
   int          atrack;              /* audio track index, -1 = none    */
   uint8_t     *apkts;               /* concatenated audio packets
                                        (arena base; re-read after
                                        every ensure)                   */
   data_transfer_arena_t aark;       /* growable storage for codecs using
                                        concatenated packets; DTS borrows
                                        file spans instead             */
   uint32_t    *asizes;
   struct media_audio_time *atimes;
#ifdef HAVE_RDTS_DECODER
   size_t      *aoffsets;            /* borrowed DTS packet spans in file_buf */
#endif
   size_t       amapped, amap_bytes, atime_cursor;
   int64_t      araw_frames, asource, atime_bias, atime_end;
   int          atime_ready, atime_failed;
   size_t       aorigin_scan, aorigin_bytes;
   int64_t      avorbis_origin;
   int          aorigin_ready;
#ifdef HAVE_RMP4
   rmp4_t      *agather;             /* persistent audio-gather demuxer
                                        for the progressive MP4 path    */
   int          agtrack;
#endif
   size_t       apkts_used;
   size_t       anpkts,     anpkts_cap;
   int64_t      atoc;                /* opus TOC frame sum so far       */
   int64_t      apreskip;
   int64_t      adiscard_ns;         /* webm DiscardPadding sum         */
   uint64_t     atrim_left;          /* owner-side trim beyond codec pre-skip */
   uint64_t     atrim;               /* container start trim (frames)   */
   unsigned     ach;                 /* decoded channels (1 or 2)       */
#ifdef HAVE_RDTS_DECODER
   float       *dts_pcm;             /* bounded multichannel downmix input */
   float        dts_matrix[8][2];
   unsigned     dts_channels;
#endif
   unsigned     arate;
   int64_t      apos;                /* frames emitted so far           */
   int64_t      atotal;              /* emit clamp; <0 = no clamp       */
   int          aeof;
#ifdef HAVE_RWMA
   float       *wma_pcm;
   int32_t      wma_matrix[8][2];
   int16_t     *wma_s16;
   retro_audio_sample_batch_float_t wma_batch;
   size_t       wma_ready, wma_offset, wma_want;
   unsigned     wma_phase;
   int          wma_audio_only;
#endif
#endif
   rwebm_t     *wgather;             /* progressive native path: one
                                        persistent gather walking both
                                        tracks - video timestamps into
                                        vts, audio packets into the
                                        blob - as far as the fill has
                                        reached                         */
   int          nvts_cap;
   int          vts_unsorted;        /* out-of-order arrival this pump  */
   int64_t      pending_seek_ns;     /* seek awaiting input or decoder
                                        capacity; <0 means none         */
   int64_t      vpts_ns;             /* pts of the last presented frame */
   int64_t      play_ns;             /* wall clock: one frame interval
                                        per retro_run.  Presentation is
                                        paced against it, so variable
                                        frame rate files repeat or drop
                                        frames to keep real time        */
   int64_t      frame_ns;            /* 1e9 / announced fps             */
   int64_t     *vts;                 /* video display timestamps, sorted
                                        (display order); pacing schedule
                                        for the demuxed path            */
   int          nvts;
   int64_t      vshown;              /* display slots presented so far;
                                        under H.264 reordering the pts
                                        clock runs ahead, so restoring a
                                        position is slot-based          */
   int64_t      dur_ns;              /* stream duration, 0 if unknown   */
   unsigned     last_input;          /* previous frame's buttons        */
   int          seeking;             /* suppress presentation           */
   rwebm_video_hdr_tone_t tone;
   int          pix10;               /* frontend accepted XRGB2101010   */
   int          planes_shown;        /* the picture up went to the planes
                                        sink, not p->fb                 */
} media_player_t;

#if defined(HAVE_RMP4) && defined(MEDIA_HAVE_AUDIO)
static void media_mp4_audio_pump(media_player_t *p);
#endif
static void media_native_pump(media_player_t *p);
static int media_ts_cmp(const void *a, const void *b);

static media_player_t media_player;
static media_hw_refresh_t media_hw_refresh;
static void *media_hw_user;
static media_hw_refresh_t media_planes_refresh;
static void *media_planes_user;
static int media_send_planes(media_player_t *p,
      const uint8_t *y, unsigned ys, const uint8_t *u, const uint8_t *v,
      unsigned uvs, unsigned w, unsigned h, unsigned yuv);

#ifdef RARCH_INTERNAL
bool libretro_media_set_video_hw_refresh(media_hw_refresh_t cb, void *user)
#else
bool media_set_video_hw_refresh(media_hw_refresh_t cb, void *user)
#endif
{
   if (media_player.dt || media_player.webm
#ifdef HAVE_RMP4
         || media_player.mp4vs
#endif
      )
      return false;
   media_hw_refresh = cb;
   media_hw_user = user;
   return true;
}

#ifdef RARCH_INTERNAL
bool libretro_media_set_video_planes_refresh(media_hw_refresh_t cb, void *user)
#else
bool media_set_video_planes_refresh(media_hw_refresh_t cb, void *user)
#endif
{
   if (media_player.dt || media_player.webm
#ifdef HAVE_RMP4
         || media_player.mp4vs
#endif
      )
      return false;
   media_planes_refresh = cb;
   media_planes_user    = user;
   return true;
}

#ifdef MEDIA_HAVE_AUDIO
/* A current packet prefix is not an audio end. MP4 knows the eventual
 * packet count, so a short audio track can still finish before the file. */
static bool media_audio_may_grow(media_player_t *p)
{
   if (!p->dt || data_transfer_complete(p->dt)
         || data_transfer_failed(p->dt) || data_transfer_capped(p->dt))
      return false;
#ifdef HAVE_RMP4
   if (p->agather)
   {
      uint32_t count = 0;
      rmp4_track_pts(p->agather, p->agtrack, &count);
      return p->anpkts < count;
   }
#endif
   return true;
}
static bool media_audio_ns_frames(int64_t ns, unsigned rate, int64_t *frames);

/* An MP4 edit and codec pre-skip address the same original sample
 * clock. Apply their maximum, not their sum; AAC/Vorbis setup has no
 * built-in pre-skip. The decoder has already handled Opus's portion. */
static int64_t media_audio_trim_frames(media_player_t *p)
{
   const uint64_t maximum = (~(uint64_t)0) >> 1;
   int64_t trim;
   if (p->atrim > maximum || p->apreskip < 0)
   { p->atime_failed = 1; return 0; }
   trim = (int64_t)p->atrim;
   if (p->atype == AUDIO_TYPE_VORBIS && trim && p->actx)
   {
      unsigned walked;
      for (walked = 0; !p->aorigin_ready && p->aorigin_scan < p->anpkts
            && walked < 256; walked++)
      {
         size_t i = p->aorigin_scan;
         int frames = audio_transfer_demuxed_packet_frames(p->actx, p->atype,
               p->apkts + p->aorigin_bytes, p->asizes[i], i);
         if (frames < 0) { p->atime_failed = 1; return 0; }
         if (frames)
         {
            /* Overlap priming consumes media time but emits no PCM.
             * A trim is relative to that first producing packet's PTS. */
            if (!media_audio_ns_frames(p->atimes[i].pts, p->arate, &p->avorbis_origin))
            { p->atime_failed = 1; return 0; }
            p->aorigin_ready = 1;
         }
         p->aorigin_bytes += p->asizes[p->aorigin_scan++];
      }
      if (!p->aorigin_ready && p->aorigin_scan == p->anpkts && !media_audio_may_grow(p))
         p->aorigin_ready = 1;
      if (p->avorbis_origin < 0 && trim > (int64_t)maximum + p->avorbis_origin)
      { p->atime_failed = 1; return 0; }
      trim = p->avorbis_origin < trim ? trim - p->avorbis_origin : 0;
   }
   if (p->atype == AUDIO_TYPE_OPUS && p->apreskip > trim) trim = p->apreskip;
   return trim;
}

static void media_audio_trim_reset(media_player_t *p)
{
   int64_t trim = media_audio_trim_frames(p);
   p->atrim_left = 0;
   if (p->atype == AUDIO_TYPE_VORBIS) p->atrim_left = (uint64_t)trim;
   else if (p->atype == AUDIO_TYPE_OPUS && trim > p->apreskip)
      p->atrim_left = (uint64_t)(trim - p->apreskip);
}

/* DTS borrows packet spans from the stable prefix. The core owns both
 * the metadata arrays and source residency, and refreshes bindings after
 * metadata growth. Other codecs retain their concatenated packet adapter. */
static bool media_audio_bind(media_player_t *p, void *decoder,
      const void *setup, size_t setup_size)
{
#ifdef HAVE_RDTS_DECODER
   if (p->atype == AUDIO_TYPE_DTS)
   {
      if (setup_size) return false;
      return audio_transfer_set_demuxed_spans(decoder, p->atype, p->file_buf,
            (size_t)p->file_len, p->aoffsets, p->asizes, p->anpkts);
   }
#endif
   return audio_transfer_set_demuxed_ptr(decoder, p->atype, setup, setup_size,
         p->apkts, p->apkts_used, p->asizes, p->anpkts);
}

static const uint8_t *media_audio_packet_data(media_player_t *p, size_t index, size_t offset)
{
#ifdef HAVE_RDTS_DECODER
   if (p->atype == AUDIO_TYPE_DTS) return p->file_buf + p->aoffsets[index];
#endif
   (void)index;
   return p->apkts + offset;
}

/* Packet metadata grows under the core owner; borrowed decoder bindings are
 * refreshed by the pump after a successful append. */
static bool media_audio_packet_reserve(media_player_t *p)
{
   size_t cap;
   uint32_t *sizes;
   struct media_audio_time *times;
#ifdef HAVE_RDTS_DECODER
   size_t *offsets = NULL;
#endif
   if (p->atime_failed) goto failed;
   if (p->anpkts < p->anpkts_cap) return true;
   cap = p->anpkts_cap ? p->anpkts_cap : 2048;
   if (cap > (size_t)-1 / 2 / sizeof(*times)) goto failed;
   cap *= 2;
   sizes = (uint32_t*)malloc(cap * sizeof(*sizes));
   times = (struct media_audio_time*)malloc(cap * sizeof(*times));
#ifdef HAVE_RDTS_DECODER
   if (p->atype == AUDIO_TYPE_DTS) offsets = (size_t*)malloc(cap * sizeof(*offsets));
   if (p->atype == AUDIO_TYPE_DTS && !offsets)
   { free(sizes); free(times); goto failed; }
#endif
   if (!sizes || !times)
   {
#ifdef HAVE_RDTS_DECODER
      free(offsets);
#endif
      free(sizes); free(times); goto failed;
   }
   if (p->anpkts)
   {
      memcpy(sizes, p->asizes, p->anpkts * sizeof(*sizes));
      memcpy(times, p->atimes, p->anpkts * sizeof(*times));
#ifdef HAVE_RDTS_DECODER
      if (offsets) memcpy(offsets, p->aoffsets, p->anpkts * sizeof(*offsets));
#endif
   }
   free(p->asizes); free(p->atimes);
   p->asizes = sizes; p->atimes = times;
#ifdef HAVE_RDTS_DECODER
   free(p->aoffsets); p->aoffsets = offsets;
#endif
   /* A later append can fail before the pump's final growth update.
    * Refresh borrowed table pointers immediately, even at old count. */
   if (p->actx)
   {
      const void *setup = NULL;
      size_t size = 0;
      if (p->wgather)
      {
         const rwebm_track *at = rwebm_get_track(p->wgather, p->atrack);
         setup = at->codec_private; size = at->codec_private_size;
      }
#ifdef HAVE_RMP4
      else if (p->agather)
      {
         const rmp4_track *at = rmp4_get_track(p->agather, p->agtrack);
         setup = at->codec_private; size = at->codec_private_size;
      }
#endif
      if (!media_audio_bind(p, p->actx, setup, size)) goto failed;
   }
   p->anpkts_cap = cap;
   return true;
failed:
   p->atime_failed = 1;
   return false;
}

static bool media_audio_ns_frames(int64_t ns, unsigned rate, int64_t *frames)
{
   const int64_t maximum = (int64_t)((~(uint64_t)0) >> 1);
   int64_t seconds = ns / 1000000000;
   int64_t fraction = (ns % 1000000000) * (int64_t)rate;
   fraction = (fraction + (fraction >= 0 ? 500000000 : -500000000)) / 1000000000;
   if (!rate || seconds > maximum / rate || seconds < -maximum / rate)
      return false;
   seconds *= rate;
   if ((fraction > 0 && seconds > maximum - fraction)
         || (fraction < 0 && seconds < -maximum - fraction)) return false;
   *frames = seconds + fraction;
   return true;
}

/* Packet timestamps are quantised, but cumulative codec sample counts
 * are exact. Snap only rounding jitter; retain real discontinuities. A
 * fixed metadata slice bounds each query over a newly grown prefix. */
static int media_audio_map(media_player_t *p)
{
   const int64_t maximum = (int64_t)((~(uint64_t)0) >> 1);
   int origin_before = p->aorigin_ready;
   int64_t trim = media_audio_trim_frames(p);
   int64_t jitter = (int64_t)p->arate / 1000 + 1;
   unsigned walked;
   if (p->atype == AUDIO_TYPE_VORBIS && p->atrim)
   {
      if (!p->aorigin_ready) return p->atime_failed ? -1 : 0;
      if (!origin_before) p->atrim_left = (uint64_t)trim;
   }
   if (p->atime_failed || p->apreskip < 0
         || (p->atype != AUDIO_TYPE_OPUS && p->atrim > (uint64_t)maximum)) goto failed;
   for (walked = 0; p->amapped < p->anpkts && walked < 256; walked++)
   {
      struct media_audio_time *t = &p->atimes[p->amapped];
      int frames = audio_transfer_demuxed_packet_frames(p->actx, p->atype,
            media_audio_packet_data(p, p->amapped, p->amap_bytes),
            p->asizes[p->amapped], p->amapped);
      int64_t pts, skip, start, anchor;
      if (frames < 0 || p->araw_frames > maximum - frames
            || !media_audio_ns_frames(t->pts, p->arate, &pts)) goto failed;
      t->source = p->araw_frames > trim ? p->araw_frames - trim : 0;
      p->araw_frames += frames;
      t->end = p->araw_frames > trim ? p->araw_frames - trim : 0;
      t->prior_end = p->atime_end;
      t->media = p->atime_end;
      skip = trim > p->araw_frames - frames ? trim - (p->araw_frames - frames) : 0;
      if (skip > frames) skip = frames;
      if (t->end > t->source)
      {
         if (pts > maximum - skip) goto failed;
         start = pts + skip;
         if (!p->atime_ready)
         {
            if (p->atype == AUDIO_TYPE_VORBIS) anchor = start;
            else if (!media_audio_ns_frames(p->atimes[0].pts, p->arate, &anchor)
                  || anchor > maximum - trim) goto failed;
            /* MP4 sample-table times still include the edit-list
             * priming samples. WebM already subtracts CodecDelay. */
#ifdef HAVE_RMP4
            if (p->agather)
            {
               const rmp4_track *at = rmp4_get_track(p->agather, p->agtrack);
               int64_t delay;
               if (p->atype == AUDIO_TYPE_VORBIS && p->atrim)
                  anchor = p->avorbis_origin > (int64_t)p->atrim
                     ? p->avorbis_origin - (int64_t)p->atrim : 0;
               if (!media_audio_ns_frames(at->presentation_delay_ns, p->arate, &delay)
                     || delay < 0 || anchor > maximum - delay) goto failed;
               anchor += delay;
            }
            else
#endif
               anchor += trim;
            if (anchor >= -jitter && anchor <= jitter) anchor = 0;
            if ((start < 0 && anchor > maximum + start)
                  || (start > 0 && anchor < -maximum + start)) goto failed;
            p->atime_bias = anchor - start;
            p->atime_ready = 1;
         }
         if ((p->atime_bias > 0 && start > maximum - p->atime_bias)
               || (p->atime_bias < 0 && start < -maximum - p->atime_bias)) goto failed;
         start += p->atime_bias;
         if (t->continued || (start >= p->atime_end - jitter
                  && start - jitter <= p->atime_end)) start = p->atime_end;
         t->media = start;
         if (start > maximum - (t->end - t->source)) goto failed;
         if (start + (t->end - t->source) > p->atime_end)
            p->atime_end = start + (t->end - t->source);
      }
      p->amap_bytes += p->asizes[p->amapped++];
   }
#ifdef HAVE_RDTS_DECODER
   if (p->atype == AUDIO_TYPE_DTS && p->amapped == p->anpkts
         && !media_audio_may_grow(p))
   {
      int64_t padding;
      if (p->adiscard_ns < 0 || !media_audio_ns_frames(p->adiscard_ns, p->arate, &padding))
         goto failed;
      p->atotal = p->araw_frames > padding ? p->araw_frames - padding : 0;
   }
#endif
   return p->amapped == p->anpkts;
failed:
   p->atime_failed = 1;
   return -1;
}

static int64_t media_audio_timeline_total(media_player_t *p)
{
   size_t lo = 0, hi = p->amapped;
   struct media_audio_time *t;
   int64_t end;
   if (p->atotal < 0 || !hi || p->amapped != p->anpkts) return -1;
   while (lo < hi)
   {
      size_t mid = lo + (hi - lo) / 2;
      if (p->atimes[mid].end < p->atotal) lo = mid + 1;
      else hi = mid;
   }
   if (lo == p->amapped)
      end = p->atime_end;
   else
   {
      t = &p->atimes[lo];
      end = p->atotal < t->end ? p->atotal : t->end;
      if (end < t->source) end = t->source;
      end = t->media + (end - t->source);
      if (end < t->prior_end) end = t->prior_end;
   }
#ifdef HAVE_RMP4
   if (p->agather)
   {
      const rmp4_track *track = rmp4_get_track(p->agather, p->agtrack);
      int64_t length, delay;
      if (track && track->presentation_duration_ns >= 0
            && media_audio_ns_frames(track->presentation_duration_ns,
               p->arate, &length)
            && media_audio_ns_frames(track->presentation_delay_ns,
               p->arate, &delay)
            && delay >= 0 && length >= 0 && length <= INT64_MAX - delay
            && end > delay + length)
         end = delay + length;
   }
#endif
   return end;
}

/* Read mono/stereo into the caller's output. Multichannel DTS needs one
 * bounded heap span, then folds directly into the caller's stereo output. */
static int media_audio_decode(media_player_t *p, int16_t *out, size_t want, size_t *got)
{
#ifdef HAVE_RDTS_DECODER
   if (p->dts_channels)
   {
      size_t i;
      unsigned lane, side;
      int result;
      if (want > MEDIA_AUDIO_CHUNK) want = MEDIA_AUDIO_CHUNK;
      result = audio_transfer_read_f32(p->actx, p->atype, p->dts_pcm, want, got);
      for (i = 0; i < *got; i++) for (side = 0; side < 2; side++)
      {
         float value = 0;
         for (lane = 0; lane < p->dts_channels; lane++)
            value += p->dts_pcm[i * p->dts_channels + lane] * p->dts_matrix[lane][side];
         value *= 32768;
         value += value >= 0 ? 0.5f : -0.5f;
         if (value > 32767) value = 32767;
         if (value < -32768) value = -32768;
         out[2 * i + side] = (int16_t)value;
      }
      return result;
   }
#endif
   return audio_transfer_read_s16(p->actx, p->atype, out, want, got);
}

static bool media_audio_channels(media_player_t *p)
{
#ifdef HAVE_RDTS_DECODER
   if (p->atype == AUDIO_TYPE_DTS && p->ach > 2 && p->ach <= 6)
   {
      if (!audio_transfer_stereo_matrix_f32(p->actx, p->atype, p->dts_matrix))
         return false;
      p->dts_pcm = (float*)malloc(MEDIA_AUDIO_CHUNK * p->ach * sizeof(float));
      if (!p->dts_pcm) return false;
      p->dts_channels = p->ach;
      p->ach = 2;
   }
#endif
   return p->ach >= 1 && p->ach <= 2 && p->arate;
}

/* One shared reader for playback and seek. apos is the presentation
 * position; asource is the decoder position. A positive jump emits
 * silence; a negative jump discards only the overlapping source frames.
 * No decoder call crosses a packet timing boundary. */
static int media_audio_read(media_player_t *p, int16_t *out, size_t want, size_t *got)
{
   unsigned walked;
   int mapped;
   *got = 0;
#if defined(HAVE_RMP4) && (defined(HAVE_RMP3) || defined(HAVE_RLPCM) || defined(HAVE_RWMA))
   /* Indexed transfers own their sample cursor. */
   if (p->atype == AUDIO_TYPE_MP3 || p->atype == AUDIO_TYPE_LPCM || p->atype == AUDIO_TYPE_WMA)
      return media_audio_decode(p, out, want, got);
#endif
   mapped = media_audio_map(p);
   if (mapped < 0) return AUDIO_PROCESS_ERROR_END;
   if (!mapped && p->atime_cursor >= p->amapped) return AUDIO_PROCESS_NEXT;
   for (walked = 0; walked < 16; walked++)
   {
      struct media_audio_time *t;
      int64_t end, position;
      size_t count;
      int ret;
      /* Keep trim beyond codec pre-skip in the core owner, preserving
       * each decoder's prediction/overlap history while discarding. */
      if (p->atrim_left)
      {
         size_t dropped = 0;
         count = p->atrim_left < (uint64_t)want ? (size_t)p->atrim_left : want;
         ret = media_audio_decode(p, out, count, &dropped);
         p->atrim_left -= dropped;
         if (ret != AUDIO_PROCESS_NEXT || !dropped) return ret;
         continue;
      }
      if (p->atime_cursor >= p->amapped)
         return mapped ? AUDIO_PROCESS_END : AUDIO_PROCESS_NEXT;
      t = &p->atimes[p->atime_cursor];
      end = t->end;
      if (p->atotal >= 0 && end > p->atotal) end = p->atotal;
      if (p->asource >= end)
      {
         p->atime_cursor++;
         continue;
      }
      position = t->media + (p->asource - t->source);
      if (position > p->apos)
      {
         count = position - p->apos < (int64_t)want
            ? (size_t)(position - p->apos) : want;
         memset(out, 0, count * p->ach * sizeof(*out));
         *got = count;
         return AUDIO_PROCESS_NEXT;
      }
      count = end - p->asource < (int64_t)want ? (size_t)(end - p->asource) : want;
      if (position < p->apos && position > p->apos - (int64_t)count)
         count = (size_t)(p->apos - position);
      ret = media_audio_decode(p, out, count, got);
      p->asource += (int64_t)*got;
      if (position == p->apos) return ret;
      *got = 0;
      if (ret != AUDIO_PROCESS_NEXT) return ret;
   }
   return AUDIO_PROCESS_NEXT;
}

#endif

static void media_drop_hw(media_player_t *p)
{
   if (p->hw_frame.image)
      video_hw_frame_abandon(&p->hw_frame);
   memset(&p->hw_frame, 0, sizeof(p->hw_frame));
   p->webm_prefetched = 0;
#ifdef HAVE_RMP4
   p->mp4_prefetched = p->mp4_prefetching = p->mp4_prefetch_count = 0;
   p->mp4_prefetch_ns = p->mp4_prefetch_start_ns = 0;
   p->mp4_prefetch_discard = -1;
   p->mp4_prefetch_last = 0;
   p->mp4_cpu_resume = 0;
#endif
}

static void media_close_webm_hw(media_player_t *p)
{
   media_drop_hw(p);
   if (p->webmvs)
      rwebm_video_stream_close(p->webmvs);
   p->webmvs = NULL;
   p->webm_cpu_resume = 0;
   p->hw_video = 0;
}

static void media_rewind_webm_hw(media_player_t *p)
{
   media_drop_hw(p);
   p->webm_cpu_resume = 0;
   if (p->webmvs)
   {
      rwebm_video_stream_rewind(p->webmvs);
      p->hw_video = rwebm_video_stream_set_hw(p->webmvs, 0);
      if (!p->hw_video)
         media_close_webm_hw(p);
   }
   p->webm_hw_shown = 0;
   p->webm_seek_slot = -1;
   p->webm_step = 0;
}

#ifdef RARCH_INTERNAL
void libretro_media_suspend_video_hw(void)
#else
void media_suspend_video_hw(void)
#endif
{
   media_player_t *p = &media_player;
   if ((!p->webm || (p->codec != RWEBM_CODEC_VP9
            && !p->webm_hw_required))
#ifdef HAVE_RMP4
         && !p->mp4vs
#endif
      )
      return;
   p->hw_restart_ns = p->vpts_ns;
   p->hw_restart = 1;
   if (p->webm_hw_required)
      p->webm_seek_slot = p->vshown > 0 ? p->vshown - 1 : 0;
   media_drop_hw(p);
#ifdef HAVE_RMP4
   if (p->mp4vs)
      rmp4_video_stream_stop_hw(p->mp4vs);
#endif
   media_close_webm_hw(p);
   p->hw_video = p->hw_started = 0;
}

#ifdef HAVE_RMP4
/* The hardware decoder cannot go on: the movie plays on in software,
 * from the key frame before the picture that is next. The last picture
 * stays up meanwhile. False when there is no software to turn to. */
static bool media_mp4_leave_hw(media_player_t *p)
{
   if (!p->hw_video || p->mp4_hw_required
         || rmp4_video_stream_completed(p->mp4vs))
      return false;
   if (MEDIA_CORE_PREFIX(log_cb))
      MEDIA_CORE_PREFIX(log_cb)(RETRO_LOG_WARN,
            "[media] The hardware decoder cannot go on, continuing in software.\n");
#ifdef RARCH_INTERNAL
   libretro_media_suspend_video_hw();
#else
   media_suspend_video_hw();
#endif
   /* not to be tried again until the video driver is another */
   p->hw_started   = 1;
   p->planes_shown = 1;
#ifdef RARCH_INTERNAL
   libretro_media_video_hw_ready();
#else
   media_video_hw_ready();
#endif
   return !p->eof;
}
#endif

static bool media_make_framebuffer(media_player_t *p, bool blank)
{
   if (!blank && (p->webm_hw_required
#ifdef HAVE_RMP4
            || p->mp4_hw_required
#endif
         ))
      return false;
   if (p->fb)
   {
      if (blank)
         memset(p->fb, 0, (size_t)p->width * p->height * sizeof(*p->fb));
      return true;
   }
   if (!p->width || !p->height
         || (size_t)p->width > SIZE_MAX / sizeof(uint32_t) / p->height)
      return false;
   p->fb = (uint32_t*)calloc((size_t)p->width * p->height,
         sizeof(uint32_t));
#ifdef HAVE_RMP4
   if (p->fb && p->mp4vs)
      rmp4_video_stream_set_output(p->mp4vs, p->fb);
#endif
   return p->fb != NULL;
}

/* The picture up, again: from p->fb, or the frontend's copy of the
 * last planes it took. */
static void media_hold_picture(media_player_t *p)
{
   if (p->planes_shown)
      MEDIA_CORE_PREFIX(video_cb)(NULL, p->width, p->height, 0);
   else
      MEDIA_CORE_PREFIX(video_cb)(p->fb, p->width, p->height,
            p->width * sizeof(uint32_t));
}

static void media_present_hw(media_player_t *p)
{
   if (p->hw_frame.image && media_hw_refresh(media_hw_user, &p->hw_frame))
   {
      memset(&p->hw_frame, 0, sizeof(p->hw_frame));
#ifdef HAVE_RMP4
      p->mp4_cpu_resume = 0;
#endif
   }
#ifdef HAVE_RMP4
   if (p->mp4vs && p->mp4_cpu_resume && p->fb)
      MEDIA_CORE_PREFIX(video_cb)(p->fb, p->width, p->height,
            p->width * sizeof(uint32_t));
   else
#endif
      MEDIA_CORE_PREFIX(video_cb)(NULL, p->width, p->height, 0);
}

#ifdef HAVE_RMP4
static void media_prefetch_mp4(media_player_t *p, int64_t target)
{
   int64_t started;
   unsigned budget = 32;
   if (!p->hw_video
         || p->eof || !p->vshown || p->seeking || p->mp4_restoring
         || p->pending_seek_ns >= 0)
      return;
   if (p->hw_frame.image)
   {
      if (!p->mp4_prefetched || p->mp4_prefetch_last
            || p->vpts_ns > target
            || p->mp4_prefetch_ns > target - p->vpts_ns)
         return;
      video_hw_frame_abandon(&p->hw_frame);
      memset(&p->hw_frame, 0, sizeof(p->hw_frame));
      p->mp4_prefetched = 0;
   }
   if (!p->mp4_prefetching)
   {
      p->mp4_prefetching = 1;
      p->mp4_prefetch_ns = p->mp4_prefetch_start_ns = 0;
      p->mp4_prefetch_count = 0;
      /* A foreground output retry already owns a non-discard packet. */
      p->mp4_prefetch_discard = rmp4_video_stream_wait_reason(p->mp4vs)
            == RMP4_VIDEO_WAIT_DECODER ? 0 : -1;
   }
   started = cpu_features_get_time_usec();
   do
   {
      int duration = 0, ret;
      if (p->mp4_prefetch_discard < 0)
      {
         int64_t end = rmp4_video_stream_next_end_time_ns(p->mp4vs);
         p->mp4_prefetch_last = end < 0;
         p->mp4_prefetch_discard = end >= 0 && end <= target;
      }
      ret = p->mp4_prefetch_discard
         ? rmp4_video_stream_discard(p->mp4vs, &duration)
         : rmp4_video_stream_skip(p->mp4vs, &duration);
      if (ret == 2) return;
      if (ret != 1)
      {
         if (media_mp4_leave_hw(p))
            return;
         p->eof = 1;
         p->mp4_prefetching = 0;
         return;
      }
      p->mp4_prefetch_start_ns = p->mp4_prefetch_ns;
      if ((int64_t)duration * 1000000 > INT64_MAX - p->mp4_prefetch_ns)
         p->mp4_prefetch_ns = INT64_MAX;
      else
         p->mp4_prefetch_ns += (int64_t)duration * 1000000;
      p->mp4_prefetch_count++;
      if (!p->mp4_prefetch_discard)
      {
         if (!rmp4_video_stream_hw_frame(p->mp4vs, &p->hw_frame))
         {
            p->eof = 1;
            p->mp4_prefetching = 0;
            return;
         }
         p->mp4_prefetched = 1;
         p->mp4_prefetch_discard = -1;
         if (p->mp4_prefetch_last || p->vpts_ns > target
               || p->mp4_prefetch_ns > target - p->vpts_ns)
            return;
         video_hw_frame_abandon(&p->hw_frame);
         memset(&p->hw_frame, 0, sizeof(p->hw_frame));
         p->mp4_prefetched = 0;
      }
      p->mp4_prefetch_discard = -1;
   } while (--budget && cpu_features_get_time_usec() - started < 4000);
}

static void media_present_mp4(media_player_t *p, int have)
{
   if (!p->hw_video)
   {
      const uint8_t *planes[3];
      unsigned strides[3], w, h, yuv;
      /* the decoder's planes, lent, to the planes sink; no new picture
       * holds the one up */
      if (     have && media_planes_refresh
            && rmp4_video_stream_planes(p->mp4vs, planes, strides,
               &w, &h, &yuv)
            && media_send_planes(p, planes[0], strides[0], planes[1],
               planes[2], strides[1], w, h, yuv) >= 0)
         return;
      if (!have && p->planes_shown)
      {
         MEDIA_CORE_PREFIX(video_cb)(NULL, p->width, p->height, 0);
         return;
      }
      p->planes_shown = 0;
      if (!media_make_framebuffer(p, false))
      {
         p->eof = 1;
         MEDIA_CORE_PREFIX(video_cb)(NULL, p->width, p->height, 0);
         MEDIA_CORE_PREFIX(environ_cb)(RETRO_ENVIRONMENT_SHUTDOWN, NULL);
         return;
      }
      if (have)
         rmp4_video_stream_render(p->mp4vs);
      MEDIA_CORE_PREFIX(video_cb)(p->fb, p->width, p->height,
            p->width * sizeof(uint32_t));
      return;
   }
   if (have && !p->hw_frame.image)
      rmp4_video_stream_hw_frame(p->mp4vs, &p->hw_frame);
   media_present_hw(p);
}
#endif

static void media_prefetch_webm(media_player_t *p)
{
   int64_t started = cpu_features_get_time_usec();
   unsigned budget = 32;
   if (!p->webmvs || !p->hw_video || p->hw_frame.image || p->eof
         || p->webm_seek_slot >= 0 || p->webm_restore_clock || p->seeking
         || p->pending_seek_ns >= 0)
      return;
   do
   {
      int ret, skipped;
      if (!p->webm_step)
         p->webm_step = p->webm_hw_shown < p->vshown ? 2 : 1;
      skipped = p->webm_step == 2;
      if (skipped)
         ret = rwebm_video_stream_skip(p->webmvs, NULL);
      else if (rwebm_video_stream_next(p->webmvs, NULL))
         ret = 1;
      else
         ret = rwebm_video_stream_waiting(p->webmvs) ? 2 : 0;
      if (ret == 2)
         return;
      p->webm_step = 0;
      if (ret != 1)
      {
         p->eof = 1;
         return;
      }
      p->webm_hw_shown++;
      if (!skipped)
      {
         if (!rwebm_video_stream_hw_frame(p->webmvs, &p->hw_frame))
         {
            p->eof = 1;
            return;
         }
         if (p->webm_hw_shown > p->vshown)
         {
            p->webm_prefetched = 1;
            return;
         }
         video_hw_frame_abandon(&p->hw_frame);
         memset(&p->hw_frame, 0, sizeof(p->hw_frame));
      }
   } while (--budget && cpu_features_get_time_usec() - started < 4000);
}

/* -------------------------------------------------------------------- */
/* I420 -> XRGB8888.  Coefficients follow the Colour                     */
/* element's MatrixCoefficients; untagged content defaults to BT.601     */
/* below 720 lines and BT.709 at or above (industry convention).         */
/* -------------------------------------------------------------------- */
static const int16_t media_coef_601[4]  = { 409, 100, 208, 516 };
static const int16_t media_coef_709[4]  = { 459,  55, 136, 541 };
static const int16_t media_coef_2020[4] = { 431,  48, 167, 548 };
static const int16_t media_full_601[4] = { 359, 88, 183, 454 };
static const int16_t media_full_709[4] = { 403, 48, 120, 475 };
static const int16_t media_full_2020[4] = { 377, 42, 146, 482 };

static const int16_t *media_yuv_coefs(unsigned matrix, unsigned height)
{
   switch (matrix)
   {
      case 1:          return media_coef_709;
      case 5: case 6:  return media_coef_601;
      case 9: case 10: return media_coef_2020;
      default:         return height >= 720 ? media_coef_709 : media_coef_601;
   }
}

static INLINE uint32_t media_yuv_px(int y, int u, int v, const int16_t *k,
      int full)
{
   int c = full ? 256 * y + 128 : 298 * (y - 16) + 128;
   int r = (c + k[0] * (v - 128)) >> 8;
   int g = (c - k[1] * (u - 128) - k[2] * (v - 128)) >> 8;
   int b = (c + k[3] * (u - 128)) >> 8;
   if (r < 0) r = 0; else if (r > 255) r = 255;
   if (g < 0) g = 0; else if (g > 255) g = 255;
   if (b < 0) b = 0; else if (b > 255) b = 255;
   return 0xff000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8)
      | (uint32_t)b;
}

/* Widen an already-blitted XRGB8888 buffer to XRGB2101010 in place (each
 * channel 8 -> 10 bits via << 2). Used when the frontend was told the format
 * is XRGB2101010 but the decoded stream turned out to be 8-bit (VP8, or VP9
 * profile 0), so the presented buffer matches the announced format. */
static void media_expand_8888_to_2101010(uint32_t *dst, unsigned stride,
      unsigned w, unsigned h)
{
   unsigned yy, xx;
   for (yy = 0; yy < h; yy++)
   {
      uint32_t *dr = dst + (size_t)yy * stride;
      for (xx = 0; xx < w; xx++)
      {
         uint32_t px = dr[xx];
         uint32_t r8 = (px >> 16) & 0xff;
         uint32_t g8 = (px >>  8) & 0xff;
         uint32_t b8 =  px        & 0xff;
         dr[xx] = ((r8 << 2) << 20)
                | ((g8 << 2) << 10)
                |  (b8 << 2)
                | 0xC0000000u;
      }
   }
}

static void media_blit_yuv(uint32_t *dst, unsigned dst_stride,
      unsigned w, unsigned h,
      const uint8_t *y, int ys, const uint8_t *u, const uint8_t *v, int uvs,
      unsigned matrix, int cvsh, int full)
{
   const int16_t *k = media_yuv_coefs(matrix, h);
   unsigned i, j;
   /* 4:2:0 in BT.601 or BT.709: the shared converter's vectorised rows */
   if (cvsh && k != media_coef_2020)
   {
      image_yuv_420_to_rgb32(dst, dst_stride, y, (unsigned)ys, u, (unsigned)uvs,
            v, (unsigned)uvs, 1, w, h,
            (k == media_coef_709 ? IMAGE_YUV_FLAG_BT709 : 0)
            | (full ? IMAGE_YUV_FLAG_FULL_RANGE : 0));
      return;
   }
   if (full)
      k = k == media_coef_709 ? media_full_709
         : (k == media_coef_2020 ? media_full_2020 : media_full_601);
   for (j = 0; j < h; j++)
   {
      const uint8_t *yr = y + j * ys;
      const uint8_t *ur = u + (j >> cvsh) * uvs;
      const uint8_t *vr = v + (j >> cvsh) * uvs;
      uint32_t *dr      = dst + (size_t)j * dst_stride;
      for (i = 0; i < w; i++)
         dr[i] = media_yuv_px(yr[i], ur[i >> 1], vr[i >> 1], k, full);
   }
}

/* 4:2:0: two luma rows share a chroma row. */
static void media_blit_i420(uint32_t *dst, unsigned dst_stride,
      unsigned w, unsigned h,
      const uint8_t *y, int ys, const uint8_t *u, const uint8_t *v, int uvs,
      unsigned matrix, int full)
{
   media_blit_yuv(dst, dst_stride, w, h, y, ys, u, v, uvs, matrix, 1, full);
}

/* A software frame's 8-bit 4:2:0 planes, lent for the call, to the
 * planes sink in the RGB blit's place, so the frontend's GPU converts
 * them: 1 shown, 0 not taken now (the last frame stays up), -1 no
 * sink to take them, or a matrix it does not speak (BT.2020) - blit. */
static int media_send_planes(media_player_t *p,
      const uint8_t *y, unsigned ys, const uint8_t *u, const uint8_t *v,
      unsigned uvs, unsigned w, unsigned h, unsigned yuv)
{
   video_hw_frame_t f;
   if (!media_planes_refresh || !media_planes_refresh(media_planes_user, NULL))
      return -1;
   memset(&f, 0, sizeof(f));
   f.planes[0]   = y;
   f.planes[1]   = u;
   f.planes[2]   = v;
   f.strides[0]  = ys;
   f.strides[1]  = f.strides[2] = uvs;
   f.chroma_step = 1;
   f.width       = w;
   f.height      = h;
   f.pixfmt      = IMAGE_PIXFMT_I420;
   f.yuv         = yuv;
   if (!media_planes_refresh(media_planes_user, &f))
   {
      MEDIA_CORE_PREFIX(video_cb)(NULL, p->width, p->height, 0);
      return 0;
   }
   p->planes_shown = 1;
   MEDIA_CORE_PREFIX(video_cb)(NULL, p->width, p->height, 0);
   return 1;
}

static int media_present_planes(media_player_t *p,
      const uint8_t *y, int ys, const uint8_t *u, const uint8_t *v, int uvs,
      unsigned w, unsigned h, unsigned matrix, int full)
{
   const int16_t *k = media_yuv_coefs(matrix, h);
   if (k == media_coef_2020)
      return -1;
   return media_send_planes(p, y, (unsigned)ys, u, v, (unsigned)uvs, w, h,
         (k == media_coef_709 ? IMAGE_YUV_FLAG_BT709 : 0)
         | (full ? IMAGE_YUV_FLAG_FULL_RANGE : 0));
}

/* -------------------------------------------------------------------- */
/* VP9 superframe index (spec annex B): an encoded chunk may carry       */
/* several frames (invisible alt-refs plus one shown frame) followed by  */
/* an index whose marker byte 0b110xxxxx appears at both ends.           */
/* Returns the number of frames and their sizes; 1 frame = whole chunk.  */
/* -------------------------------------------------------------------- */
static int media_vp9_superframe(const uint8_t *data, size_t size,
      size_t *sizes, int max_frames)
{
   uint8_t marker;
   int frames, bytes_per_size, i, k;
   size_t index_size, total;
   const uint8_t *x;

   if (size < 2)
      goto whole;
   marker = data[size - 1];
   if ((marker & 0xe0) != 0xc0)
      goto whole;
   frames         = (marker & 0x7) + 1;
   bytes_per_size = ((marker >> 3) & 0x3) + 1;
   index_size     = 2 + (size_t)frames * bytes_per_size;
   if (size < index_size || data[size - index_size] != marker)
      goto whole;
   if (frames > max_frames)
      goto whole;
   x     = data + size - index_size + 1;
   total = 0;
   for (i = 0; i < frames; i++)
   {
      size_t sz = 0;
      for (k = 0; k < bytes_per_size; k++)
         sz |= (size_t)*x++ << (k * 8);
      sizes[i] = sz;
      total   += sz;
   }
   if (total > size - index_size)
      goto whole;
   return frames;

whole:
   sizes[0] = size;
   return 1;
}

static int media_packet_shown(media_player_t *p, const rwebm_packet *pkt)
{
#ifdef HAVE_RAV1
   if (p->codec == RWEBM_CODEC_AV1)
   {
      rav1_obu_t obu;
      size_t offset = 0;
      int shown = 0;
      while (rav1_obu_next(&obu, pkt->data, pkt->size, &offset, true) == 1)
      {
         if (obu.type == 1)
         {
            if (!rav1_sequence_parse(&p->av1_sequence, obu.payload,
                     obu.payload_size))
               return 0;
         }
         else if (obu.type == 3 || obu.type == 6)
         {
            rav1_frame_prefix_t prefix;
            rav1_bits_t bits;
            memset(&bits, 0, sizeof(bits));
            bits.data = obu.payload;
            bits.size = obu.payload_size;
            if (!rav1_frame_prefix_parse(&prefix, &bits, &p->av1_sequence,
                     obu.temporal_id, obu.spatial_id, obu.type == 6))
               return 0;
            if (prefix.show_existing || prefix.show_frame)
               shown = 1;
         }
      }
      return shown;
   }
#endif
   if (p->codec == RWEBM_CODEC_VP8)
      return pkt->size && (pkt->data[0] & 0x10);
   if (p->codec == RWEBM_CODEC_VP9)
   {
      size_t sizes[8], offset = 0;
      int i, n = media_vp9_superframe(pkt->data, pkt->size, sizes, 8);
      for (i = 0; i < n; i++)
      {
         unsigned profile;
         if (!sizes[i] || sizes[i] > pkt->size - offset)
            return 1;
         profile = ((pkt->data[offset] >> 5) & 1)
               | (((pkt->data[offset] >> 4) & 1) << 1);
         if (profile == 3 || (pkt->data[offset] & 0x0a))
            return 1;
         offset += sizes[i];
      }
      return 0;
   }
   return 1;
}

/* -------------------------------------------------------------------- */
/* Decode one demuxed packet; present the shown picture if any.          */
/* Returns 1 when a picture was presented, 0 otherwise, -1 on error.     */
/* -------------------------------------------------------------------- */
static int media_present_vp9(media_player_t *p, int show)
{
   const rvp9_fb *fb = &p->vp9->fbs[show];
   unsigned w = (unsigned)fb->w < p->width  ? (unsigned)fb->w : p->width;
   unsigned h = (unsigned)fb->h < p->height ? (unsigned)fb->h : p->height;
   if (p->seeking)   /* discarded during a seek: skip the conversion */
      return 1;
   if (p->vp9->hd.bit_depth == 10)
   {
      const rwebm_track *ct = rwebm_get_track(p->webm, p->vtrack);
      unsigned peak = video_color_tonemap_peak_nits(
            ct ? ct->transfer_characteristics : 0,
            ct ? ct->max_cll : 0, ct ? &ct->mastering : NULL);
      if (ct && ct->transfer_characteristics == 16
            && (!p->tone.ready || p->tone.peak != peak))
         rwebm_video_hdr_tone_init(&p->tone, peak);
      if (p->pix10)
         rwebm_video_blit_i420_10bit_tone(p->fb, p->width, w, h,
            (const uint16_t*)fb->y, p->vp9->ys,
            (const uint16_t*)fb->u, (const uint16_t*)fb->v, p->vp9->uvs,
            ct ? ct->matrix_coefficients : 0,
            ct ? ct->transfer_characteristics : 0,
            ct ? ct->colour_range : 0,
            peak, ct ? ct->primaries : 0, &p->tone);
      else
         rwebm_video_blit_i420_hbd_tone(p->fb, p->width, w, h,
            (const uint16_t*)fb->y, p->vp9->ys,
            (const uint16_t*)fb->u, (const uint16_t*)fb->v, p->vp9->uvs,
            ct ? ct->matrix_coefficients : 0,
            ct ? ct->transfer_characteristics : 0,
            ct ? ct->colour_range : 0,
            peak, ct ? ct->primaries : 0, 0, &p->tone);
   }
   else
      {
         const rwebm_track *ct = rwebm_get_track(p->webm, p->vtrack);
         int full = ct && ct->colour_range ? ct->colour_range == 2
               : p->vp9->hd.color_range;
         if (     p->vp9->hd.subsampling_x && p->vp9->hd.subsampling_y
               && media_present_planes(p, fb->y, p->vp9->ys, fb->u, fb->v,
                  p->vp9->uvs, w, h, ct ? ct->matrix_coefficients : 0,
                  full) >= 0)
            return 1;
         media_blit_i420(p->fb, p->width, w, h, fb->y, p->vp9->ys, fb->u, fb->v,
            p->vp9->uvs, ct ? ct->matrix_coefficients : 0, full);
         if (p->pix10)
            media_expand_8888_to_2101010(p->fb, p->width, w, h);
      }
   p->planes_shown = 0;
   MEDIA_CORE_PREFIX(video_cb)(p->fb, w, h, p->width * sizeof(uint32_t));
   return 1;
}

static int media_decode_packet(media_player_t *p, const rwebm_packet *pkt)
{
   if (p->codec == RWEBM_CODEC_VP9)
   {
      size_t sizes[8];
      const uint8_t *frame = pkt->data;
      int nf     = media_vp9_superframe(pkt->data, pkt->size, sizes, 8);
      int i, r, show, last_show = -1;
      for (i = 0; i < nf; i++)
      {
         r = rvp9_decode_frame(p->vp9, frame, sizes[i], &show);
         if (r < 0)
         {
            if (r == -15 && sizes[i] > 0)
            {
               /* Unsupported profile: name it instead of a bare error.
                * Frame byte 0: marker(2) profile_low profile_high ... */
               unsigned b0      = frame[0];
               unsigned profile = ((b0 >> 5) & 1) | (((b0 >> 4) & 1) << 1);
               const char *desc = (profile >= 2)
                  ? "10/12-bit; used by HDR streams"
                  : "8-bit 4:4:4/4:2:2";
               if (MEDIA_CORE_PREFIX(log_cb))
                  MEDIA_CORE_PREFIX(log_cb)(RETRO_LOG_ERROR,
                     "[media] VP9 profile %u (%s) is not supported; "
                     "only profile 0 (8-bit 4:2:0) can be decoded.\n",
                     profile, desc);
               if (MEDIA_CORE_PREFIX(environ_cb))
               {
                  struct retro_message msg;
                  msg.msg    = (profile >= 2)
                     ? "10-bit/HDR VP9 (profile 2) is not supported"
                     : "This VP9 profile is not supported";
                  msg.frames = 240;
                  MEDIA_CORE_PREFIX(environ_cb)(
                     RETRO_ENVIRONMENT_SET_MESSAGE, &msg);
               }
            }
            else if (MEDIA_CORE_PREFIX(log_cb))
               MEDIA_CORE_PREFIX(log_cb)(RETRO_LOG_ERROR,
                  "[media] VP9 decode error %d.\n", r);
            return -1;
         }
         if (show >= 0)
            last_show = show;
         frame += sizes[i];
      }
      if (last_show >= 0)
         return media_present_vp9(p, last_show);
      return 0;
   }
#ifdef HAVE_RWEBP
   if (p->codec == RWEBM_CODEC_VP8)
   {
      const uint8_t *y, *u, *v;
      int ys, uvs, w, h, cw, ch;
      /* VP8 frame tag: bit 4 of byte 0 is show_frame. */
      int shown = pkt->size > 0 && (pkt->data[0] & 0x10);
      if (rvp8_video_decode(p->vp8, pkt->data, pkt->size) != 0)
      {
         if (MEDIA_CORE_PREFIX(log_cb))
            MEDIA_CORE_PREFIX(log_cb)(RETRO_LOG_ERROR,
               "[media] VP8 decode error.\n");
         return -1;
      }
      if (!shown)
         return 0;
      y = rvp8_video_plane(p->vp8, 0, &ys, &w, &h);
      u = rvp8_video_plane(p->vp8, 1, &uvs, &cw, &ch);
      v = rvp8_video_plane(p->vp8, 2, &uvs, &cw, &ch);
      if (!y || !u || !v)
         return -1;
      if ((unsigned)w > p->width)  w = (int)p->width;
      if ((unsigned)h > p->height) h = (int)p->height;
      if (p->seeking)   /* discarded during a seek: skip conversion */
         return 1;
      {
         const rwebm_track *ct = rwebm_get_track(p->webm, p->vtrack);
         if (media_present_planes(p, y, ys, u, v, uvs, (unsigned)w,
                  (unsigned)h, ct ? ct->matrix_coefficients : 0, 0) >= 0)
            return 1;
         media_blit_i420(p->fb, p->width, (unsigned)w, (unsigned)h, y, ys, u, v, uvs,
            ct ? ct->matrix_coefficients : 0, 0);
         if (p->pix10)
            media_expand_8888_to_2101010(p->fb, p->width,
               (unsigned)w, (unsigned)h);
      }
      p->planes_shown = 0;
      MEDIA_CORE_PREFIX(video_cb)(p->fb, (unsigned)w, (unsigned)h,
         p->width * sizeof(uint32_t));
      return 1;
   }
#endif
#ifdef MEDIA_HAVE_H264
   if (p->codec == RWEBM_CODEC_H264)
   {
      const uint8_t *y, *u, *v;
      int ys, uvs, w, h, cw, ch, dec;
      /* Mirrors the mp4 glue: rh264 hands pictures out in display
       * order; if a frame in a prediction chain fails to decode the
       * following inter frames would drift, so hold on the last good
       * picture until the next key frame restarts the chain. */
      if (p->wait_key && !pkt->keyframe)
         return 0;
      dec = rh264_video_decode(p->h264, pkt->data, pkt->size);
      if (dec < 0)
      {
         if (pkt->keyframe)
         {
            if (MEDIA_CORE_PREFIX(log_cb))
               MEDIA_CORE_PREFIX(log_cb)(RETRO_LOG_ERROR,
                  "[media] H.264 key frame decode error.\n");
            return -1;
         }
         p->wait_key = 1;
         return 0;
      }
      p->wait_key = 0;
      if (dec == 0)     /* consumed; picture held for reordering */
         return 0;
      y = rh264_video_plane(p->h264, 0, &ys,  &w,  &h);
      u = rh264_video_plane(p->h264, 1, &uvs, &cw, &ch);
      v = rh264_video_plane(p->h264, 2, &uvs, &cw, &ch);
      if (!y || !u || !v)
         return -1;
      if ((unsigned)w > p->width)  w = (int)p->width;
      if ((unsigned)h > p->height) h = (int)p->height;
      if (p->seeking)   /* discarded during a seek: skip conversion */
         return 1;
      {
         const rwebm_track *ct = rwebm_get_track(p->webm, p->vtrack);
         if (     cw < w && ch < h && rh264_video_bit_depth(p->h264) == 8
               && media_present_planes(p, y, ys, u, v, uvs, (unsigned)w,
                  (unsigned)h, ct ? ct->matrix_coefficients : 0, 0) >= 0)
            return 1;
         media_blit_yuv(p->fb, p->width, (unsigned)w, (unsigned)h, y, ys, u, v, uvs,
            ct ? ct->matrix_coefficients : 0,
               (ch < h) ? 1 : 0, 0);
         if (p->pix10)
            media_expand_8888_to_2101010(p->fb, p->width,
               (unsigned)w, (unsigned)h);
      }
      p->planes_shown = 0;
      MEDIA_CORE_PREFIX(video_cb)(p->fb, (unsigned)w, (unsigned)h,
         p->width * sizeof(uint32_t));
      return 1;
   }
#endif
   return -1;
}

#ifdef MEDIA_HAVE_H264
/* Display reordering can leave the last few pictures queued inside the
 * H.264 decoder at end of stream; present one per call.  Returns 1
 * when a picture was presented. */
static int media_drain_h264(media_player_t *p)
{
   const uint8_t *y, *u, *v;
   int ys, uvs, w, h, cw, ch;
   if (!p->h264 || rh264_video_drain(p->h264) != 0)
      return 0;
   y = rh264_video_plane(p->h264, 0, &ys,  &w,  &h);
   u = rh264_video_plane(p->h264, 1, &uvs, &cw, &ch);
   v = rh264_video_plane(p->h264, 2, &uvs, &cw, &ch);
   if (!y || !u || !v)
      return 0;
   if ((unsigned)w > p->width)  w = (int)p->width;
   if ((unsigned)h > p->height) h = (int)p->height;
   if (p->seeking)
      return 1;
   {
      const rwebm_track *ct = rwebm_get_track(p->webm, p->vtrack);
      if (     cw < w && ch < h && rh264_video_bit_depth(p->h264) == 8
            && media_present_planes(p, y, ys, u, v, uvs, (unsigned)w,
               (unsigned)h, ct ? ct->matrix_coefficients : 0, 0) >= 0)
         return 1;
      media_blit_yuv(p->fb, p->width, (unsigned)w, (unsigned)h, y, ys, u, v, uvs,
         ct ? ct->matrix_coefficients : 0,
         (ch < h) ? 1 : 0, 0);
      if (p->pix10)
         media_expand_8888_to_2101010(p->fb, p->width,
            (unsigned)w, (unsigned)h);
   }
   p->planes_shown = 0;
   MEDIA_CORE_PREFIX(video_cb)(p->fb, (unsigned)w, (unsigned)h,
      p->width * sizeof(uint32_t));
   return 1;
}
#endif

static int media_ts_cmp(const void *a, const void *b)
{
   int64_t x = *(const int64_t*)a, y = *(const int64_t*)b;
   return x < y ? -1 : x > y ? 1 : 0;
}

static size_t media_native_consumed(media_player_t *p)
{
   size_t consumed = p->webmvs
         ? rwebm_video_stream_consumed(p->webmvs) : rwebm_consumed(p->webm);
   if (p->wgather)
   {
      size_t gathered = rwebm_consumed(p->wgather);
      if (gathered < consumed)
         consumed = gathered;
   }
#if defined(MEDIA_HAVE_AUDIO) && defined(HAVE_RDTS_DECODER)
   if (p->actx && !p->aeof && p->atype == AUDIO_TYPE_DTS)
   {
      size_t audio = audio_transfer_buffer_tell(p->actx, p->atype);
      if (audio < consumed) consumed = audio;
   }
#endif
   return consumed;
}

static int media_native_inert(void *user, size_t lo, size_t hi)
{
   return data_transfer_prefix_inert((data_transfer_t*)user, lo, hi);
}

static size_t media_native_read_end(media_player_t *p)
{
   size_t lo, hi, end;
   if (p->webmvs) rwebm_video_stream_read_span(p->webmvs, &lo, &hi);
   else rwebm_read_span(p->webm, &lo, &hi);
   end = hi;
   if (p->wgather)
   {
      size_t cursor = rwebm_tell(p->wgather);
      rwebm_read_span(p->wgather, &lo, &hi);
      if (hi > end) end = hi;
      /* A metadata-only skip can leave the gather waiting for a header
       * beyond the prefix without a complete-element request yet. */
      if (cursor > end) end = cursor;
   }
   return end;
}

static void media_free_player(media_player_t *p)
{
#ifdef HAVE_RAVI
   if (p->avi_decoder) rmpeg4_video_free(p->avi_decoder);
   free(p->avi_mp3);
   free(p->avi_audio);
#endif
   media_close_webm_hw(p);
   if (p->vp9)
   {
      rvp9_free(p->vp9);
      free(p->vp9);
   }
#ifdef HAVE_RWEBP
   if (p->vp8)
      rvp8_video_close(p->vp8);
#endif
#ifdef MEDIA_HAVE_H264
   if (p->h264)
      rh264_video_close(p->h264);
#endif
   if (p->webm)
      rwebm_close(p->webm);
#ifdef HAVE_RMP4
   media_drop_hw(p);
   if (p->mp4vs)
      rmp4_video_stream_close(p->mp4vs);
#endif
#ifdef MEDIA_HAVE_AUDIO
   if (p->actx)
      audio_transfer_free(p->actx, p->atype);
#ifdef HAVE_RDTS_DECODER
   free(p->dts_pcm);
   p->dts_pcm = NULL; p->dts_channels = 0;
#endif
   data_transfer_arena_release(&p->aark);
#ifdef HAVE_RDTS_DECODER
   free(p->aoffsets); p->aoffsets = NULL;
#endif
   free(p->asizes);
   free(p->atimes);
   p->atimes = NULL;
#if defined(HAVE_RMP4)
   if (p->agather)
      rmp4_close(p->agather);
#endif
#endif
   if (p->wgather)
      rwebm_close(p->wgather);
   free(p->fb);
   free(p->vts);
   free(p->silence);
#ifdef HAVE_RWMA
   free(p->wma_pcm);
   free(p->wma_s16);
#endif
   if (p->dt)
      data_transfer_free(p->dt);   /* owns file_buf; cancels in-flight */
   else
      free(p->file_buf);
   memset(p, 0, sizeof(*p));
   p->pending_seek_ns = -1;
}

/* -------------------------------------------------------------------- */
/* libretro entry points.                                                */
/* -------------------------------------------------------------------- */
void MEDIA_CORE_PREFIX(retro_init)(void) { }

void MEDIA_CORE_PREFIX(retro_deinit)(void) { }

unsigned MEDIA_CORE_PREFIX(retro_api_version)(void)
{
   return RETRO_API_VERSION;
}

void MEDIA_CORE_PREFIX(retro_set_controller_port_device)(unsigned port,
      unsigned device)
{
   (void)port;
   (void)device;
}

void MEDIA_CORE_PREFIX(retro_get_system_info)(
      struct retro_system_info *info)
{
   memset(info, 0, sizeof(*info));
   info->library_name     = "media";
   info->library_version  = "v1";
   info->need_fullpath    = true;
   info->valid_extensions = "webm|mkv"
#ifdef HAVE_RAVI
      "|avi"
#endif
#ifdef HAVE_RDVDPLAYER
      "|ifo|vob"
#endif
#ifdef HAVE_RMP4
      "|mp4|m4v|mov"
#ifdef HAVE_RMPEG4
      "|flv"
#endif
#endif
#ifdef HAVE_RWMA
      "|wma|xwma|xma"
#endif
      ;
}

static unsigned media_audio_rate(const media_player_t *p)
{
#ifdef HAVE_RAVI
   if (p->avi_mp3) return p->avi_mp3->sampleRate;
#endif
#ifdef MEDIA_HAVE_AUDIO
   if (p->actx)
      return p->arate;
#else
   (void)p;
#endif
   return MEDIA_AUDIO_RATE;
}

void MEDIA_CORE_PREFIX(retro_get_system_av_info)(
      struct retro_system_av_info *info)
{
   media_player_t *p = &media_player;
#ifdef HAVE_RDVDPLAYER
   if (dvd_media_active())
   {
      dvd_media_av_info(info);
      return;
   }
#endif
   memset(info, 0, sizeof(*info));
   info->timing.fps            = p->fps;
   info->timing.sample_rate    = (double)media_audio_rate(p);
   info->geometry.base_width   = p->width;
   info->geometry.base_height  = p->height;
   info->geometry.max_width    = p->width;
   info->geometry.max_height   = p->height;
   info->geometry.aspect_ratio = (float)p->width / (float)p->height;
}

void MEDIA_CORE_PREFIX(retro_set_environment)(retro_environment_t cb)
{
   struct retro_log_callback log;
   struct retro_vfs_interface_info vfs;
   MEDIA_CORE_PREFIX(environ_cb) = cb;
   if (cb(RETRO_ENVIRONMENT_GET_LOG_INTERFACE, &log))
      MEDIA_CORE_PREFIX(log_cb) = log.log;
   /* Route file access through the frontend's VFS when it offers
    * one: the core's reads all go through filestream (via
    * data_transfer), so this is what makes archive members and
    * Android content:// paths loadable.  Version 1 covers the file
    * operations used; without an offer, filestream falls back to its
    * local implementation and plain paths behave as before.
    * filestream's wrapper refuses anything below its own requirement
    * (v2, for truncate), so request exactly that. */
   vfs.required_interface_version = 2;
   vfs.iface                      = NULL;
   if (cb(RETRO_ENVIRONMENT_GET_VFS_INTERFACE, &vfs) && vfs.iface)
      filestream_vfs_init(&vfs);
}

void MEDIA_CORE_PREFIX(retro_set_video_refresh)(retro_video_refresh_t cb)
{
   MEDIA_CORE_PREFIX(video_cb) = cb;
}

void MEDIA_CORE_PREFIX(retro_set_audio_sample)(retro_audio_sample_t cb)
{
   MEDIA_CORE_PREFIX(audio_cb) = cb;
}

void MEDIA_CORE_PREFIX(retro_set_audio_sample_batch)(
      retro_audio_sample_batch_t cb)
{
   MEDIA_CORE_PREFIX(audio_batch_cb) = cb;
}

void MEDIA_CORE_PREFIX(retro_set_input_poll)(retro_input_poll_t cb)
{
   MEDIA_CORE_PREFIX(input_poll_cb) = cb;
}

void MEDIA_CORE_PREFIX(retro_set_input_state)(retro_input_state_t cb)
{
   MEDIA_CORE_PREFIX(input_state_cb) = cb;
}

void MEDIA_CORE_PREFIX(retro_reset)(void)
{
   media_player_t *p = &media_player;
#ifdef HAVE_RAVI
   if (p->avi_decoder)
   {
      rmpeg4_video_reset(p->avi_decoder);
      p->avi_cursor = p->avi_start;
      p->avi_remaining = 0;
      p->avi_phase = 0;
      if (p->avi_mp3) rmp3_seek_to_frame(p->avi_mp3, 0);
      return;
   }
#endif
#ifdef HAVE_RDVDPLAYER
   if (dvd_media_active())
   {
      dvd_media_reset();
      return;
   }
#endif
#ifdef HAVE_RWMA
   if (p->wma_audio_only)
   {
      data_transfer_window_rewind(p->dt);
      audio_transfer_seek(p->actx, p->atype, 0);
      p->wma_ready = p->wma_offset = p->wma_want = 0;
      p->wma_phase = 0;
      p->apos = 0;
      p->aeof = p->eof = 0;
      return;
   }
#endif
   if (p->dt && p->discarded)
   {
      data_transfer_refill(p->dt, 0);
      p->discarded = 0;
   }
   if (p->webm)
      rwebm_rewind(p->webm);
   if (p->webm_hw_required)
   {
      p->hw_restart = 0;
      p->webm_seek_slot = -1;
   }
   p->webm_restore_clock = 0;
   media_rewind_webm_hw(p);
#ifdef HAVE_RMP4
   if (p->mp4vs)
   {
      p->mp4_restoring = 0;
      p->hw_restart = 0;
      rmp4_video_stream_rewind(p->mp4vs);
      p->hw_video = media_hw_refresh && rmp4_video_stream_set_hw(p->mp4vs, 0);
   }
#endif
   if (p->vp9)
   {
      rvp9_free(p->vp9);
      memset(p->vp9, 0, sizeof(*p->vp9));
   }
#ifdef HAVE_RWEBP
   if (p->vp8)
   {
      rvp8_video_close(p->vp8);
      p->vp8 = rvp8_video_open();
   }
#endif
#ifdef MEDIA_HAVE_H264
   if (p->h264)
   {
      const rwebm_track *vt = rwebm_get_track(p->webm, p->vtrack);
      rh264_video_close(p->h264);
      p->h264 = rh264_video_open();
      if (p->h264 && vt && vt->codec_private_size)
         rh264_video_set_extradata(p->h264, vt->codec_private,
               vt->codec_private_size);
      p->wait_key = 0;
   }
#endif
#ifdef MEDIA_HAVE_AUDIO
   if (p->actx)
      audio_transfer_seek(p->actx, p->atype, 0);
   p->asource = 0;
   media_audio_trim_reset(p);
   p->atime_cursor = 0;
   p->apos    = 0;
   p->aeof    = 0;
#endif
   p->vpts_ns = 0;
#ifdef HAVE_RMP4
   if (p->mp4vs)
   {
      p->vpts_ns = rmp4_video_stream_presentation_delay_ns(p->mp4vs);
      if (p->vpts_ns && p->fb)
         memset(p->fb, 0, (size_t)p->width * p->height * sizeof(*p->fb));
   }
#endif
   p->seeking = 0;
   p->pending_seek_ns = -1;
   p->vshown  = 0;
   p->play_ns = p->nvts ? p->vts[0] : 0;
   p->eof = 0;
}

/* Seek both streams to about target_ns.  Video restarts at the
 * preceding key frame and decodes forward discarding pictures; audio
 * rewinds and decodes forward discarding samples (every codec here
 * decodes far faster than real time, so even a long skip is a
 * fraction of a second).  Returns the position actually reached. */
#ifdef MEDIA_HAVE_AUDIO
static bool media_seek_audio(media_player_t *p, int64_t want)
{
   int16_t scratch[MEDIA_AUDIO_CHUNK * 2];
   if (!p->actx)
      return true;
#ifdef HAVE_RDTS_DECODER
   if (p->atype == AUDIO_TYPE_DTS && p->dt && p->discarded)
   {
      /* Span-backed replay needs the file bytes again; pending PCM owns
       * only the current frame. The core is the sole retirement owner. */
      if (!data_transfer_refill(p->dt, 0)) return false;
      p->discarded = 0;
   }
#endif
   if (!audio_transfer_seek(p->actx, p->atype, 0))
      return false;
   p->apos = 0;
   p->asource = 0;
   media_audio_trim_reset(p);
   p->atime_cursor = 0;
   p->aeof = 0;
   {
      int64_t total;
      media_audio_map(p);
      total = media_audio_timeline_total(p);
      if (total >= 0 && want > total) want = total;
   }
   while (p->apos < want)
   {
      size_t chunk = (size_t)(want - p->apos);
      size_t got   = 0;
      int r;
      int64_t source_before = p->asource;
      uint64_t trim_before = p->atrim_left;
      size_t mapped_before = p->amapped, cursor_before = p->atime_cursor;
      size_t origin_before = p->aorigin_scan;
      if (chunk > MEDIA_AUDIO_CHUNK)
         chunk = MEDIA_AUDIO_CHUNK;
      r = media_audio_read(p, scratch, chunk, &got);
      p->apos += (int64_t)got;
      if (r == AUDIO_PROCESS_NEXT && !got)
      {
         /* A seek already walks decoded source frames synchronously.
          * Continue a bounded metadata/trim/overlap slice only when it
          * made progress; a true resident wall must return to its feeder. */
         if (p->asource != source_before || p->atrim_left != trim_before
               || p->amapped != mapped_before || p->atime_cursor != cursor_before
               || p->aorigin_scan != origin_before)
            continue;
         return false;
      }
      if (r != AUDIO_PROCESS_NEXT || !got)
      {
         p->aeof = 1;
         break;
      }
   }
   return p->apos == want;
}
#endif

#ifdef HAVE_RMP4
static int media_mp4_restore_step(media_player_t *p)
{
   int result;
   unsigned budget = 32;
   int64_t started = cpu_features_get_time_usec();
   while (rmp4_video_stream_frame_index(p->mp4vs) < p->vshown - 1)
   {
      result = rmp4_video_stream_discard(p->mp4vs, NULL);
      if (result == 2)
         return 0;
      if (result != 1)
         return media_mp4_leave_hw(p) ? 0 : -1;
      if (!--budget || cpu_features_get_time_usec() - started >= 4000)
         return 0;
   }
   result = rmp4_video_stream_skip(p->mp4vs, NULL);
   if (result == 2)
      return 0;
   if (result != 1)
      return media_mp4_leave_hw(p) ? 0 : -1;
   if (p->hw_video)
   {
      if (!rmp4_video_stream_hw_frame(p->mp4vs, &p->hw_frame))
         return -1;
   }
   else if (!media_make_framebuffer(p, false)
         || !rmp4_video_stream_render(p->mp4vs))
      return -1;
   p->mp4_restoring = 0;
   p->seeking = MEDIA_MP4_SEEK_NONE;
   p->pending_seek_ns = -1;
   return 1;
}

static bool media_mp4_seek_begin(media_player_t *p, int64_t target_ns)
{
   p->pending_seek_ns = target_ns;
   p->seeking = rmp4_video_stream_seek_movie_begin_ns(p->mp4vs, target_ns)
      ? MEDIA_MP4_SEEK_SCAN : MEDIA_MP4_SEEK_NONE;
   if (!p->seeking)
   {
      p->pending_seek_ns = -1;
      p->eof = 1;
   }
   return p->seeking != 0;
}

static int media_mp4_seek_step(media_player_t *p)
{
   int64_t position_us = 0;
   int64_t delay = rmp4_video_stream_presentation_delay_ns(p->mp4vs);
   int ready;
   unsigned budget = 32;
   int64_t started = cpu_features_get_time_usec();
   do
   {
      ready = rmp4_video_stream_seek_movie_step(p->mp4vs, &position_us);
      if (ready || rmp4_video_stream_waiting(p->mp4vs))
         break;
   } while (--budget && cpu_features_get_time_usec() - started < 4000);
   if (ready < 0 && media_mp4_leave_hw(p))
      return 0;
   if (ready != 1)
      return ready;
   p->vshown = rmp4_video_stream_frame_index(p->mp4vs);
   p->vpts_ns = position_us * 1000;
   if (p->vpts_ns < delay)
      p->vpts_ns = delay;
   p->play_ns = p->pending_seek_ns < p->vpts_ns
      ? p->pending_seek_ns : p->vpts_ns;
   p->seeking = MEDIA_MP4_SEEK_DECODE;
   if (p->play_ns < delay)
   {
      if (!media_make_framebuffer(p, true))
         return -1;
      p->seeking = MEDIA_MP4_SEEK_BLANK;
   }
#ifdef MEDIA_HAVE_AUDIO
   if (p->actx)
      media_seek_audio(p, (int64_t)((double)p->play_ns * 1e-9 * p->arate));
#endif
   return 1;
}
#endif

/* Seek: when to_slot is negative, target_ns selects the display slot
 * (the last one at or before it); otherwise to_slot is the display
 * slot itself and target_ns only clamps (save-state restore, where
 * the slot is exact but the pts clock may run ahead of it under
 * display reordering). */
static int64_t media_seek_internal_resume(media_player_t *p, int64_t target_ns,
      int64_t to_slot, int resume)
{
   p->webm_restore_clock = 0;
   if (target_ns < 0)
      target_ns = 0;
   if (p->dur_ns > 0 && target_ns > p->dur_ns)
      target_ns = p->dur_ns;

   if (p->dt && p->discarded)
   {
      /* Seeks re-walk from the head of the media (native) or decode
       * forward from an arbitrary keyframe (mp4): everything released
       * behind playback must be readable again first.  The honest
       * cost of a backward seek: a re-read of the released span. */
      data_transfer_refill(p->dt, 0);
      p->discarded = 0;
   }

   if (p->webmvs || p->webm_hw_required)
   {
      int64_t slot = to_slot;
      if (slot < 0)
      {
         slot = 0;
         while (slot + 1 < p->nvts && p->vts[slot + 1] <= target_ns)
            slot++;
      }
      if (slot >= p->nvts)
         slot = p->nvts > 0 ? p->nvts - 1 : 0;
      if (p->webm_hw_required && !p->webmvs)
      {
         p->hw_restart = 1;
         p->hw_restart_ns = target_ns;
         p->webm_seek_slot = slot;
         p->vpts_ns = p->nvts ? p->vts[slot] : target_ns;
         p->play_ns = p->vpts_ns + p->frame_ns;
         p->vshown = slot + 1;
         p->eof = 0;
         goto seek_audio;
      }
      media_rewind_webm_hw(p);
      if (p->webmvs)
      {
         p->webm_seek_slot = slot;
         p->vpts_ns = p->nvts ? p->vts[slot] : target_ns;
         p->play_ns = p->vpts_ns + p->frame_ns;
         p->vshown = slot + 1;
         p->eof = 0;
         goto seek_audio;
      }
      if (p->webm_hw_required)
         goto seek_audio;
   }

#ifdef HAVE_RMP4
   if (p->mp4_audio_only)
   {
      p->play_ns = p->vpts_ns = target_ns;
      goto seek_audio;
   }
   if (p->mp4vs)
   {
      int64_t ms;
      int64_t delay = rmp4_video_stream_presentation_delay_ns(p->mp4vs);
      p->mp4_restoring = 0;
      p->seeking = MEDIA_MP4_SEEK_NONE;
      p->pending_seek_ns = -1;
      media_drop_hw(p);
      if (p->hw_video && !resume)
      {
         p->hw_restart = 0;
         p->eof = 0;
         media_mp4_seek_begin(p, target_ns);
         return p->vpts_ns;
      }
      ms = rmp4_video_stream_seek_movie_ms(p->mp4vs, target_ns / 1000000);
      if (target_ns < delay && p->fb)
         memset(p->fb, 0, (size_t)p->width * p->height * sizeof(*p->fb));
      /* States restore by display ordinal. Seeking consumes pictures
       * without passing through the normal playback counter. */
      p->vshown = rmp4_video_stream_frame_index(p->mp4vs);
      p->hw_video = media_hw_refresh && rmp4_video_stream_set_hw(p->mp4vs, 0);
      p->vpts_ns = ms >= 0 ? ms * 1000000 : delay;
      if (p->vpts_ns < delay)
         p->vpts_ns = delay;
      p->play_ns = target_ns < delay ? target_ns : p->vpts_ns;
      p->eof     = 0;
      (void)to_slot;   /* the mp4 glue's timestamp table is exact */
   }
   else
#endif
   {
      /* Pass 1: the display slot at or before the target (packets
       * with a presentation time below it, invisible VP8 alt-refs
       * excluded), the slot and timestamp of the preceding key frame,
       * and the total shown count for end clamping.  Slot counting
       * rather than packet timestamps keeps this exact under H.264
       * display reordering, where decode order visits timestamps out
       * of sequence. */
      rwebm_packet pkt;
      int64_t kts = 0;
      int     tidx, kf_idx = 0, total = 0, below = 0;
      if (!media_make_framebuffer(p, false))
      {
         p->eof = 1;
         return p->vpts_ns;
      }
      rwebm_rewind(p->webm);
      while (rwebm_read_packet(p->webm, &pkt) == 1)
      {
         if (pkt.track != p->vtrack)
            continue;
         if (!media_packet_shown(p, &pkt))
            continue;
         /* counting below-target packets is order-independent, so it
          * gives the target's display slot even though this walk is
          * in decode order */
         if (pkt.timestamp < target_ns)
            below++;
         if (pkt.keyframe
               && (to_slot >= 0 ? (int64_t)total <= to_slot
                                : pkt.timestamp <= target_ns))
         {
            /* at an IDR, everything decoded earlier displays earlier,
             * so the decode position is also the display slot */
            kts    = pkt.timestamp;
            kf_idx = total;
         }
         total++;
      }
      tidx = to_slot >= 0 ? (int)to_slot : below;
      if (tidx < 0)
         tidx = 0;
      if (total == 0)
         return p->vpts_ns;
      if (tidx >= total)
         tidx = total - 1;
      /* Pass 2: fresh decoders; feed from that key frame on,
       * discarding pictures until the target slot's is presented. */
      rwebm_rewind(p->webm);
      if (p->vp9)
      {
         rvp9_free(p->vp9);
         memset(p->vp9, 0, sizeof(*p->vp9));
      }
#ifdef HAVE_RWEBP
      if (p->vp8)
      {
         rvp8_video_close(p->vp8);
         p->vp8 = rvp8_video_open();
      }
#endif
#ifdef MEDIA_HAVE_H264
      if (p->h264)
      {
         const rwebm_track *vt = rwebm_get_track(p->webm, p->vtrack);
         rh264_video_close(p->h264);
         p->h264 = rh264_video_open();
         if (p->h264 && vt && vt->codec_private_size)
            rh264_video_set_extradata(p->h264, vt->codec_private,
                  vt->codec_private_size);
         p->wait_key = 0;
      }
#endif
      p->eof = 0;
      {
         int shown = kf_idx;
         p->seeking = resume || shown < tidx;
         while (rwebm_read_packet(p->webm, &pkt) == 1)
         {
            int r;
            if (pkt.track != p->vtrack || pkt.timestamp < kts)
               continue;
            r = media_decode_packet(p, &pkt);
            if (r < 0)
               break;
            if (r > 0)
            {
               if (shown >= tidx)
               {
                  shown = tidx + 1;   /* target slot presented */
                  break;
               }
               shown++;
               p->seeking = resume || shown < tidx;
            }
         }
#ifdef MEDIA_HAVE_H264
         /* out of packets with pictures still queued for display
          * reordering: drain up to and including the target slot */
         while (shown <= tidx && p->codec == RWEBM_CODEC_H264)
         {
            p->seeking = shown < tidx;
            if (!media_drain_h264(p))
               break;
            shown++;
         }
#endif
      }
      p->seeking = 0;
      /* anchor both clocks to the schedule's own timestamp for the
       * slot just presented (a caller's timestamp can run ahead of
       * the display position under reordering); the wall clock sits a
       * frame past it - where the run loop would be at this point in
       * linear playback */
      if (!resume)
      {
         p->vpts_ns = p->vts && tidx < p->nvts ? p->vts[tidx] : target_ns;
         p->play_ns = p->vpts_ns + p->frame_ns;
      }
      p->vshown  = (int64_t)tidx + 1;
   }

seek_audio:
#ifdef MEDIA_HAVE_AUDIO
   if (!resume && p->actx)
   {
      int64_t audio_ns = p->vpts_ns;
      int64_t want;
#ifdef HAVE_RMP4
      if (p->mp4vs && p->play_ns < audio_ns) audio_ns = p->play_ns;
#endif
      want = (int64_t)((double)audio_ns * 1e-9 * (double)p->arate);
      media_seek_audio(p, want);
   }
#endif
#ifdef HAVE_RMP4
   if (p->mp4vs && p->play_ns < p->vpts_ns) return p->play_ns;
#endif
   return p->vpts_ns;
}

static int64_t media_seek_internal(media_player_t *p, int64_t target_ns,
      int64_t to_slot)
{
   return media_seek_internal_resume(p, target_ns, to_slot, 0);
}

/* Edge-triggered transport controls: left/right seek 10 seconds,
 * L/R seek a minute. */
static int64_t media_seek(media_player_t *p, int64_t target_ns)
{
   return media_seek_internal(p, target_ns, -1);
}

static void media_check_input(media_player_t *p)
{
   unsigned cur = 0;
   int64_t  delta = 0;
   if (MEDIA_CORE_PREFIX(input_state_cb)(0, RETRO_DEVICE_JOYPAD, 0,
         RETRO_DEVICE_ID_JOYPAD_LEFT))
      cur |= 1;
   if (MEDIA_CORE_PREFIX(input_state_cb)(0, RETRO_DEVICE_JOYPAD, 0,
         RETRO_DEVICE_ID_JOYPAD_RIGHT))
      cur |= 2;
   if (MEDIA_CORE_PREFIX(input_state_cb)(0, RETRO_DEVICE_JOYPAD, 0,
         RETRO_DEVICE_ID_JOYPAD_L))
      cur |= 4;
   if (MEDIA_CORE_PREFIX(input_state_cb)(0, RETRO_DEVICE_JOYPAD, 0,
         RETRO_DEVICE_ID_JOYPAD_R))
      cur |= 8;
   if ((cur & 1) && !(p->last_input & 1))
      delta = (int64_t)-10000 * 1000000;
   if ((cur & 2) && !(p->last_input & 2))
      delta = (int64_t)10000 * 1000000;
   if ((cur & 4) && !(p->last_input & 4))
      delta = (int64_t)-60000 * 1000000;
   if ((cur & 8) && !(p->last_input & 8))
      delta = (int64_t)60000 * 1000000;
   p->last_input = cur;
   if (delta)
   {
      int64_t target = p->vpts_ns + delta;
      int64_t pos    = media_seek(p, target);
      struct retro_message_ext msg;
      char text[64];
      unsigned ps;
      /* The walk stops at the partial-read wall, landing as far as
       * the file has arrived; remember the real target and keep
       * retrying from the fill pump until it is reachable, so a seek
       * ahead of the fill converges on exactly the position a
       * fully-read file would give. */
#ifdef HAVE_RMP4
      if (!p->mp4vs || !p->seeking)
#endif
      {
         if (p->dt && !data_transfer_complete(p->dt)
               && !data_transfer_failed(p->dt)
               && !data_transfer_capped(p->dt)
               && target > 0 && pos + 500000000 < target)
            p->pending_seek_ns = target;
         else
            p->pending_seek_ns = -1;
      }
      ps = (unsigned)(pos / 1000000000);
      sprintf(text, "%u:%02u", ps / 60, ps % 60);
      if (p->dur_ns > 0)
      {
         unsigned ds = (unsigned)(p->dur_ns / 1000000000);
         sprintf(text, "%u:%02u / %u:%02u",
               ps / 60, ps % 60, ds / 60, ds % 60);
      }
      msg.msg      = text;
      msg.duration = 1500;
      msg.priority = 1;
      msg.level    = RETRO_LOG_INFO;
      msg.target   = RETRO_MESSAGE_TARGET_OSD;
      msg.type     = RETRO_MESSAGE_TYPE_STATUS;
      msg.progress = -1;
      MEDIA_CORE_PREFIX(environ_cb)(RETRO_ENVIRONMENT_SET_MESSAGE_EXT,
            &msg);
   }
}

#ifdef RARCH_INTERNAL
void libretro_media_video_hw_ready(void)
#else
void media_video_hw_ready(void)
#endif
{
   media_player_t *p = &media_player;
   if (p->hw_video && (!media_hw_refresh
            || !media_hw_refresh(media_hw_user, NULL)))
   {
#ifdef RARCH_INTERNAL
      libretro_media_suspend_video_hw();
#else
      media_suspend_video_hw();
#endif
   }

   if (p->webm && (p->codec == RWEBM_CODEC_VP9
            || p->webm_hw_required) && !p->hw_started)
   {
      int64_t restart_slot = p->hw_restart ? p->webm_seek_slot : -1;
      p->hw_started = 1;
      if (p->dt && p->discarded)
      {
         data_transfer_refill(p->dt, 0);
         p->discarded = 0;
      }
      if (media_hw_refresh && media_hw_refresh(media_hw_user, NULL))
      {
         size_t avail = p->dt ? data_transfer_avail(p->dt) : (size_t)p->file_len;
         p->webmvs = p->webm_hw_required
               ? rwebm_video_stream_open_hw_avail(p->file_buf,
                     (size_t)p->file_len, avail, NULL)
               : rwebm_video_stream_open_avail(p->file_buf,
                     (size_t)p->file_len, avail, NULL);
         if (p->webmvs && rwebm_video_stream_set_hw(p->webmvs, 1))
         {
            p->hw_video = 1;
            p->webm_cpu_resume = p->hw_restart && p->fb
                  && !p->webm_hw_required && !p->webm_restore_clock;
            p->webm_hw_shown = 0;
            p->webm_seek_slot = -1;
            p->webm_step = 0;
         }
         else
            media_close_webm_hw(p);
      }
      if (p->hw_restart && (!p->webm_hw_required || p->webmvs))
      {
         int64_t target = p->hw_restart_ns;
         p->hw_restart = 0;
         if (p->webm_restore_clock && p->webmvs)
            p->webm_seek_slot = restart_slot;
         /* Backend replacement preserves the display ordinal, wall clock
          * and PCM position. A fresh GPU stream catches up silently in
          * media_run_webm_hw; CPU replay rebuilds references without
          * presenting a seek picture or rewinding audio. */
         else if (!p->webmvs)
         {
            if (!p->vshown)
               rwebm_rewind(p->webm);
            else if (media_seek_internal_resume(p, target,
                     p->vshown - 1, 1) + 500000000 < target)
               p->pending_seek_ns = target;
         }
      }
      if (p->vshown)
         media_prefetch_webm(p);
   }
#ifdef HAVE_RMP4
   if (p->mp4vs)
   {
      int restarting = p->hw_restart;
      if (p->hw_restart && p->dt && p->discarded)
      {
         if (!data_transfer_refill(p->dt, 0))
         {
            p->hw_restart = 0;
            p->eof = 1;
            return;
         }
         p->discarded = 0;
      }
      if (!p->hw_started)
      {
         bool ready = media_hw_refresh
            && media_hw_refresh(media_hw_user, NULL);
         p->hw_started = 1;
         p->hw_video = ready && rmp4_video_stream_set_hw(p->mp4vs, 1);
      }
      if (p->hw_restart == 1)
         p->mp4_cpu_resume = p->hw_video && p->fb && !p->mp4_hw_required
               && !p->mp4_restoring;
      if (p->hw_restart && p->mp4_restoring)
      {
         if (rmp4_video_stream_seek_frame(p->mp4vs, (int)p->vshown - 1) < 0)
         {
            p->mp4_restoring = 0;
            p->seeking = MEDIA_MP4_SEEK_NONE;
            p->pending_seek_ns = -1;
            p->eof = 1;
         }
         p->hw_restart = 0;
      }
      else if (p->hw_restart && p->seeking)
      {
         media_mp4_seek_begin(p, p->pending_seek_ns);
         p->hw_restart = 0;
      }
      if (p->hw_restart)
      {
         /* A backend replacement is not a user seek. Resume at the next
          * display ordinal and leave the video clock and PCM state intact.
          * Millisecond timestamps lose the fractional frame duration and
          * can include an MP4 composition offset. */
         if (p->vshown > INT_MAX || (p->hw_restart == 1
               && rmp4_video_stream_seek_frame(p->mp4vs,
                     (int)p->vshown) < 0))
         {
            p->hw_restart = 0;
            p->eof = 1;
            return;
         }
         p->hw_restart = 2;
         while (rmp4_video_stream_frame_index(p->mp4vs) < p->vshown)
         {
            int result = rmp4_video_stream_discard(p->mp4vs, NULL);
            if (result == 2)
               break;
            if (result != 1 && media_mp4_leave_hw(p))
               return;
            if (result != 1)
            {
               p->hw_restart = 0;
               p->eof = 1;
               return;
            }
         }
         if (rmp4_video_stream_frame_index(p->mp4vs) == p->vshown)
         {
            p->hw_video = media_hw_refresh
               && rmp4_video_stream_set_hw(p->mp4vs, 0);
            p->hw_restart = 0;
         }
      }
      if (restarting && !p->hw_restart)
         media_prefetch_mp4(p, p->play_ns > INT64_MAX - p->frame_ns / 2
               ? INT64_MAX : p->play_ns + p->frame_ns / 2);
   }
#endif

#ifndef HAVE_RMP4
   (void)p;
#endif
}

static void media_run_webm_cpu(media_player_t *p, int advance_clock)
{
   rwebm_packet pkt;
   if (!media_make_framebuffer(p, false))
   {
      p->eof = 1;
      MEDIA_CORE_PREFIX(video_cb)(NULL, p->width, p->height, 0);
      MEDIA_CORE_PREFIX(environ_cb)(RETRO_ENVIRONMENT_SHUTDOWN, NULL);
      return;
   }

   if (!p->eof)
   {
      int presented = 0, shown_now = 0;
      int64_t target_slot = p->vshown - 1;
      /* Pacing: one frame interval of wall time per run; the last
       * display slot whose timestamp (with half a frame of tolerance
       * for container rounding) falls inside it is the one to show.
       * Constant-rate files advance exactly one slot per run;
       * variable-rate files repeat the current picture through slow
       * stretches and drop intermediates through fast ones. */
      if (advance_clock)
         p->play_ns += p->frame_ns;
      while (target_slot + 1 < p->nvts
            && p->vts[target_slot + 1] + p->frame_ns / 2 <= p->play_ns)
         target_slot++;
      while (p->vshown <= target_slot)
      {
         int r = rwebm_read_packet(p->webm, &pkt);
         if (r == 2 && p->dt && !data_transfer_complete(p->dt)
               && !data_transfer_failed(p->dt))
            /* the next block has not arrived: hold the picture; the
             * catch-up next run passes through what it missed */
            break;
         if (r != 1)
         {
#ifdef MEDIA_HAVE_H264
            /* out of packets: hand out the pictures display reordering
             * left queued before ending the stream */
            if (p->codec == RWEBM_CODEC_H264)
            {
               p->seeking = p->vshown < target_slot;
               if (media_drain_h264(p))
               {
                  if (!p->seeking)
                     shown_now = 1;
                  presented = 1;
                  p->vshown++;
                  continue;
               }
               p->seeking = 0;
            }
#endif
            p->eof = 1;
            break;
         }
         if (pkt.track != p->vtrack)
            continue;
         /* dropped intermediates skip colour conversion, like the
          * seek catch-up */
         p->seeking = p->vshown < target_slot;
         presented = media_decode_packet(p, &pkt);
         if (presented < 0)
         {
            p->seeking = 0;
            p->eof = 1;
            break;
         }
         /* With H.264 display reordering the decoded packet's
          * timestamp can lag the displayed picture's; keep the clock
          * monotonic. */
         if (presented > 0)
         {
            if (!p->seeking)
               shown_now = 1;
            p->vshown++;
            if (pkt.timestamp > p->vpts_ns)
               p->vpts_ns = pkt.timestamp;
         }
      }
      p->seeking = 0;
      if (!shown_now)   /* nothing due this run: hold the picture */
         media_hold_picture(p);
      /* every display slot shown and a further interval elapsed: the
       * stream is over (the packet reader no longer runs each frame,
       * so it cannot notice on its own) */
      if (p->nvts > 0 && p->vshown >= p->nvts && !shown_now
            && (!p->dt || data_transfer_complete(p->dt)
               || data_transfer_failed(p->dt)))
         p->eof = 1;
   }
   else
   {
      int audio_done = 1;
#ifdef MEDIA_HAVE_AUDIO
      if (p->actx && !p->aeof)
         audio_done = 0;
#endif
      media_hold_picture(p);
      if (audio_done)
         MEDIA_CORE_PREFIX(environ_cb)(RETRO_ENVIRONMENT_SHUTDOWN, NULL);
   }

}

static void media_run_webm_hw(media_player_t *p)
{
   int64_t started = cpu_features_get_time_usec();
   int64_t clock = p->play_ns;
   int64_t target = p->webm_seek_slot;
   if (p->webm_restore_clock)
   {
      p->play_ns += p->frame_ns;
      p->webm_restore_clock = 0;
   }
   if (target < 0)
   {
      target = p->vshown - 1;
      p->play_ns += p->frame_ns;
      while (target + 1 < p->nvts
            && p->vts[target + 1] + p->frame_ns / 2 <= p->play_ns)
         target++;
   }
   if (p->webm_prefetched)
   {
      if (p->webm_hw_shown - 1 < target)
         media_drop_hw(p);
      else if (p->webm_hw_shown - 1 == target)
      {
         p->webm_prefetched = 0;
         p->webm_cpu_resume = 0;
         p->vshown = p->webm_hw_shown;
         p->vpts_ns = p->vts && p->vshown <= p->nvts
               ? p->vts[p->vshown - 1] : p->vpts_ns;
      }
      else
      {
         if (p->webm_cpu_resume && p->fb)
            MEDIA_CORE_PREFIX(video_cb)(p->fb, p->width, p->height,
                  p->width * sizeof(uint32_t));
         else
            MEDIA_CORE_PREFIX(video_cb)(NULL, p->width, p->height, 0);
         return;
      }
   }
   while ((!p->eof || p->webm_seek_slot >= 0)
         && !p->hw_frame.image && p->webm_hw_shown <= target)
   {
      int ret, skipped;
      if (!p->webm_step)
         p->webm_step = p->webm_hw_shown < target ? 2 : 1;
      skipped = p->webm_step == 2;
      if (skipped)
         ret = rwebm_video_stream_skip(p->webmvs, NULL);
      else if (rwebm_video_stream_next(p->webmvs, NULL))
         ret = 1;
      else
         ret = rwebm_video_stream_waiting(p->webmvs) ? 2 : 0;
      if (ret != 1)
      {
         if (ret == 2 && !p->vshown && p->webm_seek_slot < 0)
            p->play_ns = clock;
         if (ret != 2)
         {
            p->eof = 1;
            p->webm_seek_slot = -1;
            p->webm_step = 0;
         }
         break;
      }
      p->webm_step = 0;
      p->webm_hw_shown++;
      if (!skipped && !rwebm_video_stream_hw_frame(p->webmvs, &p->hw_frame))
      {
         p->eof = 1;
         p->webm_seek_slot = -1;
         break;
      }
      if (p->webm_hw_shown - 1 < target)
         media_drop_hw(p);
      else if (!skipped)
      {
         p->webm_cpu_resume = 0;
         p->vshown = p->webm_hw_shown;
         p->vpts_ns = p->vts && p->vshown <= p->nvts
               ? p->vts[p->vshown - 1] : p->vpts_ns;
         p->webm_seek_slot = -1;
      }
      if (cpu_features_get_time_usec() - started >= 4000)
         break;
   }
   /* A replacement renderer has no cached imported picture yet. Keep the
    * last CPU image visible while the new decoder rebuilds references. */
   if (!p->hw_frame.image && p->webm_cpu_resume
         && p->webm_hw_shown <= target)
      media_run_webm_cpu(p, 0);
   else if (!p->hw_frame.image && p->fb && p->webm_hw_shown <= target)
      MEDIA_CORE_PREFIX(video_cb)(p->fb, p->width, p->height,
            p->width * sizeof(uint32_t));
   else
      media_present_hw(p);
   media_prefetch_webm(p);
   if (!p->hw_frame.image && p->nvts > 0 && p->webm_hw_shown >= p->nvts
         && (!p->dt || data_transfer_complete(p->dt) || data_transfer_failed(p->dt)))
      p->eof = 1;
   if (p->eof && !p->hw_frame.image && p->webm_seek_slot < 0)
   {
      int audio_done = 1;
#ifdef MEDIA_HAVE_AUDIO
      if (p->actx && !p->aeof)
         audio_done = 0;
#endif
      if (audio_done)
         MEDIA_CORE_PREFIX(environ_cb)(RETRO_ENVIRONMENT_SHUTDOWN, NULL);
   }
}

#ifdef HAVE_RWMA
static void media_wma_stereo(media_player_t *p, size_t frames)
{
   size_t i;
   if (p->ach == 1)
   {
      for (i = frames; i; i--)
         p->wma_pcm[2*i-1] = p->wma_pcm[2*i-2] = p->wma_pcm[i-1];
   }
   else if (p->ach > 2)
      for (i = 0; i < frames; i++)
      {
         const float *s = p->wma_pcm + i * p->ach;
         float l = 0, r = 0;
         unsigned c;
         for (c = 0; c < p->ach; c++)
         {
            l += s[c] * (float)p->wma_matrix[c][0] * (1.0f / 32768);
            r += s[c] * (float)p->wma_matrix[c][1] * (1.0f / 32768);
         }
         p->wma_pcm[2*i] = l; p->wma_pcm[2*i+1] = r;
      }
}

static void media_run_wma(media_player_t *p)
{
   size_t avail = 0, consumed;
   MEDIA_CORE_PREFIX(input_poll_cb)();
   MEDIA_CORE_PREFIX(video_cb)(p->fb, p->width, p->height, sizeof(uint32_t));
   if (!p->wma_ready && !p->aeof)
   {
      size_t got = 0;
      int status;
      size_t tell = audio_transfer_buffer_tell(p->actx, p->atype);
      if (!data_transfer_window_feed_budget(p->dt, tell, 256*1024, 64*1024,
               64*1024, &avail))
         p->aeof = 1;
      else
      {
         audio_transfer_set_avail(p->actx, p->atype, avail);
         if (!p->wma_want)
         {
            p->wma_phase += p->arate;
            p->wma_want = p->wma_phase / 60;
            p->wma_phase %= 60;
         }
         status = audio_transfer_read_f32(p->actx, p->atype, p->wma_pcm,
               p->wma_want, &got);
         if (got)
         {
            media_wma_stereo(p, got);
            p->wma_ready = got; p->wma_offset = 0; p->wma_want -= got;
            if (!p->wma_batch) convert_float_to_s16(p->wma_s16, p->wma_pcm, got*2);
         }
         if (status != AUDIO_PROCESS_NEXT) p->aeof = 1;
      }
   }
   if (p->wma_ready)
   {
      consumed = p->wma_batch ? p->wma_batch(p->wma_pcm+p->wma_offset*2,p->wma_ready) :
            MEDIA_CORE_PREFIX(audio_batch_cb)(p->wma_s16+p->wma_offset*2,p->wma_ready);
      if (consumed > p->wma_ready) consumed = p->wma_ready;
      p->wma_ready -= consumed; p->wma_offset += consumed; p->apos += (int64_t)consumed;
   }
   if (p->aeof && !p->wma_ready)
      MEDIA_CORE_PREFIX(environ_cb)(RETRO_ENVIRONMENT_SHUTDOWN, NULL);
}
#endif

#ifdef HAVE_RAVI
static int media_load_avi(media_player_t *p, size_t length)
{
   ravi_movie scan;
   enum ravi_packet_type type;
   const uint8_t *packet;
   size_t n, total = 0, pos = 0;
   if (!ravi_open(&p->avi_start, p->file_buf, length)) return 0;
   p->avi_cursor = scan = p->avi_start;
   p->width = scan.width;
   p->height = scan.height;
   p->fps = (double)scan.rate / scan.scale;
   if (p->fps < 1 || p->fps > 240) return 0;
   p->avi_decoder = rmpeg4_video_init();
   p->fb = (uint32_t*)calloc((size_t)p->width * p->height, sizeof(*p->fb));
   if (!p->avi_decoder || !p->fb) return 0;

   /* MP3 frames may straddle AVI chunks. Present one elementary stream
    * to the decoder and pull audio against the video clock. */
   while ((type = ravi_next(&scan, &packet, &n)) != RAVI_END)
   {
      if (type == RAVI_ERROR) return 0;
      if (type == RAVI_AUDIO) total += n;
   }
   if (!total) return 1;
   p->avi_audio = (uint8_t*)malloc(total);
   p->avi_mp3 = (rmp3*)calloc(1, sizeof(*p->avi_mp3));
   if (!p->avi_audio || !p->avi_mp3) return 0;
   scan = p->avi_start;
   while ((type = ravi_next(&scan, &packet, &n)) != RAVI_END)
      if (type == RAVI_AUDIO)
      {
         memcpy(p->avi_audio + pos, packet, n);
         pos += n;
      }
   if (!rmp3_init_memory(p->avi_mp3, p->avi_audio, total)) return 0;
   p->silence_frames = (size_t)(p->avi_mp3->sampleRate / p->fps) + 1;
   p->silence = (int16_t*)calloc(p->silence_frames * 2, sizeof(int16_t));
   return p->silence != NULL;
}

static void media_run_avi(media_player_t *p)
{
   rmpeg4_video_frame_t frame;
   MEDIA_CORE_PREFIX(input_poll_cb)();
   for (;;)
   {
      size_t used = 0;
      if (!p->avi_remaining)
      {
         enum ravi_packet_type type = ravi_next(&p->avi_cursor,
               &p->avi_packet, &p->avi_remaining);
         if (type != RAVI_VIDEO)
         {
            p->avi_remaining = 0;
            if (type == RAVI_AUDIO) continue;
            if (type == RAVI_END && rmpeg4_video_flush(p->avi_decoder, &frame))
               break;
            MEDIA_CORE_PREFIX(environ_cb)(RETRO_ENVIRONMENT_SHUTDOWN, NULL);
            return;
         }
         if (!p->avi_remaining) goto present; /* dropped frame repeats the framebuffer */
      }
      {
         int ready = rmpeg4_video_decode(p->avi_decoder, p->avi_packet,
               p->avi_remaining, &used, &frame);
         p->avi_packet += used;
         p->avi_remaining -= used;
         if (ready) goto render;
         if (!used) p->avi_remaining = 0;
      }
   }
render:
   if (frame.width == p->width && frame.height == p->height)
      image_yuv_420_to_rgb32(p->fb, p->width, frame.y, frame.y_stride,
            frame.cb, frame.c_stride, frame.cr, frame.c_stride, 1,
            p->width, p->height, 0);
present:
   MEDIA_CORE_PREFIX(video_cb)(p->fb, p->width, p->height, p->width * 4);
   if (p->avi_mp3)
   {
      size_t frames, got, i;
      p->avi_phase += p->avi_mp3->sampleRate / p->fps;
      frames = (size_t)p->avi_phase;
      p->avi_phase -= frames;
      got = (size_t)rmp3_read_s16(p->avi_mp3, frames, p->silence);
      if (p->avi_mp3->channels == 1)
         for (i = got; i > 0; i--)
            p->silence[2*i-1] = p->silence[2*i-2] = p->silence[i-1];
      memset(p->silence + got*2, 0, (frames-got)*2*sizeof(int16_t));
      MEDIA_CORE_PREFIX(audio_batch_cb)(p->silence, frames);
   }
}
#endif

void MEDIA_CORE_PREFIX(retro_run)(void)
{
   media_player_t *p = &media_player;
#ifdef HAVE_RAVI
   if (p->avi_decoder)
   {
      media_run_avi(p);
      return;
   }
#endif
#ifdef HAVE_RDVDPLAYER
   if (dvd_media_active())
   {
      dvd_media_run(MEDIA_CORE_PREFIX(environ_cb), MEDIA_CORE_PREFIX(video_cb),
            MEDIA_CORE_PREFIX(audio_batch_cb), MEDIA_CORE_PREFIX(input_poll_cb),
            MEDIA_CORE_PREFIX(input_state_cb));
      return;
   }
#endif
#ifdef HAVE_RWMA
   if (p->wma_audio_only)
   {
      media_run_wma(p);
      return;
   }
#endif

#ifdef RARCH_INTERNAL
   libretro_media_video_hw_ready();
#else
   media_video_hw_ready();
#endif

   if (p->webm_hw_required && !p->hw_video)
   {
      MEDIA_CORE_PREFIX(video_cb)(NULL, p->width, p->height, 0);
      if (p->hw_started)
      {
         p->eof = 1;
         MEDIA_CORE_PREFIX(environ_cb)(RETRO_ENVIRONMENT_SHUTDOWN, NULL);
      }
      return;
   }

   MEDIA_CORE_PREFIX(input_poll_cb)();
   media_check_input(p);

#ifdef HAVE_RMP4
   if (p->mp4vs || p->mp4_audio_only)
   {
      if (p->mp4_hw_required && !p->hw_video)
      {
         MEDIA_CORE_PREFIX(video_cb)(NULL, p->width, p->height, 0);
         if (p->hw_started)
         {
            p->eof = 1;
            MEDIA_CORE_PREFIX(environ_cb)(RETRO_ENVIRONMENT_SHUTDOWN, NULL);
         }
         return;
      }
      /* Progressive fill: a budget of file bytes per run - orders of
       * magnitude above any realtime bitrate, so starvation is a
       * startup transient at most - then the arrivals fan out to the
       * video stream and the audio gather. */
      if (p->dt && !data_transfer_complete(p->dt)
            && !data_transfer_failed(p->dt)
            && !data_transfer_capped(p->dt)
            && (   p->mp4_audio_only || p->pending_seek_ns >= 0
                || data_transfer_avail(p->dt)
                   < rmp4_video_stream_consumed(p->mp4vs)
                     + MEDIA_FILL_LOOKAHEAD))
      {
         size_t avail = data_transfer_iterate(p->dt, 4 * 1024 * 1024);
         if (p->mp4vs)
            rmp4_video_stream_set_avail(p->mp4vs, avail);
         if (p->pending_seek_ns >= 0 && !p->seeking)
         {
            int64_t pos = media_seek(p, p->pending_seek_ns);
            if (   data_transfer_complete(p->dt)
                || data_transfer_capped(p->dt)
                || pos + 500000000 >= p->pending_seek_ns)
               p->pending_seek_ns = -1;
         }
#ifdef MEDIA_HAVE_AUDIO
#if defined(HAVE_RLPCM) || defined(HAVE_RWMA)
         if (p->actx && (p->atype == AUDIO_TYPE_LPCM || p->atype == AUDIO_TYPE_WMA))
            audio_transfer_set_avail(p->actx, p->atype, avail);
#endif
         if (p->agather)
         {
            rmp4_set_avail(p->agather, avail);
            media_mp4_audio_pump(p);
         }
#endif
      }

#ifdef MEDIA_HAVE_AUDIO
      if (p->mp4_audio_only)
      {
         if (p->aeof)
         {
            MEDIA_CORE_PREFIX(environ_cb)(RETRO_ENVIRONMENT_SHUTDOWN, NULL);
            return;
         }
         MEDIA_CORE_PREFIX(video_cb)(p->fb, 1, 1, sizeof(uint32_t));
         p->play_ns = p->vpts_ns = (int64_t)((double)p->apos * 1e9 / p->arate);
         goto audio;
      }
#endif
      if (p->mp4_restoring)
      {
         int ready = media_mp4_restore_step(p);
         if (ready != 1)
         {
            MEDIA_CORE_PREFIX(video_cb)(NULL, p->width, p->height, 0);
            if (ready < 0)
            {
               p->mp4_restoring = 0;
               p->seeking = MEDIA_MP4_SEEK_NONE;
               p->pending_seek_ns = -1;
               p->eof = 1;
               MEDIA_CORE_PREFIX(environ_cb)(RETRO_ENVIRONMENT_SHUTDOWN, NULL);
            }
            return;
         }
      }
      if (p->seeking == MEDIA_MP4_SEEK_SCAN)
      {
         int ready = media_mp4_seek_step(p);
         if (ready != 1)
         {
            MEDIA_CORE_PREFIX(video_cb)(NULL, p->width, p->height, 0);
            if (ready < 0)
            {
               p->seeking = MEDIA_MP4_SEEK_NONE;
               p->pending_seek_ns = -1;
               p->eof = 1;
               MEDIA_CORE_PREFIX(environ_cb)(RETRO_ENVIRONMENT_SHUTDOWN, NULL);
            }
            return;
         }
      }
      if (p->seeking == MEDIA_MP4_SEEK_BLANK)
      {
         p->seeking = MEDIA_MP4_SEEK_NONE;
         p->pending_seek_ns = -1;
         p->play_ns += p->frame_ns;
         MEDIA_CORE_PREFIX(video_cb)(p->fb, p->width, p->height,
               p->width * sizeof(uint32_t));
         goto mp4_presented;
      }
      if (p->seeking == MEDIA_MP4_SEEK_PRESENT)
      {
         media_present_mp4(p, 0);
         if (!p->hw_frame.image)
         {
            p->seeking = MEDIA_MP4_SEEK_NONE;
            p->pending_seek_ns = -1;
         }
         goto audio;
      }

      if (p->hw_restart)
      {
         /* Decoder catch-up may span runs. Keep wall time moving so the
          * next ready picture catches up with audio, and supply the last
          * CPU picture if the replacement renderer has no cached frame. */
         p->play_ns += p->frame_ns;
         MEDIA_CORE_PREFIX(video_cb)(p->fb, p->width, p->height,
               p->fb ? p->width * sizeof(uint32_t) : 0);
         goto audio;
      }

      /* Terminal short states are latched outside the fill block:
       * once capped, the block above is no longer entered. */
      if (   p->dt
          && (   data_transfer_failed(p->dt)
              || data_transfer_capped(p->dt))
          && !p->fill_warned)
      {
         p->fill_warned = 1;
         if (MEDIA_CORE_PREFIX(log_cb))
            MEDIA_CORE_PREFIX(log_cb)(RETRO_LOG_WARN,
               data_transfer_capped(p->dt)
                  ? "[media] file exceeds this platform's read "
                    "window; playing the prefix.\n"
                  : "[media] file read ended short; playing what "
                    "arrived.\n");
      }

      /* Bounded-memory streaming: release the pages behind what the
       * video stream has fully consumed (audio packets are copied
       * into the pump's blob as they arrive, so the gather region
       * needs no residency of its own). The demuxer owns its sample
       * tables and decoder setup independently of these file pages. */
      if (p->dt && p->pending_seek_ns < 0)
      {
         size_t mfloor  = rmp4_video_stream_media_floor(p->mp4vs);
         size_t consumed = rmp4_video_stream_consumed(p->mp4vs);
#if defined(HAVE_RMP3) || defined(HAVE_RLPCM) || defined(HAVE_RWMA)
         /* Indexed audio borrows the source bytes, including on rewind. */
         if (p->actx && (p->atype == AUDIO_TYPE_MP3 || p->atype == AUDIO_TYPE_LPCM
                  || p->atype == AUDIO_TYPE_WMA))
            consumed = 0;
#endif
         if (   consumed > mfloor
             && consumed - mfloor > MEDIA_DISCARD_MARGIN)
         {
            data_transfer_discard(p->dt, consumed - MEDIA_DISCARD_MARGIN);
            p->discarded = 1;
         }
      }
      /* Pacing: one frame interval of wall time per run, advancing
       * the stream while the next frame's timestamp (the running
       * duration sum) falls inside it, with half a frame of tolerance
       * for millisecond quantisation.  Constant-rate files advance
       * exactly one frame per run; variable-rate files hold the
       * picture through slow stretches and pass through several
       * frames in fast ones, converting only the last. */
      p->play_ns += p->frame_ns;
      {
         int have = 0;
         if (p->mp4_prefetching)
         {
            media_prefetch_mp4(p, p->play_ns - p->frame_ns / 2);
            if (!p->mp4_prefetched || p->vpts_ns > p->play_ns - p->frame_ns / 2
                  || p->mp4_prefetch_start_ns
                     > p->play_ns - p->frame_ns / 2 - p->vpts_ns)
            {
               if (p->mp4_cpu_resume && p->fb)
                  MEDIA_CORE_PREFIX(video_cb)(p->fb, p->width, p->height,
                        p->width * sizeof(uint32_t));
               else
                  MEDIA_CORE_PREFIX(video_cb)(NULL, p->width, p->height, 0);
               goto audio;
            }
            if (p->mp4_prefetch_ns > INT64_MAX - p->vpts_ns)
               p->vpts_ns = INT64_MAX;
            else
               p->vpts_ns += p->mp4_prefetch_ns;
            p->vshown += p->mp4_prefetch_count;
            p->mp4_prefetched = p->mp4_prefetching = 0;
            have = 1;
         }
         while (!p->eof && !p->hw_frame.image
               && p->vpts_ns <= p->play_ns - p->frame_ns / 2)
         {
            int dur_ms = 0;
            /* Pass-over frames are consumed without colour
             * conversion; only the frame actually presented is
             * rendered, below.  In fast variable-rate stretches this
             * saves a full-resolution blit per dropped frame. */
            int r = rmp4_video_stream_skip(p->mp4vs, &dur_ms);
            if (r == 2 && (rmp4_video_stream_wait_reason(p->mp4vs)
                        == RMP4_VIDEO_WAIT_DECODER
                     || (p->dt && !data_transfer_complete(p->dt)
                        && !data_transfer_failed(p->dt))))
            {
               /* Hold the picture until input or decoder capacity returns. */
               if (((p->mp4_hw_required || p->hw_video) && !p->vshown)
                     || p->seeking == MEDIA_MP4_SEEK_DECODE)
                  p->play_ns -= p->frame_ns;
               break;
            }
            if (r < 0 && media_mp4_leave_hw(p))
            {
               /* what this run took from it has gone with it */
               have = 0;
               if (p->seeking)
                  break;
               continue;
            }
            if (r != 1)
            {
               p->eof = 1;
               break;
            }
            have        = 1;
            p->vpts_ns += (int64_t)dur_ms * 1000000;
            p->vshown++;
            if (p->seeking == MEDIA_MP4_SEEK_DECODE)
            {
               p->seeking = MEDIA_MP4_SEEK_PRESENT;
               break;
            }
            if (p->hw_video && p->vshown == 1)
               break;
         }
         media_present_mp4(p, have);
         if (p->seeking == MEDIA_MP4_SEEK_PRESENT && !p->hw_frame.image)
         {
            p->seeking = MEDIA_MP4_SEEK_NONE;
            p->pending_seek_ns = -1;
         }
      }
mp4_presented:
      media_prefetch_mp4(p, p->play_ns > INT64_MAX - p->frame_ns / 2
            ? INT64_MAX : p->play_ns + p->frame_ns / 2);
      if (p->eof && !p->hw_frame.image)
      {
         int audio_done = 1;
#ifdef MEDIA_HAVE_AUDIO
         if (p->actx && !p->aeof)
            audio_done = 0;
#endif
         if (audio_done)
         {
            MEDIA_CORE_PREFIX(environ_cb)(RETRO_ENVIRONMENT_SHUTDOWN, NULL);
            return;
         }
      }
      goto audio;
   }
#endif

   /* Progressive fill for the native path: budget, then fan the
    * arrivals to the playback demuxer and the gather. */
   if (p->dt && !data_transfer_complete(p->dt)
         && !data_transfer_failed(p->dt)
         && !data_transfer_capped(p->dt)
         && (   p->pending_seek_ns >= 0
             || data_transfer_avail(p->dt) < media_native_read_end(p)
             || data_transfer_avail(p->dt)
                < (p->webmvs ? rwebm_video_stream_feed_frontier(p->webmvs)
                   : rwebm_tell(p->webm)) + MEDIA_FILL_LOOKAHEAD))
   {
      size_t avail = data_transfer_iterate(p->dt, 4 * 1024 * 1024);
      rwebm_set_avail(p->webm, avail);
      if (p->webmvs)
         rwebm_video_stream_set_avail(p->webmvs, avail);
      if (p->wgather)
      {
         rwebm_set_avail(p->wgather, avail);
         media_native_pump(p);
      }
      if (p->pending_seek_ns >= 0)
      {
         int64_t pos = media_seek(p, p->pending_seek_ns);
         if (   data_transfer_complete(p->dt)
             || data_transfer_capped(p->dt)
             || pos + 500000000 >= p->pending_seek_ns)
            p->pending_seek_ns = -1;
      }
   }

   /* Terminal short states are latched outside the fill block: once
    * capped, the block above is no longer entered. */
   if (   p->dt
       && (   data_transfer_failed(p->dt)
           || data_transfer_capped(p->dt))
       && !p->fill_warned)
   {
      p->fill_warned = 1;
      if (MEDIA_CORE_PREFIX(log_cb))
         MEDIA_CORE_PREFIX(log_cb)(RETRO_LOG_WARN,
            data_transfer_capped(p->dt)
               ? "[media] file exceeds this platform's read "
                 "window; playing the prefix.\n"
               : "[media] file read ended short; playing what "
                 "arrived.\n");
   }

   /* Demuxers can retain unread laces behind their walk cursors; borrowed
    * DTS packets additionally pin the audio decoder's unread source. */
   if (p->dt && p->webm && p->pending_seek_ns < 0)
   {
      size_t mfloor   = rwebm_media_floor(p->webm);
      size_t consumed = media_native_consumed(p);
      if (   consumed > mfloor
          && consumed - mfloor > MEDIA_DISCARD_MARGIN)
      {
         data_transfer_discard(p->dt, consumed - MEDIA_DISCARD_MARGIN);
         p->discarded = 1;
      }
   }

   if (p->webmvs)
   {
      media_run_webm_hw(p);
      goto audio;
   }

   media_run_webm_cpu(p, 1);

audio:
#ifdef MEDIA_HAVE_AUDIO
   if (p->actx && !p->aeof)
   {
      /* Emit decoded audio up to the presented frame's timestamp plus
       * one nominal frame of lead; at video EOF, drain about a frame
       * interval per run so the frontend's audio pacing continues to
       * throttle us through the tail. */
      int16_t buf[MEDIA_AUDIO_CHUNK * 2];
      int16_t st[MEDIA_AUDIO_CHUNK * 2];
      /* the wall clock, not the picture's timestamp: through a slow
       * stretch of a variable-rate file the picture holds while real
       * time - and the audience's audio - keeps moving */
      int64_t target = (int64_t)(((double)p->play_ns * 1e-9 + 1.0 / p->fps)
         * (double)p->arate);
      int64_t timeline_total;
      if (p->eof)
         target = p->apos + (int64_t)((double)p->arate / p->fps) + 1;
      media_audio_map(p);
      timeline_total = media_audio_timeline_total(p);
      if (timeline_total >= 0 && target > timeline_total)
         target = timeline_total;
      if (timeline_total >= 0 && p->apos >= timeline_total
            && !media_audio_may_grow(p))
         p->aeof = 1;
      while (p->apos < target)
      {
         size_t want = (size_t)(target - p->apos);
         size_t got = 0;
         int r;
         if (want > MEDIA_AUDIO_CHUNK)
            want = MEDIA_AUDIO_CHUNK;
         r = media_audio_read(p, buf, want, &got);
         if (got)
         {
            const int16_t *out = buf;
            if (p->ach == 1)
            {
               size_t i2;
               for (i2 = 0; i2 < got; i2++)
                  st[2 * i2] = st[2 * i2 + 1] = buf[i2];
               out = st;
            }
            MEDIA_CORE_PREFIX(audio_batch_cb)(out, got);
            p->apos += (int64_t)got;
         }
         if (r == AUDIO_PROCESS_NEXT && !got) break;
         if (r != AUDIO_PROCESS_NEXT || !got)
         {
            /* A demuxed progressive source can grow after this read.
             * Keep its decoder and position until more bytes arrive. */
            if ((r == AUDIO_PROCESS_NEXT || r == AUDIO_PROCESS_END)
                  && media_audio_may_grow(p))
               break;
            p->aeof = 1;
            break;
         }
      }
   }
   else
#endif
   MEDIA_CORE_PREFIX(audio_batch_cb)(p->silence, p->silence_frames);
}


/* Walk the native gather as far as the fill has reached, appending:
 * video display slots (show-frame filtered) into the pacing table,
 * audio packets into the growable blob.  Nothing is consumed at the
 * partial-read wall; the walk resumes exactly there next call.  The
 * pacing table stays sorted (a display-reordering codec can deliver
 * out of order; the sorted multiset is the display timeline), and the
 * audio decoder is rebased under the demuxed growth contract, its
 * exact playable length growing with the packets. */
static void media_native_pump(media_player_t *p)
{
   rwebm_packet pkt;
   int agrew = 0;
   if (!p->wgather)
      return;
   while (rwebm_read_packet(p->wgather, &pkt) == 1)
   {
#ifdef MEDIA_HAVE_AUDIO
      if (p->atrack >= 0 && pkt.track == p->atrack)
      {
#ifdef HAVE_RDTS_DECODER
         if (p->atype != AUDIO_TYPE_DTS)
#endif
         {
            if (!data_transfer_arena_ensure(&p->aark,
                  p->apkts_used + pkt.size))
               return;
            p->apkts = p->aark.base;
         }
         if (!media_audio_packet_reserve(p)) return;
         {
            const rwebm_track *at = rwebm_get_track(p->wgather, p->atrack);
            const int64_t maximum = (int64_t)((~(uint64_t)0) >> 1);
            if (at->codec_delay_ns > (uint64_t)maximum
                  || pkt.timestamp < -maximum + (int64_t)at->codec_delay_ns)
            { p->atime_failed = 1; return; }
            p->atimes[p->anpkts].pts = pkt.timestamp - (int64_t)at->codec_delay_ns;
            p->atimes[p->anpkts].continued = pkt.timestamp_continuation;
         }
#ifdef HAVE_RDTS_DECODER
         if (p->atype == AUDIO_TYPE_DTS)
            p->aoffsets[p->anpkts] = (size_t)(pkt.data - p->file_buf);
         else
#endif
         memcpy(p->apkts + p->apkts_used, pkt.data, pkt.size);
         p->asizes[p->anpkts++] = (uint32_t)pkt.size;
         p->apkts_used         += pkt.size;
         if (p->atype == AUDIO_TYPE_OPUS)
            p->atoc += media_opus_pkt_frames(pkt.data, pkt.size);
         if (pkt.discard_padding > 0)
            p->adiscard_ns += pkt.discard_padding;
         agrew = 1;
         continue;
      }
#endif
      if (pkt.track != p->vtrack)
         continue;
      if (!media_packet_shown(p, &pkt))
         continue;
      if (p->nvts >= p->nvts_cap)
      {
         int nc = p->nvts_cap ? p->nvts_cap * 2 : 1024;
         int64_t *nv;
         if (!(nv = (int64_t*)realloc(p->vts,
               (size_t)nc * sizeof(int64_t))))
            return;
         p->vts      = nv;
         p->nvts_cap = nc;
      }
      if (p->nvts > 0 && pkt.timestamp < p->vts[p->nvts - 1])
         p->vts_unsorted = 1;
      p->vts[p->nvts++] = pkt.timestamp;
   }
   if (p->vts_unsorted)
   {
      qsort(p->vts, (size_t)p->nvts, sizeof(int64_t), media_ts_cmp);
      p->vts_unsorted = 0;
   }
#ifdef MEDIA_HAVE_AUDIO
   if (agrew)
   {
      /* running exact playable length (binds only at the tail, long
       * after the fill has finished) */
      if (p->atype == AUDIO_TYPE_OPUS && p->atoc > 0)
      {
         p->atotal = p->atoc - media_audio_trim_frames(p)
            - (p->adiscard_ns * 48000 + 500000000) / 1000000000;
         if (p->atotal < 0)
            p->atotal = 0;
      }
#ifdef HAVE_RAAC
      if (p->atype == AUDIO_TYPE_AAC)
      {
         p->atotal = (int64_t)p->anpkts * 1024 - (int64_t)p->atrim;
         if (p->atotal < 0)
            p->atotal = 0;
      }
#endif
      if (p->actx)
      {
         const rwebm_track *at = rwebm_get_track(p->wgather, p->atrack);
         media_audio_bind(p, p->actx, at->codec_private, at->codec_private_size);
      }
   }
#else
   (void)agrew;
#endif
}

#ifdef HAVE_RMP4
/* MP4 load path: video through the rmp4_video stream glue (H.264, VP9,
 * VP8, with display-order reordering and colr-driven conversion done
 * inside), audio through the audio_transfer demuxed arms (AAC, Opus,
 * Vorbis).  8-bit XRGB8888 output. */

#ifdef MEDIA_HAVE_AUDIO
/* Append every audio packet the fill has reached to the growable
 * blob, then rebase the decoder onto the (possibly realloc-moved)
 * arrays under audio_transfer's demuxed growth contract.  The gather
 * demuxer stops at the partial-read wall (nothing consumed) and
 * resumes exactly there next call. */
static void media_mp4_audio_pump(media_player_t *p)
{
   rmp4_packet pkt;
   int grew = 0;
   if (!p->agather)
      return;
   while (rmp4_read_packet(p->agather, &pkt) == 1)
   {
      if (pkt.track != p->agtrack)
         continue;
      if (!data_transfer_arena_ensure(&p->aark,
            p->apkts_used + pkt.size))
         return;
      p->apkts = p->aark.base;
      if (!media_audio_packet_reserve(p)) return;
      p->atimes[p->anpkts].pts = pkt.timestamp;
      p->atimes[p->anpkts].continued = 0;
      memcpy(p->apkts + p->apkts_used, pkt.data, pkt.size);
      p->asizes[p->anpkts++] = (uint32_t)pkt.size;
      p->apkts_used         += pkt.size;
#ifdef HAVE_ROPUS
      if (p->atype == AUDIO_TYPE_OPUS)
         p->atoc += media_opus_pkt_frames(pkt.data, pkt.size);
#endif
      grew = 1;
   }
   if (grew)
   {
      if (p->actx)
      {
         const rmp4_track *at = rmp4_get_track(p->agather, p->agtrack);
         audio_transfer_set_demuxed_ptr(p->actx, p->atype,
               at->codec_private, at->codec_private_size,
               p->apkts, p->apkts_used, p->asizes, p->anpkts);
      }
#ifdef HAVE_ROPUS
      /* Initial gathering can finish before a decoder exists. The
       * playable total must not remain zero for a resident Opus track. */
      if (p->atype == AUDIO_TYPE_OPUS)
      {
         p->atotal = p->atoc - media_audio_trim_frames(p);
         if (p->atotal < 0) p->atotal = 0;
      }
#endif
   }
}
#endif

static bool media_load_mp4(media_player_t *p)
{
   enum retro_pixel_format fmt = RETRO_PIXEL_FORMAT_XRGB8888;
   unsigned w = 0, h = 0;
   int nframes = 0, loops = 0;
   int64_t dur_ns = 0;

   if (!MEDIA_CORE_PREFIX(environ_cb)(
            RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &fmt))
   {
      if (MEDIA_CORE_PREFIX(log_cb))
         MEDIA_CORE_PREFIX(log_cb)(RETRO_LOG_ERROR,
            "[media] XRGB8888 is not supported.\n");
      return false;
   }

   /* Progressive open: feed until the moov (and, for a faststart
    * file, almost nothing else) has arrived.  A trailing-moov file
    * degenerates to a full read here, as it must. */
   for (;;)
   {
      int need_more = 0;
      /* The fill below is sequential, so the stall range the demuxer
       * can report (need_lo/need_hi) is of no use here. */
      p->mp4vs = rmp4_video_stream_open_avail(p->file_buf,
            (size_t)p->file_len, data_transfer_avail(p->dt), &need_more,
            NULL, NULL);
#ifdef HAVE_RAV1
      if (!p->mp4vs && !need_more && media_hw_refresh)
      {
         p->mp4vs = rmp4_video_stream_open_hw_avail(p->file_buf,
               (size_t)p->file_len, data_transfer_avail(p->dt), &need_more,
               NULL, NULL);
         p->mp4_hw_required = p->mp4vs != NULL;
      }
#endif
      if (p->mp4vs)
         break;
      if (!need_more)
         break; /* The movie may contain only audio. */
      if (data_transfer_failed(p->dt) || data_transfer_complete(p->dt))
         return false;
      data_transfer_iterate(p->dt, 512 * 1024);
   }
   if (p->mp4vs)
   {
      /* The video callback consumes XRGB8888 words; have the stream's
       * blit emit that order directly (the swap is baked at the blit's
       * interleave stage at no per-frame cost), so the per-frame copy
       * below needs no per-pixel swizzle. */
      rmp4_video_stream_set_argb(p->mp4vs, 1);
      rmp4_video_stream_set_decode_ahead(p->mp4vs, 1);
      p->hw_video = 0;
      p->hw_started = 0;
      rmp4_video_stream_get_info(p->mp4vs, &w, &h, &nframes, &loops);
      if (!w || !h)
         return false;
      p->width  = w;
      p->height = h;
   }

   /* Audio and duration come from a second, persistent demuxer over
    * the same buffer: the audio-gather cursor.  It walks only as far
    * as the fill has reached, appending packets as they arrive
    * (media_mp4_audio_pump), so playback starts without the old
    * whole-file packet walk. */
   {
      int need_more = 0;
      rmp4_t *m = rmp4_open_memory_avail(p->file_buf,
            (size_t)p->file_len, data_transfer_avail(p->dt), &need_more,
            NULL, NULL);
      /* Do not silently drop unsupported video tracks. */
      if (m && !p->mp4vs)
      {
         int i;
         for (i = 0; i < rmp4_num_tracks(m); i++)
         {
            const rmp4_track *t = rmp4_get_track(m, i);
            if (t && t->type == RMP4_TRACK_VIDEO)
            {
               if (MEDIA_CORE_PREFIX(log_cb))
                  MEDIA_CORE_PREFIX(log_cb)(RETRO_LOG_ERROR,
                        "[media] No supported MP4 video track.\n");
               rmp4_close(m);
               return false;
            }
         }
      }
      if (m)
      {
         dur_ns = rmp4_duration_ns(m);
#ifdef MEDIA_HAVE_AUDIO
         {
            const rmp4_track *at = NULL;
            int i, atrack = -1;
            for (i = 0; i < rmp4_num_tracks(m); i++)
            {
               const rmp4_track *t = rmp4_get_track(m, i);
               if (!t || t->type != RMP4_TRACK_AUDIO || atrack >= 0)
                  continue;
#ifdef HAVE_RAAC
               if (t->codec == RMP4_CODEC_AAC && t->codec_private_size)
               {
                  atrack   = i;
                  at       = t;
                  p->atype = AUDIO_TYPE_AAC;
               }
#endif
#ifdef HAVE_ROPUS
               if (t->codec == RMP4_CODEC_OPUS && t->codec_private_size
                     && atrack < 0)
               {
                  atrack   = i;
                  at       = t;
                  p->atype = AUDIO_TYPE_OPUS;
               }
#endif
#ifdef HAVE_RVORBIS
               if (t->codec == RMP4_CODEC_VORBIS && t->codec_private_size
                     && atrack < 0)
               {
                  atrack   = i;
                  at       = t;
                  p->atype = AUDIO_TYPE_VORBIS;
               }
#endif
            }
#if defined(HAVE_RMP3) || defined(HAVE_RLPCM) || defined(HAVE_RWMA)
            if (atrack < 0)
            {
               for (i = 0; i < rmp4_num_tracks(m); i++)
               {
                  const rmp4_track *t = rmp4_get_track(m, i);
                  if (!t) continue;
#ifdef HAVE_RMP3
                  if (t->codec == RMP4_CODEC_MPEG_AUDIO
                        && !memcmp(p->file_buf, "FLV\1", 4))
                     p->atype = AUDIO_TYPE_MP3;
                  else
#endif
#ifdef HAVE_RWMA
                  if (t->codec == RMP4_CODEC_WMA2)
                     p->atype = AUDIO_TYPE_WMA;
                  else
#endif
#ifdef HAVE_RLPCM
                  if (t->codec == RMP4_CODEC_PCM)
                     p->atype = AUDIO_TYPE_LPCM;
                  else
#endif
                     continue;
                  p->actx = audio_transfer_new(p->atype);
                  if (!p->actx) break;
                  audio_transfer_set_buffer_ptr(p->actx, p->atype,
                        p->file_buf, (size_t)p->file_len);
                  audio_transfer_set_avail(p->actx, p->atype, data_transfer_avail(p->dt));
                  if (!audio_transfer_set_container_track(p->actx, p->atype, i)
                        || !audio_transfer_start(p->actx, p->atype)
                        || !audio_transfer_info(p->actx, p->atype,
                           &p->ach, &p->arate, NULL)
                        || !media_audio_channels(p))
                  {
                     audio_transfer_free(p->actx, p->atype);
                     p->actx = NULL;
                  }
                  p->atotal = -1;
                  break;
               }
            }
#endif
            if (atrack >= 0)
            {
               uint32_t tcount = 0;
               rmp4_track_pts(m, atrack, &tcount);
               p->agather = m;
               p->agtrack = atrack;
               m          = NULL;   /* ownership moved to the player */
#ifdef HAVE_ROPUS
               if (p->atype == AUDIO_TYPE_OPUS
                     && at->codec_private_size >= 19)
                  p->apreskip = at->codec_private[10]
                     | ((int64_t)at->codec_private[11] << 8);
#endif
               /* Exact playable length so emission stops with the
                * presentation timeline.  For AAC it comes straight
                * from the sample tables - no packet walk; for Opus it
                * accumulates from each appended packet's TOC. */
               p->atrim = at->media_skip;
               p->atotal = -1;
               if (p->atype == AUDIO_TYPE_AAC)
                  p->atotal = (int64_t)tcount * 1024
                     - (int64_t)at->media_skip;
#ifdef HAVE_ROPUS
               if (p->atype == AUDIO_TYPE_OPUS)
                  p->atotal = 0;    /* grows with the pump */
#endif
               if (p->atotal < 0 && p->atype != AUDIO_TYPE_VORBIS)
                  p->atotal = 0;
               media_mp4_audio_pump(p);   /* what has arrived so far */
               p->actx = audio_transfer_new(p->atype);
               if (p->actx
                     && audio_transfer_set_demuxed_ptr(p->actx,
                        p->atype, at->codec_private,
                        at->codec_private_size,
                        p->apkts, p->apkts_used, p->asizes, p->anpkts)
                     && (p->atype != AUDIO_TYPE_AAC
                        || audio_transfer_set_start_trim(p->actx,
                           p->atype, at->media_skip))
                     && audio_transfer_start(p->actx, p->atype)
                     && audio_transfer_info(p->actx, p->atype,
                        &p->ach, &p->arate, NULL)
                     && media_audio_channels(p))
               {
                  media_audio_trim_reset(p);
                  if (MEDIA_CORE_PREFIX(log_cb))
                     MEDIA_CORE_PREFIX(log_cb)(RETRO_LOG_INFO,
                        "[media] mp4 audio: %s, %u Hz, %u ch, "
                        "%u packets in the tables.\n",
                        p->atype == AUDIO_TYPE_AAC ? "AAC"
                        : p->atype == AUDIO_TYPE_OPUS ? "Opus"
                        : "Vorbis",
                        p->arate, p->ach, (unsigned)tcount);
               }
               else
               {
                  if (MEDIA_CORE_PREFIX(log_cb))
                     MEDIA_CORE_PREFIX(log_cb)(RETRO_LOG_WARN,
                        "[media] mp4 audio track unusable; "
                        "playing silent.\n");
                  if (p->actx)
                     audio_transfer_free(p->actx, p->atype);
                  p->actx = NULL;
                  data_transfer_arena_release(&p->aark);
                  free(p->asizes);
                  free(p->atimes);
                  p->atimes = NULL;
                  p->apkts  = NULL;
                  p->asizes = NULL;
                  p->apkts_used = p->anpkts = p->anpkts_cap = 0;
                  rmp4_close(p->agather);
                  p->agather = NULL;
               }
            }
         }
#endif /* MEDIA_HAVE_AUDIO */
      }
      if (m)
         rmp4_close(m);
   }

   p->dur_ns = dur_ns > 0 ? dur_ns : 0;
   if (!p->mp4vs)
   {
#ifdef MEDIA_HAVE_AUDIO
      if (!p->actx)
         return false;
      p->mp4_audio_only = 1;
      p->width = p->height = 1;
      p->fps = 60.0;
      p->frame_ns = (int64_t)(1000000000.0 / p->fps + 0.5);
      return media_make_framebuffer(p, true);
#else
      return false;
#endif
   }
   /* the true mean rate comes from the timestamp span (presentation is
    * paced against the timestamps, so the announced rate must be their
    * mean or the pacing clock drifts); the duration-derived rate is
    * the fallback */
   {
      int64_t span_ms = rmp4_video_stream_span_ms(p->mp4vs);
      if (nframes > 1 && span_ms > 0)
         p->fps = (double)(nframes - 1) * 1000.0 / (double)span_ms;
      else if (nframes > 1 && dur_ns > 0)
         p->fps = (double)nframes * 1000000000.0 / (double)dur_ns;
      else
         p->fps = 30.0;
   }
   if (p->fps < 1.0 || p->fps > 240.0)
      p->fps = 30.0;

   if (!p->mp4_hw_required && !media_hw_refresh
         && !media_make_framebuffer(p, false))
      return false;
   p->silence_frames = (size_t)(media_audio_rate(p) / p->fps) + 1;
   p->frame_ns       = (int64_t)(1000000000.0 / p->fps + 0.5);
   p->silence = (int16_t*)calloc(p->silence_frames * 2, sizeof(int16_t));
   if (!p->silence)
      return false;
   rmp4_video_stream_set_output(p->mp4vs, p->fb);
   {
      const int64_t maximum = (int64_t)((~(uint64_t)0) >> 1);
      int64_t span_ms = rmp4_video_stream_span_ms(p->mp4vs);
      int64_t delay = rmp4_video_stream_presentation_delay_ns(p->mp4vs);
      if (span_ms < 0 || span_ms > (maximum - p->frame_ns) / 1000000
            || delay < 0 || delay > maximum - p->frame_ns - span_ms * 1000000)
         return false;
      p->vpts_ns = delay;
   }

   if (MEDIA_CORE_PREFIX(log_cb))
      MEDIA_CORE_PREFIX(log_cb)(RETRO_LOG_INFO,
         "[media] mp4 %ux%u, %.3f fps, %d frames.\n",
         p->width, p->height, p->fps, nframes);
   return true;
}
#endif /* HAVE_RMP4 */

#ifdef HAVE_RWMA
static bool media_load_wma(media_player_t *p, const char *path)
{
   struct retro_audio_sample_float_callback callback;
   enum retro_pixel_format pixel = RETRO_PIXEL_FORMAT_XRGB8888;
   size_t length = 0, keep, capacity;
   uint64_t header = 0;
   unsigned i;
   p->dt = data_transfer_open_window(path, 64*1024);
   if (!p->dt) return false;
   p->file_buf = (uint8_t*)data_transfer_window_base(p->dt, &length);
   if (!p->file_buf || length < 12 || length > (uint64_t)INT64_MAX) return false;
   p->file_len = (int64_t)length;
   keep = length < 64*1024 ? length : 64*1024;
   if (length >= 30 && !memcmp(p->file_buf, "\x30\x26\xb2\x75\x8e\x66\xcf\x11", 8))
   {
      for (i = 0; i < 8; i++) header |= (uint64_t)p->file_buf[16+i] << (i*8);
      if (header > 16*1024*1024 || header > length || length - (size_t)header < 50)
         return false;
      if (header + 50 > keep)
      {
         keep = (size_t)header + 50;
         if (!data_transfer_window_grow_keep(p->dt, keep)) return false;
      }
   }
   p->atype = AUDIO_TYPE_WMA;
   p->actx = audio_transfer_new(p->atype);
   if (!p->actx) return false;
   audio_transfer_set_buffer_ptr(p->actx, p->atype, p->file_buf, length);
   audio_transfer_set_avail(p->actx, p->atype, keep);
   if (!audio_transfer_start(p->actx, p->atype) ||
         !audio_transfer_info(p->actx, p->atype, &p->ach, &p->arate, NULL) ||
         !p->ach || p->ach > 8 || p->arate < 8000 || p->arate > 192000)
      return false;
   if (!audio_transfer_stereo_matrix(p->actx,p->atype,p->wma_matrix)) return false;
   capacity = (p->arate + 59) / 60;
   p->wma_pcm = (float*)malloc(capacity * (p->ach > 2 ? p->ach : 2) * sizeof(float));
   memset(&callback, 0, sizeof(callback));
   if (MEDIA_CORE_PREFIX(environ_cb)(RETRO_ENVIRONMENT_GET_AUDIO_SAMPLE_BATCH_FLOAT, &callback))
      p->wma_batch = callback.batch;
   if (!p->wma_batch)
   {
      p->wma_s16 = (int16_t*)malloc(capacity * 2 * sizeof(int16_t));
      if (!p->wma_s16) return false;
      convert_float_to_s16_init_simd();
   }
   p->fb = (uint32_t*)calloc(1, sizeof(uint32_t));
   if (!p->wma_pcm || !p->fb || !MEDIA_CORE_PREFIX(environ_cb)(
            RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &pixel)) return false;
   p->width = p->height = 1; p->fps = 60; p->wma_audio_only = 1;
   data_transfer_window_punch(p->dt, 0, audio_transfer_buffer_tell(p->actx,p->atype));
   return true;
}
#endif

bool MEDIA_CORE_PREFIX(retro_load_game)(const struct retro_game_info *info)
{
   media_player_t *p = &media_player;
   enum retro_pixel_format fmt = RETRO_PIXEL_FORMAT_XRGB8888;
   enum retro_pixel_format fmt10 = RETRO_PIXEL_FORMAT_XRGB2101010;
   int want10 = 0;
   const rwebm_track *vt = NULL;
   int64_t len = 0;
   int i;
   int64_t dur_ns;

   if (!info || !info->path)
      return false;

#ifdef HAVE_RDVDPLAYER
   {
      const char *extension = path_get_extension(info->path);
      if (string_is_equal_noncase(extension, "ifo")
            || string_is_equal_noncase(extension, "vob")
            || string_is_equal_noncase(extension, "iso"))
         return dvd_media_load(info->path, MEDIA_CORE_PREFIX(environ_cb));
   }
#endif

   memset(p, 0, sizeof(*p));
   p->pending_seek_ns = -1;
#ifdef HAVE_RWMA
   {
      const char *ext = path_get_extension(info->path);
      if (string_is_equal_noncase(ext, "wma") || string_is_equal_noncase(ext, "xwma") || string_is_equal_noncase(ext, "xma"))
      {
         if (media_load_wma(p, info->path)) return true;
         goto error;
      }
   }
#endif

   /* The file arrives through a data_transfer: a stable full-size
    * buffer filled incrementally.  MP4 plays progressively (the fill
    * continues during retro_run); the native WebM path fills to
    * completion below, load-time behaviour unchanged. */
   {
      size_t l = 0;
      /* The prefix has one retirement owner. Video, gather and borrowed
       * audio spans pin the lowest byte still needed by any cursor. */
      if (!(p->dt = data_transfer_open_prefix(info->path, 0)))
         goto error;
      p->file_buf = (uint8_t*)data_transfer_ptr(p->dt, &l);
      len         = (int64_t)l;
      if (!p->file_buf || len <= 0)
         goto error;
      /* enough for the container sniff */
      while (data_transfer_avail(p->dt) < 8
            && !data_transfer_complete(p->dt)
            && !data_transfer_failed(p->dt))
         data_transfer_iterate(p->dt, 64 * 1024);
      if (data_transfer_avail(p->dt) < 8)
         goto error;
   }
   p->file_len = len;
#ifdef HAVE_RAVI
   if (len >= 12 && !memcmp(p->file_buf, "RIFF", 4))
   {
      while (!data_transfer_complete(p->dt) && !data_transfer_failed(p->dt))
         data_transfer_iterate(p->dt, 1024 * 1024);
      if (!data_transfer_failed(p->dt) && media_load_avi(p, (size_t)len) &&
          MEDIA_CORE_PREFIX(environ_cb)(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &fmt))
         return true;
      goto error;
   }
#endif
#ifdef MEDIA_HAVE_AUDIO
   data_transfer_arena_init(&p->aark, (size_t)len);
#endif

#ifdef HAVE_RMP4
   /* Container sniff: ISO-BMFF starts with a box whose type sits at
    * offset 4 ('ftyp' in practice, but any box means BMFF); WebM/MKV
    * starts with the EBML magic.  Only MP4 goes down the mp4 path;
    * everything else tries the EBML demuxer as before. */
   if (len >= 8
         && (   !memcmp(p->file_buf, "FLV\1", 4)
             || !memcmp(p->file_buf + 4, "ftyp", 4)
             || !memcmp(p->file_buf + 4, "udta", 4)
             || !memcmp(p->file_buf + 4, "wide", 4)
             || !memcmp(p->file_buf + 4, "moov", 4)
             || !memcmp(p->file_buf + 4, "styp", 4)))
   {
      if (media_load_mp4(p))
         return true;
      goto error;
   }
#endif

   /* Prefer native 10-bit output, but only when the driver truly presents a
    * 10-bit surface end to end. SET_PIXEL_FORMAT(XRGB2101010) always
    * succeeds - the frontend silently narrows to 8-bit when the driver is not
    * 10-bit capable - so asking it alone would make us emit 10-bit that gets
    * thrown away: for 8-bit sources that is a pointless <<2 then >>2 round
    * trip, and for 10-bit sources the frontend truncates where our own 8-bit
    * path would round. GET_HDR_METADATA reports the real capability,
    * so we only take the 10-bit path when it will survive; otherwise we go
    * straight to XRGB8888 and tone-map to 8 bits directly. Older frontends
    * that do not recognise the query leave want10 = 0 (safe: plain 8-bit). */
   {
      struct retro_hdr_metadata meta;
      memset(&meta, 0, sizeof(meta));
      meta.version = 1;
      meta.size    = sizeof(meta);
      if (MEDIA_CORE_PREFIX(environ_cb)(
               RETRO_ENVIRONMENT_GET_HDR_METADATA, &meta)
            && (meta.source_formats & RETRO_HDR_SOURCE_FORMAT_HDR10_2101010)
            && MEDIA_CORE_PREFIX(environ_cb)(
               RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &fmt10))
         want10 = 1;
      else if (!MEDIA_CORE_PREFIX(environ_cb)(
               RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &fmt))
      {
         if (MEDIA_CORE_PREFIX(log_cb))
            MEDIA_CORE_PREFIX(log_cb)(RETRO_LOG_ERROR,
               "[media] XRGB8888 is not supported.\n");
         goto error;
      }
   }
   p->pix10 = want10;

   /* Progressive open: the EBML header and Tracks sit at the front. */
   for (;;)
   {
      int need_more = 0;
      p->webm = rwebm_open_memory_avail(p->file_buf, (size_t)len,
            data_transfer_avail(p->dt), &need_more);
      if (p->webm)
         break;
      if (!need_more || data_transfer_failed(p->dt)
            || data_transfer_complete(p->dt))
         goto error;
      data_transfer_iterate(p->dt, 256 * 1024);
   }

   p->vtrack = -1;
   for (i = 0; i < rwebm_num_tracks(p->webm); i++)
   {
      const rwebm_track *t = rwebm_get_track(p->webm, i);
      if (t->type != RWEBM_TRACK_VIDEO)
         continue;
      if (t->codec == RWEBM_CODEC_VP9)
      {
         p->vtrack = i;
         vt = t;
         break;
      }
#ifdef HAVE_RAV1
      if (t->codec == RWEBM_CODEC_AV1 && media_hw_refresh && p->vtrack < 0)
      {
         p->vtrack = i;
         vt = t;
      }
#endif
#ifdef MEDIA_HAVE_H264
      if (t->codec == RWEBM_CODEC_H264 && t->codec_private_size
            && p->vtrack < 0)
      {
         p->vtrack = i;
         vt = t;
      }
#endif
#ifdef HAVE_RWEBP
      if (t->codec == RWEBM_CODEC_VP8 && p->vtrack < 0)
      {
         p->vtrack = i;
         vt = t;
      }
#endif
   }
#ifdef MEDIA_HAVE_AUDIO
   p->atrack = -1;
   for (i = 0; i < rwebm_num_tracks(p->webm); i++)
   {
      const rwebm_track *t = rwebm_get_track(p->webm, i);
      if (t->type != RWEBM_TRACK_AUDIO || p->atrack >= 0)
         continue;
#ifdef HAVE_ROPUS
      if (t->codec == RWEBM_CODEC_OPUS && t->codec_private_size)
      {
         p->atrack = i;
         p->atype  = AUDIO_TYPE_OPUS;
      }
#endif
#ifdef HAVE_RVORBIS
      if (t->codec == RWEBM_CODEC_VORBIS && t->codec_private_size
            && p->atrack < 0)
      {
         p->atrack = i;
         p->atype  = AUDIO_TYPE_VORBIS;
      }
#endif
#ifdef HAVE_RDTS_DECODER
      if (t->codec == RWEBM_CODEC_DTS && p->atrack < 0)
      {
         p->atrack = i;
         p->atype = AUDIO_TYPE_DTS;
      }
#endif
#ifdef HAVE_RAAC
      if (t->codec == RWEBM_CODEC_AAC && t->codec_private_size
            && p->atrack < 0)
      {
         p->atrack = i;
         p->atype  = AUDIO_TYPE_AAC;
      }
#endif
   }
#endif
   if (p->vtrack < 0 || !vt || !vt->width || !vt->height)
   {
      if (MEDIA_CORE_PREFIX(log_cb))
         MEDIA_CORE_PREFIX(log_cb)(RETRO_LOG_ERROR,
            "[media] No supported video track found.\n");
      goto error;
   }
#ifdef HAVE_RAV1
   if (vt->codec == RWEBM_CODEC_AV1)
   {
      rav1_config_t config;
      if (!rav1_config_parse(&config, vt->codec_private,
               vt->codec_private_size))
         goto error;
      if (config.sequence.data
            && !rav1_config_sequence(&p->av1_sequence, &config))
         goto error;
      p->webm_hw_required = 1;
   }
#endif
   p->codec  = vt->codec;
   p->width  = vt->width;
   p->height = vt->height;

   /* One persistent gather demuxer builds the pacing table and the
    * audio blob as far as the fill has reached; retro_run keeps
    * pumping it as the rest of the file arrives.  Feed here only far
    * enough for a frame-rate estimate (the announced rate is the
    * schedule's mean; a 512-slot prefix pins it for constant-rate
    * files and approximates genuine VFR no worse than a mean ever
    * did) and for the audio decoder's setup. */
   {
      int need_more = 0;
      p->wgather = rwebm_open_memory_avail(p->file_buf, (size_t)len,
            data_transfer_avail(p->dt), &need_more);
      if (!p->wgather)
         goto error;
      rwebm_set_inert_callback(p->wgather, media_native_inert, p->dt);
#ifdef MEDIA_HAVE_AUDIO
      if (p->atrack >= 0)
      {
         const rwebm_track *at0 = rwebm_get_track(p->webm, p->atrack);
         if (p->atype == AUDIO_TYPE_OPUS
               && at0->codec_private_size >= 19)
            p->apreskip = at0->codec_private[10]
               | ((int64_t)at0->codec_private[11] << 8);
#ifdef HAVE_RAAC
         if (p->atype == AUDIO_TYPE_AAC)
            /* Gathered timestamps already subtract CodecDelay. AAC
             * has no additional mandatory pre-skip like Opus; negative
             * presentation samples are discarded by media_audio_read. */
            p->atrim = 0;
#endif
         p->atotal = -1;
      }
#endif
      for (;;)
      {
         media_native_pump(p);
         if (p->nvts >= 512
               || data_transfer_complete(p->dt)
               || data_transfer_failed(p->dt))
            break;
         data_transfer_iterate(p->dt, 256 * 1024);
         rwebm_set_avail(p->webm, data_transfer_avail(p->dt));
         rwebm_set_avail(p->wgather, data_transfer_avail(p->dt));
      }
#ifdef MEDIA_HAVE_AUDIO
      if (p->atrack >= 0 && p->anpkts)
      {
         const rwebm_track *at = rwebm_get_track(p->webm, p->atrack);
         p->actx = audio_transfer_new(p->atype);
         if (p->actx
               && media_audio_bind(p, p->actx, at->codec_private, at->codec_private_size)
               && (p->atype != AUDIO_TYPE_AAC
                  || audio_transfer_set_start_trim(p->actx,
                     p->atype, p->atrim))
               && audio_transfer_start(p->actx, p->atype)
               && audio_transfer_info(p->actx, p->atype,
                  &p->ach, &p->arate, NULL)
               && media_audio_channels(p))
         {
            media_audio_trim_reset(p);
            if (MEDIA_CORE_PREFIX(log_cb))
               MEDIA_CORE_PREFIX(log_cb)(RETRO_LOG_INFO,
                  "[media] audio: %s, %u Hz, %u ch.\n",
                  p->atype == AUDIO_TYPE_OPUS ? "Opus"
                  : p->atype == AUDIO_TYPE_AAC ? "AAC"
                  : p->atype == AUDIO_TYPE_DTS ? "DTS core" : "Vorbis",
                  p->arate, p->ach);
         }
         else
         {
            if (MEDIA_CORE_PREFIX(log_cb))
               MEDIA_CORE_PREFIX(log_cb)(RETRO_LOG_WARN,
                  "[media] audio track unusable; playing silent.\n");
            if (p->actx)
               audio_transfer_free(p->actx, p->atype);
            p->actx = NULL;
            data_transfer_arena_release(&p->aark);
#ifdef HAVE_RDTS_DECODER
            free(p->aoffsets); p->aoffsets = NULL;
#endif
            free(p->asizes);
            free(p->atimes);
            p->atimes = NULL;
            p->apkts  = NULL;
            p->asizes = NULL;
            p->atrack = -1;   /* the pump stops gathering it */
         }
      }
#endif
   }
   dur_ns = rwebm_duration_ns(p->webm);
   p->dur_ns = dur_ns > 0 ? dur_ns : 0;
   /* The frame rate comes from the video track's own span, not the
    * container duration (which includes the audio tail): presentation
    * is paced against the timestamp schedule, so the announced rate
    * must be the schedule's true mean or the pacing clock drifts. */
   /* Precedence: with the pacing table complete (the fill finished
    * during load - every pre-progressive load did), the table's own
    * span, exactly the historical derivation; otherwise the muxer's
    * declared DefaultDuration, exact and header-only; last, the
    * scanned prefix's mean. */
   if ((!p->dt || data_transfer_complete(p->dt))
         && p->nvts > 1 && p->vts[p->nvts - 1] > p->vts[0])
      p->fps = (double)(p->nvts - 1) * 1000000000.0
         / (double)(p->vts[p->nvts - 1] - p->vts[0]);
   else if (vt->default_duration_ns > 0)
      p->fps = 1000000000.0 / (double)vt->default_duration_ns;
   else if (p->nvts > 1 && p->vts[p->nvts - 1] > p->vts[0])
      p->fps = (double)(p->nvts - 1) * 1000000000.0
         / (double)(p->vts[p->nvts - 1] - p->vts[0]);
   else
      p->fps = 30.0;
   if (p->fps < 1.0 || p->fps > 240.0)
      p->fps = 30.0;

   if (p->codec == RWEBM_CODEC_VP9)
   {
      p->vp9 = (rvp9_dec*)calloc(1, sizeof(*p->vp9));
      if (!p->vp9)
         goto error;
   }
#ifdef MEDIA_HAVE_H264
   else if (p->codec == RWEBM_CODEC_H264)
   {
      p->h264 = rh264_video_open();
      if (!p->h264)
         goto error;
      rh264_video_set_extradata(p->h264, vt->codec_private,
            vt->codec_private_size);
   }
#endif
#ifdef HAVE_RWEBP
   else if (p->codec == RWEBM_CODEC_VP8)
   {
      p->vp8 = rvp8_video_open();
      if (!p->vp8)
         goto error;
   }
#endif

   if (!p->webm_hw_required && !media_hw_refresh
         && !media_make_framebuffer(p, false))
      goto error;
   p->silence_frames = (size_t)(media_audio_rate(p) / p->fps) + 1;
   p->frame_ns       = (int64_t)(1000000000.0 / p->fps + 0.5);
   /* pace from the first frame's timestamp, wherever the container
    * starts its clock */
   p->play_ns        = p->nvts ? p->vts[0] : 0;
   p->silence = (int16_t*)calloc(p->silence_frames * 2, sizeof(int16_t));
   if (!p->silence)
      goto error;

   if (MEDIA_CORE_PREFIX(log_cb))
      MEDIA_CORE_PREFIX(log_cb)(RETRO_LOG_INFO,
         "[media] %ux%u %s, %.3f fps, %d video packets.\n",
         p->width, p->height,
         p->webm_hw_required ? "AV1"
         : p->codec == RWEBM_CODEC_VP9 ? "VP9"
         : p->codec == RWEBM_CODEC_H264 ? "H.264" : "VP8", p->fps, p->nvts);
   return true;

error:
   media_free_player(p);
   return false;
}

bool MEDIA_CORE_PREFIX(retro_load_game_special)(unsigned type,
      const struct retro_game_info *info, size_t num)
{
   (void)type;
   (void)info;
   (void)num;
   return false;
}

void MEDIA_CORE_PREFIX(retro_unload_game)(void)
{
#ifdef HAVE_RDVDPLAYER
   if (dvd_media_active())
   {
      dvd_media_unload();
      return;
   }
#endif
   media_free_player(&media_player);
}

unsigned MEDIA_CORE_PREFIX(retro_get_region)(void)
{
   return RETRO_REGION_NTSC;
}

void *MEDIA_CORE_PREFIX(retro_get_memory_data)(unsigned id)
{
   (void)id;
   return NULL;
}

size_t MEDIA_CORE_PREFIX(retro_get_memory_size)(unsigned id)
{
   (void)id;
   return 0;
}

/* The state of a movie is its position; serialising it makes the
 * frontend's save-state machinery a resume feature - saving on exit
 * and loading on start picks playback up where it left off, restored
 * through the same seek path the transport controls use. */
#define MEDIA_STATE_SIZE 40

size_t MEDIA_CORE_PREFIX(retro_serialize_size)(void)
{
#ifdef HAVE_RAVI
   if (media_player.avi_decoder) return 0;
#endif
#ifdef HAVE_RDVDPLAYER
   if (dvd_media_active()) return 0;
#endif
#ifdef HAVE_RWMA
   if (media_player.wma_audio_only) return 0;
#endif
   return MEDIA_STATE_SIZE;
}

bool MEDIA_CORE_PREFIX(retro_serialize)(void *data, size_t size)
{
   media_player_t *p = &media_player;
   uint8_t *d = (uint8_t*)data;
   uint64_t v = (uint64_t)p->vpts_ns;
   uint64_t s = (uint64_t)p->vshown;
   uint64_t clock = (uint64_t)p->play_ns;
   uint64_t audio_pos = 0;
   int i;
#ifdef HAVE_RAVI
   if (media_player.avi_decoder) return false;
#endif
#ifdef HAVE_RDVDPLAYER
   if (dvd_media_active()) return false;
#endif
#ifdef HAVE_RWMA
   if (p->wma_audio_only) return false;
#endif
   if (size < MEDIA_STATE_SIZE || !d || !p->file_buf)
      return false;
#ifdef HAVE_RMP4
   if (p->mp4vs && !p->mp4_restoring
         && (p->seeking == MEDIA_MP4_SEEK_SCAN
            || p->seeking == MEDIA_MP4_SEEK_DECODE))
      return false;
#endif
#ifdef MEDIA_HAVE_AUDIO
   audio_pos = (uint64_t)p->apos;
#endif
   d[0] = 'W'; d[1] = 'P'; d[2] = 'O'; d[3] = 'S';
   d[4] = 3;   d[6] = 0;   d[7] = 0;
   /* Whether playback had already ended.  The clock and slot below
    * describe a position, and at the end of a movie that position is
    * the last frame - restoring from them alone resumes just before
    * the end instead of at it.  Older states leave this zero, which is
    * what they meant. */
   d[5] = (uint8_t)(p->eof ? 1 : 0);
#ifdef MEDIA_HAVE_AUDIO
   if (p->aeof)
      d[5] |= 2;
#endif
   for (i = 0; i < 8; i++)
   {
      d[8 + i]  = (uint8_t)(v >> (8 * i));
      d[16 + i] = (uint8_t)(s >> (8 * i));
      d[24 + i] = (uint8_t)(clock >> (8 * i));
      d[32 + i] = (uint8_t)(audio_pos >> (8 * i));
   }
   return true;
}

bool MEDIA_CORE_PREFIX(retro_unserialize)(const void *data, size_t size)
{
   media_player_t *p = &media_player;
   const uint8_t *d = (const uint8_t*)data;
   uint64_t v = 0, s = 0, clock = 0, audio_pos = 0;
   int i;
#ifdef HAVE_RAVI
   if (media_player.avi_decoder) return false;
#endif
#ifdef HAVE_RDVDPLAYER
   if (dvd_media_active()) return false;
#endif
#ifdef HAVE_RWMA
   if (p->wma_audio_only) return false;
#endif
   if (size < 16 || !d || !p->file_buf)
      return false;
   if (d[0] != 'W' || d[1] != 'P' || d[2] != 'O' || d[3] != 'S')
      return false;
   for (i = 0; i < 8; i++)
      v |= (uint64_t)d[8 + i] << (8 * i);
   if (v > INT64_MAX)
      return false;
   if (d[4] == 3)
   {
      if (size < MEDIA_STATE_SIZE)
         return false;
      for (i = 0; i < 8; i++)
      {
         s         |= (uint64_t)d[16 + i] << (8 * i);
         clock     |= (uint64_t)d[24 + i] << (8 * i);
         audio_pos |= (uint64_t)d[32 + i] << (8 * i);
      }
      if (     s > INT_MAX || clock > (uint64_t)(INT64_MAX - p->frame_ns)
            || audio_pos > INT64_MAX || (d[5] & ~3))
         return false;
      p->pending_seek_ns = -1;
      p->seeking = 0;
#ifdef HAVE_RMP4
      if (p->mp4vs)
      {
         if (p->dt && p->discarded)
         {
            data_transfer_refill(p->dt, 0);
            p->discarded = 0;
         }
         p->mp4_restoring = 0;
         media_drop_hw(p);
         if (rmp4_video_stream_seek_frame(p->mp4vs,
               s > 0 ? (int)s - 1 : 0) < 0)
            return false;
         p->hw_video = media_hw_refresh && rmp4_video_stream_set_hw(p->mp4vs, 0);
         if (s > 0)
         {
            if (p->hw_video)
            {
               p->hw_restart = 0;
               p->mp4_restoring = 1;
               p->seeking = MEDIA_MP4_SEEK_SCAN;
               p->pending_seek_ns = (int64_t)v;
            }
            else if (rmp4_video_stream_skip(p->mp4vs, NULL) != 1
                  || !media_make_framebuffer(p, false)
                  || !rmp4_video_stream_render(p->mp4vs))
               return false;
         }
      }
      else
#endif
      if (s > 0)
         media_seek_internal(p, (int64_t)v, (int64_t)s - 1);
      else
         MEDIA_CORE_PREFIX(retro_reset)();
      p->vpts_ns = (int64_t)v;
      p->vshown  = (int64_t)s;
      p->play_ns = (int64_t)clock;
      p->webm_restore_clock = s > 0
            && (p->webmvs || p->webm_hw_required);
      p->eof     = (d[5] & 1) != 0;
#ifdef MEDIA_HAVE_AUDIO
      if (!media_seek_audio(p, (int64_t)audio_pos))
         return false;
      p->apos = (int64_t)audio_pos;
      p->aeof = (d[5] & 2) != 0;
#endif
#ifdef HAVE_RMP4
      if (p->mp4vs && p->hw_video && !s && p->play_ns < p->vpts_ns)
      {
         if (!media_make_framebuffer(p, true))
            return false;
         p->seeking = MEDIA_MP4_SEEK_BLANK;
      }
      if (p->mp4_restoring && media_mp4_restore_step(p) < 0)
      {
         p->mp4_restoring = 0;
         p->seeking = MEDIA_MP4_SEEK_NONE;
         p->pending_seek_ns = -1;
         return false;
      }
#endif
      return true;
   }
   if (d[4] == 2 && size >= 24)
   {
      for (i = 0; i < 8; i++)
         s |= (uint64_t)d[16 + i] << (8 * i);
      if (s > INT_MAX)
         return false;
      /* the slot is exact where the pts clock can run ahead of the
       * display position (H.264 reordering); the mp4 branch keeps
       * using the timestamp, whose own table is exact */
#ifdef HAVE_RMP4
      if (p->mp4vs)
         media_seek(p, (int64_t)v);
      else
#endif
         media_seek_internal(p, (int64_t)v,
               s > 0 ? (int64_t)s - 1 : 0);
      /* a state taken after the last frame restores to the end, with
       * that frame held, rather than to just before it */
      if (d[5])
         p->eof = 1;
      return true;
   }
   if (d[4] != 1)
      return false;
   media_seek(p, (int64_t)v);
   return true;
}

void MEDIA_CORE_PREFIX(retro_cheat_reset)(void) { }

void MEDIA_CORE_PREFIX(retro_cheat_set)(unsigned idx, bool enabled,
      const char *code)
{
   (void)idx;
   (void)enabled;
   (void)code;
}
