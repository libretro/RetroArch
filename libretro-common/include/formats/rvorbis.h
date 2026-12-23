#ifndef RVORBIS_INCLUDE_RVORBIS_H
#define RVORBIS_INCLUDE_RVORBIS_H

#include <stdint.h> /* fixed-width types used throughout (self-contained header) */
#include <stddef.h> /* size_t */

#include <assert.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct
{
   char *alloc_buffer;
   int   alloc_buffer_length_in_bytes;
} rvorbis_alloc;

/*   FUNCTIONS USEABLE WITH ALL INPUT MODES */

typedef struct rvorbis rvorbis;

typedef struct
{
   unsigned int sample_rate;
   int channels;

   unsigned int setup_memory_required;
   unsigned int setup_temp_memory_required;
   unsigned int temp_memory_required;

   int max_frame_size;
} rvorbis_info;

/* get general information about the file.
 *
 * channels is what the stream carries, one through sixteen; the
 * decoder does not fold anything down, and multichannel output comes
 * out in Vorbis's own channel order (for six: L, C, R, SL, SR, LFE),
 * which is not the order most players write to a file. */
extern rvorbis_info rvorbis_get_info(rvorbis *f);

/* get the last error detected (clears it, too) */
extern int rvorbis_get_error(rvorbis *f);

/* close an ogg vorbis file and free all memory in use */
extern void rvorbis_close(rvorbis *f);

/*   PULLING INPUT API */

/* This API assumes rvorbis is allowed to pull data from a source--
 * either a block of memory containing the _entire_ vorbis stream, or a
 * FILE * that you or it create, or possibly some other reading mechanism
 * if you go modify the source to replace the FILE * case with some kind
 * of callback to your code. (But if you don't support seeking, you may
 * just want to go ahead and use pushdata.) */

extern rvorbis * rvorbis_open_memory(const unsigned char *data, int len,
		int *error, rvorbis_alloc *alloc_buffer);
/* create an ogg vorbis decoder from an ogg vorbis stream in memory (note
 * this must be the entire stream!). on failure, returns NULL and sets *error */

extern int rvorbis_seek(rvorbis *f, unsigned int sample_number);
/* Total number of samples per channel in the stream (0 if unknown). */
extern unsigned int rvorbis_stream_length_in_samples(rvorbis *f);
/* these functions seek in the Vorbis file to (approximately) 'sample_number'.
 * after calling seek_frame(), the next call to get_frame_*() will include
 * the specified sample. after calling rvorbis_seek(), the next call to
 * rvorbis_get_samples_* will start with the specified sample. If you
 * do not need to seek to EXACTLY the target sample when using get_samples_*,
 * you can also use seek_frame(). */

extern void rvorbis_seek_start(rvorbis *f);

/* Current byte offset of the decoder's read cursor within the input
 * buffer.  Monotonic through playback; seek_start returns it to the
 * first audio page. */
extern unsigned int rvorbis_buffer_tell(rvorbis *f);
/* this function is equivalent to rvorbis_seek(f,0), but it
 * actually works */

extern int rvorbis_get_samples_float_interleaved(rvorbis *f, int channels, float *buffer, int num_floats);

extern int rvorbis_get_samples_s16_interleaved(rvorbis *f, int channels, int16_t *buffer, int num_shorts);
/* gets num_shorts samples as native signed 16-bit, interleaved, via
 * the fixed-point pipeline: Q28 inverse MDCT and windowing, quantised
 * to s16 (round half away from zero, clamped) at the interleave copy. */

/*   RAW PACKET API */

/* For containers that delimit Vorbis packets themselves (Matroska/WebM
 * and the rest), which carry the setup headers out of band and hand the
 * audio over one bare packet at a time.  No Ogg is involved and none is
 * synthesised: the packets are decoded where the caller's container
 * holds them.
 *
 * A context opened this way takes packets and nothing else.  The
 * pulling API above - seek, buffer_tell, stream_length_in_samples,
 * get_samples_* - reads an Ogg stream this context does not have, and
 * must not be used on it.  rvorbis_get_info, rvorbis_get_error and
 * rvorbis_close apply to both. */

extern rvorbis * rvorbis_open_packets(const unsigned char *id_header,
      int id_len, const unsigned char *setup_header, int setup_len,
      int *error, rvorbis_alloc *alloc);
/* create a decoder from the identification header (30 bytes) and the
 * setup header, both as the container stores them - packet type byte
 * and "vorbis" signature included.  The comment header is not needed.
 * On failure, returns NULL and sets *error. */

