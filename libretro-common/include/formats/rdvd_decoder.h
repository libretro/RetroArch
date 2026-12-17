/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: MIT */
#ifndef LIBRETRO_RDVD_DECODER_H
#define LIBRETRO_RDVD_DECODER_H
#include <formats/rmpeg1_video.h>
#include <formats/rmpeg1_ps.h>
#include <formats/rdvd_packet.h>
RETRO_BEGIN_DECLS

typedef struct rdvd_decoder rdvd_decoder_t;
enum rdvd_decode_result
{
   RDVD_DECODE_MORE = 0,
   RDVD_DECODE_VIDEO,
   RDVD_DECODE_AUDIO,
   RDVD_DECODE_NAV,
   RDVD_DECODE_END,
   RDVD_DECODE_ERROR,
   RDVD_DECODE_ENCRYPTED,
   RDVD_DECODE_UNSUPPORTED,
   RDVD_DECODE_NEED_VIDEO,
   RDVD_DECODE_SUBPICTURE
};
typedef struct rdvd_decoded
{
   rmpeg1_video_frame_t video;
   const float *pcm;
   size_t frames;
   unsigned channels, sample_rate;
   uint32_t layout;
   uint64_t pts;
   unsigned rate_num, rate_den;
   unsigned aspect_code;
   rdvd_packet_t nav;
   rdvd_packet_t subpicture;
} rdvd_decoded_t;

/* One owner decodes MPEG-2 video and one DVD AC-3, LPCM or DTS core substream.
 * DTS requires HAVE_RDTS_DECODER; DTS-HD extensions are not decoded.
 * Stream indices are zero-based. No filesystem, clock or presentation
 * policy: the caller supplies decrypted program-stream bytes. */
rdvd_decoder_t *rdvd_decoder_new(unsigned video_index, unsigned audio_index);
void rdvd_decoder_free(rdvd_decoder_t *decoder);
/* Explicit IFO-selected codec/index. NONE disables audio; AC3/LPCM (or DTS
 * with HAVE_RDTS_DECODER) select
 * one physical substream. Resets decode state. new() defaults to probing
 * the first supported codec at its supplied index for standalone VOBs. */
bool rdvd_decoder_select_audio(rdvd_decoder_t *decoder,
                               enum rdvd_packet_kind kind, unsigned index);
/* Runtime stream change: discards only pending audio and its timestamps.
 * Video references, owned ES, current PES/input borrow and EOF survive.
 * A failed decoder requires a full reset first. */
bool rdvd_decoder_audio_stream(rdvd_decoder_t *decoder,
                               enum rdvd_packet_kind kind, unsigned index);
/* Default disabled. Selected private-stream packets are borrowed until
 * the next decoder call; the caller owns SPU assembly and display policy. */
bool rdvd_decoder_select_subpicture(rdvd_decoder_t *decoder, unsigned index,
                                    bool enabled);
/* Invalidates views and resets codecs/timestamps after a discontinuity. */
void rdvd_decoder_reset(rdvd_decoder_t *decoder);
/* Input is borrowed until next returns MORE or a terminal result. Drain
 * before feeding again. Empty input is a no-op. No input-sized allocation. */
bool rdvd_decoder_feed(rdvd_decoder_t *decoder, const uint8_t *data,
                       size_t size);
/* Output borrows decoder storage until the next call/reset/free. PCM is
 * interleaved in layout-bit order. pts is a 90-kHz timestamp, or
 * RMPEG1_PS_NO_PTS. Video planes remain in native 4:2:0 and display order.
 * Rate is the exact video cadence. Navigation is exposed, not executed. */
enum rdvd_decode_result rdvd_decoder_next(rdvd_decoder_t *decoder,
                                          rdvd_decoded_t *out);
/* With want_video=false, buffers compressed video in the codec's bounded
 * window while reaching interleaved audio/NAV/SPU. MORE relinquishes input
 * even when owned ES remains queued. NEED_VIDEO retains the pending PES
 * and input borrow: poll(true) before retrying/feeding. At EOF, poll(true)
 * drains delayed video references before END can be returned. */
enum rdvd_decode_result rdvd_decoder_poll(rdvd_decoder_t *decoder,
                                          rdvd_decoded_t *out, bool want_video);
/* After the last feed, drain to END, including delayed video references.
 * A partial audio frame at EOF is an error. Reset before further feeds. */
void rdvd_decoder_flush(rdvd_decoder_t *decoder);
RETRO_END_DECLS
#endif