extern int rvorbis_packet_decode(rvorbis *f, const void *packet,
      size_t len, int s16);
/* decode one audio packet.  s16 selects the pipeline the frames are
 * produced through, matching the read that will drain them (the two
 * may still be mixed freely: a read in the other format converts what
 * is pending).  Returns the number of frames now available, which is 0
 * for the first audio packet - overlap-add has no left half to fold it
 * into yet - and 0 for a packet that holds no audio.  Returns < 0 if
 * the context was not opened with rvorbis_open_packets. */

extern int rvorbis_packet_pending(rvorbis *f);
/* frames decoded and not yet read. */

extern int rvorbis_packet_read_float(rvorbis *f, int channels,
      float *buffer, int num_floats);
extern int rvorbis_packet_read_s16(rvorbis *f, int channels,
      int16_t *buffer, int num_shorts);
/* drain up to num_floats/num_shorts divided by channels frames of what
 * the last packet produced, interleaved to the caller's channel count.
 * Returns the frames copied; short of the ask means the packet is
 * spent, not that the stream is. */

extern int rvorbis_packet_skip(rvorbis *f, int frames);
/* drop up to @frames of what is pending without writing them anywhere,
 * as a read would drop them.  Returns the frames dropped. */

extern int rvorbis_packet_frames(rvorbis *f, const void *packet,
      size_t len);
/* how many frames the packet contributes, read off its header without
 * decoding it - the analogue of the duration an Opus packet carries in
 * its TOC byte.  Lets a caller locate or measure the audio in a
 * container it cannot otherwise place: a Matroska timestamp is
 * millisecond-quantised and cannot say where a frame is, and Matroska
 * has no granule position to ask instead.  0 for a packet carrying no
 * audio, < 0 for a malformed one or a context not opened with
 * rvorbis_open_packets.  Touches no decoder state, so it can be used
 * on a context that is mid-stream.  Note the first packet after an
 * open or a reset yields nothing whatever this reports - overlap-add
 * has no left half to fold it into - so a caller summing a stream
 * counts from the second.  */

extern void rvorbis_packet_reset(rvorbis *f);
/* discard the overlap history and the pending frames, leaving the
 * context as it was before its first packet.  This is what a rewind is
 * on a packet-fed stream: the caller restarts its own packet walk. */


/*   STREAMING OGG API */

/* For an .ogg that is not resident: bytes are handed over a window at a
 * time and PCM comes back as they arrive, so what a decode costs in
 * memory is a packet rather than a file.  The pulling API above wants
 * the whole stream addressable at once - it seeks by bisecting over it -
 * which a caller reading from storage, or off a CD image, does not have
 * and should not have to fabricate.
 *
 * This is the same shape rflac uses: point it at input, point it at
 * output, and step it.
 *
 *    rvorbis_stream_t *s = rvorbis_stream_new();
 *    rvorbis_stream_set_out_s16(s, pcm, frames);
 *    for (;;)
 *    {
 *       rvorbis_stream_set_in(s, buf, filled);
 *       r = rvorbis_stream_process(s, &read, &wrote);
 *       memmove(buf, buf + read, filled -= read);
 *       if (r == RVORBIS_STREAM_NEED_IN)
 *          filled += pull_bytes(buf + filled, cap - filled);
 *       else if (r != RVORBIS_STREAM_OK)
 *          break;
 *    }
 *
 * Input is consumed, not borrowed: @read says how much was taken and
 * the rest must be presented again, so a window may slide freely.  A
 * packet whole in the window is decoded where it lies; only one cut by
 * the window's end is gathered, and held across calls.
 *
 * Seeking is the caller's: Ogg locates a sample by bisecting on page
 * granule positions, and only the caller can read at an arbitrary
 * offset.  Reset the stream, re-point input at a guess, and read
 * rvorbis_stream_granule() once a page has been parsed to see where
 * that guess landed; the headers stay parsed across a reset, so
 * converging costs no decode.
 */

#define RVORBIS_STREAM_OK        0
#define RVORBIS_STREAM_NEED_IN   1  /* input window is spent            */
#define RVORBIS_STREAM_EOS       2  /* end-of-stream page was consumed  */
#define RVORBIS_STREAM_ERROR   (-1)

typedef struct rvorbis_stream rvorbis_stream_t;

rvorbis_stream_t *rvorbis_stream_new(void);
void rvorbis_stream_free(rvorbis_stream_t *s);

/**
 * rvorbis_stream_set_in:
 *
 * Presents a window of the Ogg stream. Need not be page- or
 * packet-aligned and may be as small as one byte; what is not consumed
 * must be presented again at the head of the next window.
 */
void rvorbis_stream_set_in(rvorbis_stream_t *s, const void *in, size_t in_size);

/**
 * rvorbis_stream_set_out_s16:
 * rvorbis_stream_set_out_f32:
 *
 * Sets the destination and its capacity in frames. Which one was set
 * last selects the pipeline the frames are produced through. Interleaved
 * at the stream's own channel count, which rvorbis_stream_info() reports.
 *
 * A NULL destination, or a capacity of zero, means parse-only: process
 * consumes what it needs to read the setup headers and stops there,
 * producing nothing. That is what opening a stream wants, the channel
 * count not being known until those headers are in.
 */
void rvorbis_stream_set_out_s16(rvorbis_stream_t *s, int16_t *out,
      size_t out_frames);
void rvorbis_stream_set_out_f32(rvorbis_stream_t *s, float *out,
      size_t out_frames);

/**
 * rvorbis_stream_set_out_skip:
 *
 * As the setters above, but the frames are dropped rather than written:
 * what decoding forward to a seek target wants.  The pipeline the last
 * setter chose is kept.
 */
void rvorbis_stream_set_out_skip(rvorbis_stream_t *s, size_t out_frames);

/**
 * rvorbis_stream_process:
 * @read       : receives how many input bytes were consumed
 * @wrote      : receives how many frames were written
 *
 * Consumes input and produces output until one of them runs out.
 *
 * Returns: RVORBIS_STREAM_OK when the output is full, NEED_IN when the
 * input is spent and more would let it continue, EOS when the stream
 * ended, or RVORBIS_STREAM_ERROR.
 */
int rvorbis_stream_process(rvorbis_stream_t *s, size_t *read, size_t *wrote);

/**
 * rvorbis_stream_info:
 *
 * Returns: nonzero once the setup headers have been parsed, which is
 * the point channels and rate are known.
 */
int rvorbis_stream_info(const rvorbis_stream_t *s, rvorbis_info *out);

/**
 * rvorbis_stream_granule:
 *
 * Returns: the granule position of the last page parsed, i.e. the frame
 * the stream had reached at the end of that page. This is what a seek
 * bisects on.
 */
uint64_t rvorbis_stream_granule(const rvorbis_stream_t *s);

/**
 * rvorbis_stream_decoder:
 *
 * Returns: the underlying decoder once the headers have been parsed,
 * else NULL. For rvorbis_get_info and the other queries that apply to
 * any context; the decode entry points must not be called on it
 * directly, the stream being what drives it.
 */
rvorbis *rvorbis_stream_decoder(const rvorbis_stream_t *s);

/**
 * rvorbis_stream_tell:
 *
 * Returns: the frame position the next emitted frame sits at.
 *
 * Meaningless until rvorbis_stream_pos_known() reports otherwise, which
 * it does from the first page boundary crossed after a reset: a resync
 * lands inside a page and nothing in the bitstream says where the
 * output from it belongs. Discard what comes out before that point -
 * it is decoded without overlap history and is wrong anyway - and the
 * frames after it are exactly placed.
 */
uint64_t rvorbis_stream_tell(const rvorbis_stream_t *s);

int rvorbis_stream_pos_known(const rvorbis_stream_t *s);

/**
 * rvorbis_stream_reset:
 *
 * Discards the demuxer position, the partly-assembled packet and the
 * overlap history, so the next input may come from anywhere in the
 * stream; the next Ogg capture pattern is resynchronised on. The parsed
 * headers survive, so this is a seek rather than a reopen.
 */
void rvorbis_stream_reset(rvorbis_stream_t *s);

/**
 * rvorbis_stream_rewind:
 *
 * As reset, but for input resuming at the head of the stream rather
 * than at an arbitrary offset, so the position is known immediately
 * instead of at the first page boundary crossed. A target inside the
 * first page is reachable only this way.
 */
void rvorbis_stream_rewind(rvorbis_stream_t *s);

/**
 * rvorbis_stream_reuse:
 *
 * Turns the stream to another file, whose head is to be fed next as to
 * a new one. Where that file has the identification and setup headers
 * of the last - as files out of one encoder at one setting do - the
 * decoder built from them is kept, which is nearly all an open costs.
 */
void rvorbis_stream_reuse(rvorbis_stream_t *s);

/**
 * rvorbis_stream_get_error:
 *
 * Returns: the last error, cleared by the call.
 */
int rvorbis_stream_get_error(rvorbis_stream_t *s);

#ifdef __cplusplus
}
#endif

#endif /* RVORBIS_INCLUDE_RVORBIS_H */
