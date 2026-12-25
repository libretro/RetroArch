/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (rjpeg.c).
 * ---------------------------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge,
 * to any person obtaining a copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

/* Baseline and progressive JPEG decoder.
 *
 * What it implements: baseline sequential and progressive JFIF/EXIF
 * streams, 8-bit precision, grayscale, YCbCr and Adobe four-component
 * CMYK/YCCK with all common chroma subsamplings, restart markers, and
 * BGRA/RGBA output with SIMD IDCT, upsampling and colour conversion.
 *
 * An ICC profile in APP2 (matrix/TRC, RGB or grey) takes the output to
 * sRGB, a row at a time as it is made.
 * What it does not implement: arithmetic entropy coding, hierarchical
 * and lossless JPEG modes or 12-bit precision. Raw decoder/row output
 * retains coded orientation; the shared still-image loader applies EXIF
 * orientation from APP1. Baseline encoding lives
 * in rjpeg_encode.c.
 *
 * Originally derived from stb_image's JPEG sources and since reworked
 * for RetroArch: the decoder is driven incrementally (rjpeg_process_image
 * yields between bounded row batches so a large image never blocks the
 * caller for a whole decode), the hot IDCT / upsample / YCbCr-to-RGBA
 * stages have SSE2 and NEON kernels selected at runtime, and the output
 * pipeline is shared between the two drivers.
 *
 * The decode proceeds in the usual JPEG order:
 *
 *   markers  -> the segment parser (rjpeg_process_marker / frame / scan
 *               headers) reads quantisation and Huffman tables and the
 *               frame geometry;
 *   entropy  -> rjpeg_parse_entropy_coded_data walks the MCUs, Huffman-
 *               decoding coefficients into per-component blocks (with a
 *               separate progressive-refinement path);
 *   spatial  -> each 8x8 block is dequantised and run through the inverse
 *               DCT back to pixels;
 *   output   -> chroma planes are upsampled to full resolution and the
 *               samples are converted to BGRA/RGBA, one row at a time
 *               (see the "Shared output pipeline" section).
 */

#include <stdint.h>
#include <stdarg.h>
#include <stddef.h> /* ptrdiff_t on osx */
#include <stdlib.h>
#include <string.h>

#include <retro_inline.h>
#include <retro_endianness.h>
#include <boolean.h>
#include <formats/image.h>
#include <formats/image_cms.h>
#include <formats/rjpeg.h>

/* APP2 chunks of an ICC profile kept: a megabyte, far past any
 * matrix/TRC profile */
#define RJPEG_ICC_CHUNKS 16
#include <features/features_cpu.h>

/* Header-parse modes for rjpeg_decode_jpeg_header: SCAN_LOAD parses and
 * keeps the tables for a full decode; SCAN_TYPE only sniffs geometry. */
enum
{
   RJPEG_SCAN_LOAD = 0,
   RJPEG_SCAN_TYPE
};

typedef uint8_t *(*rjpeg_resample_row_func)(uint8_t *out, uint8_t *in0, uint8_t *in1,
                                    int w, int hs);

typedef struct
{
   rjpeg_resample_row_func resample;
   uint8_t *line0;
   uint8_t *line1;
   int hs,vs;   /* expansion factor in each axis */
   int w_lores; /* horizontal pixels pre-expansion */
   int ystep;   /* how far through vertical expansion we are */
   int ypos;    /* which pre-expansion row we're on */
} rjpeg_resample;

enum rjpeg_phase
{
   RJPEG_PHASE_DECODE = 0,
   RJPEG_PHASE_RESAMPLE
};

/* Iterative decode states -- mirrors how rpng walks chunks.
 * The entropy decode (the hot path) is broken into MCU-row
 * batches so the caller can yield between rows. */
enum rjpeg_iter_state
{
   RJPEG_ITER_PARSE_HEADER = 0,  /* SOI + markers before first SOS       */
   RJPEG_ITER_ENTROPY_ROWS,      /* MCU-row-at-a-time entropy decode      */
   RJPEG_ITER_PROG_SCAN,         /* progressive: next marker or scan      */
   RJPEG_ITER_PROG_BLOCKS,
   RJPEG_ITER_PROG_RESTART,
   RJPEG_ITER_FINISH_PROG,       /* progressive: dequant+IDCT after scans */
   RJPEG_ITER_DONE,              /* all decoding finished                 */
   RJPEG_ITER_ERROR               /* unrecoverable error                   */
};

/* Forward declaration -- full definition appears later in the file */
struct rjpeg_jpeg_s;

struct rjpeg_process
{
   struct rjpeg_jpeg_s  *j;            /* heap-allocated decode state           */
   uint8_t          *output;       /* output pixel buffer (4 * w * h)       */
   rjpeg_resample    res_comp[4];  /* per-component resample state          */
   unsigned          cur_row;      /* current output row during resample    */
   enum rjpeg_phase  phase;
};

struct rjpeg
{
   struct rjpeg_process   *process;
   uint8_t                *buff_data;
   size_t                  buff_len;       /* set by set_buf_ptr caller (image_transfer) */
   /* Prefix decoding: resident byte count from buff_data.  Defaults to
    * buff_len (whole buffer resident).  rjpeg_set_avail lowers it and
    * the entropy row driver yields with rjpeg_need_more() true when the
    * decode reaches the resident frontier while more file is still to
    * arrive.  See img_buffer_true_end / hit_wall in the decode ctx. */
   size_t                  avail_len;
   bool                    avail_set;      /* rjpeg_set_avail was called      */
   bool                    need_more;      /* last iterate stalled at the wall */
   /* Throttle for stalled MCU rows.  A row that starves at the resident
    * frontier is rolled back and retried from scratch, so on a slow
    * read the same row is decoded over and over - once per delivery -
    * until enough bytes have arrived to finish it.  With a typical row
    * costing far more than one read chunk that is the dominant cost
    * (measured 20x redundant row decodes at 1 KiB per delivery on a
    * 3.6 MiB image).
    *
    * Track the frontier at which the row stalled and a running estimate
    * of how many bytes a row consumes (seeded from the first committed
    * rows), then require roughly that much fresh data before retrying.
    * The estimate only gates retries - it never affects decoded output,
    * and a wrong guess costs at most one extra deferred tick. */
   size_t                  stall_at;      /* frontier when row stalled  */
   size_t                  row_start;     /* cursor at row attempt start*/
   size_t                  row_bytes_est; /* observed bytes per MCU row */

   /* Iterative decode state --
    * NULL until rjpeg_start() allocates it. */
   struct rjpeg_jpeg_s    *iter_j;
   enum rjpeg_iter_state   iter_state;
   int                     iter_mcu_row;   /* current MCU row during entropy  */
   int                     iter_marker;    /* pending marker between scans    */
   bool                    iter_started;   /* rjpeg_start() was called        */

   /* Progressive finish-phase tracking (RJPEG_ITER_FINISH_PROG) */
   int                     prog_col, prog_component, prog_block;
   unsigned                prog_dc;
   unsigned                prog_ac;
   bool                    prog_refined;
   bool                    prog_ff;
   int                     iter_finish_comp;  /* current component index       */
   int                     iter_finish_row;   /* MCU rows inverse-transformed  */

   /* Fused iterate+resample state: when iterating baseline interleaved,
    * the resample for MCU-row N runs after MCU-row N+1's entropy decode.
    * This overlaps the two phases and avoids the serial
    * entropy→done→resample pipeline. */
   rjpeg_resample          iter_res[4];       /* per-component resample state  */
   uint8_t                *iter_output;       /* RGBA8888 output buffer        */
   unsigned                iter_out_row;      /* next output row to resample   */
   int                     iter_resample_ready; /* 1 = resample state inited   */
   bool                    iter_rgba_used;    /* byte order the fused resample
                                               * emitted with: supports_rgba is
                                               * latched by rjpeg_process_image,
                                               * which the task pipeline only
                                               * calls after iteration, so the
                                               * fusion runs with the default
                                               * (BGRA) and the flag's real
                                               * value arrives later          */

   /* Output byte order selector. Latched from the rjpeg_process_image
    * parameter and consulted by the resample+colorconvert callsites.
    * false -> BGRA (ARGB32 on LE); true -> RGBA (ABGR32 on LE). */
   bool                    supports_rgba;

   /* rjpeg_decode_rows: where the rows go (NULL otherwise), the row
    * written when the caller names no memory of its own, and the
    * decode state kept from one image to the next with its arena */
   const struct rjpeg_rows *rows;
   uint8_t                *row_buf;
   size_t                  row_buf_size;
   struct rjpeg_jpeg_s    *kept_j;
   /* rows was set by rjpeg_set_rows (a declined size makes the image
    * instead of failing); its size() has been asked, and the answer
    * the rows got, kept for every later ask */
   bool                    rows_soft;
   unsigned                thumbnail_cap;
   bool                    rows_sized;
   bool                    rows_ok;
};

/* Entropy bit-buffer width.
 *
 * The buffer holds bits left-justified, and a refill tops it up to
 * within one byte of full.  A 32-bit accumulator therefore admits only
 * one or two bytes per refill, so grow_buffer is re-entered roughly
 * once per coefficient.  Widening it to a register-sized word lets a
 * single refill carry ~7 bytes instead, cutting the refill rate by
 * about 3x on a 64-bit host.
 *
 * The width follows the natural register size: 32-bit targets (PSP,
 * Vita, 3DS, Wii, PS2, 32-bit ARM) keep the original accumulator
 * rather than pay for emulated 64-bit shifts on every symbol. */
#if defined(_WIN64) || defined(__LP64__) || defined(_LP64) \
 || defined(__x86_64__) || defined(_M_X64) || defined(__aarch64__) \
 || defined(__powerpc64__) || defined(__ppc64__) || defined(__mips64)
typedef uint64_t rjpeg_bitbuf;
#define RJPEG_BITBUF_BITS 64
#else
typedef uint32_t rjpeg_bitbuf;
#define RJPEG_BITBUF_BITS 32
#endif

/* Refill target: top up while at least one more byte still fits. */
#define RJPEG_BITBUF_FILL (RJPEG_BITBUF_BITS - 8)

/* Rotate-left over the bit buffer, recognised as a single ROL
 * instruction by GCC, Clang and MSVC.  Every caller guards the bit
 * count so that y >= 1 (a zero-length receive is skipped upstream),
 * keeping the (RJPEG_BITBUF_BITS - y) shift in range. */
#define RJPEG_LROT(x,y) \
   (((x) << (y)) | ((x) >> (RJPEG_BITBUF_BITS - (y))))

/* x86/x64 detection */
#if defined(__SSE2__)
#include <emmintrin.h>

#ifdef _MSC_VER
#define RJPEG_SIMD_ALIGN(type, name) __declspec(align(16)) type name
#else
#define RJPEG_SIMD_ALIGN(type, name) type name __attribute__((aligned(16)))
#endif

#endif

/* Auto-detect NEON support */
#if !defined(RJPEG_NEON) \
   && (defined(__ARM_NEON) || defined(__ARM_NEON__) || defined(HAVE_NEON))
#define RJPEG_NEON
#endif

#ifdef RJPEG_NEON
#include <arm_neon.h>
/* assume GCC or Clang on ARM targets */
#define RJPEG_SIMD_ALIGN(type, name) type name __attribute__((aligned(16)))
#endif

#ifndef RJPEG_SIMD_ALIGN
#define RJPEG_SIMD_ALIGN(type, name) type name
#endif

/* rjpeg_context has been folded into rjpeg_jpeg (struct rjpeg_jpeg_s).
 * The I/O primitives below take rjpeg_jpeg* directly. */
typedef struct rjpeg_jpeg_s rjpeg_jpeg;

/* I/O primitives moved after struct definition — see below */

/* huffman decoding acceleration */
#define FAST_BITS   9  /* larger handles more cases; smaller stomps less cache */

typedef struct
{
   unsigned int maxcode[18];
   int    delta[17];   /* old 'firstsymbol' - old 'firstcode' */
   /* weirdly, repacking this into AoS is a 10% speed loss, instead of a win */
   uint16_t code[256];
   uint8_t  fast[1 << FAST_BITS];
   uint8_t  values[256];
   uint8_t  size[257];
} rjpeg_huffman;

struct rjpeg_jpeg_s
{
   /* Embedded context (was separately allocated rjpeg_jpeg).
    * Eliminating the j-> double indirection saves ~50K pointer
    * chases per 1080p frame in the hot entropy decode path. */
   uint8_t *img_buffer;
   uint8_t *img_buffer_original;
   uint8_t *img_buffer_end;
   /* Prefix decoding.  img_buffer_end is the RESIDENT frontier: every
    * bounds check in the reader (marker scan, block byte reads, the
    * bit-buffer refill) stops there, so a partial buffer never reads an
    * un-arrived byte.  img_buffer_true_end is the real end of the file
    * (== the frontier once the whole file is resident).  When the bit
    * reader runs dry at the frontier while the true end is further
    * ahead, it sets hit_wall instead of padding with zeros: the caller
    * rewinds the current MCU row, feeds more, and retries.  With no
    * prefix feeding, true_end == img_buffer_end and hit_wall never
    * fires - the reader behaves exactly as before. */
   uint8_t *img_buffer_true_end;
   int      hit_wall;   /* refill reached the resident frontier, not EOF */
   int      img_n;
   /* Colour transform byte from the Adobe APP14 segment, or -1 if the
    * segment was absent.  Disambiguates the two 4-component layouts
    * (0 = CMYK, 2 = YCCK) and the two 3-component ones (0 = RGB,
    * 1 = YCbCr).  See rjpeg_process_marker() and rjpeg_output_rows(). */
   int      app14_transform;
   /* A JFIF APP0 segment was seen: its colour space is YCbCr whatever
    * else the file says. */
   int      jfif;
   /* APP2 ICC_PROFILE chunks where they lie in the file, by sequence
    * number, of icc_count; and the transform made from them */
   const uint8_t *icc_at[RJPEG_ICC_CHUNKS];
   uint16_t       icc_len[RJPEG_ICC_CHUNKS];
   unsigned       icc_count;
   image_cms_t   *cms;
   /* Three components holding R, G and B rather than Y, Cb and Cr -
    * decided once the markers are in (rjpeg_is_rgb), as libjpeg does:
    * JFIF means YCbCr; else Adobe's transform 0 means RGB; else the
    * component ids 'R', 'G', 'B' do. */
   int      rgb;
   uint32_t img_x;
   uint32_t img_y;

   /* kernels */
   void (*idct_block_kernel)(uint8_t *out, int out_stride, short data[64]);
   void (*dequant_idct_block_kernel)(uint8_t *out, int out_stride,
         short data[64], uint8_t *dequant);
   void (*YCbCr_to_RGB_kernel)(uint8_t *out, const uint8_t *y, const uint8_t *pcb,
         const uint8_t *pcr, int count, int step, bool supports_rgba);
   uint8_t *(*resample_row_hv_2_kernel)(uint8_t *out, uint8_t *in_near,
         uint8_t *in_far, int w, int hs);
   /* Fused chroma upsample (hv_2) + YCbCr->RGBA8888.
    * Eliminates the linebuf write+read round-trip by keeping upsampled
    * chroma in SIMD registers and feeding directly to color math.
    * Output byte order (BGRA vs RGBA) is selected by supports_rgba.
    * NULL = not available; use separate resample + colorconvert. */
   void (*upsample_YCbCr_to_BGRA_kernel)(uint8_t *out, const uint8_t *y_row,
         uint8_t *cb_near, uint8_t *cb_far,
         uint8_t *cr_near, uint8_t *cr_far,
         int chroma_w, int out_w, bool supports_rgba);

   /* definition of jpeg image component */
   struct
   {
      uint8_t *data;
      void *raw_data, *raw_coeff;
      uint8_t *linebuf;
      short   *coeff;            /* progressive only */
      int id;
      int h,v;
      int tq;
      int hd,ha;
      int dc_pred;

      int x,y,w2,h2;
      int ring_h2;         /* plane rows actually allocated: equals h2
                            * normally; smaller when the iterative
                            * fused decode rings the planes (3 MCU-row
                            * spans).  Every plane-row address is taken
                            * modulo this, an identity at full size. */
      int      coeff_w;          /* number of 8x8 coefficient blocks */
      int      coeff_h;          /* number of 8x8 coefficient blocks */
   } img_comp[4];

   /* Single arena allocation for all component buffers.
    * When non-NULL, raw_data/raw_coeff/linebuf point into this
    * arena and must NOT be individually freed. */
   unsigned thumbnail_cap;
   int block_side, coeff_stride;
   int    plane_ring;   /* 1 = component planes may be ring-sized (set
                         * by the iterative driver before SOF; the
                         * monolithic path always decodes whole images
                         * ahead of resampling and needs full planes) */
   void  *comp_arena;
   size_t comp_arena_size;
   /* An arena an earlier image used, kept by rjpeg_decode_rows for the
    * next to take if it fits (NULL otherwise) */
   void  *spare_arena;
   size_t spare_arena_size;

   /* sizes for components, interleaved MCUs */
   int img_h_max, img_v_max;
   int img_mcu_x, img_mcu_y;
   int img_mcu_w, img_mcu_h;

   int            code_bits;     /* number of valid bits */
   int            nomore;        /* flag if we saw a marker so must stop */
   int            progressive;
   int            spec_start;
   int            spec_end;
   int            succ_high;
   int            succ_low;
   int            eob_run;
   int scan_n, order[4];
   int restart_interval, todo;
   rjpeg_bitbuf   code_buffer;   /* jpeg entropy-coded buffer */
   rjpeg_huffman huff_dc[4];     /* unsigned int alignment */
   rjpeg_huffman huff_ac[4];     /* unsigned int alignment */
   int16_t fast_ac[4][1 << FAST_BITS];
   unsigned char huff_dc_defined;
   unsigned char huff_ac_defined;
   unsigned char dequant_defined;
   unsigned char  marker;        /* marker seen while filling entropy buffer */
   uint8_t dequant[4][64];
};

#define RJPEG_AT_EOF(s)     ((s)->img_buffer >= (s)->img_buffer_end)

/* Checked byte read: 0 at end of buffer (the inverse of RJPEG_AT_EOF). */
#define RJPEG_GET8(s)       (RJPEG_AT_EOF(s) ? 0 : *(s)->img_buffer++)

/* Fast 16-bit big-endian read: single bounds check for 2 bytes.
 * A one-byte-at-a-time read would do 2 bounds checks.
 * At EOF, returns partial or zero like the original. */
static INLINE uint32_t rjpeg_get16be(rjpeg_jpeg *s)
{
   uint32_t hi;
   if (s->img_buffer + 1 < s->img_buffer_end)
   {
      hi = s->img_buffer[0];
      s->img_buffer += 2;
      return (hi << 8) | s->img_buffer[-1];
   }
   /* Fallback for last byte or empty */
   hi = RJPEG_GET8(s);
   return (hi << 8) | RJPEG_GET8(s);
}

/* Output rows emitted per rjpeg_process_image call while resampling. */
#define RJPEG_ROWS_PER_CALL 8

#define RJPEG_F2F(x)  ((int) (((x) * 4096 + 0.5)))
#define RJPEG_FSH(x)  ((x) * 4096)

#define RJPEG_MARKER_NONE  0xff

/* If there's a pending marker from the entropy stream, return that
 * otherwise, fetch from the stream and get a marker. if there's no
 * marker, return 0xff, which is never a valid marker value
 */

/* In each scan, we'll have scan_n components, and the order
 * of the components is specified by order[] */
#define RJPEG_RESTART(x)     ((x) >= 0xd0 && (x) <= 0xd7)

#define JPEG_MARKER           0xFF
#define JPEG_MARKER_SOI       0xD8
#define JPEG_MARKER_SOS       0xDA
#define JPEG_MARKER_EOI       0xD9
#define JPEG_MARKER_APP1      0xE1
#define JPEG_MARKER_APP2      0xE2
#define JPEG_MARKER_APP14     0xEE

/* use comparisons since in some cases we handle more than one case (e.g. SOF) */

#define RJPEG_DIV4(x)              ((uint8_t) ((x) >> 2))
#define RJPEG_DIV16(x)             ((uint8_t) ((x) >> 4))

/* Exact rounded (x*y)/255 for x,y in [0,255], without a divide:
 * t = x*y+128; (t + (t>>8)) >> 8.  Used by the CMYK/YCCK black-plane
 * multiply.  Both arguments are evaluated once. */
#define RJPEG_MUL255(x, y)         rjpeg_mul255((unsigned)(x), (unsigned)(y))

static INLINE uint8_t rjpeg_mul255(unsigned x, unsigned y)
{
   unsigned t = x * y + 128;
   return (uint8_t)((t + (t >> 8)) >> 8);
}

static int rjpeg_build_huffman(rjpeg_huffman *h, int *count)
{
   int i,j,k = 0,code;

   /* build size list for each symbol (from JPEG spec) */
   for (i = 0; i < 16; ++i)
      for (j = 0; j < count[i]; ++j)
         h->size[k++] = (uint8_t) (i+1);

   h->size[k] = 0;
   /* compute actual symbols (from jpeg spec) */
   code       = 0;
   k          = 0;

   for (j = 1; j <= 16; ++j)
   {
      /* compute delta to add to code to compute symbol id */
      h->delta[j] = k - code;
      if (h->size[k] == j)
      {
         while (h->size[k] == j)
            h->code[k++] = (uint16_t) (code++);

         /* Bad code lengths, corrupt JPEG? */
         if (code-1 >= (1 << j))
            return 0;
      }
      /* compute largest code + 1 for this size, preshifted as needed later */
      h->maxcode[j] = code << (16-j);
      code <<= 1;
   }
   h->maxcode[j] = 0xffffffff;

   /* build non-spec acceleration table; 255 is flag for not-accelerated */
   memset(h->fast, 255, 1 << FAST_BITS);
   for (i = 0; i < k; ++i)
   {
      int s = h->size[i];
      if (s <= FAST_BITS)
      {
         int c = h->code[i] << (FAST_BITS-s);
         int m = 1 << (FAST_BITS-s);
         for (j = 0; j < m; ++j)
            h->fast[c+j] = (uint8_t) i;
      }
   }
   return 1;
}

/* build a table that decodes both magnitude and value of small ACs in
 * one go. */
static void rjpeg_build_fast_ac(int16_t *fast_ac, rjpeg_huffman *h)
{
   int i;

   for (i = 0; i < (1 << FAST_BITS); ++i)
   {
      uint8_t fast = h->fast[i];

      fast_ac[i] = 0;

      if (fast < 255)
      {
         int rs      = h->values[fast];
         int run     = (rs >> 4) & 15;
         int magbits = rs & 15;
         int len     = h->size[fast];

         if (magbits && len + magbits <= FAST_BITS)
         {
            /* magnitude code followed by receive_extend code */
            int k = ((i << len) & ((1 << FAST_BITS) - 1)) >> (FAST_BITS - magbits);
            int m = 1 << (magbits - 1);
            if (k < m)
               k += (~0U << magbits) + 1;

            /* if the result is small enough, we can fit it in fast_ac table */
            /* k is signed and routinely negative here; shifting a
             * negative value left is undefined, so scale instead. */
            if (k >= -128 && k <= 127)
               fast_ac[i] = (int16_t) ((k * 256) + (run << 4) + (len + magbits));
         }
      }
   }
}

/* -----------------------------------------------------------------------
 * Bulk bitstream fill
 *
 * The original grow_buffer_unsafe reads one byte at a time via
 * RJPEG_GET8, branching on 0xFF for each byte.  Since this function
 * is called on every Huffman symbol (up to 63× per 8×8 block), the
 * per-byte overhead dominates small-block decode time.
 *
 * This replacement reads up to 4 bytes in a single memory access when
 * it's safe (≥4 bytes remaining in the buffer), scans the loaded word
 * for 0xFF marker prefixes, and inserts all clean bytes at once.  The
 * 0xFF00 "byte-stuff" escape is handled inline.
 *
 * When fewer than 4 bytes remain or a marker is encountered, we fall
 * back to the safe byte-at-a-time path.
 *
 * Invariant: on entry, code_bits ≤ RJPEG_BITBUF_FILL (room for at
 *            least 1 byte).
 *            on exit,  code_bits > RJPEG_BITBUF_FILL  OR nomore == 1.
 * ----------------------------------------------------------------------- */

static void rjpeg_grow_buffer_unsafe(rjpeg_jpeg *j)
{
   rjpeg_jpeg *s = j;

   /* Read-ahead depth for this call.  Normally fill the whole word.
    * When a resident frontier is in play (prefix decoding) keep the
    * original 24-bit target instead: the byte-at-a-time fallback probes
    * the byte after a 0xFF to tell a marker from a stuffed literal, and
    * a deeper target pushes that probe past the frontier, consuming
    * bytes that have not arrived and committing a row from them.
    * Correctness outranks refill rate there, and a prefix decode is
    * bounded by byte arrival rather than by refill cost anyway.
    *
    * Note this caps the loop only.  Bits are still deposited at
    * RJPEG_BITBUF_FILL - code_bits so the buffer stays left-justified
    * whatever the target. */
   int fill = (j->img_buffer_end == j->img_buffer_true_end)
      ? RJPEG_BITBUF_FILL : 24;

   if (j->nomore)
   {
      /* Already hit a marker — pad with zeros */
      while (j->code_bits <= fill)
         j->code_bits += 8;
      return;
   }

   /* Prefix decoding: the refill has reached the resident frontier but
    * the file continues past it.  Do NOT pad and do NOT set nomore -
    * that would be irreversible and corrupt the current MCU row.  Flag
    * the wall and leave code_bits as-is; the row driver checkpoints
    * before each MCU row and rewinds when it sees hit_wall, so the
    * partially-consumed row is retried intact once more bytes arrive.
    * When the whole file is resident (true_end == img_buffer_end) this
    * is never taken. */
   if (     j->img_buffer     >= j->img_buffer_end
         && j->img_buffer_end <  j->img_buffer_true_end)
   {
      j->hit_wall = 1;
      /* Do NOT pad here.  Padding would let bit consumers proceed on
       * fabricated bits and spin (they loop until code_bits>24).  Leave
       * the bit buffer as-is: the huff decode guard below returns -1 on
       * hit_wall, and the row driver rolls the row back and retries once
       * fed.  When the whole file is resident this branch is never
       * taken and the classic padding paths run. */
      return;
   }

   /* Fast path: bulk-read when ≥4 bytes remain in the buffer.
    * This avoids per-byte function call overhead and lets us
    * scan for 0xFF with simple comparisons on loaded bytes. */
   while (j->code_bits <= fill)
   {
      ptrdiff_t remaining = s->img_buffer_end - s->img_buffer;

#if RJPEG_BITBUF_BITS == 64
      /* Whole refill in one step.  The loop below takes bytes until
       * the count passes the target, which from code_bits is exactly
       * k = (FILL - code_bits) / 8 + 1 of them, each landing at
       * FILL - (code_bits + 8i).  When none of the next eight bytes is
       * 0xFF - nearly always, in entropy-coded data - those k bytes
       * read as one big-endian number go in with one shift and one OR,
       * leaving the buffer, the count and the read position exactly as
       * the loop would.  An 0xFF anywhere in the eight, fewer than
       * eight bytes left, or the 24-bit prefix-decoding target take
       * the byte path. */
      if (remaining >= 8 && fill == RJPEG_BITBUF_FILL)
      {
         const uint64_t ones = ((uint64_t)0x01010101u << 32) | 0x01010101u;
         const uint8_t *p    = s->img_buffer;
         /* big-endian, assembled so that GCC and Clang emit one load
          * and a byte swap on little-endian hosts */
         uint64_t       v    = ((uint64_t)p[0] << 56) | ((uint64_t)p[1] << 48)
                             | ((uint64_t)p[2] << 40) | ((uint64_t)p[3] << 32)
                             | ((uint64_t)p[4] << 24) | ((uint64_t)p[5] << 16)
                             | ((uint64_t)p[6] <<  8) |  (uint64_t)p[7];
         uint64_t       x    = ~v; /* a zero byte here is an 0xFF in v */
         if (!((x - ones) & ~x & (ones << 7)))
         {
            int k = ((RJPEG_BITBUF_FILL - j->code_bits) >> 3) + 1;
            j->code_buffer |= (rjpeg_bitbuf)((v >> (64 - 8 * k))
                  << (64 - j->code_bits - 8 * k));
            j->code_bits   += 8 * k;
            s->img_buffer  += k;
            return;
         }
      }
#endif

      if (remaining >= 4)
      {
         /* Load 4 bytes.  We scan for 0xFF from left to right,
          * consuming clean bytes and stopping at the first marker
          * prefix.  Most JPEG data has no 0xFF bytes in the entropy
          * stream (they're escaped as 0xFF00), so the common case
          * consumes all 4 bytes with no marker. */
         uint8_t b0 = s->img_buffer[0];
         uint8_t b1 = s->img_buffer[1];
         uint8_t b2 = s->img_buffer[2];
         uint8_t b3 = s->img_buffer[3];

         /* Check each byte for 0xFF.  The compiler will branch-predict
          * these as not-taken since 0xFF is rare in entropy data. */
         if (b0 == 0xFF)
            goto handle_ff_at_0;
         j->code_buffer |= (rjpeg_bitbuf)b0 << (RJPEG_BITBUF_FILL - j->code_bits);
         j->code_bits   += 8;
         if (j->code_bits > fill)
         {
            s->img_buffer += 1;
            return;
         }

         if (b1 == 0xFF)
            goto handle_ff_at_1;
         j->code_buffer |= (rjpeg_bitbuf)b1 << (RJPEG_BITBUF_FILL - j->code_bits);
         j->code_bits   += 8;
         if (j->code_bits > fill)
         {
            s->img_buffer += 2;
            return;
         }

         if (b2 == 0xFF)
            goto handle_ff_at_2;
         j->code_buffer |= (rjpeg_bitbuf)b2 << (RJPEG_BITBUF_FILL - j->code_bits);
         j->code_bits   += 8;
         if (j->code_bits > fill)
         {
            s->img_buffer += 3;
            return;
         }

         if (b3 == 0xFF)
            goto handle_ff_at_3;
         j->code_buffer |= (rjpeg_bitbuf)b3 << (RJPEG_BITBUF_FILL - j->code_bits);
         j->code_bits   += 8;
         s->img_buffer  += 4;

         /* Four bytes may not have reached the fill target on a wide
          * buffer; let the loop condition decide whether to go again. */
         continue;

         /* 0xFF handling: consume the bytes before the 0xFF, then
          * check the byte after 0xFF.  If it's 0x00, that's a
          * byte-stuffed 0xFF data byte.  If non-zero, it's a real
          * marker — set j->marker and stop. */
handle_ff_at_0:
         s->img_buffer += 1;
         goto handle_ff;
handle_ff_at_1:
         s->img_buffer += 2;
         goto handle_ff;
handle_ff_at_2:
         s->img_buffer += 3;
         goto handle_ff;
handle_ff_at_3:
         s->img_buffer += 4;
         /* fall through */
handle_ff:
         {
            /* s->img_buffer now points past the 0xFF byte.
             * Read the byte after the 0xFF. */
            if (s->img_buffer < s->img_buffer_end)
            {
               uint8_t c = *s->img_buffer++;
               if (c != 0)
               {
                  /* Real marker found */
                  j->marker = c;
                  j->nomore = 1;
                  /* Pad remaining bits with zeros */
                  while (j->code_bits <= fill)
                     j->code_bits += 8;
                  return;
               }
               /* Byte-stuff: 0xFF00 means literal 0xFF data byte */
               j->code_buffer |= (rjpeg_bitbuf)0xFF << (RJPEG_BITBUF_FILL - j->code_bits);
               j->code_bits   += 8;
               if (j->code_bits > fill)
                  return;
               /* Need more bytes — loop back to top */
               continue;
            }
            else if (s->img_buffer_end < s->img_buffer_true_end)
            {
               /* The 0xFF is the last resident byte and the one that
                * says what it is has not arrived.  Calling it the end
                * would set nomore and pad zeros - irreversible, and
                * the row would then complete on fabricated bits and be
                * kept.  Give the 0xFF back and stall like any other
                * refill at the frontier; the row is retried once fed. */
               s->img_buffer--;
               j->hit_wall = 1;
               while (j->code_bits <= fill)
                  j->code_bits += 8;
               return;
            }
            else
            {
               /* EOF right after 0xFF — treat as end */
               j->nomore = 1;
               while (j->code_bits <= fill)
                  j->code_bits += 8;
               return;
            }
         }
      }
      else
      {
         int b;
         /* Fewer than 4 bytes remain to the resident frontier.  If the
          * frontier is below the true file end, those "missing" bytes
          * have simply not arrived: flag the wall and stop instead of
          * reading zero-padding into the bit buffer.  The row driver
          * rolls back and retries once fed.  When the whole file is
          * resident (frontier == true end) this is a real end-of-data
          * and the classic byte-at-a-time padding below runs. */
         if (     s->img_buffer     >= s->img_buffer_end
               && s->img_buffer_end <  s->img_buffer_true_end)
         {
            j->hit_wall = 1;
            while (j->code_bits <= fill)
               j->code_bits += 8;
            return;
         }

         /* Fewer than 4 bytes remain: byte-at-a-time fallback */
         b = RJPEG_GET8(s);
         if (b == 0xFF)
         {
            int c;
            /* Same as above: an 0xFF as the last resident byte must not
             * be read as stuffing (GET8 gives 0 at the frontier, which
             * would leave the real 0x00 to be read as data next time). */
            if (     s->img_buffer     >= s->img_buffer_end
                  && s->img_buffer_end <  s->img_buffer_true_end)
            {
               s->img_buffer--;
               j->hit_wall = 1;
               while (j->code_bits <= fill)
                  j->code_bits += 8;
               return;
            }
            c = RJPEG_GET8(s);
            if (c != 0)
            {
               j->marker = (unsigned char)c;
               j->nomore = 1;
               return;
            }
         }
         j->code_buffer |= (rjpeg_bitbuf)b << (RJPEG_BITBUF_FILL - j->code_bits);
         j->code_bits   += 8;
      }
   }
}

/* (1 << n) - 1 */
static uint32_t rjpeg_bmask[17]={0,1,3,7,15,31,63,127,255,511,1023,2047,4095,8191,16383,32767,65535};

/* decode a JPEG huffman value from the bitstream */
static INLINE int rjpeg_jpeg_huff_decode(rjpeg_jpeg *j, rjpeg_huffman *h)
{
   unsigned int temp;
   int c,k;

   if (j->code_bits < 16)
      rjpeg_grow_buffer_unsafe(j);

   /* If the refill stopped at the resident frontier (more file to
    * come), the bits just padded in are not real: fail the decode so
    * the MCU-row driver rolls back and retries once fed.  Harmless when
    * the whole file is resident - hit_wall is never set then. */
   if (j->hit_wall)
      return -1;

   c = (j->code_buffer >> (RJPEG_BITBUF_BITS - FAST_BITS)) & ((1 << FAST_BITS)-1);
   k = h->fast[c];

   if (k < 255)
   {
      int s = h->size[k];
      if (s > j->code_bits)
         return -1;
      j->code_buffer <<= s;
      j->code_bits -= s;
      return h->values[k];
   }

   temp = (unsigned int)(j->code_buffer >> (RJPEG_BITBUF_BITS - 16));
   for (k=FAST_BITS+1 ; ; ++k)
      if (temp < h->maxcode[k])
         break;

   if (k == 17)
   {
      j->code_bits -= 16;
      return -1;
   }

   if (k > j->code_bits)
      return -1;

   c = (int)((j->code_buffer >> (RJPEG_BITBUF_BITS - k)) & rjpeg_bmask[k])
         + h->delta[k];

   j->code_bits -= k;
   j->code_buffer <<= k;
   return h->values[c];
}

/* _nocheck variant: caller guarantees code_bits >= 16.
 * Used from decode_block where grow_buffer was just called. */
static INLINE int rjpeg_jpeg_huff_decode_nocheck(rjpeg_jpeg *j,
      rjpeg_huffman *h)
{
   unsigned int temp;
   int c = (j->code_buffer >> (RJPEG_BITBUF_BITS - FAST_BITS)) & ((1 << FAST_BITS)-1);
   int k = h->fast[c];

   if (k < 255)
   {
      int s = h->size[k];
      if (s > j->code_bits)
         return -1;
      j->code_buffer <<= s;
      j->code_bits -= s;
      return h->values[k];
   }

   temp = (unsigned int)(j->code_buffer >> (RJPEG_BITBUF_BITS - 16));
   for (k=FAST_BITS+1 ; ; ++k)
      if (temp < h->maxcode[k])
         break;

   if (k == 17)
   {
      j->code_bits -= 16;
      return -1;
   }

   if (k > j->code_bits)
      return -1;

   c = (int)((j->code_buffer >> (RJPEG_BITBUF_BITS - k)) & rjpeg_bmask[k])
         + h->delta[k];

   j->code_bits -= k;
   j->code_buffer <<= k;
   return h->values[c];
}

/* bias[n] = (-1<<n) + 1 */
static int const rjpeg_jbias[16] = {0,-1,-3,-7,-15,-31,-63,-127,-255,-511,-1023,-2047,-4095,-8191,-16383,-32767};

/* combined JPEG 'receive' and JPEG 'extend', since baseline
 * always extends everything it receives. */
static INLINE int rjpeg_extend_receive(rjpeg_jpeg *j, int n)
{
   rjpeg_bitbuf k;
   int sgn;
   if (j->code_bits < n)
   {
      rjpeg_grow_buffer_unsafe(j);
      if (j->hit_wall) return 0;
   }

   /* 0 or -1 taken from the top bit, without depending on the
    * implementation-defined result of right-shifting a signed value. */
   sgn             = -(int)(j->code_buffer >> (RJPEG_BITBUF_BITS - 1));
   k               = RJPEG_LROT(j->code_buffer, n);
   j->code_buffer  = k & ~(rjpeg_bitbuf)rjpeg_bmask[n];
   k              &= rjpeg_bmask[n];
   j->code_bits   -= n;
   return (int)k + (rjpeg_jbias[n] & ~sgn);
}

/* get some unsigned bits */
static INLINE int rjpeg_jpeg_get_bits(rjpeg_jpeg *j, int n)
{
   rjpeg_bitbuf k;
   if (j->code_bits < n)
   {
      rjpeg_grow_buffer_unsafe(j);
      if (j->hit_wall) return 0;
   }
   k              = RJPEG_LROT(j->code_buffer, n);
   j->code_buffer = k & ~(rjpeg_bitbuf)rjpeg_bmask[n];
   k             &= rjpeg_bmask[n];
   j->code_bits  -= n;
   return (int)k;
}

static INLINE int rjpeg_jpeg_get_bit(rjpeg_jpeg *j)
{
   rjpeg_bitbuf k;
   if (j->code_bits < 1)
   {
      rjpeg_grow_buffer_unsafe(j);
      if (j->hit_wall) return 0;
   }

   k                = j->code_buffer;
   j->code_buffer <<= 1;
   --j->code_bits;
   /* Every caller tests this as a boolean.  Return a plain 0/1: the top
    * bit of a wide buffer no longer fits in the int return type. */
   return (int)(k >> (RJPEG_BITBUF_BITS - 1));
}

/* given a value that's at position X in the zigzag stream,
 * where does it appear in the 8x8 matrix coded as row-major? */
static uint8_t rjpeg_jpeg_dezigzag[64+15] =
{
    0,  1,  8, 16,  9,  2,  3, 10,
   17, 24, 32, 25, 18, 11,  4,  5,
   12, 19, 26, 33, 40, 48, 41, 34,
   27, 20, 13,  6,  7, 14, 21, 28,
   35, 42, 49, 56, 57, 50, 43, 36,
   29, 22, 15, 23, 30, 37, 44, 51,
   58, 59, 52, 45, 38, 31, 39, 46,
   53, 60, 61, 54, 47, 55, 62, 63,
   /* let corrupt input sample past end */
   63, 63, 63, 63, 63, 63, 63, 63,
   63, 63, 63, 63, 63, 63, 63
};

/* decode one 64-entry block--
 *
 * Deferred zero-fill: the caller is responsible for ensuring data[0..63]
 * are zero on entry (done once at the start of the MCU row, then maintained
 * by zeroing only the positions written after each IDCT).  This avoids
 * a full memset(data,0,128) per block — saving ~1.3M zero-writes/frame
 * at 1080p since ~40% of blocks are DC-only and never touch positions 1-63.
 *
 * Returns the zigzag index k at which decoding stopped (1 for DC-only,
 * up to 64 for a full block, 0 on error).  The caller uses this to
 * clean up: zero data[dezigzag[1..k-1]] after IDCT consumes the block.
 */
static INLINE int rjpeg_jpeg_decode_block(
      rjpeg_jpeg *j, short data[64],
      rjpeg_huffman *hdc,
      rjpeg_huffman *hac,
      int16_t *fac,
      int b,
      uint8_t *dequant)
{
   int dc,k;
   int t;
   int diff      = 0;

   if (j->code_bits < 16)
      rjpeg_grow_buffer_unsafe(j);
   if (j->hit_wall)
      return 0;   /* refill stalled at resident frontier: fail, roll back */
   t = rjpeg_jpeg_huff_decode_nocheck(j, hdc);

   /* t is a raw Huffman table value (0-255).  A DC magnitude category is
    * only ever 0-15; anything larger comes from a corrupt DHT segment and
    * would index rjpeg_bmask[] / rjpeg_jbias[] out of bounds and shift by
    * more than the bit-buffer width.  Reject rather than trust it. */
   if (t < 0 || t > 15)
      return 0;

   if (t)
      diff                = rjpeg_extend_receive(j, t);
   dc                     = j->img_comp[b].dc_pred + diff;
   j->img_comp[b].dc_pred = dc;
   data[0]                = (short) (dc * dequant[0]);

   k                      = 1;
   do
   {
      unsigned int zig;
      int c,r,s;
      /* Single grow_buffer per AC iteration: guarantees >= 16 bits.
       * The fast_ac path consumes at most 16 bits (FAST_BITS=9 + 7
       * for the coefficient). The slow path's huff_decode_nocheck
       * consumes at most 16 bits, then extend_receive_nocheck
       * consumes at most 10 bits (max AC category). We check once
       * here; both paths skip their internal checks. */
      if (j->code_bits < 16)
         rjpeg_grow_buffer_unsafe(j);
      if (j->hit_wall)
         return 0;   /* refill stalled at resident frontier: fail, roll back */
      c = (j->code_buffer >> (RJPEG_BITBUF_BITS - FAST_BITS)) & ((1 << FAST_BITS)-1);
      r = fac[c];
      if (r)
      {
         k               += (r >> 4) & 15;
         s                = r & 15;
         if (k > 63)
            return 0;
         j->code_buffer <<= s;
         j->code_bits    -= s;
         zig              = rjpeg_jpeg_dezigzag[k++];
         data[zig]        = (short) ((r >> 8) * dequant[zig]);
      }
      else
      {
         int rs = rjpeg_jpeg_huff_decode_nocheck(j, hac);

         if (rs < 0)
            return 0;

         s = rs & 15;
         r = rs >> 4;
         if (s == 0)
         {
            if (rs != 0xf0)
               break;
            k += 16;
         }
         else
         {
            k += r;
            if (k > 63)
               return 0;
            zig = rjpeg_jpeg_dezigzag[k++];
            data[zig] = (short) (rjpeg_extend_receive(j,s) * dequant[zig]);
         }
      }
   } while (k < 64);
   return k;
}

/* Clean up the data[] buffer after IDCT by zeroing only the positions
 * that decode_block wrote to.  data[0] (DC) is always written and always
 * needs zeroing.  AC positions are at dezigzag[1..k_end-1].
 * For DC-only blocks (k_end==1), only data[0] is zeroed — no loop. */
/* Zero the AC coefficients [k_end, 64) of a block that ended early via
 * an end-of-block Huffman symbol, leaving the already-written low
 * coefficients intact before the inverse DCT. */
static INLINE void rjpeg_block_cleanup(short data[64], int k_end)
{
   int k;
   data[0] = 0;
   for (k = 1; k < k_end; ++k)
      data[rjpeg_jpeg_dezigzag[k]] = 0;
}

static int rjpeg_jpeg_decode_block_prog_dc(
      rjpeg_jpeg *j,
      short data[64],
      rjpeg_huffman *hdc,
      int b)
{
   /* Can't merge DC and AC. Corrupt JPEG? */
   if (j->spec_end != 0)
      return 0;

   if (j->code_bits < 16)
      rjpeg_grow_buffer_unsafe(j);

   if (j->succ_high == 0)
   {
      int t;
      int dc;
      int diff = 0;

      /* first scan for DC coefficient, must be first */
      t       = rjpeg_jpeg_huff_decode(j, hdc);
      /* huff_decode returns -1 on a bad code, and a corrupt table can
       * yield a category above 15; both are out-of-range indices for
       * rjpeg_bmask[] / rjpeg_jbias[] and out-of-range shift counts. */
      if (t < 0 || t > 15)
         return 0;
      if (t)
         diff = rjpeg_extend_receive(j, t);

      dc      = j->img_comp[b].dc_pred + diff;
      j->img_comp[b].dc_pred = dc;
      data[0] = (short) (dc * (1 << j->succ_low));
   }
   else
   {
      /* refinement scan for DC coefficient */
      if (rjpeg_jpeg_get_bit(j))
         data[0] += (short) (1 << j->succ_low);
   }
   return 1;
}

static int rjpeg_jpeg_decode_block_prog_ac(
      rjpeg_jpeg *j,
      short data[64],
      rjpeg_huffman *hac,
      int16_t *fac)
{
   int k;

   /* Can't merge DC and AC. Corrupt JPEG? */
   if (j->spec_start == 0)
      return 0;

   if (j->succ_high == 0)
   {
      int shift = j->succ_low;

      if (j->eob_run)
      {
         --j->eob_run;
         return 1;
      }

      k = j->spec_start;
      do
      {
         unsigned int zig;
         int c,r,s;
         if (j->code_bits < 16)
            rjpeg_grow_buffer_unsafe(j);
         if (j->hit_wall) return 0;
         c = (j->code_buffer >> (RJPEG_BITBUF_BITS - FAST_BITS)) & ((1 << FAST_BITS)-1);
         r = fac[c];
         if (r)
         {
            /* fast-AC path */
            k               += (r >> 4) & 15; /* run */
            s                = r & 15; /* combined length */
            j->code_buffer <<= s;
            j->code_bits    -= s;
            zig              = rjpeg_jpeg_dezigzag[k++];
            data[zig]        = (short) ((r >> 8) * (1 << shift));
         }
         else
         {
            int rs = rjpeg_jpeg_huff_decode(j, hac);

            /* Bad huffman code. Corrupt JPEG? */
            if (rs < 0)
               return 0;

            s = rs & 15;
            r = rs >> 4;
            if (s == 0)
            {
               if (r < 15)
               {
                  j->eob_run = (1 << r);
                  if (r)
                     j->eob_run += rjpeg_jpeg_get_bits(j, r);
                  --j->eob_run;
                  break;
               }
               k += 16;
            }
            else
            {
               k         += r;
               zig        = rjpeg_jpeg_dezigzag[k++];
               data[zig]  = (short) (rjpeg_extend_receive(j,s) * (1 << shift));
            }
         }
      } while (k <= j->spec_end);
   }
   else
   {
      /* refinement scan for these AC coefficients */

      short bit = (short) (1 << j->succ_low);

      if (j->eob_run)
      {
         --j->eob_run;
         for (k = j->spec_start; k <= j->spec_end; ++k)
         {
            short *p = &data[rjpeg_jpeg_dezigzag[k]];
            if (*p != 0)
               if (rjpeg_jpeg_get_bit(j))
                  if ((*p & bit) == 0)
                  {
                     if (*p > 0)
                        *p += bit;
                     else
                        *p -= bit;
                  }
         }
      }
      else
      {
         k = j->spec_start;
         do
         {
            int r,s;
            int rs = rjpeg_jpeg_huff_decode(j, hac);

            /* Bad huffman code. Corrupt JPEG? */
            if (rs < 0)
               return 0;

            s = rs & 15;
            r = rs >> 4;
            if (s == 0)
            {
               if (r < 15)
               {
                  j->eob_run = (1 << r) - 1;
                  if (r)
                     j->eob_run += rjpeg_jpeg_get_bits(j, r);
                  r = 64; /* force end of block */
               }
               else
               {
                  /* r=15 s=0 should write 16 0s, so we just do
                   * a run of 15 0s and then write s (which is 0),
                   * so we don't have to do anything special here */
               }
            }
            else
            {
               /* Bad huffman code. Corrupt JPEG? */
               if (s != 1)
                  return 0;

               /* sign bit */
               if (rjpeg_jpeg_get_bit(j))
                  s = bit;
               else
                  s = -bit;
            }

            /* advance by r */
            while (k <= j->spec_end)
            {
               short *p = &data[rjpeg_jpeg_dezigzag[k++]];
               if (*p != 0)
               {
                  if (rjpeg_jpeg_get_bit(j))
                     if ((*p & bit) == 0)
                     {
                        if (*p > 0)
                           *p += bit;
                        else
                           *p -= bit;
                     }
               }
               else
               {
                  if (r == 0)
                  {
                     *p = (short) s;
                     break;
                  }
                  --r;
               }
            }
         } while (k <= j->spec_end);
      }
   }
   return 1;
}

/* take a -128..127 value and rjpeg_clamp it and convert to 0..255 */
static INLINE uint8_t rjpeg_clamp(int x)
{
   /* trick to use a single test to catch both cases */
   if ((unsigned int) x > 255)
      return (x < 0) ? 0 : 255;
   return (uint8_t) x;
}

/* derived from jidctint -- DCT_ISLOW */
#define RJPEG_IDCT_1D(s0,s1,s2,s3,s4,s5,s6,s7) \
   int t0,t1,p4,p5,x0,x1,x2,x3; \
   int p2 = s2;                                \
   int p3 = s6;                                \
   int p1 = (p2+p3) * RJPEG_F2F(0.5411961f);   \
   int t2 = p1 + p3 * RJPEG_F2F(-1.847759065f);\
   int t3 = p1 + p2 * RJPEG_F2F( 0.765366865f);\
   p2 = s0;                                    \
   p3 = s4;                                    \
   t0 = RJPEG_FSH(p2+p3);                      \
   t1 = RJPEG_FSH(p2-p3);                      \
   x0 = t0+t3;                                 \
   x3 = t0-t3;                                 \
   x1 = t1+t2;                                 \
   x2 = t1-t2;                                 \
   t0 = s7;                                    \
   t1 = s5;                                    \
   t2 = s3;                                    \
   t3 = s1;                                    \
   p3 = t0+t2;                                 \
   p4 = t1+t3;                                 \
   p1 = t0+t3;                                 \
   p2 = t1+t2;                                 \
   p5 = (p3+p4) * RJPEG_F2F( 1.175875602f);    \
   t0 = t0      * RJPEG_F2F( 0.298631336f);    \
   t1 = t1      * RJPEG_F2F( 2.053119869f);    \
   t2 = t2      * RJPEG_F2F( 3.072711026f);    \
   t3 = t3      * RJPEG_F2F( 1.501321110f);    \
   p1 = p5 + p1 * RJPEG_F2F(-0.899976223f);    \
   p2 = p5 + p2 * RJPEG_F2F(-2.562915447f);    \
   p3 = p3      * RJPEG_F2F(-1.961570560f);    \
   p4 = p4      * RJPEG_F2F(-0.390180644f);    \
   t3 += p1+p4;                                \
   t2 += p2+p3;                                \
   t1 += p2+p4;                                \
   t0 += p1+p3

static void rjpeg_idct_block(uint8_t *out, int out_stride, short data[64])
{
   int i,val[64],*v=val;
   uint8_t   *o = NULL;
   int16_t   *d = data;

   /* columns */
   for (i = 0; i < 8; ++i,++d, ++v)
   {
      /* if all zeroes, shortcut -- this avoids dequantizing 0s and IDCTing */
      if (     d[ 8] == 0
            && d[16] == 0
            && d[24] == 0
            && d[32] == 0
            && d[40] == 0
            && d[48] == 0
            && d[56] == 0)
      {
         /*    no shortcut                 0     seconds
          *    (1|2|3|4|5|6|7)==0          0     seconds
          *    all separate               -0.047 seconds
          *    1 && 2|3 && 4|5 && 6|7:    -0.047 seconds */
         int dcterm = d[0] * 4;
         v[0] = v[8] = v[16] = v[24] = v[32] = v[40] = v[48] = v[56] = dcterm;
      }
      else
      {
         RJPEG_IDCT_1D(d[ 0],d[ 8],d[16],d[24],d[32],d[40],d[48],d[56]);

         /* constants scaled things up by 1<<12; let's bring them back
          * down, but keep 2 extra bits of precision */
         x0 += 512;
         x1 += 512;
         x2 += 512;
         x3 += 512;

         v[ 0] = (x0+t3) >> 10;
         v[56] = (x0-t3) >> 10;
         v[ 8] = (x1+t2) >> 10;
         v[48] = (x1-t2) >> 10;
         v[16] = (x2+t1) >> 10;
         v[40] = (x2-t1) >> 10;
         v[24] = (x3+t0) >> 10;
         v[32] = (x3-t0) >> 10;
      }
   }

   for (i = 0, v=val, o=out; i < 8; ++i,v+=8,o+=out_stride)
   {
      /* no fast case since the first 1D IDCT spread components out */
      RJPEG_IDCT_1D(v[0],v[1],v[2],v[3],v[4],v[5],v[6],v[7]);

      /* constants scaled things up by 1<<12, plus we had 1<<2 from first
       * loop, plus horizontal and vertical each scale by sqrt(8) so together
       * we've got an extra 1<<3, so 1<<17 total we need to remove.
       * so we want to round that, which means adding 0.5 * 1<<17,
       * aka 65536. Also, we'll end up with -128 to 127 that we want
       * to encode as 0..255 by adding 128, so we'll add that before the shift
       */
      x0 += 65536 + (128<<17);
      x1 += 65536 + (128<<17);
      x2 += 65536 + (128<<17);
      x3 += 65536 + (128<<17);

      /* Tried computing the shifts into temps, or'ing the temps to see
       * if any were out of range, but that was slower */
      o[0] = rjpeg_clamp((x0+t3) >> 17);
      o[7] = rjpeg_clamp((x0-t3) >> 17);
      o[1] = rjpeg_clamp((x1+t2) >> 17);
      o[6] = rjpeg_clamp((x1-t2) >> 17);
      o[2] = rjpeg_clamp((x2+t1) >> 17);
      o[5] = rjpeg_clamp((x2-t1) >> 17);
      o[3] = rjpeg_clamp((x3+t0) >> 17);
      o[4] = rjpeg_clamp((x3-t0) >> 17);
   }
}

#if defined(__SSE2__)
/* sse2 integer IDCT. not the fastest possible implementation but it
 * produces bit-identical results to the generic C version so it's
 * fully "transparent".
 */
static void rjpeg_idct_simd(uint8_t *out, int out_stride, short data[64])
{
   /* This is constructed to match our regular (generic) integer IDCT exactly. */
   __m128i row0, row1, row2, row3, row4, row5, row6, row7;
   __m128i tmp;

   /* dot product constant: even elems=x, odd elems=y */
   #define dct_const(x,y)  _mm_setr_epi16((x),(y),(x),(y),(x),(y),(x),(y))

   /* out(0) = c0[even]*x + c0[odd]*y   (c0, x, y 16-bit, out 32-bit)
    * out(1) = c1[even]*x + c1[odd]*y
    */
   #define dct_rot(out0,out1, x,y,c0,c1) \
      __m128i c0##lo   = _mm_unpacklo_epi16((x),(y)); \
      __m128i c0##hi   = _mm_unpackhi_epi16((x),(y)); \
      __m128i out0##_l = _mm_madd_epi16(c0##lo, c0); \
      __m128i out0##_h = _mm_madd_epi16(c0##hi, c0); \
      __m128i out1##_l = _mm_madd_epi16(c0##lo, c1); \
      __m128i out1##_h = _mm_madd_epi16(c0##hi, c1)

   /* out = in << 12  (in 16-bit, out 32-bit) */
   #define dct_widen(out, in) \
      __m128i out##_l = _mm_srai_epi32(_mm_unpacklo_epi16(_mm_setzero_si128(), (in)), 4); \
      __m128i out##_h = _mm_srai_epi32(_mm_unpackhi_epi16(_mm_setzero_si128(), (in)), 4)

   /* wide add */
   #define dct_wadd(out, a, b) \
      __m128i out##_l = _mm_add_epi32(a##_l, b##_l); \
      __m128i out##_h = _mm_add_epi32(a##_h, b##_h)

   /* wide sub */
   #define dct_wsub(out, a, b) \
      __m128i out##_l = _mm_sub_epi32(a##_l, b##_l); \
      __m128i out##_h = _mm_sub_epi32(a##_h, b##_h)

   /* butterfly a/b, add bias, then shift by "s" and pack */
   #define dct_bfly32o(out0, out1, a,b,bias,s) \
      { \
         __m128i abiased_l = _mm_add_epi32(a##_l, bias); \
         __m128i abiased_h = _mm_add_epi32(a##_h, bias); \
         dct_wadd(sum, abiased, b); \
         dct_wsub(dif, abiased, b); \
         out0 = _mm_packs_epi32(_mm_srai_epi32(sum_l, s), _mm_srai_epi32(sum_h, s)); \
         out1 = _mm_packs_epi32(_mm_srai_epi32(dif_l, s), _mm_srai_epi32(dif_h, s)); \
      }

   /* 8-bit interleave step (for transposes) */
   #define dct_interleave8(a, b) \
      tmp = a; \
      a = _mm_unpacklo_epi8(a, b); \
      b = _mm_unpackhi_epi8(tmp, b)

   /* 16-bit interleave step (for transposes) */
   #define dct_interleave16(a, b) \
      tmp = a; \
      a = _mm_unpacklo_epi16(a, b); \
      b = _mm_unpackhi_epi16(tmp, b)

   #define dct_pass(bias,shift) \
      { \
         /* even part */ \
         dct_rot(t2e,t3e, row2,row6, rot0_0,rot0_1); \
         __m128i sum04 = _mm_add_epi16(row0, row4); \
         __m128i dif04 = _mm_sub_epi16(row0, row4); \
         dct_widen(t0e, sum04); \
         dct_widen(t1e, dif04); \
         dct_wadd(x0, t0e, t3e); \
         dct_wsub(x3, t0e, t3e); \
         dct_wadd(x1, t1e, t2e); \
         dct_wsub(x2, t1e, t2e); \
         /* odd part */ \
         dct_rot(y0o,y2o, row7,row3, rot2_0,rot2_1); \
         dct_rot(y1o,y3o, row5,row1, rot3_0,rot3_1); \
         __m128i sum17 = _mm_add_epi16(row1, row7); \
         __m128i sum35 = _mm_add_epi16(row3, row5); \
         dct_rot(y4o,y5o, sum17,sum35, rot1_0,rot1_1); \
         dct_wadd(x4, y0o, y4o); \
         dct_wadd(x5, y1o, y5o); \
         dct_wadd(x6, y2o, y5o); \
         dct_wadd(x7, y3o, y4o); \
         dct_bfly32o(row0,row7, x0,x7,bias,shift); \
         dct_bfly32o(row1,row6, x1,x6,bias,shift); \
         dct_bfly32o(row2,row5, x2,x5,bias,shift); \
         dct_bfly32o(row3,row4, x3,x4,bias,shift); \
      }

   __m128i rot0_0 = dct_const(RJPEG_F2F(0.5411961f), RJPEG_F2F(0.5411961f) + RJPEG_F2F(-1.847759065f));
   __m128i rot0_1 = dct_const(RJPEG_F2F(0.5411961f) + RJPEG_F2F( 0.765366865f), RJPEG_F2F(0.5411961f));
   __m128i rot1_0 = dct_const(RJPEG_F2F(1.175875602f) + RJPEG_F2F(-0.899976223f), RJPEG_F2F(1.175875602f));
   __m128i rot1_1 = dct_const(RJPEG_F2F(1.175875602f), RJPEG_F2F(1.175875602f) + RJPEG_F2F(-2.562915447f));
   __m128i rot2_0 = dct_const(RJPEG_F2F(-1.961570560f) + RJPEG_F2F( 0.298631336f), RJPEG_F2F(-1.961570560f));
   __m128i rot2_1 = dct_const(RJPEG_F2F(-1.961570560f), RJPEG_F2F(-1.961570560f) + RJPEG_F2F( 3.072711026f));
   __m128i rot3_0 = dct_const(RJPEG_F2F(-0.390180644f) + RJPEG_F2F( 2.053119869f), RJPEG_F2F(-0.390180644f));
   __m128i rot3_1 = dct_const(RJPEG_F2F(-0.390180644f), RJPEG_F2F(-0.390180644f) + RJPEG_F2F( 1.501321110f));

   /* rounding biases in column/row passes, see rjpeg_idct_block for explanation. */
   __m128i bias_0 = _mm_set1_epi32(512);
   __m128i bias_1 = _mm_set1_epi32(65536 + (128<<17));

   /* load */
   row0 = _mm_load_si128((const __m128i *) (data + 0*8));
   row1 = _mm_load_si128((const __m128i *) (data + 1*8));
   row2 = _mm_load_si128((const __m128i *) (data + 2*8));
   row3 = _mm_load_si128((const __m128i *) (data + 3*8));
   row4 = _mm_load_si128((const __m128i *) (data + 4*8));
   row5 = _mm_load_si128((const __m128i *) (data + 5*8));
   row6 = _mm_load_si128((const __m128i *) (data + 6*8));
   row7 = _mm_load_si128((const __m128i *) (data + 7*8));

   /* DC-only shortcut: if all AC coefficients are zero, the entire
    * 8x8 block is a uniform fill.  At quality 85, ~40% of blocks
    * hit this path, skipping the full 2-pass butterfly + transpose.
    *
    * We OR rows 1-7 together and also mask out the DC element of
    * row0 (position 0).  If the combined OR is all-zero, only the
    * DC coefficient is non-zero.
    *
    * Cost: 7 OR ops + 1 shift + 1 compare + 1 movemask = ~10 cycles.
    * Savings when hit: ~80 cycles of butterfly + transpose + pack. */
   {
      __m128i ac_or = _mm_or_si128(row1, row2);
      ac_or = _mm_or_si128(ac_or, row3);
      ac_or = _mm_or_si128(ac_or, row4);
      ac_or = _mm_or_si128(ac_or, row5);
      ac_or = _mm_or_si128(ac_or, row6);
      ac_or = _mm_or_si128(ac_or, row7);
      /* Mask out DC: shift row0 right by 2 bytes so element 0 drops
       * off and elements 1-7 are checked */
      ac_or = _mm_or_si128(ac_or, _mm_srli_si128(row0, 2));

      if (_mm_movemask_epi8(_mm_cmpeq_epi16(ac_or,
                  _mm_setzero_si128())) == 0xFFFF)
      {
         /* All AC == 0.  The IDCT of a DC-only block produces a
          * uniform value: clamp(((dc + 4) >> 3) + 128).
          * But data[0] is already dequantized (dc * dequant[0])
          * by the caller, so we just apply the IDCT scale. */
         int dc  = (int)(short)_mm_extract_epi16(row0, 0);
         int val = ((dc + 4) >> 3) + 128;
         uint8_t fill;
         if ((unsigned)val > 255)
            fill = (val < 0) ? 0 : 255;
         else
            fill = (uint8_t)val;

         {
            __m128i fv = _mm_set1_epi8((char)fill);
            int r;
            for (r = 0; r < 8; ++r, out += out_stride)
               _mm_storel_epi64((__m128i*)out, fv);
         }
         return;
      }
   }

   /* column pass */
   dct_pass(bias_0, 10);

   {
      /* 16bit 8x8 transpose pass 1 */
      dct_interleave16(row0, row4);
      dct_interleave16(row1, row5);
      dct_interleave16(row2, row6);
      dct_interleave16(row3, row7);

      /* transpose pass 2 */
      dct_interleave16(row0, row2);
      dct_interleave16(row1, row3);
      dct_interleave16(row4, row6);
      dct_interleave16(row5, row7);

      /* transpose pass 3 */
      dct_interleave16(row0, row1);
      dct_interleave16(row2, row3);
      dct_interleave16(row4, row5);
      dct_interleave16(row6, row7);
   }

   /* row pass */
   dct_pass(bias_1, 17);

   {
      /* pack */
      __m128i p0 = _mm_packus_epi16(row0, row1); /* a0a1a2a3...a7b0b1b2b3...b7 */
      __m128i p1 = _mm_packus_epi16(row2, row3);
      __m128i p2 = _mm_packus_epi16(row4, row5);
      __m128i p3 = _mm_packus_epi16(row6, row7);

      /* 8bit 8x8 transpose pass 1 */
      dct_interleave8(p0, p2); /* a0e0a1e1... */
      dct_interleave8(p1, p3); /* c0g0c1g1... */

      /* transpose pass 2 */
      dct_interleave8(p0, p1); /* a0c0e0g0... */
      dct_interleave8(p2, p3); /* b0d0f0h0... */

      /* transpose pass 3 */
      dct_interleave8(p0, p2); /* a0b0c0d0... */
      dct_interleave8(p1, p3); /* a4b4c4d4... */

      /* store */
      _mm_storel_epi64((__m128i *) out, p0); out += out_stride;
      _mm_storel_epi64((__m128i *) out, _mm_shuffle_epi32(p0, 0x4e)); out += out_stride;
      _mm_storel_epi64((__m128i *) out, p2); out += out_stride;
      _mm_storel_epi64((__m128i *) out, _mm_shuffle_epi32(p2, 0x4e)); out += out_stride;
      _mm_storel_epi64((__m128i *) out, p1); out += out_stride;
      _mm_storel_epi64((__m128i *) out, _mm_shuffle_epi32(p1, 0x4e)); out += out_stride;
      _mm_storel_epi64((__m128i *) out, p3); out += out_stride;
      _mm_storel_epi64((__m128i *) out, _mm_shuffle_epi32(p3, 0x4e));
   }

#undef dct_const
#undef dct_rot
#undef dct_widen
#undef dct_wadd
#undef dct_wsub
#undef dct_bfly32o
#undef dct_interleave8
#undef dct_interleave16
#undef dct_pass
}

#endif

#ifdef RJPEG_NEON

/* NEON integer IDCT. should produce bit-identical
 * results to the generic C version. */
static void rjpeg_idct_simd(uint8_t *out, int out_stride, short data[64])
{
   int16x8_t row0, row1, row2, row3, row4, row5, row6, row7;

   int16x4_t rot0_0 = vdup_n_s16(RJPEG_F2F(0.5411961f));
   int16x4_t rot0_1 = vdup_n_s16(RJPEG_F2F(-1.847759065f));
   int16x4_t rot0_2 = vdup_n_s16(RJPEG_F2F( 0.765366865f));
   int16x4_t rot1_0 = vdup_n_s16(RJPEG_F2F( 1.175875602f));
   int16x4_t rot1_1 = vdup_n_s16(RJPEG_F2F(-0.899976223f));
   int16x4_t rot1_2 = vdup_n_s16(RJPEG_F2F(-2.562915447f));
   int16x4_t rot2_0 = vdup_n_s16(RJPEG_F2F(-1.961570560f));
   int16x4_t rot2_1 = vdup_n_s16(RJPEG_F2F(-0.390180644f));
   int16x4_t rot3_0 = vdup_n_s16(RJPEG_F2F( 0.298631336f));
   int16x4_t rot3_1 = vdup_n_s16(RJPEG_F2F( 2.053119869f));
   int16x4_t rot3_2 = vdup_n_s16(RJPEG_F2F( 3.072711026f));
   int16x4_t rot3_3 = vdup_n_s16(RJPEG_F2F( 1.501321110f));

#define dct_long_mul(out, inq, coeff) \
   int32x4_t out##_l = vmull_s16(vget_low_s16(inq), coeff); \
   int32x4_t out##_h = vmull_s16(vget_high_s16(inq), coeff)

#define dct_long_mac(out, acc, inq, coeff) \
   int32x4_t out##_l = vmlal_s16(acc##_l, vget_low_s16(inq), coeff); \
   int32x4_t out##_h = vmlal_s16(acc##_h, vget_high_s16(inq), coeff)

#define dct_widen(out, inq) \
   int32x4_t out##_l = vshll_n_s16(vget_low_s16(inq), 12); \
   int32x4_t out##_h = vshll_n_s16(vget_high_s16(inq), 12)

/* wide add */
#define dct_wadd(out, a, b) \
   int32x4_t out##_l = vaddq_s32(a##_l, b##_l); \
   int32x4_t out##_h = vaddq_s32(a##_h, b##_h)

/* wide sub */
#define dct_wsub(out, a, b) \
   int32x4_t out##_l = vsubq_s32(a##_l, b##_l); \
   int32x4_t out##_h = vsubq_s32(a##_h, b##_h)

/* butterfly a/b, then shift using "shiftop" by "s" and pack */
#define dct_bfly32o(out0,out1, a,b,shiftop,s) \
   { \
      dct_wadd(sum, a, b); \
      dct_wsub(dif, a, b); \
      out0 = vcombine_s16(shiftop(sum_l, s), shiftop(sum_h, s)); \
      out1 = vcombine_s16(shiftop(dif_l, s), shiftop(dif_h, s)); \
   }

#define dct_pass(shiftop, shift) \
   { \
      /* even part */ \
      int16x8_t sum26 = vaddq_s16(row2, row6); \
      dct_long_mul(p1e, sum26, rot0_0); \
      dct_long_mac(t2e, p1e, row6, rot0_1); \
      dct_long_mac(t3e, p1e, row2, rot0_2); \
      int16x8_t sum04 = vaddq_s16(row0, row4); \
      int16x8_t dif04 = vsubq_s16(row0, row4); \
      dct_widen(t0e, sum04); \
      dct_widen(t1e, dif04); \
      dct_wadd(x0, t0e, t3e); \
      dct_wsub(x3, t0e, t3e); \
      dct_wadd(x1, t1e, t2e); \
      dct_wsub(x2, t1e, t2e); \
      /* odd part */ \
      int16x8_t sum15 = vaddq_s16(row1, row5); \
      int16x8_t sum17 = vaddq_s16(row1, row7); \
      int16x8_t sum35 = vaddq_s16(row3, row5); \
      int16x8_t sum37 = vaddq_s16(row3, row7); \
      int16x8_t sumodd = vaddq_s16(sum17, sum35); \
      dct_long_mul(p5o, sumodd, rot1_0); \
      dct_long_mac(p1o, p5o, sum17, rot1_1); \
      dct_long_mac(p2o, p5o, sum35, rot1_2); \
      dct_long_mul(p3o, sum37, rot2_0); \
      dct_long_mul(p4o, sum15, rot2_1); \
      dct_wadd(sump13o, p1o, p3o); \
      dct_wadd(sump24o, p2o, p4o); \
      dct_wadd(sump23o, p2o, p3o); \
      dct_wadd(sump14o, p1o, p4o); \
      dct_long_mac(x4, sump13o, row7, rot3_0); \
      dct_long_mac(x5, sump24o, row5, rot3_1); \
      dct_long_mac(x6, sump23o, row3, rot3_2); \
      dct_long_mac(x7, sump14o, row1, rot3_3); \
      dct_bfly32o(row0,row7, x0,x7,shiftop,shift); \
      dct_bfly32o(row1,row6, x1,x6,shiftop,shift); \
      dct_bfly32o(row2,row5, x2,x5,shiftop,shift); \
      dct_bfly32o(row3,row4, x3,x4,shiftop,shift); \
   }

   /* load */
   row0 = vld1q_s16(data + 0*8);
   row1 = vld1q_s16(data + 1*8);
   row2 = vld1q_s16(data + 2*8);
   row3 = vld1q_s16(data + 3*8);
   row4 = vld1q_s16(data + 4*8);
   row5 = vld1q_s16(data + 5*8);
   row6 = vld1q_s16(data + 6*8);
   row7 = vld1q_s16(data + 7*8);

   /* DC-only shortcut (same logic as SSE2 path).
    * Uses vmaxvq_u16 (ARMv8) or a reduction chain (ARMv7)
    * to check if all AC coefficients are zero. */
   {
      int16x8_t ac_or = vorrq_s16(row1, row2);
      ac_or = vorrq_s16(ac_or, row3);
      ac_or = vorrq_s16(ac_or, row4);
      ac_or = vorrq_s16(ac_or, row5);
      ac_or = vorrq_s16(ac_or, row6);
      ac_or = vorrq_s16(ac_or, row7);
      /* Check AC positions of row0 (elements 1-7) */
      ac_or = vorrq_s16(ac_or, vextq_s16(row0, vdupq_n_s16(0), 1));

#if defined(__aarch64__)
      if (vmaxvq_u16(vreinterpretq_u16_s16(
            vabsq_s16(ac_or))) == 0)
#else
      /* ARMv7 fallback: OR-reduce to a single lane */
      {
         uint32x4_t w = vreinterpretq_u32_s16(ac_or);
         uint32x2_t h = vorr_u32(vget_low_u32(w), vget_high_u32(w));
         if ((vget_lane_u32(h, 0) | vget_lane_u32(h, 1)) == 0)
#endif
      {
         int dc  = vgetq_lane_s16(row0, 0);
         int val = ((dc + 4) >> 3) + 128;
         uint8_t fill;
         if ((unsigned)val > 255)
            fill = (val < 0) ? 0 : 255;
         else
            fill = (uint8_t)val;

         {
            uint8x8_t fv = vdup_n_u8(fill);
            int r;
            for (r = 0; r < 8; ++r, out += out_stride)
               vst1_u8(out, fv);
         }
         return;
      }
#if !defined(__aarch64__)
      }
#endif
   }

   /* add DC bias */
   row0 = vaddq_s16(row0, vsetq_lane_s16(1024, vdupq_n_s16(0), 0));

   /* column pass */
   dct_pass(vrshrn_n_s32, 10);

   /* 16bit 8x8 transpose */
   {
/* these three map to a single VTRN.16, VTRN.32, and VSWP, respectively.
 * whether compilers actually get this is another story, sadly. */
#define dct_trn16(x, y) { int16x8x2_t t = vtrnq_s16(x, y); x = t.val[0]; y = t.val[1]; }
#define dct_trn32(x, y) { int32x4x2_t t = vtrnq_s32(vreinterpretq_s32_s16(x), vreinterpretq_s32_s16(y)); x = vreinterpretq_s16_s32(t.val[0]); y = vreinterpretq_s16_s32(t.val[1]); }
#define dct_trn64(x, y) { int16x8_t x0 = x; int16x8_t y0 = y; x = vcombine_s16(vget_low_s16(x0), vget_low_s16(y0)); y = vcombine_s16(vget_high_s16(x0), vget_high_s16(y0)); }

      /* pass 1 */
      dct_trn16(row0, row1); /* a0b0a2b2a4b4a6b6 */
      dct_trn16(row2, row3);
      dct_trn16(row4, row5);
      dct_trn16(row6, row7);

      /* pass 2 */
      dct_trn32(row0, row2); /* a0b0c0d0a4b4c4d4 */
      dct_trn32(row1, row3);
      dct_trn32(row4, row6);
      dct_trn32(row5, row7);

      /* pass 3 */
      dct_trn64(row0, row4); /* a0b0c0d0e0f0g0h0 */
      dct_trn64(row1, row5);
      dct_trn64(row2, row6);
      dct_trn64(row3, row7);

#undef dct_trn16
#undef dct_trn32
#undef dct_trn64
   }

   /* row pass
    * vrshrn_n_s32 only supports shifts up to 16, we need
    * 17. so do a non-rounding shift of 16 first then follow
    * up with a rounding shift by 1. */
   dct_pass(vshrn_n_s32, 16);

   {
      /* pack and round */
      uint8x8_t p0 = vqrshrun_n_s16(row0, 1);
      uint8x8_t p1 = vqrshrun_n_s16(row1, 1);
      uint8x8_t p2 = vqrshrun_n_s16(row2, 1);
      uint8x8_t p3 = vqrshrun_n_s16(row3, 1);
      uint8x8_t p4 = vqrshrun_n_s16(row4, 1);
      uint8x8_t p5 = vqrshrun_n_s16(row5, 1);
      uint8x8_t p6 = vqrshrun_n_s16(row6, 1);
      uint8x8_t p7 = vqrshrun_n_s16(row7, 1);

      /* again, these can translate into one instruction, but often don't. */
#define dct_trn8_8(x, y) { uint8x8x2_t t = vtrn_u8(x, y); x = t.val[0]; y = t.val[1]; }
#define dct_trn8_16(x, y) { uint16x4x2_t t = vtrn_u16(vreinterpret_u16_u8(x), vreinterpret_u16_u8(y)); x = vreinterpret_u8_u16(t.val[0]); y = vreinterpret_u8_u16(t.val[1]); }
#define dct_trn8_32(x, y) { uint32x2x2_t t = vtrn_u32(vreinterpret_u32_u8(x), vreinterpret_u32_u8(y)); x = vreinterpret_u8_u32(t.val[0]); y = vreinterpret_u8_u32(t.val[1]); }

      /* sadly can't use interleaved stores here since we only write
       * 8 bytes to each scan line! */

      /* 8x8 8-bit transpose pass 1 */
      dct_trn8_8(p0, p1);
      dct_trn8_8(p2, p3);
      dct_trn8_8(p4, p5);
      dct_trn8_8(p6, p7);

      /* pass 2 */
      dct_trn8_16(p0, p2);
      dct_trn8_16(p1, p3);
      dct_trn8_16(p4, p6);
      dct_trn8_16(p5, p7);

      /* pass 3 */
      dct_trn8_32(p0, p4);
      dct_trn8_32(p1, p5);
      dct_trn8_32(p2, p6);
      dct_trn8_32(p3, p7);

      /* store */
      vst1_u8(out, p0);
      out += out_stride;
      vst1_u8(out, p1);
      out += out_stride;
      vst1_u8(out, p2);
      out += out_stride;
      vst1_u8(out, p3);
      out += out_stride;
      vst1_u8(out, p4);
      out += out_stride;
      vst1_u8(out, p5);
      out += out_stride;
      vst1_u8(out, p6);
      out += out_stride;
      vst1_u8(out, p7);

#undef dct_trn8_8
#undef dct_trn8_16
#undef dct_trn8_32
   }

#undef dct_long_mul
#undef dct_long_mac
#undef dct_widen
#undef dct_wadd
#undef dct_wsub
#undef dct_bfly32o
#undef dct_pass
}

#endif /* RJPEG_NEON */

static uint8_t rjpeg_get_marker(rjpeg_jpeg *j)
{
   uint8_t x;

   if (j->marker != RJPEG_MARKER_NONE)
   {
      x = j->marker;
      j->marker = RJPEG_MARKER_NONE;
      return x;
   }

   x = RJPEG_GET8(j);
   if (x != 0xff)
      return RJPEG_MARKER_NONE;
   while (x == 0xff)
      x = RJPEG_GET8(j);
   return x;
}

/* after a restart interval, rjpeg_jpeg_reset the entropy decoder and
 * the dc prediction
 */
static void rjpeg_jpeg_reset(rjpeg_jpeg *j)
{
   j->code_bits           = 0;
   j->code_buffer         = 0;
   j->nomore              = 0;
   j->img_comp[0].dc_pred = 0;
   j->img_comp[1].dc_pred = 0;
   j->img_comp[2].dc_pred = 0;
   j->img_comp[3].dc_pred = 0;
   j->marker              = RJPEG_MARKER_NONE;
   j->todo                = j->restart_interval ? j->restart_interval : 0x7fffffff;
   j->eob_run             = 0;

   /* no more than 1<<31 MCUs if no restart_interval? that's plenty safe,
    * since we don't even allow 1<<30 pixels */
}

static int rjpeg_parse_entropy_coded_data(rjpeg_jpeg *z)
{
   rjpeg_jpeg_reset(z);

   if (z->scan_n == 1)
   {
      int i, j;
      int n = z->order[0];
      int w = (z->img_comp[n].x+7) >> 3;
      int h = (z->img_comp[n].y+7) >> 3;

      /* non-interleaved data, we just need to process one block at a time,
       * in trivial scanline order
       * number of blocks to do just depends on how many actual "pixels" this
       * component has, independent of interleaved MCU blocking and such */

      if (z->progressive)
      {
         for (j = 0; j < h; ++j)
         {
            for (i = 0; i < w; ++i)
            {
               short *data = z->img_comp[n].coeff + 64 * (i + j * z->img_comp[n].coeff_w);

               if (z->spec_start == 0)
               {
                  if (!rjpeg_jpeg_decode_block_prog_dc(z, data, &z->huff_dc[z->img_comp[n].hd], n))
                     return 0;
               }
               else
               {
                  int ha = z->img_comp[n].ha;
                  if (!rjpeg_jpeg_decode_block_prog_ac(z, data, &z->huff_ac[ha], z->fast_ac[ha]))
                     return 0;
               }

               /* every data block is an MCU, so countdown the restart interval */
               if (--z->todo <= 0)
               {
                  if (z->code_bits < 24)
                     rjpeg_grow_buffer_unsafe(z);

                  if (!RJPEG_RESTART(z->marker))
                     return 1;
                  rjpeg_jpeg_reset(z);
               }
            }
         }
      }
      else
      {
         RJPEG_SIMD_ALIGN(short, data[64]);
         int comp_ha    = z->img_comp[n].ha;
         int comp_hd    = z->img_comp[n].hd;
         int comp_w2    = z->img_comp[n].w2;
         uint8_t *comp_data = z->img_comp[n].data;
         rjpeg_huffman *hdc = z->huff_dc + comp_hd;
         rjpeg_huffman *hac = z->huff_ac + comp_ha;
         int16_t *fac       = z->fast_ac[comp_ha];
         uint8_t *dq        = z->dequant[z->img_comp[n].tq];
         void (*idct_fn)(uint8_t *out, int out_stride, short data[64])
            = z->idct_block_kernel;

         memset(data, 0, 64 * sizeof(data[0]));

         for (j = 0; j < h; ++j)
         {
            for (i = 0; i < w; ++i)
            {
               int k_end = rjpeg_jpeg_decode_block(z, data,
                        hdc, hac, fac, n, dq);
               if (!k_end)
                  return 0;

               idct_fn(comp_data + comp_w2 * j * 8 + i * 8,
                     comp_w2, data);

               rjpeg_block_cleanup(data, k_end);

               /* every data block is an MCU, so countdown the restart interval */
               if (--z->todo <= 0)
               {
                  if (z->code_bits < 24)
                     rjpeg_grow_buffer_unsafe(z);

                  /* if it's NOT a restart, then just bail,
                   * so we get corrupt data rather than no data */
                  if (!RJPEG_RESTART(z->marker))
                     return 1;
                  rjpeg_jpeg_reset(z);
               }
            }
         }
      }
   }
   else
   {
      /* interleaved */
      int i,j,k,x,y;

      if (z->progressive)
      {
         for (j = 0; j < z->img_mcu_y; ++j)
         {
            for (i = 0; i < z->img_mcu_x; ++i)
            {
               /* scan an interleaved MCU... process scan_n components in order */
               for (k = 0; k < z->scan_n; ++k)
               {
                  int n = z->order[k];
                  /* scan out an MCU's worth of this component; that's just determined
                   * by the basic H and V specified for the component */
                  for (y = 0; y < z->img_comp[n].v; ++y)
                  {
                     for (x = 0; x < z->img_comp[n].h; ++x)
                     {
                        int      x2 = (i*z->img_comp[n].h + x);
                        int      y2 = (j*z->img_comp[n].v + y);
                        short dummy[64];
                        short *data = dummy;
                        /* Padding still consumes DC bits and updates the predictor. */
                        if (x2 < z->img_comp[n].coeff_w && y2 < z->img_comp[n].coeff_h)
                           data = z->img_comp[n].coeff + 64 * ((size_t)y2 * z->img_comp[n].coeff_w + x2);
                        else
                           dummy[0] = 0;
                        if (!rjpeg_jpeg_decode_block_prog_dc(z, data, &z->huff_dc[z->img_comp[n].hd], n))
                           return 0;
                     }
                  }
               }

               /* after all interleaved components, that's an interleaved MCU,
                * so now count down the restart interval */
               if (--z->todo <= 0)
               {
                  if (z->code_bits < 24)
                     rjpeg_grow_buffer_unsafe(z);
                  if (!RJPEG_RESTART(z->marker))
                     return 1;
                  rjpeg_jpeg_reset(z);
               }
            }
         }
      }
      else
      {
         RJPEG_SIMD_ALIGN(short, data[64]);
         memset(data, 0, 64 * sizeof(data[0]));

         for (j = 0; j < z->img_mcu_y; ++j)
         {
            for (i = 0; i < z->img_mcu_x; ++i)
            {
               /* scan an interleaved MCU... process scan_n components in order */
               for (k = 0; k < z->scan_n; ++k)
               {
                  int n = z->order[k];
                  int comp_h  = z->img_comp[n].h;
                  int comp_v  = z->img_comp[n].v;
                  int comp_ha = z->img_comp[n].ha;
                  int comp_w2 = z->img_comp[n].w2;
                  uint8_t *comp_data = z->img_comp[n].data;
                  rjpeg_huffman *hdc = z->huff_dc + z->img_comp[n].hd;
                  rjpeg_huffman *hac = z->huff_ac + comp_ha;
                  int16_t *fac       = z->fast_ac[comp_ha];
                  uint8_t *dq        = z->dequant[z->img_comp[n].tq];

                  for (y = 0; y < comp_v; ++y)
                  {
                     for (x = 0; x < comp_h; ++x)
                     {
                        int x2    = (i * comp_h + x) * 8;
                        int y2    = (j * comp_v + y) * 8;
                        int k_end = rjpeg_jpeg_decode_block(z, data,
                                 hdc, hac, fac,
                                 n, dq);
                        if (!k_end)
                           return 0;

                        z->idct_block_kernel(comp_data + comp_w2 * y2 + x2,
                              comp_w2, data);

                        rjpeg_block_cleanup(data, k_end);
                     }
                  }
               }

               /* after all interleaved components, that's an interleaved MCU,
                * so now count down the restart interval */
               if (--z->todo <= 0)
               {
                  if (z->code_bits < 24)
                     rjpeg_grow_buffer_unsafe(z);
                  if (!RJPEG_RESTART(z->marker))
                     return 1;
                  rjpeg_jpeg_reset(z);
               }
            }
         }
      }
   }

   return 1;
}

/* -----------------------------------------------------------------------
 * Fused dequantize + IDCT kernels
 *
 * The progressive path previously called rjpeg_jpeg_dequantize() then
 * idct_block_kernel() — two passes over the same 64-short block.
 * These fused versions fold the multiply-by-quantization-table into
 * the IDCT load, eliminating the intermediate store+load round-trip
 * (128 bytes written then immediately read back).
 *
 * Each variant also adds a DC-only fast path: if all 63 AC coefficients
 * are zero after dequantization, the output is a flat 8x8 fill — no
 * butterfly math needed.  At quality 85, ~40% of blocks hit this.
 * ----------------------------------------------------------------------- */

/* Scalar fused dequant+IDCT with DC-only shortcut */
static void rjpeg_dequant_idct_block(uint8_t *out, int out_stride,
      short data[64], uint8_t *dequant)
{
   int i, val[64], *v = val;
   uint8_t *o = NULL;
   int16_t *d = data;

   /* Dequantize in-place first, then check for DC-only shortcut.
    * We need the dequantized values for the zero check anyway. */
   for (i = 0; i < 64; ++i)
      data[i] = (short)(data[i] * dequant[i]);

   /* DC-only fast path: if all AC coefficients are zero, the entire
    * 8x8 block is a uniform fill.  This avoids the full 2-pass IDCT. */
   {
      int all_zero = 1;
      for (i = 1; i < 64; ++i)
      {
         if (data[i] != 0)
         {
            all_zero = 0;
            break;
         }
      }
      if (all_zero)
      {
         /* DC coefficient goes through the same scale path as the
          * IDCT: column pass does d[0]<<2, row pass adds
          * 65536+(128<<17) then >>17.  Net: clamp(((d[0]+4)>>3)+128). */
         uint8_t fill;
         int dc   = data[0];
         int val8 = ((dc + 4) >> 3) + 128;
         if ((unsigned)val8 > 255)
            fill  = (val8 < 0) ? 0 : 255;
         else
            fill  = (uint8_t)val8;

         for (i = 0; i < 8; ++i, out += out_stride)
            memset(out, fill, 8);
         return;
      }
   }

   /* Full IDCT — identical to rjpeg_idct_block but data is already
    * dequantized so we skip the per-element multiply. */

   /* columns */
   for (i = 0; i < 8; ++i, ++d, ++v)
   {
      if (     d[ 8] == 0
            && d[16] == 0
            && d[24] == 0
            && d[32] == 0
            && d[40] == 0
            && d[48] == 0
            && d[56] == 0)
      {
         int dcterm = d[0] * 4;
         v[0] = v[8] = v[16] = v[24] = v[32] = v[40] = v[48] = v[56] = dcterm;
      }
      else
      {
         RJPEG_IDCT_1D(d[ 0],d[ 8],d[16],d[24],d[32],d[40],d[48],d[56]);
         x0 += 512; x1 += 512; x2 += 512; x3 += 512;
         v[ 0] = (x0+t3) >> 10;
         v[56] = (x0-t3) >> 10;
         v[ 8] = (x1+t2) >> 10;
         v[48] = (x1-t2) >> 10;
         v[16] = (x2+t1) >> 10;
         v[40] = (x2-t1) >> 10;
         v[24] = (x3+t0) >> 10;
         v[32] = (x3-t0) >> 10;
      }
   }

   for (i = 0, v = val, o = out; i < 8; ++i, v += 8, o += out_stride)
   {
      RJPEG_IDCT_1D(v[0],v[1],v[2],v[3],v[4],v[5],v[6],v[7]);
      x0 += 65536 + (128<<17);
      x1 += 65536 + (128<<17);
      x2 += 65536 + (128<<17);
      x3 += 65536 + (128<<17);
      o[0] = rjpeg_clamp((x0+t3) >> 17);
      o[7] = rjpeg_clamp((x0-t3) >> 17);
      o[1] = rjpeg_clamp((x1+t2) >> 17);
      o[6] = rjpeg_clamp((x1-t2) >> 17);
      o[2] = rjpeg_clamp((x2+t1) >> 17);
      o[5] = rjpeg_clamp((x2-t1) >> 17);
      o[3] = rjpeg_clamp((x3+t0) >> 17);
      o[4] = rjpeg_clamp((x3-t0) >> 17);
   }
}

#if defined(__SSE2__)
/* SSE2 fused dequant+IDCT: folds quantization multiply into the row
 * loads, adds DC-only shortcut using _mm_movemask_epi8. */
static void rjpeg_dequant_idct_simd(uint8_t *out, int out_stride,
      short data[64], uint8_t *dequant)
{
   __m128i row0, row1, row2, row3, row4, row5, row6, row7;
   __m128i tmp;
   __m128i zero = _mm_setzero_si128();

   /* Fused load+dequantize: load 8 coefficients and 8 quant values,
    * widen quant from uint8 to int16, multiply in one step.
    * This replaces the separate dequantize pass entirely. */
#define LOAD_DEQUANT_ROW(rowvar, idx) \
   { \
      __m128i coeff = _mm_load_si128((const __m128i*)(data + (idx)*8)); \
      __m128i q8    = _mm_loadl_epi64((const __m128i*)(dequant + (idx)*8)); \
      __m128i q16   = _mm_unpacklo_epi8(q8, zero); \
      rowvar        = _mm_mullo_epi16(coeff, q16); \
   }

   LOAD_DEQUANT_ROW(row0, 0)
   LOAD_DEQUANT_ROW(row1, 1)
   LOAD_DEQUANT_ROW(row2, 2)
   LOAD_DEQUANT_ROW(row3, 3)
   LOAD_DEQUANT_ROW(row4, 4)
   LOAD_DEQUANT_ROW(row5, 5)
   LOAD_DEQUANT_ROW(row6, 6)
   LOAD_DEQUANT_ROW(row7, 7)

#undef LOAD_DEQUANT_ROW

   /* DC-only shortcut: if all AC coefficients are zero after dequant,
    * the 8x8 block is a uniform fill.  Check rows 1-7 plus AC
    * coefficients in row 0 (positions 1-7). */
   {
      __m128i ac_or = _mm_or_si128(row1, row2);
      ac_or = _mm_or_si128(ac_or, row3);
      ac_or = _mm_or_si128(ac_or, row4);
      ac_or = _mm_or_si128(ac_or, row5);
      ac_or = _mm_or_si128(ac_or, row6);
      ac_or = _mm_or_si128(ac_or, row7);
      /* Mask out DC (element 0 of row0) — shift row0 left by 2 bytes
       * so element 0 becomes 0 and elements 1-7 shift into 0-6 */
      ac_or = _mm_or_si128(ac_or, _mm_srli_si128(row0, 2));

      if (_mm_movemask_epi8(_mm_cmpeq_epi16(ac_or, zero)) == 0xFFFF)
      {
         /* All AC == 0: output is flat fill from DC value.
          * DC path: ((dc + 4) >> 3) + 128, clamped to [0,255]. */
         int dc  = (int)(short)_mm_extract_epi16(row0, 0);
         int val = ((dc + 4) >> 3) + 128;
         uint8_t fill;
         if ((unsigned)val > 255)
            fill = (val < 0) ? 0 : 255;
         else
            fill = (uint8_t)val;

         {
            __m128i fillvec = _mm_set1_epi8((char)fill);
            int r;
            for (r = 0; r < 8; ++r, out += out_stride)
               _mm_storel_epi64((__m128i*)out, fillvec);
         }
         return;
      }
   }

   /* Full IDCT — same as rjpeg_idct_simd but rows are already
    * dequantized from the fused load above. */

   #define dct_const(x,y)  _mm_setr_epi16((x),(y),(x),(y),(x),(y),(x),(y))

   #define dct_rot(out0,out1, x,y,c0,c1) \
      __m128i c0##lo   = _mm_unpacklo_epi16((x),(y)); \
      __m128i c0##hi   = _mm_unpackhi_epi16((x),(y)); \
      __m128i out0##_l = _mm_madd_epi16(c0##lo, c0); \
      __m128i out0##_h = _mm_madd_epi16(c0##hi, c0); \
      __m128i out1##_l = _mm_madd_epi16(c0##lo, c1); \
      __m128i out1##_h = _mm_madd_epi16(c0##hi, c1)

   #define dct_widen(out, in) \
      __m128i out##_l = _mm_srai_epi32(_mm_unpacklo_epi16(_mm_setzero_si128(), (in)), 4); \
      __m128i out##_h = _mm_srai_epi32(_mm_unpackhi_epi16(_mm_setzero_si128(), (in)), 4)

   #define dct_wadd(out, a, b) \
      __m128i out##_l = _mm_add_epi32(a##_l, b##_l); \
      __m128i out##_h = _mm_add_epi32(a##_h, b##_h)

   #define dct_wsub(out, a, b) \
      __m128i out##_l = _mm_sub_epi32(a##_l, b##_l); \
      __m128i out##_h = _mm_sub_epi32(a##_h, b##_h)

   #define dct_bfly32o(out0, out1, a,b,bias,s) \
      { \
         __m128i abiased_l = _mm_add_epi32(a##_l, bias); \
         __m128i abiased_h = _mm_add_epi32(a##_h, bias); \
         dct_wadd(sum, abiased, b); \
         dct_wsub(dif, abiased, b); \
         out0 = _mm_packs_epi32(_mm_srai_epi32(sum_l, s), _mm_srai_epi32(sum_h, s)); \
         out1 = _mm_packs_epi32(_mm_srai_epi32(dif_l, s), _mm_srai_epi32(dif_h, s)); \
      }

   #define dct_interleave8(a, b) \
      tmp = a; \
      a = _mm_unpacklo_epi8(a, b); \
      b = _mm_unpackhi_epi8(tmp, b)

   #define dct_interleave16(a, b) \
      tmp = a; \
      a = _mm_unpacklo_epi16(a, b); \
      b = _mm_unpackhi_epi16(tmp, b)

   #define dct_pass(bias,shift) \
      { \
         dct_rot(t2e,t3e, row2,row6, rot0_0,rot0_1); \
         __m128i sum04 = _mm_add_epi16(row0, row4); \
         __m128i dif04 = _mm_sub_epi16(row0, row4); \
         dct_widen(t0e, sum04); \
         dct_widen(t1e, dif04); \
         dct_wadd(x0, t0e, t3e); \
         dct_wsub(x3, t0e, t3e); \
         dct_wadd(x1, t1e, t2e); \
         dct_wsub(x2, t1e, t2e); \
         dct_rot(y0o,y2o, row7,row3, rot2_0,rot2_1); \
         dct_rot(y1o,y3o, row5,row1, rot3_0,rot3_1); \
         __m128i sum17 = _mm_add_epi16(row1, row7); \
         __m128i sum35 = _mm_add_epi16(row3, row5); \
         dct_rot(y4o,y5o, sum17,sum35, rot1_0,rot1_1); \
         dct_wadd(x4, y0o, y4o); \
         dct_wadd(x5, y1o, y5o); \
         dct_wadd(x6, y2o, y5o); \
         dct_wadd(x7, y3o, y4o); \
         dct_bfly32o(row0,row7, x0,x7,bias,shift); \
         dct_bfly32o(row1,row6, x1,x6,bias,shift); \
         dct_bfly32o(row2,row5, x2,x5,bias,shift); \
         dct_bfly32o(row3,row4, x3,x4,bias,shift); \
      }

   {
      __m128i rot0_0 = dct_const(RJPEG_F2F(0.5411961f), RJPEG_F2F(0.5411961f) + RJPEG_F2F(-1.847759065f));
      __m128i rot0_1 = dct_const(RJPEG_F2F(0.5411961f) + RJPEG_F2F( 0.765366865f), RJPEG_F2F(0.5411961f));
      __m128i rot1_0 = dct_const(RJPEG_F2F(1.175875602f) + RJPEG_F2F(-0.899976223f), RJPEG_F2F(1.175875602f));
      __m128i rot1_1 = dct_const(RJPEG_F2F(1.175875602f), RJPEG_F2F(1.175875602f) + RJPEG_F2F(-2.562915447f));
      __m128i rot2_0 = dct_const(RJPEG_F2F(-1.961570560f) + RJPEG_F2F( 0.298631336f), RJPEG_F2F(-1.961570560f));
      __m128i rot2_1 = dct_const(RJPEG_F2F(-1.961570560f), RJPEG_F2F(-1.961570560f) + RJPEG_F2F( 3.072711026f));
      __m128i rot3_0 = dct_const(RJPEG_F2F(-0.390180644f) + RJPEG_F2F( 2.053119869f), RJPEG_F2F(-0.390180644f));
      __m128i rot3_1 = dct_const(RJPEG_F2F(-0.390180644f), RJPEG_F2F(-0.390180644f) + RJPEG_F2F( 1.501321110f));

      __m128i bias_0 = _mm_set1_epi32(512);
      __m128i bias_1 = _mm_set1_epi32(65536 + (128<<17));

      dct_pass(bias_0, 10);

      {
         dct_interleave16(row0, row4);
         dct_interleave16(row1, row5);
         dct_interleave16(row2, row6);
         dct_interleave16(row3, row7);
         dct_interleave16(row0, row2);
         dct_interleave16(row1, row3);
         dct_interleave16(row4, row6);
         dct_interleave16(row5, row7);
         dct_interleave16(row0, row1);
         dct_interleave16(row2, row3);
         dct_interleave16(row4, row5);
         dct_interleave16(row6, row7);
      }

      dct_pass(bias_1, 17);

      {
         __m128i p0 = _mm_packus_epi16(row0, row1);
         __m128i p1 = _mm_packus_epi16(row2, row3);
         __m128i p2 = _mm_packus_epi16(row4, row5);
         __m128i p3 = _mm_packus_epi16(row6, row7);
         dct_interleave8(p0, p2);
         dct_interleave8(p1, p3);
         dct_interleave8(p0, p1);
         dct_interleave8(p2, p3);
         dct_interleave8(p0, p2);
         dct_interleave8(p1, p3);
         _mm_storel_epi64((__m128i *) out, p0); out += out_stride;
         _mm_storel_epi64((__m128i *) out, _mm_shuffle_epi32(p0, 0x4e)); out += out_stride;
         _mm_storel_epi64((__m128i *) out, p2); out += out_stride;
         _mm_storel_epi64((__m128i *) out, _mm_shuffle_epi32(p2, 0x4e)); out += out_stride;
         _mm_storel_epi64((__m128i *) out, p1); out += out_stride;
         _mm_storel_epi64((__m128i *) out, _mm_shuffle_epi32(p1, 0x4e)); out += out_stride;
         _mm_storel_epi64((__m128i *) out, p3); out += out_stride;
         _mm_storel_epi64((__m128i *) out, _mm_shuffle_epi32(p3, 0x4e));
      }
   }

   #undef dct_const
   #undef dct_rot
   #undef dct_widen
   #undef dct_wadd
   #undef dct_wsub
   #undef dct_bfly32o
   #undef dct_interleave8
   #undef dct_interleave16
   #undef dct_pass
}
#endif /* __SSE2__ fused dequant+IDCT */

#ifdef RJPEG_NEON
/* NEON fused dequant+IDCT with DC-only shortcut */
static void rjpeg_dequant_idct_neon(uint8_t *out, int out_stride,
      short data[64], uint8_t *dequant)
{
   /* Fuse dequantize into the NEON IDCT by multiplying during load,
    * then run the standard NEON IDCT butterfly.
    * For brevity, we dequantize in-place first (8 NEON multiply ops),
    * then delegate to the existing rjpeg_idct_simd which loads from
    * the same buffer.  This still saves the store+load round-trip vs
    * the two-function path because the data stays hot in L1. */
   int i;
   for (i = 0; i < 64; i += 8)
   {
      int16x8_t d   = vld1q_s16(data + i);
      uint8x8_t q8  = vld1_u8(dequant + i);
      int16x8_t q16 = vreinterpretq_s16_u16(vmovl_u8(q8));
      vst1q_s16(data + i, vmulq_s16(d, q16));
   }

   /* DC-only check: OR all AC coefficients */
   {
      int16x8_t r1 = vld1q_s16(data + 8);
      int16x8_t r2 = vld1q_s16(data + 16);
      int16x8_t r3 = vld1q_s16(data + 24);
      int16x8_t r4 = vld1q_s16(data + 32);
      int16x8_t r5 = vld1q_s16(data + 40);
      int16x8_t r6 = vld1q_s16(data + 48);
      int16x8_t r7 = vld1q_s16(data + 56);
      int16x8_t ac_or = vorrq_s16(r1, r2);
      ac_or = vorrq_s16(ac_or, r3);
      ac_or = vorrq_s16(ac_or, r4);
      ac_or = vorrq_s16(ac_or, r5);
      ac_or = vorrq_s16(ac_or, r6);
      ac_or = vorrq_s16(ac_or, r7);
      /* Also check AC coefficients in row 0 (indices 1-7) */
      {
         int16x8_t r0 = vld1q_s16(data);
         int16x8_t r0_shifted = vextq_s16(r0, vdupq_n_s16(0), 1);
         ac_or = vorrq_s16(ac_or, r0_shifted);
      }

      /* If all AC zero: uniform fill */
#if defined(__aarch64__)
      if (vmaxvq_u16(vreinterpretq_u16_s16(
            vabsq_s16(ac_or))) == 0)
#else
      /* ARMv7 fallback: OR-reduce to a single lane */
      {
         uint32x4_t w = vreinterpretq_u32_s16(ac_or);
         uint32x2_t h = vorr_u32(vget_low_u32(w), vget_high_u32(w));
         if ((vget_lane_u32(h, 0) | vget_lane_u32(h, 1)) == 0)
#endif
      {
         int dc  = data[0];
         int val = ((dc + 4) >> 3) + 128;
         uint8_t fill;
         if ((unsigned)val > 255)
            fill = (val < 0) ? 0 : 255;
         else
            fill = (uint8_t)val;

         {
            uint8x8_t fv = vdup_n_u8(fill);
            int r;
            for (r = 0; r < 8; ++r, out += out_stride)
               vst1_u8(out, fv);
         }
         return;
      }
#if !defined(__aarch64__)
      }
#endif
   }

   /* Full IDCT on already-dequantized data */
   rjpeg_idct_simd(out, out_stride, data);
}
#endif /* RJPEG_NEON fused dequant+IDCT */

static void rjpeg_jpeg_finish(rjpeg_jpeg *z)
{
   int i,j,n;

   if (!z->progressive)
      return;

   /* Fused dequantize+IDCT: single pass per block instead of
    * the old rjpeg_jpeg_dequantize() + z->idct_block_kernel()
    * two-pass sequence.  Saves one 128-byte store+load round-trip
    * per 8x8 block and adds a DC-only fast path. */
   for (n = 0; n < z->img_n; ++n)
   {
      int w = (z->img_comp[n].x+7) >> 3;
      int h = (z->img_comp[n].y+7) >> 3;
      for (j = 0; j < h; ++j)
      {
         for (i = 0; i < w; ++i)
         {
            short *data = z->img_comp[n].coeff + 64 * (i + j * z->img_comp[n].coeff_w);
            z->dequant_idct_block_kernel(
                  z->img_comp[n].data + z->img_comp[n].w2 * j * 8 + i * 8,
                  z->img_comp[n].w2, data,
                  z->dequant[z->img_comp[n].tq]);
         }
      }
   }
}

static int rjpeg_process_marker(rjpeg_jpeg *z, int m)
{
   int L;
   switch (m)
   {
      case RJPEG_MARKER_NONE: /* no marker found */
         /* Expected marker. Corrupt JPEG? */
         return 0;

      case 0xDD: /* DRI - specify restart interval */

         /* Bad DRI length. Corrupt JPEG? */
         if (rjpeg_get16be(z) != 4)
            return 0;

         z->restart_interval = rjpeg_get16be(z);
         return 1;

      case 0xDB: /* DQT - define quantization table */
         L = rjpeg_get16be(z)-2;
         while (L > 0)
         {
            int q = RJPEG_GET8(z);
            int p = q >> 4;
            int t = q & 15,i;

            /* Bad DQT type. Corrupt JPEG? */
            if (p != 0)
               return 0;

            /* Bad DQT table. Corrupt JPEG? */
            if (t > 3)
               return 0;

            /* Bulk-read 64 quantization values directly from buffer.
             * The old code did a bounds check per byte (64 checks).
             * After verifying 64 bytes remain, we read with no per-byte check. */
            if (z->img_buffer + 64 <= z->img_buffer_end)
            {
               for (i = 0; i < 64; ++i)
                  z->dequant[t][rjpeg_jpeg_dezigzag[i]] = *z->img_buffer++;
            }
            else
            {
               for (i = 0; i < 64; ++i)
                  z->dequant[t][rjpeg_jpeg_dezigzag[i]] = RJPEG_GET8(z);
            }
            z->dequant_defined |= (unsigned char)(1U << t);
            L -= 65;
         }
         return L == 0;

      case 0xC4: /* DHT - define huffman table */
         L = rjpeg_get16be(z)-2;
         while (L > 0)
         {
            int sizes[16],i,n = 0;
            uint8_t *v = NULL;
            int q      = RJPEG_GET8(z);
            int tc     = q >> 4;
            int th     = q & 15;

            /* Bad DHT header. Corrupt JPEG? */
            if (tc > 1 || th > 3)
               return 0;

            /* Bulk-read 16 size bytes: one bounds check instead of 16. */
            if (z->img_buffer + 16 <= z->img_buffer_end)
            {
               for (i = 0; i < 16; ++i)
               {
                  sizes[i] = *z->img_buffer++;
                  n += sizes[i];
               }
            }
            else
            {
               for (i = 0; i < 16; ++i)
               {
                  sizes[i] = RJPEG_GET8(z);
                  n += sizes[i];
               }
            }
            L -= 17;

            /* Bad DHT symbol count. Corrupt JPEG?
             *
             * n is the sum of 16 independent count bytes, so a
             * malformed segment can declare up to 16*255 = 4080
             * symbols.  Both consumers below are sized for the 256 the
             * format allows: rjpeg_build_huffman fills size[] (257
             * bytes, and the last member of rjpeg_huffman) and the
             * value read memcpy()s n bytes into values[256].  Without
             * this bound a crafted DHT overruns both by kilobytes,
             * corrupting the neighbouring Huffman and fast_ac tables.
             * The overrun stays inside the rjpeg_jpeg allocation only
             * because of where those members happen to sit, which is
             * not a property worth relying on. */
            if (n > 256)
               return 0;

            if (tc == 0)
            {
               if (!rjpeg_build_huffman(z->huff_dc+th, sizes))
                  return 0;
               v = z->huff_dc[th].values;
            }
            else
            {
               if (!rjpeg_build_huffman(z->huff_ac+th, sizes))
                  return 0;
               v = z->huff_ac[th].values;
            }
            /* Bulk-read n value bytes */
            if (z->img_buffer + n <= z->img_buffer_end)
            {
               memcpy(v, z->img_buffer, n);
               z->img_buffer += n;
            }
            else
            {
               for (i = 0; i < n; ++i)
                  v[i] = RJPEG_GET8(z);
            }
            if (tc != 0)
            {
               rjpeg_build_fast_ac(z->fast_ac[th], z->huff_ac + th);
               z->huff_ac_defined |= (unsigned char)(1U << th);
            }
            else
               z->huff_dc_defined |= (unsigned char)(1U << th);
            L -= n;
         }
         return L == 0;
   }

   /* check for comment block or APP blocks */
   if ((m >= 0xE0 && m <= 0xEF) || m == 0xFE)
   {
      /* Skip the segment payload, clamped to the end of the buffer. */
      int n = rjpeg_get16be(z)-2;
      /* A segment length below 2 is malformed, and reading the length at
       * end of data yields 0.  The clamp below only bounds the cursor
       * from above, so a negative payload length would walk it backwards
       * and the enclosing marker scan would never terminate. */
      if (n < 0)
         return 0;

      /* Adobe APP14 records the colour transform the encoder applied.
       * Its payload is "Adobe" (5 bytes), version (2), flags0 (2),
       * flags1 (2), transform (1) - 12 bytes, so anything shorter is
       * not one and the signature check is only reached when 12 bytes
       * are both declared and resident.  The peek does not move the
       * cursor; the common skip below still consumes the segment. */
      if (     m == JPEG_MARKER_APP14
            && n >= 12
            && z->img_buffer_end - z->img_buffer >= 12
            && z->img_buffer[0] == 'A'
            && z->img_buffer[1] == 'd'
            && z->img_buffer[2] == 'o'
            && z->img_buffer[3] == 'b'
            && z->img_buffer[4] == 'e')
         z->app14_transform = z->img_buffer[11];
      if (     m == 0xE0
            && n >= 5
            && z->img_buffer_end - z->img_buffer >= 5
            && z->img_buffer[0] == 'J'
            && z->img_buffer[1] == 'F'
            && z->img_buffer[2] == 'I'
            && z->img_buffer[3] == 'F'
            && z->img_buffer[4] == 0)
         z->jfif = 1;
      /* ICC_PROFILE\0, sequence number, count, then the chunk: noted
       * where it lies when all of it is here */
      if (     m == JPEG_MARKER_APP2
            && n > 14
            && z->img_buffer_end - z->img_buffer >= n
            && !memcmp(z->img_buffer, "ICC_PROFILE", 12))
      {
         unsigned seq = z->img_buffer[12], cnt = z->img_buffer[13];
         if (     seq >= 1 && seq <= cnt && cnt <= RJPEG_ICC_CHUNKS
               && (!z->icc_count || z->icc_count == cnt))
         {
            z->icc_count        = cnt;
            z->icc_at[seq - 1]  = z->img_buffer + 14;
            z->icc_len[seq - 1] = (uint16_t)(n - 14);
         }
      }

      if (z->img_buffer + n > z->img_buffer_end)
         z->img_buffer = z->img_buffer_end;
      else
         z->img_buffer += n;
      return 1;
   }
   return 0;
}

/* after we see SOS */
static int rjpeg_process_scan_header(rjpeg_jpeg *z)
{
   int i;
   int aa;
   int Ls    = rjpeg_get16be(z);
   z->scan_n = RJPEG_GET8(z);

   /* Bad SOS component count. Corrupt JPEG? */
   if (z->scan_n < 1 || z->scan_n > 4 || z->scan_n > (int) z->img_n)
      return 0;

   /* Bad SOS length. Corrupt JPEG? */
   if (Ls != 6+2*z->scan_n)
      return 0;

   for (i = 0; i < z->scan_n; ++i)
   {
      int which;
      int id = RJPEG_GET8(z);
      int q  = RJPEG_GET8(z);

      for (which = 0; which < z->img_n; ++which)
         if (z->img_comp[which].id == id)
            break;
      if (which == z->img_n)
         return 0; /* no match */

      /* Bad DC huff. Corrupt JPEG? */
      z->img_comp[which].hd = q >> 4;   if (z->img_comp[which].hd > 3)
         return 0;

      /* Bad AC huff. Corrupt JPEG? */
      z->img_comp[which].ha = q & 15;   if (z->img_comp[which].ha > 3)
         return 0;

      z->order[i] = which;
   }

   z->spec_start = RJPEG_GET8(z);
   z->spec_end   = RJPEG_GET8(z); /* should be 63, but might be 0 */
   aa            = RJPEG_GET8(z);
   z->succ_high  = (aa >> 4);
   z->succ_low   = (aa & 15);

   if (z->progressive)
   {
      /* Bad SOS. Corrupt JPEG? */
      if (  z->spec_start > 63 ||
            z->spec_end > 63   ||
            z->spec_start > z->spec_end ||
            z->succ_high > 13           ||
            z->succ_low > 13)
         return 0;
   }
   else
   {
      /* Bad SOS. Corrupt JPEG? */
      if (z->spec_start != 0)
         return 0;
      if (z->succ_high != 0 || z->succ_low != 0)
         return 0;

      z->spec_end = 63;
   }

   for (i = 0; i < z->scan_n; ++i)
   {
      int which = z->order[i];
      unsigned char tq = (unsigned char)(1U << z->img_comp[which].tq);
      unsigned char hd = (unsigned char)(1U << z->img_comp[which].hd);
      unsigned char ha = (unsigned char)(1U << z->img_comp[which].ha);

      if (!z->progressive)
      {
         if (!(z->dequant_defined & tq) ||
               !(z->huff_dc_defined & hd) ||
               !(z->huff_ac_defined & ha))
            return 0;
      }
      else if (z->spec_start == 0)
      {
         if (z->succ_high == 0 && !(z->huff_dc_defined & hd))
            return 0;
      }
      else if (!(z->huff_ac_defined & ha))
         return 0;
   }

   return 1;
}

static int rjpeg_has_quantization_tables(const rjpeg_jpeg *j)
{
   int i;
   for (i = 0; i < j->img_n; ++i)
      if (!(j->dequant_defined & (1U << j->img_comp[i].tq)))
         return 0;
   return 1;
}

/* The component arena: the spare one when it is big enough, else new
 * memory; zeroed if asked.  Sets comp_arena and comp_arena_size (the
 * memory's real size, so a later image can reuse all of it). */
static uint8_t *rjpeg_arena_take(rjpeg_jpeg *z, size_t size, int zero)
{
   uint8_t *arena = NULL;
   size_t   cap   = size;
   if (z->spare_arena)
   {
      if (z->spare_arena_size >= size)
      {
         arena = (uint8_t*)z->spare_arena;
         cap   = z->spare_arena_size;
         if (zero)
            memset(arena, 0, size);
      }
      else
         free(z->spare_arena);
      z->spare_arena      = NULL;
      z->spare_arena_size = 0;
   }
   if (!arena)
      arena = (uint8_t*)(zero ? calloc(1, size) : malloc(size));
   if (arena)
   {
      z->comp_arena      = arena;
      z->comp_arena_size = cap;
   }
   return arena;
}

static int rjpeg_process_frame_header(rjpeg_jpeg *z, int scan)
{
   rjpeg_jpeg *s = z;
   int Lf,p,i,q, h_max=1,v_max=1,c;
   Lf = rjpeg_get16be(s);

   /* JPEG */

   /* Bad SOF len. Corrupt JPEG? */
   if (Lf < 11)
      return 0;

   p  = RJPEG_GET8(s);

   /* JPEG baseline */

   /* Only 8-bit. JPEG format not supported? */
   if (p != 8)
      return 0;

   s->img_y = rjpeg_get16be(s);

   /* Legal, but we don't handle it--but neither does IJG */

   /* No header height, JPEG format not supported? */
   if (s->img_y == 0)
      return 0;

   s->img_x = rjpeg_get16be(s);

   /* No header width. Corrupt JPEG? */
   if (s->img_x == 0)
      return 0;

   /* On 32-bit hosts the (size_t) casts on the malloc sites below
    * are not enough by themselves: the per-component arena and
    * iter_output buffers can still demand multi-hundred-MB
    * allocations that fragment or fail the address space, even
    * with overflow-safe arithmetic.  Cap dimensions on 32-bit
    * (matching the cap rbmp.c, rtga.c and rwebp.c apply) to
    * preserve the previous host-resource ceiling there.
    *
    * On 64-bit hosts the SIZE_MAX/4 guard further down in this
    * function plus the (size_t) casts make the allocations safe
    * regardless of dimensions, and a desktop user loading a
    * large legitimate JPEG (cf. IrfanView, image-pipeline tools)
    * is a real use case.  Do not cap there. */
#if SIZE_MAX <= 0xFFFFFFFFu
   if (s->img_x > 0x4000u || s->img_y > 0x4000u)
      return 0;
#endif

   c = RJPEG_GET8(s);

   /* JFIF requires 1 (grayscale) or 3 (YCbCr).  Adobe additionally
    * emits 4-component frames: CMYK, or YCCK when APP14 says
    * transform 2.  Both are decoded to BGRA/RGBA in
    * rjpeg_output_rows(); everything downstream of here is already
    * written against img_n rather than a hardcoded 3. */

   /* Bad component count. Corrupt JPEG? */
   if (c != 3 && c != 1 && c != 4)
      return 0;

   s->img_n = c;

   for (i = 0; i < c; ++i)
   {
      z->img_comp[i].data = NULL;
      z->img_comp[i].linebuf = NULL;
   }

   /* Bad SOF length. Corrupt JPEG? */
   if (Lf != 8+3*s->img_n)
      return 0;

   for (i = 0; i < s->img_n; ++i)
   {
      int k;
      /* Any id will do - the scans name components by it - but two
       * components cannot share one.  JFIF numbers them from 1, some
       * jpegtran builds from 0, Adobe's CMYK and RGB files use 'C',
       * 'M', 'Y', 'K' and 'R', 'G', 'B'; libjpeg takes all of these,
       * and requiring 1.. or 0.. refused every Adobe CMYK file the
       * 4-component path below exists for. */
      z->img_comp[i].id = RJPEG_GET8(s);
      for (k = 0; k < i; ++k)
         if (z->img_comp[k].id == z->img_comp[i].id)
            return 0;

      q                = RJPEG_GET8(s);
      z->img_comp[i].h = (q >> 4);

      /* Bad H. Corrupt JPEG? */
      if (!z->img_comp[i].h || z->img_comp[i].h > 4)
         return 0;

      z->img_comp[i].v = q & 15;

      /* Bad V. Corrupt JPEG? */
      if (!z->img_comp[i].v || z->img_comp[i].v > 4)
         return 0;

      z->img_comp[i].tq = RJPEG_GET8(s);

      /* Bad TQ. Corrupt JPEG? */
      if (z->img_comp[i].tq > 3)
         return 0;
   }

   if (scan != RJPEG_SCAN_LOAD)
      return 1;

   /* Image too large to decode?
    * Guard against allocations that would overflow size_t.
    * The output buffer is img_x * img_y * 4 bytes (BGRA), so we check
    * that img_x * img_n * img_y fits in size_t with room for the ×4. */
   {
      size_t max_pixels = (size_t)-1 / 4; /* SIZE_MAX / 4, portable */
      if (max_pixels / s->img_x / s->img_n < s->img_y)
         return 0;
   }

   /* One component: its scans are non-interleaved whatever it says,
    * one block an MCU in the component's own raster of blocks, and
    * there is nothing for its sampling to be relative to - a 2x2
    * grayscale plane is the same plane as a 1x1 one, block for block.
    * Read it as 1x1 (as libjpeg does), so it takes the 1x1 grayscale
    * paths: the row driver and the row-at-a-time emitter instead of a
    * whole plane, and no MCU padding to twice its blocks. */
   if (s->img_n == 1)
      z->img_comp[0].h = z->img_comp[0].v = 1;

   for (i = 0; i < s->img_n; ++i)
   {
      if (z->img_comp[i].h > h_max)
         h_max = z->img_comp[i].h;
      if (z->img_comp[i].v > v_max)
         v_max = z->img_comp[i].v;
   }

   /* compute interleaved MCU info */
   z->img_h_max = h_max;
   z->img_v_max = v_max;
   z->img_mcu_w = h_max * 8;
   z->img_mcu_h = v_max * 8;
   z->img_mcu_x = (s->img_x + z->img_mcu_w-1) / z->img_mcu_w;
   z->img_mcu_y = (s->img_y + z->img_mcu_h-1) / z->img_mcu_h;

   if (z->progressive)
   {
      /* ----------------------------------------------------------------
       * Arena allocation for progressive component buffers
       *
       * Instead of N separate malloc calls (raw_data + raw_coeff per
       * component), we compute the total size, allocate once, and
       * partition the arena into aligned sub-regions.  This reduces
       * syscall overhead and guarantees spatial locality.
       * ---------------------------------------------------------------- */
      size_t arena_size = 0;
      size_t offsets_data[4], offsets_coeff[4], offsets_linebuf[4];
      uint8_t *arena;
      unsigned longest = s->img_x > s->img_y ? s->img_x : s->img_y;
      int side = 8;
      if (z->plane_ring && z->thumbnail_cap)
         while (side > 1 && longest / (16 / side) >= z->thumbnail_cap)
            side /= 2;
      z->block_side = side;
      /* At half size only 48 discarded frequencies need a refinement
       * bit. Smaller squares still need four 16-bit mask words. */
      z->coeff_stride = side == 8 ? 64 : side * side + (side == 4 ? 3 : 4);

      for (i = 0; i < s->img_n; ++i)
      {
         z->img_comp[i].x        = (s->img_x * z->img_comp[i].h + h_max-1) / h_max;
         z->img_comp[i].y        = (s->img_y * z->img_comp[i].v + v_max-1) / v_max;
         /* Keep the sample planes MCU-aligned. Only visible blocks
          * participate in AC scans and the final inverse transform. */
         z->img_comp[i].coeff_w  = (z->img_comp[i].x + 7) >> 3;
         z->img_comp[i].coeff_h  = (z->img_comp[i].y + 7) >> 3;
         z->img_comp[i].w2       = z->img_mcu_x * z->img_comp[i].h * side;
         z->img_comp[i].h2       = z->img_mcu_y * z->img_comp[i].v * side;
         z->img_comp[i].ring_h2  = z->img_comp[i].h2;
         /* The scans only ever fill coefficients; the planes are
          * written by the finish phase, which on the iterative path
          * inverse-transforms and emits one MCU row at a time - so, as
          * for baseline, three MCU-row spans of plane are all that is
          * ever live.  The monolithic path (plane_ring 0) finishes
          * whole planes and keeps them whole. */
         if (z->plane_ring)
         {
            int span = z->img_comp[i].v * side * 3;
            if (span < z->img_comp[i].ring_h2)
               z->img_comp[i].ring_h2 = span;
         }

         /* raw_data: w2*ring_h2 bytes + 15 for alignment */
         offsets_data[i] = arena_size;
         arena_size += (size_t)z->img_comp[i].w2 * z->img_comp[i].ring_h2 + 15;
         arena_size = (arena_size + 15) & ~(size_t)15;

         /* raw_coeff: coeff_w * coeff_h * coeff_stride shorts + 15 for alignment */
         offsets_coeff[i] = arena_size;
         arena_size += (size_t)z->img_comp[i].coeff_w
                     * z->img_comp[i].coeff_h * z->coeff_stride * sizeof(short) + 15;
         arena_size = (arena_size + 15) & ~(size_t)15;

         /* linebuf: img_x + 3 bytes (resample scratch, used later) */
         offsets_linebuf[i] = arena_size;
         arena_size += ((size_t)s->img_x * side + 7) / 8 + 3;
         arena_size = (arena_size + 15) & ~(size_t)15;
      }

      /* A scan may never reach a coefficient. */
      arena = rjpeg_arena_take(z, arena_size, 1);
      if (!arena)
         return 0;

      for (i = 0; i < s->img_n; ++i)
      {
         z->img_comp[i].raw_data  = arena + offsets_data[i];
         z->img_comp[i].data      = (uint8_t*)(((size_t)(arena + offsets_data[i]) + 15) & ~(size_t)15);
         z->img_comp[i].linebuf   = arena + offsets_linebuf[i];
         z->img_comp[i].raw_coeff = arena + offsets_coeff[i];
         z->img_comp[i].coeff     = (short*)(((size_t)(arena + offsets_coeff[i]) + 15) & ~(size_t)15);
      }
   }
   else
   {
      /* ----------------------------------------------------------------
       * Arena allocation for baseline component buffers
       * Only raw_data needed (no coefficient storage).
       * ---------------------------------------------------------------- */
      size_t arena_size = 0;
      size_t offsets_data[4], offsets_linebuf[4];
      uint8_t *arena;

      for (i = 0; i < s->img_n; ++i)
      {
         z->img_comp[i].x        = (s->img_x * z->img_comp[i].h + h_max-1) / h_max;
         z->img_comp[i].y        = (s->img_y * z->img_comp[i].v + v_max-1) / v_max;
         z->img_comp[i].w2       = z->img_mcu_x * z->img_comp[i].h * 8;
         z->img_comp[i].h2       = z->img_mcu_y * z->img_comp[i].v * 8;

         /* Fused iterative decode: only three MCU-row spans of a
          * plane are ever live (the span being written, the span
          * pending resample, and the previous span's last row for
          * the vertical resampler's continuity), so the plane can be
          * a recycling window of that many rows.  See
          * rjpeg_plane_ring_undo() for the cases that revert this. */
         z->img_comp[i].ring_h2  = z->img_comp[i].h2;
         if (z->plane_ring)
         {
            int span = z->img_comp[i].v * 8 * 3;
            if (span < z->img_comp[i].ring_h2)
               z->img_comp[i].ring_h2 = span;
         }

         offsets_data[i] = arena_size;
         arena_size += (size_t)z->img_comp[i].w2 * z->img_comp[i].ring_h2 + 15;
         arena_size = (arena_size + 15) & ~(size_t)15;

         /* linebuf: img_x + 3 bytes (resample scratch, used later) */
         offsets_linebuf[i] = arena_size;
         arena_size += (size_t)s->img_x + 3;
         arena_size = (arena_size + 15) & ~(size_t)15;
      }

      /* Whole planes can outlive a stream that never scans them; a
       * ring is only used when one scan covers every component. */
      arena = rjpeg_arena_take(z, arena_size, !z->plane_ring);
      if (!arena)
         return 0;

      for (i = 0; i < s->img_n; ++i)
      {
         z->img_comp[i].raw_data  = arena + offsets_data[i];
         z->img_comp[i].data      = (uint8_t*)(((size_t)(arena + offsets_data[i]) + 15) & ~(size_t)15);
         z->img_comp[i].linebuf   = arena + offsets_linebuf[i];
         z->img_comp[i].coeff     = 0;
         z->img_comp[i].raw_coeff = 0;
      }
   }

   return 1;
}

static int rjpeg_decode_jpeg_header(rjpeg_jpeg *z, int scan)
{
   int m;
   z->marker = RJPEG_MARKER_NONE; /* initialize cached marker to empty */
   m         = rjpeg_get_marker(z);

   /* No SOI. Corrupt JPEG? */
   if (m != JPEG_MARKER_SOI)
      return 0;

   if (scan == RJPEG_SCAN_TYPE)
      return 1;

   m = rjpeg_get_marker(z);
   /* Consume tables/misc segments until a start-of-frame marker:
    * SOF0 (baseline), SOF1 (extended sequential) or SOF2 (progressive). */
   while (m != 0xc0 && m != 0xc1 && m != 0xc2)
   {
      if (!rjpeg_process_marker(z,m))
         return 0;
      m = rjpeg_get_marker(z);
      while (m == RJPEG_MARKER_NONE)
      {
         /* some files have extra padding after their blocks, so ok, we'll scan */

         /* No SOF. Corrupt JPEG? */
         if (RJPEG_AT_EOF(z))
            return 0;

         m = rjpeg_get_marker(z);
      }
   }
   z->progressive = m == 0xc2;
   if (!rjpeg_process_frame_header(z, scan))
      return 0;
   return 1;
}

/* decode image to YCbCr format */
static int rjpeg_decode_jpeg_image(rjpeg_jpeg *j)
{
   int m;
   for (m = 0; m < 4; m++)
   {
      j->img_comp[m].raw_data = NULL;
      j->img_comp[m].raw_coeff = NULL;
   }
   j->restart_interval = 0;
   if (!rjpeg_decode_jpeg_header(j, RJPEG_SCAN_LOAD))
      return 0;
   m = rjpeg_get_marker(j);

   while (m != JPEG_MARKER_EOI)
   {
      if (m == JPEG_MARKER_SOS)
      {
         if (!rjpeg_process_scan_header(j))
            return 0;
         if (!rjpeg_parse_entropy_coded_data(j))
            return 0;

         if (j->marker == RJPEG_MARKER_NONE )
         {
            /* handle 0s at the end of image data from IP Kamera 9060 */
            uint8_t *p   = j->img_buffer;
            uint8_t *end = j->img_buffer_end;
            while (p < end)
            {
               uint8_t x = *p++;
               if (x == 0xFF && p < end)
               {
                  j->marker = *p++;
                  break;
               }
               else if (x != 0) /* Junk before marker. Corrupt JPEG? */
               {
                  j->img_buffer = p;
                  return 0;
               }
            }
            j->img_buffer = p;

            /* if we reach eof without hitting a marker,
             * rjpeg_get_marker() below will fail and we'll eventually return 0 */
         }
      }
      else
      {
         if (!rjpeg_process_marker(j, m))
            return 0;
      }
      m = rjpeg_get_marker(j);
   }

   if (j->progressive)
   {
      if (!rjpeg_has_quantization_tables(j))
         return 0;
      rjpeg_jpeg_finish(j);
   }
   return 1;
}

/* static jfif-centered resampling (across block boundaries) */

static uint8_t *rjpeg_resample_row_1(uint8_t *out, uint8_t *in_near,
      uint8_t *in_far, int w, int hs)
{
   (void)out;
   (void)in_far;
   (void)w;
   (void)hs;
   return in_near;
}

static uint8_t* rjpeg_resample_row_v_2(uint8_t *out, uint8_t *in_near,
      uint8_t *in_far, int w, int hs)
{
   /* need to generate two samples vertically for every one in input */
   int i = 0;
   (void)hs;

#if defined(__SSE2__)
   for (; i + 15 < w; i += 16)
   {
      __m128i zero    = _mm_setzero_si128();
      __m128i near_b  = _mm_loadu_si128((const __m128i*)(in_near + i));
      __m128i far_b   = _mm_loadu_si128((const __m128i*)(in_far  + i));
      __m128i near_lo, far_lo, sum_lo;
      __m128i near_hi, far_hi, sum_hi;

      /* Process low 8 bytes: (3*near + far + 2) >> 2 */
      near_lo = _mm_unpacklo_epi8(near_b, zero);
      far_lo  = _mm_unpacklo_epi8(far_b, zero);
      sum_lo  = _mm_add_epi16(_mm_add_epi16(near_lo, _mm_slli_epi16(near_lo, 1)), far_lo);
      sum_lo  = _mm_srli_epi16(_mm_add_epi16(sum_lo, _mm_set1_epi16(2)), 2);

      /* Process high 8 bytes */
      near_hi = _mm_unpackhi_epi8(near_b, zero);
      far_hi  = _mm_unpackhi_epi8(far_b, zero);
      sum_hi  = _mm_add_epi16(_mm_add_epi16(near_hi, _mm_slli_epi16(near_hi, 1)), far_hi);
      sum_hi  = _mm_srli_epi16(_mm_add_epi16(sum_hi, _mm_set1_epi16(2)), 2);

      _mm_storeu_si128((__m128i*)(out + i), _mm_packus_epi16(sum_lo, sum_hi));
   }
#elif defined(RJPEG_NEON)
   for (; i + 7 < w; i += 8)
   {
      uint8x8_t near_b = vld1_u8(in_near + i);
      uint8x8_t far_b  = vld1_u8(in_far  + i);
      uint16x8_t near_w = vmovl_u8(near_b);
      uint16x8_t far_w  = vmovl_u8(far_b);
      /* 3*near + far + 2, then >> 2 */
      uint16x8_t sum = vaddq_u16(vaddq_u16(near_w, vshlq_n_u16(near_w, 1)), far_w);
      sum = vshrq_n_u16(vaddq_u16(sum, vdupq_n_u16(2)), 2);
      vst1_u8(out + i, vmovn_u16(sum));
   }
#endif

   for (; i < w; ++i)
      out[i] = RJPEG_DIV4(3*in_near[i] + in_far[i] + 2);
   return out;
}

static uint8_t*  rjpeg_resample_row_h_2(uint8_t *out, uint8_t *in_near,
      uint8_t *in_far, int w, int hs)
{
   /* need to generate two samples horizontally for every one in input */
   int i;
   uint8_t *input = in_near;

   if (w == 1)
   {
      /* if only one sample, can't do any interpolation */
      out[0] = out[1] = input[0];
      return out;
   }

   out[0] = input[0];
   out[1] = RJPEG_DIV4(input[0]*3 + input[1] + 2);

   i = 1;

#if defined(__SSE2__)
   /* Process 8 input pixels at a time -> 16 output pixels.
    * For each input pixel i:
    *   out[i*2+0] = (3*input[i] + input[i-1] + 2) >> 2
    *   out[i*2+1] = (3*input[i] + input[i+1] + 2) >> 2
    */
   for (; i + 8 < w - 1; i += 8)
   {
      __m128i zero, bias, cur, prev, next;
      __m128i cur_w, prev_w, next_w;
      __m128i base, even, odd, lo, hi, result;

      zero = _mm_setzero_si128();
      bias = _mm_set1_epi16(2);

      cur  = _mm_loadl_epi64((const __m128i*)(input + i));
      prev = _mm_loadl_epi64((const __m128i*)(input + i - 1));
      next = _mm_loadl_epi64((const __m128i*)(input + i + 1));

      cur_w  = _mm_unpacklo_epi8(cur, zero);
      prev_w = _mm_unpacklo_epi8(prev, zero);
      next_w = _mm_unpacklo_epi8(next, zero);

      /* 3*cur + 2 */
      base = _mm_add_epi16(_mm_add_epi16(cur_w, _mm_slli_epi16(cur_w, 1)), bias);
      even = _mm_srli_epi16(_mm_add_epi16(base, prev_w), 2);
      odd  = _mm_srli_epi16(_mm_add_epi16(base, next_w), 2);

      /* Interleave even/odd into output */
      lo = _mm_unpacklo_epi16(even, odd);
      hi = _mm_unpackhi_epi16(even, odd);
      /* Pack back to bytes */
      result = _mm_packus_epi16(lo, hi);
      _mm_storeu_si128((__m128i*)(out + i * 2), result);
   }
#elif defined(RJPEG_NEON)
   for (; i + 8 < w - 1; i += 8)
   {
      uint8x8_t cur  = vld1_u8(input + i);
      uint8x8_t prev = vld1_u8(input + i - 1);
      uint8x8_t next = vld1_u8(input + i + 1);

      uint16x8_t cur_w  = vmovl_u8(cur);
      uint16x8_t prev_w = vmovl_u8(prev);
      uint16x8_t next_w = vmovl_u8(next);

      /* 3*cur + 2 */
      uint16x8_t base = vaddq_u16(vaddq_u16(cur_w, vshlq_n_u16(cur_w, 1)),
                                  vdupq_n_u16(2));
      uint16x8_t even = vshrq_n_u16(vaddq_u16(base, prev_w), 2);
      uint16x8_t odd  = vshrq_n_u16(vaddq_u16(base, next_w), 2);

      /* Interleave even/odd */
      uint8x8x2_t o;
      o.val[0] = vmovn_u16(even);
      o.val[1] = vmovn_u16(odd);
      vst2_u8(out + i * 2, o);
   }
#endif

   for (; i < w-1; ++i)
   {
      int n      = 3 * input[i] + 2;
      out[i*2+0] = RJPEG_DIV4(n+input[i-1]);
      out[i*2+1] = RJPEG_DIV4(n+input[i+1]);
   }
   out[i*2+0]    = RJPEG_DIV4(input[w-1]*3 + input[w-2] + 2);
   out[i*2+1]    = input[w-1];

   (void)in_far;
   (void)hs;

   return out;
}

static uint8_t *rjpeg_resample_row_hv_2(uint8_t *out, uint8_t *in_near,
      uint8_t *in_far, int w, int hs)
{
   /* need to generate 2x2 samples for every one in input */
   int i,t0,t1;
   if (w == 1)
   {
      out[0] = out[1] = RJPEG_DIV4(3*in_near[0] + in_far[0] + 2);
      return out;
   }

   t1     = 3*in_near[0] + in_far[0];
   out[0] = RJPEG_DIV4(t1+2);

   for (i = 1; i < w; ++i)
   {
      t0         = t1;
      t1         = 3*in_near[i]+in_far[i];
      out[i*2-1] = RJPEG_DIV16(3*t0 + t1 + 8);
      out[i*2  ] = RJPEG_DIV16(3*t1 + t0 + 8);
   }
   out[w*2-1] = RJPEG_DIV4(t1+2);

   (void)hs;

   return out;
}

#if defined(__SSE2__) || defined(RJPEG_NEON)
static uint8_t *rjpeg_resample_row_hv_2_simd(uint8_t *out, uint8_t *in_near,
      uint8_t *in_far, int w, int hs)
{
   /* need to generate 2x2 samples for every one in input */
   int i = 0,t0,t1;

   if (w == 1)
   {
      out[0] = out[1] = RJPEG_DIV4(3*in_near[0] + in_far[0] + 2);
      return out;
   }

   t1 = 3*in_near[0] + in_far[0];
   /* process groups of 8 pixels for as long as we can.
    * note we can't handle the last pixel in a row in this loop
    * because we need to handle the filter boundary conditions.
    */
   for (; i < ((w-1) & ~7); i += 8)
   {
#if defined(__SSE2__)
      /* load and perform the vertical filtering pass
       * this uses 3*x + y = 4*x + (y - x) */
      __m128i zero, farb, nearb, farw, nearw, diff, nears, curr;
      __m128i prv0, nxt0, prev, next;
      __m128i bias, curs, prvd, nxtd, curb, even, odd;
      __m128i int0, int1, de0, de1, outv;

      zero  = _mm_setzero_si128();
      farb  = _mm_loadl_epi64((__m128i *) (in_far + i));
      nearb = _mm_loadl_epi64((__m128i *) (in_near + i));
      farw  = _mm_unpacklo_epi8(farb, zero);
      nearw = _mm_unpacklo_epi8(nearb, zero);
      diff  = _mm_sub_epi16(farw, nearw);
      nears = _mm_slli_epi16(nearw, 2);
      curr  = _mm_add_epi16(nears, diff); /* current row */

      /* horizontal filter works the same based on shifted vers of current
       * row. "prev" is current row shifted right by 1 pixel; we need to
       * insert the previous pixel value (from t1).
       * "next" is current row shifted left by 1 pixel, with first pixel
       * of next block of 8 pixels added in.
       */
      prv0 = _mm_slli_si128(curr, 2);
      nxt0 = _mm_srli_si128(curr, 2);
      prev = _mm_insert_epi16(prv0, t1, 0);
      next = _mm_insert_epi16(nxt0, 3*in_near[i+8] + in_far[i+8], 7);

      /* horizontal filter, polyphase implementation since it's convenient:
       * even pixels = 3*cur + prev = cur*4 + (prev - cur)
       * odd  pixels = 3*cur + next = cur*4 + (next - cur)
       * note the shared term. */
      bias = _mm_set1_epi16(8);
      curs = _mm_slli_epi16(curr, 2);
      prvd = _mm_sub_epi16(prev, curr);
      nxtd = _mm_sub_epi16(next, curr);
      curb = _mm_add_epi16(curs, bias);
      even = _mm_add_epi16(prvd, curb);
      odd  = _mm_add_epi16(nxtd, curb);

      /* interleave even and odd pixels, then undo scaling. */
      int0 = _mm_unpacklo_epi16(even, odd);
      int1 = _mm_unpackhi_epi16(even, odd);
      de0  = _mm_srli_epi16(int0, 4);
      de1  = _mm_srli_epi16(int1, 4);

      /* pack and write output */
      outv = _mm_packus_epi16(de0, de1);
      _mm_storeu_si128((__m128i *) (out + i*2), outv);
#elif defined(RJPEG_NEON)
      /* load and perform the vertical filtering pass
       * this uses 3*x + y = 4*x + (y - x) */
      uint8x8_t farb  = vld1_u8(in_far + i);
      uint8x8_t nearb = vld1_u8(in_near + i);
      int16x8_t diff  = vreinterpretq_s16_u16(vsubl_u8(farb, nearb));
      int16x8_t nears = vreinterpretq_s16_u16(vshll_n_u8(nearb, 2));
      int16x8_t curr  = vaddq_s16(nears, diff); /* current row */

      /* horizontal filter works the same based on shifted vers of current
       * row. "prev" is current row shifted right by 1 pixel; we need to
       * insert the previous pixel value (from t1).
       * "next" is current row shifted left by 1 pixel, with first pixel
       * of next block of 8 pixels added in. */
      int16x8_t prv0 = vextq_s16(curr, curr, 7);
      int16x8_t nxt0 = vextq_s16(curr, curr, 1);
      int16x8_t prev = vsetq_lane_s16(t1, prv0, 0);
      int16x8_t next = vsetq_lane_s16(3*in_near[i+8] + in_far[i+8], nxt0, 7);

      /* horizontal filter, polyphase implementation since it's convenient:
       * even pixels = 3*cur + prev = cur*4 + (prev - cur)
       * odd  pixels = 3*cur + next = cur*4 + (next - cur)
       * note the shared term.
       */
      int16x8_t curs = vshlq_n_s16(curr, 2);
      int16x8_t prvd = vsubq_s16(prev, curr);
      int16x8_t nxtd = vsubq_s16(next, curr);
      int16x8_t even = vaddq_s16(curs, prvd);
      int16x8_t odd  = vaddq_s16(curs, nxtd);

      /* undo scaling and round, then store with even/odd phases interleaved */
      uint8x8x2_t o;
      o.val[0] = vqrshrun_n_s16(even, 4);
      o.val[1] = vqrshrun_n_s16(odd,  4);
      vst2_u8(out + i*2, o);
#endif

      /* "previous" value for next iteration */
      t1 = 3*in_near[i+7] + in_far[i+7];
   }

   t0       = t1;
   t1       = 3*in_near[i] + in_far[i];
   out[i*2] = RJPEG_DIV16(3*t1 + t0 + 8);

   for (++i; i < w; ++i)
   {
      t0         = t1;
      t1         = 3*in_near[i]+in_far[i];
      out[i*2-1] = RJPEG_DIV16(3*t0 + t1 + 8);
      out[i*2  ] = RJPEG_DIV16(3*t1 + t0 + 8);
   }
   out[w*2-1]    = RJPEG_DIV4(t1+2);

   (void)hs;

   return out;
}
#endif

static uint8_t *rjpeg_resample_row_generic(uint8_t *out,
      uint8_t *in_near, uint8_t *in_far, int w, int hs)
{
   /* resample with nearest-neighbor */
   int i,j;
   (void)in_far;

   for (i = 0; i < w; ++i)
      for (j = 0; j < hs; ++j)
         out[i*hs+j] = in_near[i];
   return out;
}

/* this is a reduced-precision calculation of YCbCr-to-RGB introduced
 * to make sure the code produces the same results in both SIMD and scalar */
#ifndef FLOAT2FIXED
#define FLOAT2FIXED(x)  (((int) ((x) * 4096.0f + 0.5f)) << 8)
#endif

/* Scalar YCbCr -> RGBA8888 (BGRA byte order) or RGBA (RGBA byte order).
 *
 * Byte order is selected by supports_rgba:
 *   false -> out[0..3] = B,G,R,0xff  (reads as ARGB32 on LE; default)
 *   true  -> out[0..3] = R,G,B,0xff  (reads as ABGR32 on LE; needed by
 *                                     GLES drivers without BGRA8888)
 *
 * The branch is hoisted out of the loop: two tight loops rather than
 * per-pixel branching. Matches rpng's pattern. */
static void rjpeg_YCbCr_to_RGB_row(uint8_t *out, const uint8_t *y,
      const uint8_t *pcb, const uint8_t *pcr, int count, int step,
      bool supports_rgba)
{
   int i;
   if (supports_rgba)
   {
      for (i = 0; i < count; ++i)
      {
         int y_fixed = (y[i] << 20) + (1<<19); /* rounding */
         int cr = pcr[i] - 128;
         int cb = pcb[i] - 128;
         int r = y_fixed +  cr* FLOAT2FIXED(1.40200f);
         int g = y_fixed + (cr*-FLOAT2FIXED(0.71414f)) + ((cb*-FLOAT2FIXED(0.34414f)) & 0xffff0000);
         int b = y_fixed                               +   cb* FLOAT2FIXED(1.77200f);
         r >>= 20;
         g >>= 20;
         b >>= 20;
         if ((unsigned) r > 255)
            r = (r < 0) ? 0 : 255;
         if ((unsigned) g > 255)
            g = (g < 0) ? 0 : 255;
         if ((unsigned) b > 255)
            b = (b < 0) ? 0 : 255;
         out[0] = (uint8_t)r;
         out[1] = (uint8_t)g;
         out[2] = (uint8_t)b;
         out[3] = 255;
         out += step;
      }
   }
   else
   {
      for (i = 0; i < count; ++i)
      {
         int y_fixed = (y[i] << 20) + (1<<19); /* rounding */
         int cr = pcr[i] - 128;
         int cb = pcb[i] - 128;
         int r = y_fixed +  cr* FLOAT2FIXED(1.40200f);
         int g = y_fixed + (cr*-FLOAT2FIXED(0.71414f)) + ((cb*-FLOAT2FIXED(0.34414f)) & 0xffff0000);
         int b = y_fixed                               +   cb* FLOAT2FIXED(1.77200f);
         r >>= 20;
         g >>= 20;
         b >>= 20;
         if ((unsigned) r > 255)
            r = (r < 0) ? 0 : 255;
         if ((unsigned) g > 255)
            g = (g < 0) ? 0 : 255;
         if ((unsigned) b > 255)
            b = (b < 0) ? 0 : 255;
         /* BGRA byte order -- reads as ARGB32 on LE. */
         out[0] = (uint8_t)b;
         out[1] = (uint8_t)g;
         out[2] = (uint8_t)r;
         out[3] = 255;
         out += step;
      }
   }
}

#if defined(__SSE2__) || defined(RJPEG_NEON)
static void rjpeg_YCbCr_to_RGB_simd(uint8_t *out, const uint8_t *y,
      const uint8_t *pcb, const uint8_t *pcr, int count, int step,
      bool supports_rgba)
{
   int i = 0;

#if defined(__SSE2__)
   /* step == 3 is pretty ugly on the final interleave, and i'm not convinced
    * it's useful in practice (you wouldn't use it for textures, for example).
    * so just accelerate step == 4 case.
    */
   if (step == 4)
   {
      /* this is a fairly straightforward implementation and not super-optimized. */
      __m128i signflip  = _mm_set1_epi8(-0x80);
      __m128i cr_const0 = _mm_set1_epi16(   (short) ( 1.40200f*4096.0f+0.5f));
      __m128i cr_const1 = _mm_set1_epi16( - (short) ( 0.71414f*4096.0f+0.5f));
      __m128i cb_const0 = _mm_set1_epi16( - (short) ( 0.34414f*4096.0f+0.5f));
      __m128i cb_const1 = _mm_set1_epi16(   (short) ( 1.77200f*4096.0f+0.5f));
      __m128i y_bias    = _mm_set1_epi8((char) (unsigned char) 128);
      __m128i xw        = _mm_set1_epi16(255); /* alpha channel */

      for (; i+7 < count; i += 8)
      {
         /* load */
         __m128i y_bytes = _mm_loadl_epi64((__m128i *) (y+i));
         __m128i cr_bytes = _mm_loadl_epi64((__m128i *) (pcr+i));
         __m128i cb_bytes = _mm_loadl_epi64((__m128i *) (pcb+i));
         __m128i cr_biased = _mm_xor_si128(cr_bytes, signflip); /* -128 */
         __m128i cb_biased = _mm_xor_si128(cb_bytes, signflip); /* -128 */

         /* unpack to short (and left-shift cr, cb by 8) */
         __m128i yw  = _mm_unpacklo_epi8(y_bias, y_bytes);
         __m128i crw = _mm_unpacklo_epi8(_mm_setzero_si128(), cr_biased);
         __m128i cbw = _mm_unpacklo_epi8(_mm_setzero_si128(), cb_biased);

         /* color transform */
         __m128i yws = _mm_srli_epi16(yw, 4);
         __m128i cr0 = _mm_mulhi_epi16(cr_const0, crw);
         __m128i cb0 = _mm_mulhi_epi16(cb_const0, cbw);
         __m128i cb1 = _mm_mulhi_epi16(cbw, cb_const1);
         __m128i cr1 = _mm_mulhi_epi16(crw, cr_const1);
         __m128i rws = _mm_add_epi16(cr0, yws);
         __m128i gwt = _mm_add_epi16(cb0, yws);
         __m128i bws = _mm_add_epi16(yws, cb1);
         __m128i gws = _mm_add_epi16(gwt, cr1);

         /* descale */
         __m128i rw = _mm_srai_epi16(rws, 4);
         __m128i bw = _mm_srai_epi16(bws, 4);
         __m128i gw = _mm_srai_epi16(gws, 4);

         /* Back to byte, set up for transpose. The first pack decides
          * whether R or B goes into the low position of each output pixel:
          *   packus(bw, rw) -> BGRA byte order (ARGB32 on LE)
          *   packus(rw, bw) -> RGBA byte order (ABGR32 on LE, supports_rgba)
          * The rest of the unpack cascade is identical either way. */
         __m128i brb = supports_rgba
            ? _mm_packus_epi16(rw, bw)
            : _mm_packus_epi16(bw, rw);
         __m128i gxb = _mm_packus_epi16(gw, xw);

         /* transpose to interleave channels */
         __m128i t0 = _mm_unpacklo_epi8(brb, gxb);
         __m128i t1 = _mm_unpackhi_epi8(brb, gxb);
         __m128i o0 = _mm_unpacklo_epi16(t0, t1);
         __m128i o1 = _mm_unpackhi_epi16(t0, t1);

         /* store */
         _mm_storeu_si128((__m128i *) (out + 0), o0);
         _mm_storeu_si128((__m128i *) (out + 16), o1);
         out += 32;
      }
   }
#endif

#ifdef RJPEG_NEON
   /* in this version, step=3 support would be easy to add. but is there demand? */
   if (step == 4)
   {
      uint8x8_t signflip = vdup_n_u8(0x80);
      int16x8_t cr_const0 = vdupq_n_s16(   (short) ( 1.40200f*4096.0f+0.5f));
      int16x8_t cr_const1 = vdupq_n_s16( - (short) ( 0.71414f*4096.0f+0.5f));
      int16x8_t cb_const0 = vdupq_n_s16( - (short) ( 0.34414f*4096.0f+0.5f));
      int16x8_t cb_const1 = vdupq_n_s16(   (short) ( 1.77200f*4096.0f+0.5f));

      for (; i+7 < count; i += 8)
      {
         uint8x8x4_t o;

         /* load */
         uint8x8_t y_bytes  = vld1_u8(y + i);
         uint8x8_t cr_bytes = vld1_u8(pcr + i);
         uint8x8_t cb_bytes = vld1_u8(pcb + i);
         int8x8_t cr_biased = vreinterpret_s8_u8(vsub_u8(cr_bytes, signflip));
         int8x8_t cb_biased = vreinterpret_s8_u8(vsub_u8(cb_bytes, signflip));

         /* expand to s16 */
         int16x8_t yws = vreinterpretq_s16_u16(vshll_n_u8(y_bytes, 4));
         int16x8_t crw = vshll_n_s8(cr_biased, 7);
         int16x8_t cbw = vshll_n_s8(cb_biased, 7);

         /* color transform */
         int16x8_t cr0 = vqdmulhq_s16(crw, cr_const0);
         int16x8_t cb0 = vqdmulhq_s16(cbw, cb_const0);
         int16x8_t cr1 = vqdmulhq_s16(crw, cr_const1);
         int16x8_t cb1 = vqdmulhq_s16(cbw, cb_const1);
         int16x8_t rws = vaddq_s16(yws, cr0);
         int16x8_t gws = vaddq_s16(vaddq_s16(yws, cb0), cr1);
         int16x8_t bws = vaddq_s16(yws, cb1);

         /* Undo scaling, round, convert to byte. vst4_u8 interleaves
          * val[0..3] into successive output bytes; whichever of R/B
          * we put into val[0] becomes the pixel's low byte:
          *   val[0]=b, val[2]=r -> BGRA byte order (ARGB32 on LE)
          *   val[0]=r, val[2]=b -> RGBA byte order (ABGR32 on LE, supports_rgba)
          * val[1]=g and val[3]=alpha are invariant. */
         if (supports_rgba)
         {
            o.val[0] = vqrshrun_n_s16(rws, 4);
            o.val[2] = vqrshrun_n_s16(bws, 4);
         }
         else
         {
            o.val[0] = vqrshrun_n_s16(bws, 4);
            o.val[2] = vqrshrun_n_s16(rws, 4);
         }
         o.val[1] = vqrshrun_n_s16(gws, 4);
         o.val[3] = vdup_n_u8(255);

         /* store, interleaving low/1/2/alpha */
         vst4_u8(out, o);
         out += 8*4;
      }
   }
#endif

   /* Scalar tail for the remaining pixels the SIMD loop couldn't
    * consume: count%8 at step==4, or step!=4, or the whole row in
    * rgba mode on NEON where the SIMD loop was skipped entirely.
    * Delegating to the scalar kernel keeps the two paths bit-identical
    * and honours supports_rgba without duplicating the branch here. */
   if (i < count)
      rjpeg_YCbCr_to_RGB_row(out, y + i, pcb + i, pcr + i,
            count - i, step, supports_rgba);
}
#endif

/* -----------------------------------------------------------------------
 * Fused chroma upsample (hv_2) + YCbCr→BGRA
 *
 * Eliminates the linebuf write+read round-trip (~7.7 KB/row at 1080p)
 * by keeping upsampled chroma values in SIMD registers and feeding
 * them directly to the color transform math.
 *
 * Input:  Y row (out_w pixels), Cb/Cr near+far rows (chroma_w pixels each)
 * Output: BGRA row (out_w * 4 bytes)
 *
 * The chroma upsample logic is identical to resample_row_hv_2_simd:
 *   vert:  curr = 4*near + (far - near)    [per 8 chroma pixels]
 *   horiz: even = 3*curr + prev, odd = 3*curr + next, both >> 4
 * But instead of packing to uint8 and storing, we keep the int16
 * values and feed them straight into the YCbCr→RGB color math.
 * ----------------------------------------------------------------------- */

/* Scalar fallback: performs hv_2 upsample + YCbCr→BGRA without SIMD.
 * Calls the existing scalar resample + color convert functions directly
 * through a stack buffer, guaranteeing bit-exact output. */
static void rjpeg_upsample_YCbCr_to_BGRA_row(uint8_t *out, const uint8_t *y_row,
      uint8_t *cb_near, uint8_t *cb_far,
      uint8_t *cr_near, uint8_t *cr_far,
      int chroma_w, int out_w, bool supports_rgba)
{
   /* Upsampled chroma is chroma_w*2 pixels wide. This used to be staged
    * through fixed 1920-byte stack buffers, which overflowed the stack for
    * any image wider than 1920px (a 2048px 4:2:0 image needs 2048 bytes).
    *
    * rjpeg_resample_row_hv_2() cannot simply be called on sub-ranges instead:
    * it is a stateful filter (each output blends the current chroma sample
    * with the previous one, and the first/last output replicate the edge), so
    * splitting it would introduce a seam at every chunk boundary. Inline the
    * same recurrence here and emit pixels as they are produced, which needs
    * no staging buffer at all and is bit-identical to the previous
    * resample-then-convert for every width. */
   uint8_t px_cb[2], px_cr[2];
   int i;
   int cb_t1, cr_t1;

   if (chroma_w <= 0 || out_w <= 0)
      return;

   if (chroma_w == 1)
   {
      px_cb[0] = px_cb[1] = RJPEG_DIV4(3*cb_near[0] + cb_far[0] + 2);
      px_cr[0] = px_cr[1] = RJPEG_DIV4(3*cr_near[0] + cr_far[0] + 2);
      rjpeg_YCbCr_to_RGB_row(out, y_row, px_cb, px_cr,
            out_w < 2 ? out_w : 2, 4, supports_rgba);
      return;
   }

   cb_t1 = 3*cb_near[0] + cb_far[0];
   cr_t1 = 3*cr_near[0] + cr_far[0];

   /* out[0] is the replicated left edge */
   px_cb[0] = RJPEG_DIV4(cb_t1 + 2);
   px_cr[0] = RJPEG_DIV4(cr_t1 + 2);
   rjpeg_YCbCr_to_RGB_row(out, y_row, px_cb, px_cr, 1, 4, supports_rgba);

   for (i = 1; i < chroma_w; ++i)
   {
      int cb_t0 = cb_t1;
      int cr_t0 = cr_t1;
      int p     = i*2 - 1;
      int n;

      cb_t1 = 3*cb_near[i] + cb_far[i];
      cr_t1 = 3*cr_near[i] + cr_far[i];

      px_cb[0] = RJPEG_DIV16(3*cb_t0 + cb_t1 + 8);
      px_cb[1] = RJPEG_DIV16(3*cb_t1 + cb_t0 + 8);
      px_cr[0] = RJPEG_DIV16(3*cr_t0 + cr_t1 + 8);
      px_cr[1] = RJPEG_DIV16(3*cr_t1 + cr_t0 + 8);

      if (p >= out_w)
         return;
      n = (p + 2 <= out_w) ? 2 : 1;
      rjpeg_YCbCr_to_RGB_row(out + (size_t)p * 4, y_row + p,
            px_cb, px_cr, n, 4, supports_rgba);
   }

   /* out[chroma_w*2-1] is the replicated right edge */
   {
      int p = chroma_w*2 - 1;
      if (p < out_w)
      {
         px_cb[0] = RJPEG_DIV4(cb_t1 + 2);
         px_cr[0] = RJPEG_DIV4(cr_t1 + 2);
         rjpeg_YCbCr_to_RGB_row(out + (size_t)p * 4, y_row + p,
               px_cb, px_cr, 1, 4, supports_rgba);
      }
   }
}

#if defined(__SSE2__) || defined(RJPEG_NEON)
static void rjpeg_upsample_YCbCr_to_BGRA_simd(uint8_t *out, const uint8_t *y_row,
      uint8_t *cb_near, uint8_t *cb_far,
      uint8_t *cr_near, uint8_t *cr_far,
      int chroma_w, int out_w, bool supports_rgba)
{
   int i = 0, px = 0;
   int cb_carry = 3 * cb_near[0] + cb_far[0];
   int cr_carry = 3 * cr_near[0] + cr_far[0];

#if defined(__SSE2__)
   {
      __m128i signflip  = _mm_set1_epi8(-0x80);
      __m128i cr_const0 = _mm_set1_epi16(   (short) ( 1.40200f*4096.0f+0.5f));
      __m128i cr_const1 = _mm_set1_epi16( - (short) ( 0.71414f*4096.0f+0.5f));
      __m128i cb_const0 = _mm_set1_epi16( - (short) ( 0.34414f*4096.0f+0.5f));
      __m128i cb_const1 = _mm_set1_epi16(   (short) ( 1.77200f*4096.0f+0.5f));
      __m128i y_bias    = _mm_set1_epi8((char)(unsigned char)128);
      __m128i xw        = _mm_set1_epi16(255);
      __m128i bias16    = _mm_set1_epi16(8);
      __m128i zero      = _mm_setzero_si128();

      for (; i < ((chroma_w - 1) & ~7); i += 8, px += 16)
      {
         __m128i cb_farb, cb_nearb, cb_farw, cb_nearw, cb_diff, cb_nears, cb_curr;
         __m128i cr_farb, cr_nearb, cr_farw, cr_nearw, cr_diff, cr_nears, cr_curr;
         __m128i cb_prv0, cb_nxt0, cb_prev, cb_next, cb_curs, cb_prvd, cb_nxtd, cb_curb, cb_even, cb_odd;
         __m128i cr_prv0, cr_nxt0, cr_prev, cr_next, cr_curs, cr_prvd, cr_nxtd, cr_curb, cr_even, cr_odd;

         /* ---- Vertical filter: curr = 4*near + (far - near) ---- */
         cb_farb  = _mm_loadl_epi64((__m128i*)(cb_far + i));
         cb_nearb = _mm_loadl_epi64((__m128i*)(cb_near + i));
         cb_farw  = _mm_unpacklo_epi8(cb_farb, zero);
         cb_nearw = _mm_unpacklo_epi8(cb_nearb, zero);
         cb_diff  = _mm_sub_epi16(cb_farw, cb_nearw);
         cb_nears = _mm_slli_epi16(cb_nearw, 2);
         cb_curr  = _mm_add_epi16(cb_nears, cb_diff);

         cr_farb  = _mm_loadl_epi64((__m128i*)(cr_far + i));
         cr_nearb = _mm_loadl_epi64((__m128i*)(cr_near + i));
         cr_farw  = _mm_unpacklo_epi8(cr_farb, zero);
         cr_nearw = _mm_unpacklo_epi8(cr_nearb, zero);
         cr_diff  = _mm_sub_epi16(cr_farw, cr_nearw);
         cr_nears = _mm_slli_epi16(cr_nearw, 2);
         cr_curr  = _mm_add_epi16(cr_nears, cr_diff);

         /* ---- Horizontal filter ---- */
         cb_prv0 = _mm_slli_si128(cb_curr, 2);
         cb_nxt0 = _mm_srli_si128(cb_curr, 2);
         cb_prev = _mm_insert_epi16(cb_prv0, cb_carry, 0);
         cb_next = _mm_insert_epi16(cb_nxt0, 3*cb_near[i+8]+cb_far[i+8], 7);

         cr_prv0 = _mm_slli_si128(cr_curr, 2);
         cr_nxt0 = _mm_srli_si128(cr_curr, 2);
         cr_prev = _mm_insert_epi16(cr_prv0, cr_carry, 0);
         cr_next = _mm_insert_epi16(cr_nxt0, 3*cr_near[i+8]+cr_far[i+8], 7);

         cb_curs = _mm_slli_epi16(cb_curr, 2);
         cb_prvd = _mm_sub_epi16(cb_prev, cb_curr);
         cb_nxtd = _mm_sub_epi16(cb_next, cb_curr);
         cb_curb = _mm_add_epi16(cb_curs, bias16);
         cb_even = _mm_add_epi16(cb_prvd, cb_curb);
         cb_odd  = _mm_add_epi16(cb_nxtd, cb_curb);

         cr_curs = _mm_slli_epi16(cr_curr, 2);
         cr_prvd = _mm_sub_epi16(cr_prev, cr_curr);
         cr_nxtd = _mm_sub_epi16(cr_next, cr_curr);
         cr_curb = _mm_add_epi16(cr_curs, bias16);
         cr_even = _mm_add_epi16(cr_prvd, cr_curb);
         cr_odd  = _mm_add_epi16(cr_nxtd, cr_curb);

         /* Pack upsampled chroma to uint8 (16 pixels each).
          * cb_bytes_16[0..7] = first 8 output pixels, [8..15] = second 8. */
         {
            __m128i int0, int1, de0, de1;
            __m128i cb_bytes_16, cr_bytes_16;
            __m128i y_all, yb_lo, yb_hi;
            __m128i cb_lo, cb_hi, cr_lo, cr_hi;
            __m128i cb_biased, cr_biased;
            __m128i yw, crw, cbw, yws;
            __m128i cr0, cb0, cb1, cr1, rws, gws, bws;
            __m128i rw, gw, bw, brb, gxb, t0, t1, o0, o1;

            /* Cb: interleave even/odd, descale, pack */
            int0 = _mm_unpacklo_epi16(cb_even, cb_odd);
            int1 = _mm_unpackhi_epi16(cb_even, cb_odd);
            de0  = _mm_srli_epi16(int0, 4);
            de1  = _mm_srli_epi16(int1, 4);
            cb_bytes_16 = _mm_packus_epi16(de0, de1);

            /* Cr: interleave even/odd, descale, pack */
            int0 = _mm_unpacklo_epi16(cr_even, cr_odd);
            int1 = _mm_unpackhi_epi16(cr_even, cr_odd);
            de0  = _mm_srli_epi16(int0, 4);
            de1  = _mm_srli_epi16(int1, 4);
            cr_bytes_16 = _mm_packus_epi16(de0, de1);

            /* Load all 16 Y bytes at once */
            y_all = _mm_loadu_si128((__m128i*)(y_row + px));

            /* ---- Pixels 0-7 (low halves) ---- */
            yb_lo = y_all; /* low 8 bytes used by unpacklo */
            cb_lo = cb_bytes_16;
            cr_lo = cr_bytes_16;

            cb_biased = _mm_xor_si128(cb_lo, signflip);
            cr_biased = _mm_xor_si128(cr_lo, signflip);

            yw  = _mm_unpacklo_epi8(y_bias, yb_lo);
            crw = _mm_unpacklo_epi8(zero, cr_biased);
            cbw = _mm_unpacklo_epi8(zero, cb_biased);

            yws = _mm_srli_epi16(yw, 4);
            cr0 = _mm_mulhi_epi16(cr_const0, crw);
            cb0 = _mm_mulhi_epi16(cb_const0, cbw);
            cb1 = _mm_mulhi_epi16(cbw, cb_const1);
            cr1 = _mm_mulhi_epi16(crw, cr_const1);
            rws = _mm_add_epi16(cr0, yws);
            gws = _mm_add_epi16(_mm_add_epi16(cb0, yws), cr1);
            bws = _mm_add_epi16(yws, cb1);

            rw  = _mm_srai_epi16(rws, 4);
            bw  = _mm_srai_epi16(bws, 4);
            gw  = _mm_srai_epi16(gws, 4);

            /* Swap pack arg order when emitting RGBA byte order; see
             * rjpeg_YCbCr_to_RGB_simd for the reasoning. */
            brb = supports_rgba
               ? _mm_packus_epi16(rw, bw)
               : _mm_packus_epi16(bw, rw);
            gxb = _mm_packus_epi16(gw, xw);

            t0 = _mm_unpacklo_epi8(brb, gxb);
            t1 = _mm_unpackhi_epi8(brb, gxb);
            o0 = _mm_unpacklo_epi16(t0, t1);
            o1 = _mm_unpackhi_epi16(t0, t1);

            _mm_storeu_si128((__m128i*)(out + px*4),      o0);
            _mm_storeu_si128((__m128i*)(out + px*4 + 16), o1);

            /* ---- Pixels 8-15 (high halves) ---- */
            yb_hi = _mm_srli_si128(y_all, 8);
            cb_hi = _mm_srli_si128(cb_bytes_16, 8);
            cr_hi = _mm_srli_si128(cr_bytes_16, 8);

            cb_biased = _mm_xor_si128(cb_hi, signflip);
            cr_biased = _mm_xor_si128(cr_hi, signflip);

            yw  = _mm_unpacklo_epi8(y_bias, yb_hi);
            crw = _mm_unpacklo_epi8(zero, cr_biased);
            cbw = _mm_unpacklo_epi8(zero, cb_biased);

            yws = _mm_srli_epi16(yw, 4);
            cr0 = _mm_mulhi_epi16(cr_const0, crw);
            cb0 = _mm_mulhi_epi16(cb_const0, cbw);
            cb1 = _mm_mulhi_epi16(cbw, cb_const1);
            cr1 = _mm_mulhi_epi16(crw, cr_const1);
            rws = _mm_add_epi16(cr0, yws);
            gws = _mm_add_epi16(_mm_add_epi16(cb0, yws), cr1);
            bws = _mm_add_epi16(yws, cb1);

            rw  = _mm_srai_epi16(rws, 4);
            bw  = _mm_srai_epi16(bws, 4);
            gw  = _mm_srai_epi16(gws, 4);

            brb = supports_rgba
               ? _mm_packus_epi16(rw, bw)
               : _mm_packus_epi16(bw, rw);
            gxb = _mm_packus_epi16(gw, xw);

            t0 = _mm_unpacklo_epi8(brb, gxb);
            t1 = _mm_unpackhi_epi8(brb, gxb);
            o0 = _mm_unpacklo_epi16(t0, t1);
            o1 = _mm_unpackhi_epi16(t0, t1);

            _mm_storeu_si128((__m128i*)(out + (px+8)*4),      o0);
            _mm_storeu_si128((__m128i*)(out + (px+8)*4 + 16), o1);
         }

         cb_carry = 3*cb_near[i+7] + cb_far[i+7];
         cr_carry = 3*cr_near[i+7] + cr_far[i+7];
      }
   }
#endif

#ifdef RJPEG_NEON
   {
      uint8x8_t signflip = vdup_n_u8(0x80);
      int16x8_t cr_const0 = vdupq_n_s16(   (short) ( 1.40200f*4096.0f+0.5f));
      int16x8_t cr_const1 = vdupq_n_s16( - (short) ( 0.71414f*4096.0f+0.5f));
      int16x8_t cb_const0 = vdupq_n_s16( - (short) ( 0.34414f*4096.0f+0.5f));
      int16x8_t cb_const1 = vdupq_n_s16(   (short) ( 1.77200f*4096.0f+0.5f));

      for (; i < ((chroma_w - 1) & ~7); i += 8, px += 16)
      {
         /* Vertical filter */
         uint8x8_t cb_farb  = vld1_u8(cb_far + i);
         uint8x8_t cb_nearb = vld1_u8(cb_near + i);
         int16x8_t cb_diff  = vreinterpretq_s16_u16(vsubl_u8(cb_farb, cb_nearb));
         int16x8_t cb_nears = vreinterpretq_s16_u16(vshll_n_u8(cb_nearb, 2));
         int16x8_t cb_curr  = vaddq_s16(cb_nears, cb_diff);

         uint8x8_t cr_farb  = vld1_u8(cr_far + i);
         uint8x8_t cr_nearb = vld1_u8(cr_near + i);
         int16x8_t cr_diff  = vreinterpretq_s16_u16(vsubl_u8(cr_farb, cr_nearb));
         int16x8_t cr_nears = vreinterpretq_s16_u16(vshll_n_u8(cr_nearb, 2));
         int16x8_t cr_curr  = vaddq_s16(cr_nears, cr_diff);

         /* Horizontal filter */
         int16x8_t cb_prv0 = vextq_s16(cb_curr, cb_curr, 7);
         int16x8_t cb_nxt0 = vextq_s16(cb_curr, cb_curr, 1);
         int16x8_t cb_prev = vsetq_lane_s16(cb_carry, cb_prv0, 0);
         int16x8_t cb_next = vsetq_lane_s16(3*cb_near[i+8]+cb_far[i+8], cb_nxt0, 7);

         int16x8_t cr_prv0 = vextq_s16(cr_curr, cr_curr, 7);
         int16x8_t cr_nxt0 = vextq_s16(cr_curr, cr_curr, 1);
         int16x8_t cr_prev = vsetq_lane_s16(cr_carry, cr_prv0, 0);
         int16x8_t cr_next = vsetq_lane_s16(3*cr_near[i+8]+cr_far[i+8], cr_nxt0, 7);

         int16x8_t cb_curs = vshlq_n_s16(cb_curr, 2);
         int16x8_t cb_even = vaddq_s16(cb_curs, vsubq_s16(cb_prev, cb_curr));
         int16x8_t cb_odd  = vaddq_s16(cb_curs, vsubq_s16(cb_next, cb_curr));

         int16x8_t cr_curs = vshlq_n_s16(cr_curr, 2);
         int16x8_t cr_even = vaddq_s16(cr_curs, vsubq_s16(cr_prev, cr_curr));
         int16x8_t cr_odd  = vaddq_s16(cr_curs, vsubq_s16(cr_next, cr_curr));

         /* Pack to uint8, interleaved even/odd */
         uint8x8x2_t cb_packed, cr_packed;
         cb_packed.val[0] = vqrshrun_n_s16(cb_even, 4);
         cb_packed.val[1] = vqrshrun_n_s16(cb_odd, 4);
         cr_packed.val[0] = vqrshrun_n_s16(cr_even, 4);
         cr_packed.val[1] = vqrshrun_n_s16(cr_odd, 4);

         /* Process two batches of 8 output pixels */
         {
            int j;
            uint8_t cb_tmp[16], cr_tmp[16];
            vst2_u8(cb_tmp, cb_packed);
            vst2_u8(cr_tmp, cr_packed);

            for (j = 0; j < 2; ++j)
            {
               uint8x8_t yb  = vld1_u8(y_row + px + j*8);
               uint8x8_t cbb = vld1_u8(cb_tmp + j*8);
               uint8x8_t crb = vld1_u8(cr_tmp + j*8);

               int8x8_t cb_biased = vreinterpret_s8_u8(vsub_u8(cbb, signflip));
               int8x8_t cr_biased = vreinterpret_s8_u8(vsub_u8(crb, signflip));

               int16x8_t yws = vreinterpretq_s16_u16(vshll_n_u8(yb, 4));
               int16x8_t crw = vshll_n_s8(cr_biased, 7);
               int16x8_t cbw = vshll_n_s8(cb_biased, 7);

               int16x8_t cr0 = vqdmulhq_s16(crw, cr_const0);
               int16x8_t cb0 = vqdmulhq_s16(cbw, cb_const0);
               int16x8_t cr1 = vqdmulhq_s16(crw, cr_const1);
               int16x8_t cb1 = vqdmulhq_s16(cbw, cb_const1);

               /* Match rjpeg_YCbCr_to_RGB_simd: val[0]<->val[2] swap
                * selects the output byte order. B goes into the
                * (y + cb1) slot and R into (y + cr0) regardless;
                * only which output lane they land in changes. */
               uint8x8x4_t o;
               if (supports_rgba)
               {
                  o.val[0] = vqrshrun_n_s16(vaddq_s16(yws, cr0), 4);
                  o.val[2] = vqrshrun_n_s16(vaddq_s16(yws, cb1), 4);
               }
               else
               {
                  o.val[0] = vqrshrun_n_s16(vaddq_s16(yws, cb1), 4);
                  o.val[2] = vqrshrun_n_s16(vaddq_s16(yws, cr0), 4);
               }
               o.val[1] = vqrshrun_n_s16(vaddq_s16(vaddq_s16(yws, cb0), cr1), 4);
               o.val[3] = vdup_n_u8(255);

               vst4_u8(out + (px + j*8)*4, o);
            }
         }

         cb_carry = 3*cb_near[i+7] + cb_far[i+7];
         cr_carry = 3*cr_near[i+7] + cr_far[i+7];
      }
   }
#endif

   /* Scalar tail: upsample remaining chroma into a stack buffer,
    * then call the standard color convert function for bit-exact output. */
   if (i < chroma_w)
   {
      int tail_out = out_w - px;
      if (tail_out > 0)
      {
         uint8_t cb_buf[256], cr_buf[256];
         int j, op = 0;
         int cb_t0 = cb_carry;
         int cr_t0 = cr_carry;
         int cb_t1 = 3*cb_near[i] + cb_far[i];
         int cr_t1 = 3*cr_near[i] + cr_far[i];

         cb_buf[op] = RJPEG_DIV16(3*cb_t1 + cb_t0 + 8);
         cr_buf[op] = RJPEG_DIV16(3*cr_t1 + cr_t0 + 8);
         op++;

         for (j = i + 1; j < chroma_w; ++j)
         {
            cb_t0 = cb_t1; cr_t0 = cr_t1;
            cb_t1 = 3*cb_near[j] + cb_far[j];
            cr_t1 = 3*cr_near[j] + cr_far[j];
            cb_buf[op] = RJPEG_DIV16(3*cb_t0 + cb_t1 + 8);
            cr_buf[op] = RJPEG_DIV16(3*cr_t0 + cr_t1 + 8);
            op++;
            cb_buf[op] = RJPEG_DIV16(3*cb_t1 + cb_t0 + 8);
            cr_buf[op] = RJPEG_DIV16(3*cr_t1 + cr_t0 + 8);
            op++;
         }

         cb_buf[op] = RJPEG_DIV4(cb_t1 + 2);
         cr_buf[op] = RJPEG_DIV4(cr_t1 + 2);
         op++;

         if (tail_out > op) tail_out = op;
         rjpeg_YCbCr_to_RGB_row(out + px*4, y_row + px,
               cb_buf, cr_buf, tail_out, 4, supports_rgba);
      }
   }
}
#endif


/* set up the kernels */
static void rjpeg_setup_jpeg(rjpeg_jpeg *j)
{
   uint64_t mask = cpu_features_get();

   (void)mask;

   j->idct_block_kernel        = rjpeg_idct_block;
   j->dequant_idct_block_kernel = rjpeg_dequant_idct_block;
   j->YCbCr_to_RGB_kernel      = rjpeg_YCbCr_to_RGB_row;
   j->resample_row_hv_2_kernel = rjpeg_resample_row_hv_2;
   j->upsample_YCbCr_to_BGRA_kernel = rjpeg_upsample_YCbCr_to_BGRA_row;

#if defined(__SSE2__)
   if (mask & RETRO_SIMD_SSE2)
   {
      j->idct_block_kernel        = rjpeg_idct_simd;
      j->dequant_idct_block_kernel = rjpeg_dequant_idct_simd;
      j->YCbCr_to_RGB_kernel      = rjpeg_YCbCr_to_RGB_simd;
      j->resample_row_hv_2_kernel = rjpeg_resample_row_hv_2_simd;
      j->upsample_YCbCr_to_BGRA_kernel = rjpeg_upsample_YCbCr_to_BGRA_simd;
   }
#endif

#ifdef RJPEG_NEON
   j->idct_block_kernel           = rjpeg_idct_simd;
   j->dequant_idct_block_kernel   = rjpeg_dequant_idct_neon;
   j->YCbCr_to_RGB_kernel         = rjpeg_YCbCr_to_RGB_simd;
   j->resample_row_hv_2_kernel    = rjpeg_resample_row_hv_2_simd;
   j->upsample_YCbCr_to_BGRA_kernel = rjpeg_upsample_YCbCr_to_BGRA_simd;
#endif
}

/* clean up the temporary component buffers */
/* The profile's chunks forgotten and its transform let go, for the
 * next image */
static void rjpeg_icc_reset(rjpeg_jpeg *j)
{
   image_cms_free(j->cms);
   j->cms       = NULL;
   j->icc_count = 0;
   memset((void*)j->icc_at, 0, sizeof(j->icc_at));
}

static void rjpeg_cleanup_jpeg(rjpeg_jpeg *j)
{
   int i;

   image_cms_free(j->cms);
   j->cms = NULL;

   if (j->spare_arena)
   {
      free(j->spare_arena);
      j->spare_arena      = NULL;
      j->spare_arena_size = 0;
   }

   /* If an arena was used, all component data/coeff pointers
    * live inside it — free the arena and null everything. */
   if (j->comp_arena)
   {
      free(j->comp_arena);
      j->comp_arena      = NULL;
      j->comp_arena_size = 0;

      for (i = 0; i < j->img_n; ++i)
      {
         j->img_comp[i].raw_data  = NULL;
         j->img_comp[i].data      = NULL;
         j->img_comp[i].raw_coeff = NULL;
         j->img_comp[i].coeff     = NULL;
         j->img_comp[i].linebuf   = NULL;
      }
   }
   else
   {
      /* Fallback: individually-allocated buffers (shouldn't happen
       * with the arena path, but kept for safety). */
      for (i = 0; i < j->img_n; ++i)
      {
         if (j->img_comp[i].raw_data)
         {
            free(j->img_comp[i].raw_data);
            j->img_comp[i].raw_data = NULL;
            j->img_comp[i].data = NULL;
         }

         if (j->img_comp[i].raw_coeff)
         {
            free(j->img_comp[i].raw_coeff);
            j->img_comp[i].raw_coeff = 0;
            j->img_comp[i].coeff = 0;
         }

         if (j->img_comp[i].linebuf)
         {
            free(j->img_comp[i].linebuf);
            j->img_comp[i].linebuf = NULL;
         }
      }
   }
}

static void rjpeg_process_free(struct rjpeg_process *proc)
{
   if (!proc)
      return;

   if (proc->j)
   {
      rjpeg_cleanup_jpeg(proc->j);
      free(proc->j);
   }

   if (proc->output)
      free(proc->output);

   free(proc);
}

/* -----------------------------------------------------------------------
 * Iterative decode helpers
 *
 * These break the old monolithic rjpeg_decode_jpeg_image() into pieces
 * that return after bounded work, matching the rpng_iterate_image()
 * pattern so the task scheduler can yield between calls.
 *
 * Baseline (non-progressive) interleaved images (the vast majority)
 * are split into MCU-row batches: each call to rjpeg_iterate_image()
 * decodes one row of MCUs (img_mcu_x blocks × scan_n components).
 * For a 1920×1080 4:2:0 image that's ~120 MCU-rows, each taking
 * ~40-80 µs, well within any per-frame time budget.
 *
 * Progressive scans yield at block row boundaries or after 128 blocks.
 * ----------------------------------------------------------------------- */

/* Decode one MCU-row (j=mcu_row) of an interleaved baseline scan.
 * Returns 1 on success, 0 on error. */
static int rjpeg_parse_entropy_one_mcu_row_interleaved(
      rjpeg_jpeg *z, int mcu_row)
{
   int i, k, x, y;
   RJPEG_SIMD_ALIGN(short, data[64]);
   void (*idct_fn)(uint8_t *out, int out_stride, short data[64])
      = z->idct_block_kernel;
   int mcu_x  = z->img_mcu_x;
   int scan_n = z->scan_n;

   /* Zero once at the start of the row.  decode_block maintains the
    * zero invariant via rjpeg_block_cleanup after each IDCT. */
   memset(data, 0, 64 * sizeof(data[0]));

   for (i = 0; i < mcu_x; ++i)
   {
      for (k = 0; k < scan_n; ++k)
      {
         /* Hoist all img_comp[n] fields into locals.
          * The compiler can't do this because decode_block takes z
          * as a pointer — the aliasing barrier forces it to reload
          * every field through z->img_comp[n] on each iteration.
          * These fields are constant across the block loop. */
         int n            = z->order[k];
         int comp_h       = z->img_comp[n].h;
         int comp_v       = z->img_comp[n].v;
         int comp_ha      = z->img_comp[n].ha;
         int comp_hd      = z->img_comp[n].hd;
         int comp_w2      = z->img_comp[n].w2;
         int comp_rh2     = z->img_comp[n].ring_h2;
         uint8_t *comp_data = z->img_comp[n].data;
         rjpeg_huffman *hdc = z->huff_dc + comp_hd;
         rjpeg_huffman *hac = z->huff_ac + comp_ha;
         int16_t *fac       = z->fast_ac[comp_ha];
         uint8_t *dq        = z->dequant[z->img_comp[n].tq];

         for (y = 0; y < comp_v; ++y)
         {
            int y2 = ((mcu_row * comp_v + y) * 8) % comp_rh2;
            for (x = 0; x < comp_h; ++x)
            {
               int x2 = (i * comp_h + x) * 8;
               int k_end;

               k_end = rjpeg_jpeg_decode_block(z, data,
                        hdc, hac, fac, n, dq);
               if (!k_end)
                  return 0;

               idct_fn(comp_data + comp_w2 * y2 + x2,
                     comp_w2, data);

               rjpeg_block_cleanup(data, k_end);
            }
         }
      }

      if (--z->todo <= 0)
      {
         if (z->code_bits < 24)
            rjpeg_grow_buffer_unsafe(z);
         /* The restart marker for this interval may not have arrived
          * yet: if the refill stalled at the resident frontier, fail
          * the row so it rolls back rather than committing without the
          * marker (and resetting predictors on stale state). */
         if (z->hit_wall)
            return 0;
         if (!RJPEG_RESTART(z->marker))
            return 1;
         rjpeg_jpeg_reset(z);
      }
   }

   return 1;
}

/* The decode state at the start of an image; the spare arena is the
 * caller's to set */
static void rjpeg_iter_init(rjpeg_t *rjpeg, rjpeg_jpeg *j)
{
   /* Zero only fields that need init. The definition masks below guard
    * the table contents until the corresponding marker initializes them. */
   memset(j->img_comp, 0, sizeof(j->img_comp));
   j->code_bits = 0; j->code_buffer = 0;
   j->nomore = 0; j->progressive = 0;
   j->scan_n = 0; j->eob_run = 0;
   j->marker = RJPEG_MARKER_NONE;
   j->restart_interval = 0; j->todo = 0;
   j->huff_dc_defined = 0; j->huff_ac_defined = 0;
   j->dequant_defined = 0;
   j->comp_arena = NULL; j->comp_arena_size = 0;
   j->thumbnail_cap = rjpeg->thumbnail_cap;
   j->plane_ring = 1;   /* iterative: fused decode may ring the planes */
   j->img_n = 0;
   j->app14_transform = -1;   /* no Adobe APP14 seen yet */
   j->jfif            = 0;
   j->rgb             = 0;
   rjpeg_icc_reset(j);

   /* Context fields embedded in j */
   j->img_buffer          = (uint8_t*)rjpeg->buff_data;
   j->img_buffer_original = (uint8_t*)rjpeg->buff_data;
   /* img_buffer_end is the RESIDENT frontier; true_end is the real file
    * end.  Equal when no prefix feeding is in play. */
   j->img_buffer_end      = (uint8_t*)rjpeg->buff_data + rjpeg->avail_len;
   j->img_buffer_true_end = (uint8_t*)rjpeg->buff_data + rjpeg->buff_len;
   j->hit_wall            = 0;

   rjpeg->iter_j    = j;
   rjpeg->iter_state    = RJPEG_ITER_PARSE_HEADER;
   rjpeg->iter_mcu_row  = 0;
   rjpeg->iter_marker   = 0;
   rjpeg->prog_ff = false;
   rjpeg->prog_dc = rjpeg->prog_ac = 0;
   rjpeg->prog_refined = false;
   rjpeg->iter_started  = true;
   rjpeg->iter_output   = NULL;
   rjpeg->iter_out_row  = 0;
   rjpeg->iter_resample_ready = 0;

   rjpeg_setup_jpeg(j);
}

bool rjpeg_start(rjpeg_t *rjpeg)
{
   rjpeg_jpeg    *j = NULL;

   if (!rjpeg || !rjpeg->buff_data)
      return false;

   /* Allocate the decode state structures */
   j = (rjpeg_jpeg*)malloc(sizeof(*j));
   if (!j)
      return false;

   j->spare_arena      = NULL;
   j->spare_arena_size = 0;
   j->cms              = NULL;
   rjpeg_iter_init(rjpeg, j);
   return true;
}

bool rjpeg_is_valid(rjpeg_t *rjpeg)
{
   if (!rjpeg)
      return false;
   /* Valid if we started and didn't error out */
   if (!rjpeg->iter_started)
      return false;
   if (rjpeg->iter_state == RJPEG_ITER_ERROR)
      return false;
   return true;
}

/* Resample output rows from a completed MCU-row during iteration.
 * Called after each MCU-row's entropy+IDCT finishes.  Each MCU-row
 * produces vs*8 rows of component data (16 at 4:2:0); we resample
 * those rows into the BGRA output buffer.
 *
 * max_row = min(img_y, (mcu_row+1) * v_max * 8) -- clamp to image height. */
/* -----------------------------------------------------------------------
 * Shared output pipeline
 *
 * Both decode drivers - the fused iterate path (rjpeg_iterate_image)
 * and the phase machine in rjpeg_process_image - finish the same way:
 * per-component chroma upsampling followed by YCbCr-to-BGRA conversion,
 * one output row at a time.  The two helpers below are that pipeline;
 * the drivers differ only in where the cursor and buffers live and in
 * how many rows they emit per call.  Output is always 4 bytes per pixel
 * (BGRA, or RGBA when supports_rgba is set).
 * ----------------------------------------------------------------------- */

static int rjpeg_is_rgb(const rjpeg_jpeg *j)
{
   if (j->img_n != 3 || j->jfif)
      return 0;
   if (j->app14_transform >= 0)
      return !j->app14_transform;
   return j->img_comp[0].id == 'R' && j->img_comp[1].id == 'G'
         && j->img_comp[2].id == 'B';
}

/* The APP2 profile to sRGB, NULL when it changes nothing or cannot be
 * used.  One chunk, nearly every file, is read where it lies; more
 * are joined once, in order, and let go once the tables are made. */
static void rjpeg_cms_begin(rjpeg_jpeg *j)
{
   struct image_cms_space sp;
   const uint8_t *p   = NULL;
   uint8_t       *own = NULL;
   size_t         len = 0;
   unsigned       i;

   image_cms_free(j->cms);
   j->cms = NULL;
   if (!j->icc_count || (j->img_n != 1 && j->img_n != 3))
      return;
   for (i = 0; i < j->icc_count; i++)
   {
      if (!j->icc_at[i])
         return;
      len += j->icc_len[i];
   }
   if (j->icc_count == 1)
      p = j->icc_at[0];
   else
   {
      size_t at = 0;
      if (!(own = (uint8_t*)malloc(len)))
         return;
      for (i = 0; i < j->icc_count; i++)
      {
         memcpy(own + at, j->icc_at[i], j->icc_len[i]);
         at += j->icc_len[i];
      }
      p = own;
   }
   if (     image_cms_icc_is_gray(p, len) == (j->img_n == 1)
         && image_cms_space_from_icc(&sp, p, len))
      j->cms = image_cms_new(&sp, 0);
   free(own);
}

/* Set up per-component resample state after the frame header has been
 * parsed.  hs/vs are the horizontal/vertical subsample factors relative
 * to the largest component (1 or 2 for all common JPEGs; anything else
 * falls back to the generic box resampler).  Returns 0 on allocation
 * failure. */
static int rjpeg_resample_setup(rjpeg_jpeg *j, rjpeg_resample *res)
{
   int k;
   /* Every component is resampled: 1 (grayscale), 3 (YCbCr or RGB)
    * or 4 (CMYK/YCCK, where the K plane carries its own sampling
    * factors and must be upsampled like any other). */
   int decode_n = j->img_n;

   j->rgb = rjpeg_is_rgb(j);
   rjpeg_cms_begin(j);

   for (k = 0; k < decode_n; ++k)
   {
      rjpeg_resample *r = &res[k];

      /* Resample scratch for one upsampled row.  Normally this points
       * into the component arena; the malloc is a fallback so the
       * pipeline never dereferences NULL if the arena was bypassed. */
      if (!j->img_comp[k].linebuf)
      {
         j->img_comp[k].linebuf = (uint8_t *) malloc(j->img_x + 3);
         if (!j->img_comp[k].linebuf)
            return 0;
      }

      r->hs       = j->img_h_max / j->img_comp[k].h;
      r->vs       = j->img_v_max / j->img_comp[k].v;
      r->ystep    = r->vs >> 1;
      r->w_lores  = (j->img_x + r->hs - 1) / r->hs;
      r->ypos     = 0;
      r->line0    = r->line1 = j->img_comp[k].data;
      r->resample = rjpeg_resample_row_generic;

      if (r->hs == 1)
      {
         if      (r->vs == 1)
            r->resample = rjpeg_resample_row_1;
         else if (r->vs == 2)
            r->resample = rjpeg_resample_row_v_2;
      }
      else if (r->hs == 2)
      {
         if (r->vs == 1)
            r->resample = rjpeg_resample_row_h_2;
         else if (r->vs == 2)
            r->resample = j->resample_row_hv_2_kernel;
      }
   }
   return 1;
}

#ifdef MSB_FIRST
/* BGRA/RGBA bytes to the words of an image, in place */
static void rjpeg_row_words(uint32_t *row, unsigned n)
{
   unsigned i;
   for (i = 0; i < n; i++)
   {
      uint32_t v = row[i];
      row[i] = (v >> 24) | ((v >> 8) & 0xFF00u)
             | ((v << 8) & 0xFF0000u) | (v << 24);
   }
}
#endif

/* Emit output rows until *cur_row reaches stop_row (clamped to the
 * image height), advancing the per-component resample cursors.
 *
 * For 4:2:0 and 4:2:2 colour a fused kernel upsamples chroma
 * and colour-converts in one pass, so the Cb/Cr rows are never
 * materialised; the fused near/far row pointers must be captured
 * BEFORE the resample loop advances ystep, which is why they are
 * computed up front.  Grayscale replicates Y into all three channels.
 * The alpha byte is always 0xFF. */
static bool rjpeg_output_rows(rjpeg_jpeg *z, rjpeg_resample *res,
      uint8_t *output, unsigned *cur_row, unsigned stop_row,
      bool supports_rgba, rjpeg_t *rjpeg)
{
   const struct rjpeg_rows *rows = rjpeg->rows;
   uint8_t *coutput[4] = {NULL};
   int decode_n = z->img_n;

   /* use_fused depends only on the frame geometry and the selected
    * kernel, all fixed once the header is parsed, so it is constant for
    * every row in the image - hoist it out of the row loop. */
   int use_fused = (z->img_n == 3
         && !z->rgb
         && z->upsample_YCbCr_to_BGRA_kernel
         && decode_n >= 3
         && res[1].hs == 2
         && res[2].hs == 2
         && res[1].vs == res[2].vs
         && (res[1].vs == 1 || res[1].vs == 2));

   if (stop_row > z->img_y)
      stop_row = z->img_y;

   while (*cur_row < stop_row)
   {
      int k;
      unsigned jj  = *cur_row;
      uint8_t *out;

      int fused_y_bot1 = 0, fused_y_bot2 = 0;
      uint8_t *fused_cb_near = NULL, *fused_cb_far = NULL;
      uint8_t *fused_cr_near = NULL, *fused_cr_far = NULL;

      /* Where the caller wants the row, or rjpeg's own row; an image
       * of the caller's otherwise */
      if (rows)
      {
         out = rows->row ? rows->row(rows->user, jj) : NULL;
         if (!out)
         {
            /* The caller can supply some rows or all of them. Only
             * reserve a reusable fallback on the first missing row. */
            size_t need = (size_t)4 * z->img_x;
            if (rjpeg->row_buf_size < need)
            {
               uint8_t *buf = (uint8_t*)malloc(need);
               if (!buf)
               {
                  rjpeg->rows_ok = false;
                  return false;
               }
               free(rjpeg->row_buf);
               rjpeg->row_buf      = buf;
               rjpeg->row_buf_size = need;
            }
            out = rjpeg->row_buf;
         }
      }
      else
         out = output + (size_t)4 * z->img_x * jj;

      if (use_fused)
      {
         rjpeg_resample *r1 = &res[1];
         rjpeg_resample *r2 = &res[2];
         fused_y_bot1 = r1->ystep >= (r1->vs >> 1);
         fused_y_bot2 = r2->ystep >= (r2->vs >> 1);
         fused_cb_near = fused_y_bot1 ? r1->line1 : r1->line0;
         fused_cb_far  = fused_y_bot1 ? r1->line0 : r1->line1;
         fused_cr_near = fused_y_bot2 ? r2->line1 : r2->line0;
         fused_cr_far  = fused_y_bot2 ? r2->line0 : r2->line1;
         /* 4:2:2: near == far reduces the kernel's vertical filter to
          * a no-op, leaving exactly rjpeg_resample_row_h_2. */
         if (r1->vs == 1)
         {
            fused_cb_far = fused_cb_near;
            fused_cr_far = fused_cr_near;
         }
      }

      for (k = 0; k < decode_n; ++k)
      {
         rjpeg_resample *r = &res[k];
         int y_bot = r->ystep >= (r->vs >> 1);

         /* When the fused kernel handles Cb/Cr, skip their resample;
          * Y (k==0) still runs so out gets its zero-copy row pointer. */
         if (use_fused && k >= 1)
            coutput[k] = NULL;
         else
            coutput[k] = r->resample(z->img_comp[k].linebuf,
                  y_bot ? r->line1 : r->line0,
                  y_bot ? r->line0 : r->line1,
                  r->w_lores, r->hs);

         if (++r->ystep >= r->vs)
         {
            r->ystep = 0;
            r->line0 = r->line1;
            if (++r->ypos < z->img_comp[k].y)
               r->line1 = z->img_comp[k].data
                  + (size_t)(r->ypos % (unsigned)z->img_comp[k].ring_h2)
                  * z->img_comp[k].w2;
         }
      }

      if (z->img_n == 4)
      {
         /* Four components: CMYK, or YCCK when APP14 says transform 2.
          *
          * Adobe stores CMYK inverted - the byte on disk is 255-C - and
          * libjpeg hands those raw values to the caller rather than
          * undoing it, so every consumer has applied the same
          * reconstruction itself: R = v_c * v_k / 255, and likewise for
          * G and B.  rjpeg's output contract is BGRA/RGBA, so it does
          * that here.
          *
          * YCCK is that same inverted CMYK with the forward YCbCr
          * transform applied to the first three planes, so the
          * ordinary YCbCr->RGB kernel run over them recovers the
          * complement of the stored bytes - true C, M and Y - and the
          * YCCK path has to invert before the same multiply.  (This is
          * why libjpeg's ycck_cmyk_convert emits MAXJSAMPLE minus the
          * YCbCr result while its CMYK path is a null convert.)  A
          * A 4-component frame with no APP14 is read as CMYK, and an
          * unrecognised transform as YCCK, both matching libjpeg's
          * assumptions.  Note that the marker-less case is still taken
          * to be Adobe-inverted: decoders disagree here (libjpeg hands
          * the raw planes out and leaves it to the caller, so ffmpeg
          * treats them literally while Pillow always inverts), and
          * four-component JPEGs in the wild are overwhelmingly of
          * Adobe origin even when a tool has since stripped the
          * segment, so inverting is the better bet.
          *
          * RJPEG_MUL255 is an exact rounded x*y/255 without a divide.
          * The fused kernel is 3-component only, so this path always
          * has materialised coutput[] rows for every plane. */
         uint8_t *y = coutput[0];
         if (y && coutput[1] && coutput[2] && coutput[3])
         {
            const uint8_t *k = coutput[3];
            unsigned i;
            /* > 0 rather than == 2: libjpeg maps transform 0 to CMYK,
             * 2 to YCCK and warns-then-assumes-YCCK for anything else,
             * and -1 (no APP14) must land on CMYK. */
            if (z->app14_transform > 0)
            {
               /* YCCK.  The kernel honours supports_rgba and stores
                * alpha, and the invert-and-scale below is identical
                * per channel, so byte order needs no further care. */
               z->YCbCr_to_RGB_kernel(out, y, coutput[1], coutput[2],
                     z->img_x, 4, supports_rgba);
               for (i = 0; i < z->img_x; ++i)
               {
                  unsigned kv  = k[i];
                  out[i*4    ] = RJPEG_MUL255(255 - out[i*4    ], kv);
                  out[i*4 + 1] = RJPEG_MUL255(255 - out[i*4 + 1], kv);
                  out[i*4 + 2] = RJPEG_MUL255(255 - out[i*4 + 2], kv);
               }
            }
            else if (supports_rgba)
            {
               for (i = 0; i < z->img_x; ++i)
               {
                  unsigned kv  = k[i];
                  out[i*4    ] = RJPEG_MUL255(coutput[0][i], kv);
                  out[i*4 + 1] = RJPEG_MUL255(coutput[1][i], kv);
                  out[i*4 + 2] = RJPEG_MUL255(coutput[2][i], kv);
                  out[i*4 + 3] = 255;
               }
            }
            else
            {
               /* BGRA byte order -- reads as ARGB32 on LE. */
               for (i = 0; i < z->img_x; ++i)
               {
                  unsigned kv  = k[i];
                  out[i*4    ] = RJPEG_MUL255(coutput[2][i], kv);
                  out[i*4 + 1] = RJPEG_MUL255(coutput[1][i], kv);
                  out[i*4 + 2] = RJPEG_MUL255(coutput[0][i], kv);
                  out[i*4 + 3] = 255;
               }
            }
         }
      }
      else if (z->img_n == 3 && z->rgb)
      {
         /* R, G and B planes: no colour transform, only the byte order
          * the caller asked for. */
         if (coutput[0] && coutput[1] && coutput[2])
         {
            const uint8_t *r = coutput[0], *g = coutput[1], *b = coutput[2];
            unsigned i;
            if (!supports_rgba)
            {
               const uint8_t *t = r;
               r = b;
               b = t;
            }
            for (i = 0; i < z->img_x; ++i)
            {
               out[i*4    ] = r[i];
               out[i*4 + 1] = g[i];
               out[i*4 + 2] = b[i];
               out[i*4 + 3] = 255;
            }
         }
      }
      else if (z->img_n == 3)
      {
         uint8_t *y = coutput[0];
         if (y)
         {
            if (use_fused)
            {
               z->upsample_YCbCr_to_BGRA_kernel(out, y,
                     fused_cb_near, fused_cb_far,
                     fused_cr_near, fused_cr_far,
                     res[1].w_lores, z->img_x,
                     supports_rgba);
            }
            else
            {
               z->YCbCr_to_RGB_kernel(out, y, coutput[1],
                     coutput[2], z->img_x, 4,
                     supports_rgba);
            }
         }
      }
      else
      {
         /* Grayscale: replicate luma into R, G and B.  The three colour
          * bytes are equal so byte order does not matter, and alpha is
          * constant, so each pixel is a single 32-bit store. */
         uint8_t *y = coutput[0];
         if (y)
         {
            uint32_t *out32 = (uint32_t *)out;
            unsigned i;
            for (i = 0; i < z->img_x; ++i)
            {
               uint32_t g = y[i];
#ifdef MSB_FIRST
               out32[i] = (g << 24) | (g << 16) | (g << 8) | 0xFFu;
#else
               out32[i] = 0xFF000000u | (g << 16) | (g << 8) | g;
#endif
            }
         }
      }

      /* To sRGB in place, the row still in cache */
      if (z->cms)
         image_cms_row_bytes(z->cms, out, z->img_x, supports_rgba);

      if (rows)
      {
         if (rows->done)
            rows->done(rows->user, jj, out);
      }
#ifdef MSB_FIRST
      else
         rjpeg_row_words((uint32_t*)out, z->img_x);
#endif

      (*cur_row)++;
   }
   return true;
}

/* Revert ring-sized baseline planes to full size.  Called before any
 * entropy data has been decoded, when a condition incompatible with
 * the fused ring shows up only at SOS time: a non-interleaved scan
 * (scan_n != img_n decodes one component's whole plane per scan), or
 * the fused resample failing to initialise.  Geometry (x, y, w2, h2)
 * survives from the frame header; only the arena is re-cut. */
static int rjpeg_plane_ring_undo(rjpeg_jpeg *z)
{
   size_t arena_size = 0;
   size_t offsets_data[4], offsets_linebuf[4];
   uint8_t *arena;
   int i;

   if (!z->plane_ring)
      return 1;

   for (i = 0; i < z->img_n; ++i)
   {
      z->img_comp[i].ring_h2 = z->img_comp[i].h2;
      offsets_data[i] = arena_size;
      arena_size += (size_t)z->img_comp[i].w2 * z->img_comp[i].h2 + 15;
      arena_size = (arena_size + 15) & ~(size_t)15;
      offsets_linebuf[i] = arena_size;
      arena_size += (size_t)z->img_x + 3;
      arena_size = (arena_size + 15) & ~(size_t)15;
   }

   /* The ring's arena goes, its memory reused when it is big enough.
    * Nothing has been decoded into it yet. */
   if (z->comp_arena)
   {
      if (!z->spare_arena)
      {
         z->spare_arena      = z->comp_arena;
         z->spare_arena_size = z->comp_arena_size;
      }
      else
         free(z->comp_arena);
      z->comp_arena      = NULL;
      z->comp_arena_size = 0;
   }

   /* Grayscale's only scan fills its plane. */
   arena = rjpeg_arena_take(z, arena_size, z->img_n != 1);
   if (!arena)
      return 0;

   for (i = 0; i < z->img_n; ++i)
   {
      z->img_comp[i].raw_data  = arena + offsets_data[i];
      z->img_comp[i].data      = (uint8_t*)(((size_t)(arena + offsets_data[i]) + 15) & ~(size_t)15);
      z->img_comp[i].linebuf   = arena + offsets_linebuf[i];
      z->img_comp[i].coeff     = 0;
      z->img_comp[i].raw_coeff = 0;
   }

   z->plane_ring = 0;
   return 1;
}

/* Ask size once. A declined size under rjpeg_set_rows selects
 * whole-image output instead. */
static bool rjpeg_rows_begin(rjpeg_t *rjpeg, const rjpeg_jpeg *j)
{
   const struct rjpeg_rows *rows = rjpeg->rows;

   if (!rows)
      return true;
   if (rjpeg->rows_sized)
      return rjpeg->rows_ok;
   rjpeg->rows_sized = true;
   rjpeg->rows_ok    = false;
   if (rows->size && !rows->size(rows->user, j->img_x, j->img_y))
   {
      if (!rjpeg->rows_soft)
         return false;
      rjpeg->rows      = NULL;
      rjpeg->rows_soft = false;
      return true;
   }
   rjpeg->rows_ok = true;
   return true;
}

/* Initialize the fused iterate+resample state after the header is parsed.
 * Sets up resample contexts and allocates the output buffer. */
static int rjpeg_iterate_init_resample(rjpeg_t *rjpeg)
{
   rjpeg_jpeg *j = rjpeg->iter_j;

   if (!rjpeg_resample_setup(j, rjpeg->iter_res))
      return 0;
   if (!rjpeg_rows_begin(rjpeg, j))
      return 0;

   /* Rows to the caller: there is no image */
   if (!rjpeg->rows)
   {
      /* (size_t) casts: img_x and img_y are uint32_t.  Even with the
       * 0x4000 cap above this only matters on 32-bit hosts, but the
       * cast makes the expression robust against future cap changes. */
      rjpeg->iter_output = (uint8_t *)malloc(
            (size_t)4 * (size_t)j->img_x * (size_t)j->img_y);
      if (!rjpeg->iter_output)
         return 0;
   }

   rjpeg->iter_out_row = 0;
   /* The fusion originally emitted right up to the boundary of the
    * just-decoded MCU row.  The vertical resampler's in_far pointer
    * (line1) crosses that boundary for the last output rows of the
    * span - for 4:2:0, output row 16m+15 interpolates chroma from
    * plane row 8m+8, the first row of the NEXT, not-yet-decoded MCU
    * row - producing wrong pixels on every interior MCU-row seam
    * (the "ystep state bug" this flag was parked over).  Emission now
    * lags one MCU row behind decode, so every plane row the
    * resampler can touch is already written; the final row is
    * flushed when the last MCU row commits. */
   rjpeg->iter_resample_ready = 1;
   return 1;
}

/* One component, not subsampled: its blocks and its MCUs coincide */
#define RJPEG_GREY_1X1(j) (    (j)->img_n == 1 \
                            && (j)->img_comp[0].h == 1 \
                            && (j)->img_comp[0].v == 1)

/* A refinement can touch all 63 AC coefficients. Checkpoint only the
 * current block near a partial frontier, never a row or the whole scan.
 * Even 64 pairs of 16 Huffman and 15 magnitude bits, all byte-stuffed,
 * plus bit-reader lookahead fit inside 512 bytes. */
static int rjpeg_prog_block(rjpeg_jpeg *j, int n, short *block)
{
   int ac = j->spec_start != 0;
   int ha = j->img_comp[n].ha;
   if (j->img_buffer_end == j->img_buffer_true_end
         || j->img_buffer_end - j->img_buffer >= 512)
      return ac ? rjpeg_jpeg_decode_block_prog_ac(j, block, &j->huff_ac[ha], j->fast_ac[ha])
         : rjpeg_jpeg_decode_block_prog_dc(j, block, &j->huff_dc[j->img_comp[n].hd], n);
   else
   {
      short saved[64];
      uint8_t *at = j->img_buffer;
      rjpeg_bitbuf bits = j->code_buffer;
      int count = j->code_bits, eob = j->eob_run, dc = j->img_comp[n].dc_pred;
      int nomore = j->nomore, marker = j->marker, ok;
      size_t bytes = ac ? sizeof(saved) : sizeof(short);
      memcpy(saved, block, bytes);
      ok = ac ? rjpeg_jpeg_decode_block_prog_ac(j, block, &j->huff_ac[ha], j->fast_ac[ha])
         : rjpeg_jpeg_decode_block_prog_dc(j, block, &j->huff_dc[j->img_comp[n].hd], n);
      if (!j->hit_wall) return ok;
      memcpy(block, saved, bytes);
      j->img_buffer = at;
      j->code_buffer = bits;
      j->code_bits = count;
      j->eob_run = eob;
      j->img_comp[n].dc_pred = dc;
      j->nomore = nomore;
      j->marker = (unsigned char)marker;
      return 0;
   }
}

/* For a 4x4 square, pack the four right-hand columns of the
 * first four rows into bits 0..15 and the bottom half into 16..47. */
static INLINE int rjpeg_refinement_bit(int side, int pos)
{
   if (side != 4) return pos;
   return pos < 32 ? (pos >> 3) * 4 + (pos & 7) - 4 : pos - 16;
}

/* Refinement reads a correction bit for each previously nonzero
 * coefficient, even outside the low-frequency square. Reconstruct only
 * the current spectral band. Commit the mask after the block succeeds. */
static int rjpeg_compact_block(rjpeg_jpeg *j, int n, short *stored)
{
   int side = j->block_side;
   short block[64] = {0};
   unsigned short *mask = (unsigned short*)(stored + side * side);
   int k;
   if (!j->spec_start)
   {
      block[0] = stored[0];
      if (!rjpeg_prog_block(j, n, block)) return 0;
      stored[0] = block[0];
      return 1;
   }
   if (!j->succ_high && j->eob_run)
   {
      --j->eob_run;
      return 1;
   }
   if (j->succ_high)
      for (k = j->spec_start; k <= j->spec_end; k++)
      {
         int pos = rjpeg_jpeg_dezigzag[k];
         int x = pos & 7, y = pos >> 3;
         if (x < side && y < side)
            block[pos] = stored[y * side + x];
         else
         {
            int bit = rjpeg_refinement_bit(side, pos);
            if (mask[bit >> 4] & (1u << (bit & 15)))
               block[pos] = 1;
         }
      }
   if (!rjpeg_prog_block(j, n, block)) return 0;
   for (k = j->spec_start; k <= j->spec_end; k++)
   {
      int pos = rjpeg_jpeg_dezigzag[k];
      int x = pos & 7, y = pos >> 3;
      if (x < side && y < side)
         stored[y * side + x] = block[pos];
      else if (block[pos])
      {
         int bit = rjpeg_refinement_bit(side, pos);
         mask[bit >> 4] |= (uint16_t)(1u << (bit & 15));
      }
   }
   return 1;
}

/* Reduced inverse DCT. Each non-DC basis is sqrt(2) times the
 * cosine at the output sample centre in Q12. JPEG scales the two
 * dimensional sum by 1/8 regardless of the output block size. */
static void rjpeg_small_idct(uint8_t *dst, int stride, const short *src,
      const uint8_t *quant, int side, int pitch)
{
   static const int16_t basis[4][4] = {
      {4096, 5352, 4096, 2217}, {4096, 2217, -4096, -5352},
      {4096,-2217,-4096, 5352}, {4096,-5352, 4096, -2217}
   };
   int64_t tmp[4][4];
   int x, y, k;
   if (side == 1)
   {
      *dst = rjpeg_clamp(128 + ((src[0] * quant[0] + 4) >> 3));
      return;
   }
   for (y = 0; y < side; y++)
      for (x = 0; x < side; x++)
      {
         int64_t sum = 0;
         for (k = 0; k < side; k++)
         {
            int b = side == 4 ? basis[x][k] : (x && k ? -4096 : 4096);
            sum += (int64_t)b * src[y * pitch + k] * quant[8 * y + k];
         }
         tmp[y][x] = sum;
      }
   for (y = 0; y < side; y++)
      for (x = 0; x < side; x++)
      {
         int64_t sum = 0;
         for (k = 0; k < side; k++)
         {
            int b = side == 4 ? basis[y][k] : (y && k ? -4096 : 4096);
            sum += tmp[k][x] * b;
         }
         dst[y * stride + x] = rjpeg_clamp(128 + (int)((sum + (1 << 26)) >> 27));
      }
}

/* One block row or 128 blocks, whichever comes first. The cursor always
 * names the next uncommitted block, including inside an interleaved MCU. */
static bool rjpeg_progressive_step(rjpeg_t *r)
{
   rjpeg_jpeg *j = r->iter_j;
   int single = j->scan_n == 1;
   int first = j->order[0];
   int cols = single ? (j->img_comp[first].x + 7) >> 3 : j->img_mcu_x;
   int rows = single ? (j->img_comp[first].y + 7) >> 3 : j->img_mcu_y;
   int budget = 128;
   j->hit_wall = 0;
   while (budget--)
   {
      int n = j->order[r->prog_component];
      int h = single ? 1 : j->img_comp[n].h;
      int v = single ? 1 : j->img_comp[n].v;
      int x = r->prog_col * h + r->prog_block % h;
      int y = r->iter_mcu_row * v + r->prog_block / h;
      short dummy[64];
      short *block = dummy;
      if (x < j->img_comp[n].coeff_w && y < j->img_comp[n].coeff_h)
         block = j->img_comp[n].coeff
            + j->coeff_stride * ((size_t)y * j->img_comp[n].coeff_w + x);
      else
         memset(dummy, 0, sizeof(dummy));
      if (!(j->block_side == 8 ? rjpeg_prog_block(j, n, block)
                               : rjpeg_compact_block(j, n, block)))
      {
         if (j->hit_wall) r->need_more = true;
         else r->iter_state = RJPEG_ITER_ERROR;
         return false;
      }
      if (++r->prog_block < h*v) continue;
      r->prog_block = 0;
      if (++r->prog_component < j->scan_n) continue;
      r->prog_component = 0;
      if (++r->prog_col == cols)
      {
         r->prog_col = 0;
         r->iter_mcu_row++;
      }
      if (r->iter_mcu_row == rows)
      {
         int k;
         if (!j->spec_start)
            for (k = 0; k < j->scan_n; k++)
               r->prog_dc |= 1u << j->order[k];
         else if (j->spec_start <= 9)
         {
            r->prog_ac |= 1u << first;
            if (!first && j->succ_high)
               r->prog_refined = true;
         }
         r->iter_state = RJPEG_ITER_PROG_SCAN;
         return true;
      }
      if (--j->todo == 0)
      {
         r->iter_state = RJPEG_ITER_PROG_RESTART;
         return true;
      }
      if (!r->prog_col) break;
   }
   return true;
}

/* A marker can straddle deliveries. Keep a pending FF separately and
 * never hand a partial length-prefixed segment to a mutating parser. */
static int rjpeg_prog_marker(rjpeg_t *r)
{
   rjpeg_jpeg *j = r->iter_j;
   unsigned budget = 4096;
   if (j->marker != RJPEG_MARKER_NONE)
      r->iter_marker = rjpeg_get_marker(j);
   while (r->iter_marker == RJPEG_MARKER_NONE)
   {
      unsigned c;
      if (!budget--) return 0;
      if (RJPEG_AT_EOF(j)) goto wait;
      c = *j->img_buffer++;
      if (c == 255) r->prog_ff = true;
      else if (!c) r->prog_ff = false;
      else if (r->prog_ff)
      {
         r->iter_marker = c;
         r->prog_ff = false;
      }
      else return -1;
   }
   if (r->iter_marker != JPEG_MARKER_EOI && !RJPEG_RESTART(r->iter_marker))
   {
      size_t left = (size_t)(j->img_buffer_end - j->img_buffer);
      unsigned len;
      if (left < 2) goto wait;
      len = (j->img_buffer[0] << 8) | j->img_buffer[1];
      if (len < 2) return -1;
      if (len > left) goto wait;
   }
   return 1;
wait:
   if (j->img_buffer_end == j->img_buffer_true_end) return -1;
   r->need_more = true;
   return 0;
}

bool rjpeg_iterate_image(rjpeg_t *rjpeg)
{
   rjpeg_jpeg *j;

   if (!rjpeg || !rjpeg->iter_started)
      return false;

   j = rjpeg->iter_j;
   if (!j)
      return false;

   /* Clear the wall flag on entry: it is set again only if this call
    * actually stalls at the resident frontier.  Otherwise a stale flag
    * from a prior wall would survive into the completion path and make
    * a finished decode look like it still needs bytes. */
   rjpeg->need_more = false;

   switch (rjpeg->iter_state)
   {
      case RJPEG_ITER_PARSE_HEADER:
      {
         /* Phase 1: Parse the JPEG header and all markers up to the
          * first SOS, allocate component buffers, then set up for
          * entropy decode.  This is typically fast (<100 µs) so we
          * do it in one shot. */
         int m;

         for (m = 0; m < 4; m++)
         {
            j->img_comp[m].raw_data  = NULL;
            j->img_comp[m].raw_coeff = NULL;
         }
         j->restart_interval = 0;

         if (!rjpeg_decode_jpeg_header(j, RJPEG_SCAN_LOAD))
         {
            rjpeg->iter_state = RJPEG_ITER_ERROR;
            return false;
         }

         /* Get the first marker after the header */
         rjpeg->iter_marker = rjpeg_get_marker(j);

         if (j->progressive)
         {
            rjpeg->iter_state  = RJPEG_ITER_PROG_SCAN;
            return true; /* more work — start processing scans */
         }

         /* Baseline: find SOS, parse it, prepare for MCU-row iteration */
         m = rjpeg->iter_marker;
         while (m != JPEG_MARKER_SOS)
         {
            if (m == JPEG_MARKER_EOI || RJPEG_AT_EOF(j))
            {
               rjpeg->iter_state = RJPEG_ITER_ERROR;
               return false;
            }
            if (!rjpeg_process_marker(j, m))
            {
               rjpeg->iter_state = RJPEG_ITER_ERROR;
               return false;
            }
            m = rjpeg_get_marker(j);
         }

         if (!rjpeg_process_scan_header(j))
         {
            rjpeg->iter_state = RJPEG_ITER_ERROR;
            return false;
         }

         rjpeg_jpeg_reset(j);
         rjpeg->iter_mcu_row = 0;

         /* For non-interleaved single-component scans, fall back
          * to the monolithic path. A
          * single-component scan uses the non-interleaved MCU geometry
          * (one block per MCU) that the per-MCU-row driver does not
          * speak.  The monolithic parser writes whole-plane addresses,
          * so the fusion must stand down and any plane ring must be
          * reverted first.  A grayscale image of 1x1 sampling is the
          * exception: its one component's blocks are its MCUs either
          * way, in the same order, so the per-MCU-row driver decodes it
          * as it is, and the fusion emits it a row at a time. */
         if (j->scan_n == 1 && !RJPEG_GREY_1X1(j))
         {
            rjpeg->iter_resample_ready = 0;
            if (j->plane_ring && !rjpeg_plane_ring_undo(j))
            {
               rjpeg->iter_state = RJPEG_ITER_ERROR;
               return false;
            }
            /* The monolithic entropy path has no resident-frontier
             * awareness.  If a prefix caller set avail below the full
             * length, the buffer is still partial: yield need_more so
             * the caller feeds the rest before this one-shot decode
             * runs.  (rjpeg_header_ready already steers single-component
             * scans away from early start, so this is a safety net.) */
            if (j->img_buffer_end < j->img_buffer_true_end)
            {
               rjpeg->need_more = true;
               return false;
            }
            if (!rjpeg_parse_entropy_coded_data(j))
            {
               rjpeg->iter_state = RJPEG_ITER_ERROR;
               return false;
            }
            /* Check for trailing markers / EOI */
            {
               int mx = rjpeg_get_marker(j);
               while (mx != JPEG_MARKER_EOI && !RJPEG_AT_EOF(j))
               {
                  if (mx == JPEG_MARKER_SOS)
                  {
                     /* Multi-scan baseline is unusual but handle it.
                      * Not under a plane ring though: earlier spans
                      * have been recycled and a further scan cannot
                      * be decoded over them (the fused output is
                      * already complete at this point). */
                     if (j->plane_ring)
                        break;
                     if (!rjpeg_process_scan_header(j))
                        break;
                     if (!rjpeg_parse_entropy_coded_data(j))
                        break;
                  }
                  else
                  {
                     if (!rjpeg_process_marker(j, mx))
                        break;
                  }
                  mx = rjpeg_get_marker(j);
               }
            }
            rjpeg->iter_state = RJPEG_ITER_DONE;
            return false;
         }

         /* Exclude APP segments and tables from the row refill estimate.
          * This cursor advances only when an entire MCU row commits. */
         rjpeg->row_start = (size_t)(j->img_buffer - j->img_buffer_original);
         rjpeg->row_bytes_est = rjpeg->stall_at = 0;
         rjpeg->iter_state = RJPEG_ITER_ENTROPY_ROWS;

         /* Initialize fused resample so we can process output rows
          * as MCU-rows complete, overlapping entropy+resample.
          * Progressive never enters ENTROPY_ROWS (scans go through
          * PROG_SCAN / FINISH_PROG and need full coefficient planes),
          * so arming it there would only allocate the output buffer
          * early for nothing.  The fusion (and with it the plane
          * ring) also requires the single interleaved scan: a
          * non-interleaved scan decodes one component's whole plane
          * before the others exist, which neither the per-MCU-row
          * emitter nor a three-span ring can serve. */
         if (      !rjpeg->iter_resample_ready
               &&  !j->progressive
               &&  (j->img_n > 1 || RJPEG_GREY_1X1(j))
               &&   j->scan_n == j->img_n)
            rjpeg_iterate_init_resample(rjpeg);
         if (!rjpeg->iter_resample_ready && j->plane_ring)
         {
            /* Fusion is not running (unsupported scan layout, or its
             * setup failed): the sequential fallback needs whole
             * planes. */
            if (!rjpeg_plane_ring_undo(j))
            {
               rjpeg->iter_state = RJPEG_ITER_ERROR;
               return false;
            }
         }

         return true; /* more work to do */
      }

      case RJPEG_ITER_ENTROPY_ROWS:
      {
         /* Resume throttle: a stalled row is retried from scratch, so
          * retrying after only a sliver of new data repeats the whole
          * row decode and starves again a few bytes later.  Wait until
          * enough fresh bytes have arrived to plausibly finish it. */
         if (     rjpeg->stall_at != 0
               && j->img_buffer_end < j->img_buffer_true_end)
         {
            size_t need = rjpeg->row_bytes_est;
            /* Until a row has committed we have no estimate; fall back
             * to requiring any forward progress. */
            if (need == 0)
               need = 1;
            if (rjpeg->avail_len < rjpeg->stall_at + need)
            {
               rjpeg->need_more = true;
               return false;
            }
         }
         /* Phase 2: Decode one MCU-row per call.
          * This is the key yield point that makes JPEG non-blocking. */
         if (rjpeg->iter_mcu_row >= j->img_mcu_y)
         {
            /* All MCU rows done -- consume remaining markers to EOI */
            if (j->marker == RJPEG_MARKER_NONE)
            {
               /* Scan for next marker: direct pointer access avoids
                * redundant AT_EOF + get8 bounds checks. */
               uint8_t *p   = j->img_buffer;
               uint8_t *end = j->img_buffer_end;
               while (p < end)
               {
                  uint8_t x = *p++;
                  if (x == 0xFF && p < end)
                  {
                     uint8_t c = *p++;
                     if (c != 0)
                     {
                        j->marker = c;
                        break;
                     }
                  }
                  else if (x != 0)
                     break; /* junk, but tolerate it */
               }
               j->img_buffer = p;
            }
            rjpeg->iter_state = RJPEG_ITER_DONE;
            return false; /* iteration complete */
         }

         /* Prefix decoding: before decoding this MCU row, snapshot the
          * entropy state the row will mutate.  The row is a pure
          * function of this snapshot plus the resident bytes, so if the
          * decode runs into the resident frontier (hit_wall) we can
          * restore the snapshot exactly and retry the same row once
          * more of the file has arrived.  The component pixel writes for
          * an un-committed row are simply overwritten on the retry.
          *
          * Cheap: a handful of scalars plus four DC predictors, saved
          * once per MCU row (img_mcu_y times), not per block.  When the
          * whole buffer is resident hit_wall never fires and the
          * snapshot is dead weight the branch predictor hides. */
         if (j->img_buffer_end < j->img_buffer_true_end)
         {
            uint8_t *save_buf   = j->img_buffer;
            rjpeg_bitbuf save_cbuf  = j->code_buffer;
            int      save_cbits = j->code_bits;
            int      save_nomore= j->nomore;
            unsigned char save_marker = j->marker;
            int      save_todo  = j->todo;
            int      save_eob   = j->eob_run;
            int      save_dc0   = j->img_comp[0].dc_pred;
            int      save_dc1   = j->img_comp[1].dc_pred;
            int      save_dc2   = j->img_comp[2].dc_pred;
            int      save_dc3   = j->img_comp[3].dc_pred;

            j->hit_wall = 0;

            if (!rjpeg_parse_entropy_one_mcu_row_interleaved(
                     j, rjpeg->iter_mcu_row))
            {
               /* A genuine decode error, unless it was only the wall:
                * on the wall, restore and ask for more. */
               if (j->hit_wall)
               {
                  j->img_buffer          = save_buf;
                  j->code_buffer         = save_cbuf;
                  j->code_bits           = save_cbits;
                  j->nomore              = save_nomore;
                  j->marker              = save_marker;
                  j->todo                = save_todo;
                  j->eob_run             = save_eob;
                  j->img_comp[0].dc_pred = save_dc0;
                  j->img_comp[1].dc_pred = save_dc1;
                  j->img_comp[2].dc_pred = save_dc2;
                  j->img_comp[3].dc_pred = save_dc3;
                  rjpeg->need_more       = true;
                  rjpeg->stall_at        = rjpeg->avail_len;
                  return false;   /* yield: caller feeds and re-enters */
               }
               rjpeg->iter_state = RJPEG_ITER_ERROR;
               return false;
            }

            /* The row completed without erroring, but the refill may
             * still have touched the wall on its final speculative
             * grow (code_bits padded past the last real byte).  If the
             * cursor ended at the frontier with the file continuing,
             * the row's tail bits may be padding: roll back and retry
             * so the row is never committed from un-arrived bytes. */
            if (j->hit_wall)
            {
               j->img_buffer          = save_buf;
               j->code_buffer         = save_cbuf;
               j->code_bits           = save_cbits;
               j->nomore              = save_nomore;
               j->marker              = save_marker;
               j->todo                = save_todo;
               j->eob_run             = save_eob;
               j->img_comp[0].dc_pred = save_dc0;
               j->img_comp[1].dc_pred = save_dc1;
               j->img_comp[2].dc_pred = save_dc2;
               j->img_comp[3].dc_pred = save_dc3;
               rjpeg->need_more       = true;
               rjpeg->stall_at        = rjpeg->avail_len;
               return false;
            }
         }
         else
         {
            /* The whole file is here now, but the row may be the retry
             * of one that stalled at the frontier: hit_wall is still set
             * from that attempt, and every block decode reads it as a
             * stall, failing the row - and with it the image - for good.
             * Nothing can stall any more, so it is clear. */
            j->hit_wall = 0;
            if (!rjpeg_parse_entropy_one_mcu_row_interleaved(
                     j, rjpeg->iter_mcu_row))
            {
               rjpeg->iter_state = RJPEG_ITER_ERROR;
               return false;
            }
         }

         rjpeg->need_more   = false;
         {
            /* Bytes this row consumed; keep a simple running maximum so
             * the throttle errs toward waiting rather than thrashing. */
            size_t used = (size_t)(j->img_buffer - j->img_buffer_original);
            if (used > rjpeg->row_start)
            {
               size_t got = used - rjpeg->row_start;
               if (got > rjpeg->row_bytes_est)
                  rjpeg->row_bytes_est = got;
            }
            rjpeg->row_start = used;
         }
         rjpeg->stall_at    = 0;   /* row committed: no pending stall */
         rjpeg->iter_mcu_row++;

         /* Fused resample, one MCU row behind decode: the vertical
          * resampler's in_far row for the tail of a span is the first
          * plane row of the FOLLOWING MCU row, so a span is only
          * emitted once the row after it has been decoded.  The data
          * read is then at worst one MCU row old - still
          * cache-resident - and every plane row touched is valid.
          * When the LAST MCU row commits there is no following row to
          * wait for and the remainder is flushed to img_y (in_far's
          * advance is bounded by comp.y at the image edge). */
         if (rjpeg->iter_resample_ready
               && (rjpeg->iter_output || rjpeg->rows))
         {
            unsigned max_row;
            rjpeg->iter_rgba_used = rjpeg->supports_rgba;
            if (rjpeg->iter_mcu_row >= j->img_mcu_y)
               max_row = j->img_y;
            else if (rjpeg->iter_mcu_row > 0)
               max_row = (rjpeg->iter_mcu_row - 1) * j->img_v_max * 8;
            else
               max_row = 0;
            if (max_row > j->img_y)
               max_row = j->img_y;
            if (!rjpeg_output_rows(rjpeg->iter_j, rjpeg->iter_res, rjpeg->iter_output,
                  &rjpeg->iter_out_row, max_row, rjpeg->supports_rgba,
                  rjpeg))
            {
               rjpeg->iter_state = RJPEG_ITER_ERROR;
               return false;
            }
         }

         if (rjpeg->iter_mcu_row >= j->img_mcu_y)
         {
            /* Last row -- handle trailing data */
            if (j->marker == RJPEG_MARKER_NONE)
            {
               uint8_t *p   = j->img_buffer;
               uint8_t *end = j->img_buffer_end;
               while (p < end)
               {
                  uint8_t x = *p++;
                  if (x == 0xFF && p < end)
                  {
                     uint8_t c = *p++;
                     if (c != 0) { j->marker = c; break; }
                  }
                  else if (x != 0)
                     break;
               }
               j->img_buffer = p;
            }
            rjpeg->iter_state = RJPEG_ITER_DONE;
            return false;
         }

         return true; /* more MCU rows remain */
      }

      case RJPEG_ITER_PROG_BLOCKS:
         return rjpeg_progressive_step(rjpeg);

      case RJPEG_ITER_PROG_RESTART:
      case RJPEG_ITER_PROG_SCAN:
      {
         int status = rjpeg_prog_marker(rjpeg);
         int m = rjpeg->iter_marker;
         if (!status) return !rjpeg->need_more;
         if (status < 0) goto prog_error;
         rjpeg->iter_marker = RJPEG_MARKER_NONE;
         if (rjpeg->iter_state == RJPEG_ITER_PROG_RESTART)
         {
            if (!RJPEG_RESTART(m)) goto prog_error;
            rjpeg_jpeg_reset(j);
            rjpeg->iter_state = RJPEG_ITER_PROG_BLOCKS;
            return true;
         }
         if (m == JPEG_MARKER_EOI)
         {
            if (!rjpeg_has_quantization_tables(j))
            {
               rjpeg->iter_state = RJPEG_ITER_ERROR;
               return false;
            }
            /* Entropy traversal uses original dimensions until EOI. */
            if (j->block_side < 8)
            {
               int n, d = 8 / j->block_side;
               j->img_x = (j->img_x + d - 1) / d;
               j->img_y = (j->img_y + d - 1) / d;
               for (n = 0; n < j->img_n; n++)
               {
                  j->img_comp[n].x = (j->img_comp[n].x + d - 1) / d;
                  j->img_comp[n].y = (j->img_comp[n].y + d - 1) / d;
               }
            }
            /* All scans consumed - transition to IDCT phase, which
             * emits the output as it goes (see FINISH_PROG): the
             * planes may be ring-sized, so there is no later pass that
             * could read them whole. */
            if (!rjpeg->iter_resample_ready
                  && !rjpeg_iterate_init_resample(rjpeg))
            {
               rjpeg->iter_state = RJPEG_ITER_ERROR;
               return false;
            }
            rjpeg->iter_finish_comp = 0;
            rjpeg->iter_finish_row  = 0;
            rjpeg->iter_state       = RJPEG_ITER_FINISH_PROG;
            return true;
         }

         if (m != JPEG_MARKER_SOS)
         {
            if (!rjpeg_process_marker(j, m)) goto prog_error;
            return true;
         }
         if (!rjpeg_process_scan_header(j) || (j->scan_n > 1 && j->spec_start))
            goto prog_error;
         rjpeg_jpeg_reset(j);
         rjpeg->iter_mcu_row = 0;
         rjpeg->prog_col = rjpeg->prog_component = rjpeg->prog_block = 0;
         rjpeg->iter_state = RJPEG_ITER_PROG_BLOCKS;
         return true;
prog_error:
         rjpeg->iter_state = RJPEG_ITER_ERROR;
         return false;
      }

      /* -----------------------------------------------------------
       * Progressive finish phase: dequant + IDCT
       *
       * After all scans are decoded, the coefficient buffer holds
       * the full DCT data.  We run the fused dequant+IDCT one
       * component block-row at a time, yielding between rows.
       *
       * For a 1080p 4:2:0 image this gives ~135 Y rows + ~68 Cb
       * rows + ~68 Cr rows = ~271 yield points, each processing
       * one row of 8×8 blocks (~40-80 µs per row).
       * ----------------------------------------------------------- */
      case RJPEG_ITER_FINISH_PROG:
      {
         /* One MCU row per call, across every component: dequantise
          * and inverse-transform its block rows into the (ring) planes,
          * then emit the output rows that are now complete - one MCU
          * row behind, as the baseline fusion does, because the
          * vertical resampler's far row for the tail of a span is the
          * first plane row of the next.  The planes never exist whole
          * and are never read back cold in a separate resample pass;
          * rjpeg_process_image finds the output already made. */
         int side = j->block_side;
         int m = rjpeg->iter_finish_row;
         int n;

         if (m < j->img_mcu_y)
         {
            unsigned max_row;
            for (n = 0; n < j->img_n; ++n)
            {
               int v   = j->img_comp[n].v;
               int wb  = (j->img_comp[n].x + side - 1) / side;
               int hb  = (j->img_comp[n].y + side - 1) / side;
               int br  = m * v;
               int end = br + v < hb ? br + v : hb;
               for (; br < end; ++br)
               {
                  uint8_t *dst = j->img_comp[n].data
                     + (size_t)j->img_comp[n].w2
                     * (size_t)((br * side) % j->img_comp[n].ring_h2);
                  const short *src = j->img_comp[n].coeff
                     + (size_t)j->coeff_stride * ((size_t)br * j->img_comp[n].coeff_w);
                  int i;
                  if (side < 8)
                  {
                     for (i = 0; i < wb; ++i)
                        rjpeg_small_idct(dst + i * side, j->img_comp[n].w2,
                              src + j->coeff_stride * i,
                              j->dequant[j->img_comp[n].tq], side, side);
                     continue;
                  }
                  for (i = 0; i < wb; ++i)
                     j->dequant_idct_block_kernel(dst + i * 8,
                           j->img_comp[n].w2, (short*)src + 64 * i,
                           j->dequant[j->img_comp[n].tq]);
               }
            }
            rjpeg->iter_finish_row = ++m;

            rjpeg->iter_rgba_used = rjpeg->supports_rgba;
            if (m >= j->img_mcu_y)
               max_row = j->img_y;
            else
               max_row = (unsigned)(m - 1) * j->img_v_max * side;
            if (max_row > j->img_y)
               max_row = j->img_y;
            if (!rjpeg_output_rows(j, rjpeg->iter_res, rjpeg->iter_output,
                  &rjpeg->iter_out_row, max_row, rjpeg->supports_rgba,
                  rjpeg))
            {
               rjpeg->iter_state = RJPEG_ITER_ERROR;
               return false;
            }
            if (m < j->img_mcu_y)
               return true; /* yield after each MCU row */
         }

         /* All components finished */
         rjpeg->iter_state = RJPEG_ITER_DONE;
      }
      break;

      case RJPEG_ITER_DONE:
      case RJPEG_ITER_ERROR:
      default:
         break;
   }

   return false;
}

int rjpeg_process_image(rjpeg_t *rjpeg, void **buf_data,
      size_t size, unsigned *width, unsigned *height,
      bool supports_rgba)
{
   if (!rjpeg)
      return IMAGE_PROCESS_ERROR;

   /* A row sink may already have consumed part of the image. Never
    * replay those rows through the synchronous fallback on failure. */
   if (rjpeg->rows && rjpeg->rows_sized && !rjpeg->rows_ok)
      return IMAGE_PROCESS_ERROR;

   /* Latch for the kernel callsites below. */
   rjpeg->supports_rgba = supports_rgba;

   /* -----------------------------------------------------------
    * Phase 0 -- DECODE: either use the already-decoded data from
    * the iterative path (rjpeg_iterate_image), or fall back to
    * the monolithic decode for the synchronous caller.
    * Then set up resample state for incremental row processing.
    * ----------------------------------------------------------- */
   if (!rjpeg->process)
   {
      rjpeg_jpeg    *j    = NULL;
      struct rjpeg_process *proc = (struct rjpeg_process*)calloc(1, sizeof(*proc));
      if (!proc)
         return IMAGE_PROCESS_ERROR;

      if (rjpeg->iter_started
            && rjpeg->iter_state == RJPEG_ITER_DONE
            && rjpeg->iter_j)
      {
         /* Iterative path completed -- reuse its decode state.
          * Transfer ownership from rjpeg->iter_j to proc->j. */
         j             = rjpeg->iter_j;
         rjpeg->iter_j = NULL;

         /* rjpeg_set_rows, and the fusion emitted every row: done,
          * with no image to hand over. */
         if (     rjpeg->iter_resample_ready && rjpeg->rows
               && rjpeg->iter_out_row >= j->img_y)
         {
            *buf_data = NULL;
            *width    = j->img_x;
            *height   = j->img_y;
            rjpeg->rows       = NULL;
            rjpeg->rows_soft  = false;
            rjpeg_cleanup_jpeg(j);
            free(j);
            free(proc);
            return IMAGE_PROCESS_END;
         }

         /* If the fused iterate+resample already produced the BGRA
          * output, skip the entire resample phase. */
         if (rjpeg->iter_resample_ready && rjpeg->iter_output
               && rjpeg->iter_out_row >= j->img_y)
         {
            /* The fusion ran before this call latched supports_rgba,
             * so it emitted with the default order.  If the caller
             * wants the other one, swap R and B in place - one warm
             * pass, and only on the mismatching configuration. */
            if (rjpeg->iter_rgba_used != supports_rgba)
            {
               uint8_t *p   = rjpeg->iter_output;
               uint8_t *end = p + (size_t)4 * j->img_x * j->img_y;
#ifdef MSB_FIRST
               p++;   /* the words' bytes are A, R, G, B */
#endif
               for (; p < end; p += 4)
               {
                  uint8_t t = p[0];
                  p[0]      = p[2];
                  p[2]      = t;
               }
            }
            *buf_data = rjpeg->iter_output;
            *width  = j->img_x;
            *height = j->img_y;
            rjpeg->iter_output = NULL; /* transfer ownership */

            rjpeg_cleanup_jpeg(j);
            free(j);
            free(proc);
            return IMAGE_PROCESS_END;
         }

         /* Set the buffer end pointer if the iterative path
          * didn't have it (start() is called before size is known
          * via set_buf_ptr, but the buffer was already set). */
         if (!j->img_buffer_end || j->img_buffer_end == j->img_buffer_original)
            j->img_buffer_end = (uint8_t*)rjpeg->buff_data + size;
      }
      else
      {
         /* Synchronous fallback -- do the full decode now.
          * This path is used by image_texture_load_internal()
          * which calls iterate in a tight loop anyway.
          *
          * The monolithic decoder reads the whole entropy stream in
          * one pass with no resident-frontier awareness, so it must
          * only run over a fully resident buffer.  If a prefix caller
          * set avail below the full length and the iterative decode
          * has not completed, the buffer is still partial: refuse
          * rather than read past the frontier. */
         if (rjpeg->avail_set && rjpeg->avail_len < rjpeg->buff_len)
         {
            free(proc);
            return IMAGE_PROCESS_ERROR;
         }

         j = (rjpeg_jpeg*)malloc(sizeof(*j));
         if (!j)
         {
            free(proc);
            return IMAGE_PROCESS_ERROR;
         }
         j->cms = NULL;

         /* Zero only fields that need init */
         memset(j->img_comp, 0, sizeof(j->img_comp));
         j->code_bits = 0; j->code_buffer = 0;
         j->nomore = 0; j->progressive = 0;
         j->scan_n = 0; j->eob_run = 0;
         j->marker = RJPEG_MARKER_NONE;
         j->restart_interval = 0; j->todo = 0;
         j->huff_dc_defined = 0; j->huff_ac_defined = 0;
         j->dequant_defined = 0;
         j->comp_arena = NULL; j->comp_arena_size = 0;
         j->spare_arena = NULL; j->spare_arena_size = 0;
         j->plane_ring = 0;   /* monolithic: full planes required */

         /* Context fields embedded in j */
         j->img_buffer          = (uint8_t*)rjpeg->buff_data;
         j->img_buffer_original = (uint8_t*)rjpeg->buff_data;
         j->img_buffer_end      = (uint8_t*)rjpeg->buff_data + size;
         /* The prefix-decoding fields were only ever initialised on
          * the iterative path; this malloc-init list predates them.
          * Uninitialised hit_wall read in every entropy block decode
          * (flagged by valgrind on the pre-change code too) - benign
          * or fatal purely by heap-layout luck.  The monolithic path
          * runs over a fully resident buffer, so the frontier is the
          * end and no wall is ever hit. */
         j->img_buffer_true_end = j->img_buffer_end;
         j->hit_wall            = 0;

         rjpeg_setup_jpeg(j);

         j->img_n            = 0;
         j->app14_transform  = -1;   /* no Adobe APP14 seen yet */
         j->jfif             = 0;
         j->rgb              = 0;
         rjpeg_icc_reset(j);

         if (!rjpeg_decode_jpeg_image(j))
         {
            rjpeg_cleanup_jpeg(j);
            free(j);
            free(proc);
            return IMAGE_PROCESS_ERROR;
         }
      }

      proc->j = j;

      if (!rjpeg_resample_setup(j, proc->res_comp))
      {
         rjpeg_process_free(proc);
         return IMAGE_PROCESS_ERROR;
      }

      if (!rjpeg_rows_begin(rjpeg, j))
      {
         rjpeg_process_free(proc);
         return IMAGE_PROCESS_ERROR;
      }

      /* Allocate output buffer (always 4 bytes per pixel), unless the
       * rows go to rjpeg_set_rows's caller */
      if (!rjpeg->rows)
      {
         proc->output = (uint8_t *) malloc(
               (size_t)4 * (size_t)j->img_x * (size_t)j->img_y);
         if (!proc->output)
         {
            rjpeg_process_free(proc);
            return IMAGE_PROCESS_ERROR;
         }
      }

      proc->cur_row     = 0;
      proc->phase       = RJPEG_PHASE_RESAMPLE;

      *width            = j->img_x;
      *height           = j->img_y;

      rjpeg->process    = proc;

      return IMAGE_PROCESS_NEXT;
   }

   /* -----------------------------------------------------------
    * Phase 1 -- RESAMPLE: process a batch of output rows per call.
    * Chroma upsampling + YCbCr-to-RGB conversion.
    * Batching amortises per-call overhead while still giving the
    * caller regular yield points.
    * ----------------------------------------------------------- */
   if (rjpeg->process->phase == RJPEG_PHASE_RESAMPLE)
   {
      struct rjpeg_process *proc = rjpeg->process;
      rjpeg_jpeg           *z    = proc->j;

      *width  = z->img_x;
      *height = z->img_y;

      /* Emit a bounded batch of rows through the shared pipeline.
       * 8 rows at ~6 us/row (1080p) ~ 50 us per call - well within any
       * frame budget while cutting the call count from ~1080 to ~135
       * for 1080p images. */
      if (!rjpeg_output_rows(z, proc->res_comp, proc->output,
            &proc->cur_row, proc->cur_row + RJPEG_ROWS_PER_CALL,
            rjpeg->supports_rgba, rjpeg))
      {
         rjpeg_process_free(proc);
         rjpeg->process = NULL;
         return IMAGE_PROCESS_ERROR;
      }

      if (proc->cur_row < z->img_y)
         return IMAGE_PROCESS_NEXT;

      /* All rows resampled -- YCbCr conversion already wrote BGRA
       * (ARGB as uint32), so no swizzle pass is needed.
       * Free decode buffers and hand off the pixel buffer. */
      rjpeg_cleanup_jpeg(z);

      /* Transfer ownership of the pixel buffer to the caller (NULL
       * when the rows went to rjpeg_set_rows's caller) */
      *buf_data     = proc->output;
      proc->output  = NULL; /* prevent rjpeg_process_free from freeing it */
      rjpeg->rows      = NULL;
      rjpeg->rows_soft = false;

      /* Clean up the process state */
      rjpeg_process_free(rjpeg->process);
      rjpeg->process = NULL;

      return IMAGE_PROCESS_END;
   }

   return IMAGE_PROCESS_ERROR;
}

/* Declare the output byte order before iteration starts.  The fused
 * iterate+resample emits final pixels during rjpeg_iterate_image,
 * long before rjpeg_process_image latches supports_rgba from its
 * caller; without this the fusion emits the default (BGRA) and a
 * caller wanting RGBA pays a full cold repair pass over the output.
 * The task pipeline knows the video driver's preference at setup, so
 * it can hand it over here. */
void rjpeg_set_rows(rjpeg_t *rjpeg, const struct rjpeg_rows *rows)
{
   if (!rjpeg || rjpeg->process || rjpeg->iter_j)
      return;
   rjpeg->rows       = rows;
   rjpeg->rows_soft  = rows != NULL;
   rjpeg->rows_sized = false;
}

void rjpeg_set_thumbnail_cap(rjpeg_t *rjpeg, unsigned cap)
{
   if (rjpeg && !rjpeg->iter_j && !rjpeg->process)
      rjpeg->thumbnail_cap = cap;
}

void rjpeg_set_out_rgba(rjpeg_t *rjpeg, bool rgba)
{
   if (rjpeg)
      rjpeg->supports_rgba = rgba;
}

bool rjpeg_set_buf_ptr(rjpeg_t *rjpeg, void *data, size_t len)
{
   if (!rjpeg)
      return false;

   rjpeg->buff_data = (uint8_t*)data;
   rjpeg->buff_len  = len;
   /* Default: whole buffer resident.  A prefix caller lowers this via
    * rjpeg_set_avail after set_buf_ptr. */
   if (!rjpeg->avail_set)
      rjpeg->avail_len = len;
   rjpeg->need_more = false;

   return true;
}

/* Prefix decoding: declare how many bytes from buff_data are resident.
 * Monotonic, clamped to buff_len.  While the resident frontier is below
 * buff_len, the entropy decoder yields at the frontier with
 * rjpeg_need_more() true instead of decoding past it; raise avail and
 * iterate again.  Never calling this leaves the whole buffer resident
 * (classic behaviour). */
void rjpeg_set_avail(rjpeg_t *rjpeg, size_t avail)
{
   if (!rjpeg)
      return;
   if (avail > rjpeg->buff_len)
      avail = rjpeg->buff_len;
   if (!rjpeg->avail_set)
   {
      rjpeg->avail_set = true;
      rjpeg->avail_len = avail;
   }
   else if (avail > rjpeg->avail_len)   /* monotonic: bytes never un-arrive */
      rjpeg->avail_len = avail;

   /* Push the new frontier into the live decode context if a decode is
    * already running (the read progresses during iteration). */
   if (rjpeg->iter_j)
      rjpeg->iter_j->img_buffer_end =
            (uint8_t*)rjpeg->buff_data + rjpeg->avail_len;
}

bool rjpeg_need_more(const rjpeg_t *rjpeg)
{
   return rjpeg ? rjpeg->need_more : false;
}

size_t rjpeg_consumed_pinned(const rjpeg_t *r, size_t *lo, size_t *hi)
{
   const rjpeg_jpeg *j;
   size_t at;
   unsigned i;
   bool pin = lo && hi && !*hi;
   if (!r || !r->iter_started || !(j = r->iter_j))
      return 0;
   if (!j->progressive)
   {
      /* A stalled row restores its bit buffer, predictors and input
       * cursor. Only the bytes before that checkpoint are disposable.
       * The fused path has already consumed any borrowed ICC chunks. */
      if (!r->iter_resample_ready || (r->iter_state != RJPEG_ITER_ENTROPY_ROWS
               && r->iter_state != RJPEG_ITER_DONE))
         return 0;
      return r->row_start;
   }
   at = (size_t)(j->img_buffer - j->img_buffer_original);
   if (r->iter_resample_ready)
   {
      /* The transform now owns all it needs from the profile. */
      if (lo && hi) *lo = *hi = 0;
      return at;
   }
   for (i = 0; i < j->icc_count; i++)
   {
      size_t start, end;
      if (!j->icc_at[i]) continue;
      start = (size_t)(j->icc_at[i] - j->img_buffer_original);
      end = start + j->icc_len[i];
      if (pin)
      {
         /* Sequence numbers need not follow file order. */
         if (!*hi || start < *lo) *lo = start;
         if (end > *hi) *hi = end;
      }
      else if (!lo || !hi || start < *lo || end > *hi)
      {
         /* Never grow a pin across pages already discarded. Keep
          * later APP2 segments in the moving window instead. */
         if (start < at) at = start;
      }
   }
   return at;
}

size_t rjpeg_consumed(const rjpeg_t *r)
{
   return rjpeg_consumed_pinned(r, NULL, NULL);
}

unsigned rjpeg_preview_stage(const rjpeg_t *r)
{
   const rjpeg_jpeg *j;
   if (!r || !(j = r->iter_j)
         || (r->iter_state != RJPEG_ITER_PROG_SCAN
            && r->iter_state != RJPEG_ITER_PROG_BLOCKS
            && r->iter_state != RJPEG_ITER_PROG_RESTART)
         || (j->img_n != 1 && j->img_n != 3)
         || r->prog_dc != (1u << j->img_n) - 1
         || !rjpeg_has_quantization_tables(j))
      return 0;
   /* DC stays stable during AC scans. Never sample partially updated
    * AC coefficients, or a DC scan still in progress. */
   if (r->iter_state != RJPEG_ITER_PROG_SCAN)
      return j->spec_start ? 1 : 0;
   if (!(r->prog_ac & 1) || j->block_side == 1) return 1;
   if (r->prog_refined) return 4;
   if (j->img_n == 3 && r->prog_ac == 7) return 3;
   return 2;
}

bool rjpeg_preview(const rjpeg_t *r, uint32_t *dst, unsigned *w, unsigned *h)
{
   const rjpeg_jpeg *j;
   unsigned x, y, scale, side, stage = rjpeg_preview_stage(r);
   int rgb;
   if (!stage || !w || !h) return false;
   j = r->iter_j;
   side = stage == 1 ? 1 : stage == 2 ? 2 : 4;
   if (side > (unsigned)j->block_side) side = j->block_side;
   /* Avoid a 4x4 transform when at most two samples per block fit. */
   if (side == 4 && (j->img_x > 2048 || j->img_y > 2048))
      side = 2;
   scale = 8 / side;
   while (j->img_x > 512 * scale || j->img_y > 512 * scale)
      scale++;
   *w = (j->img_x + scale - 1) / scale;
   *h = (j->img_y + scale - 1) / scale;
   if (!dst) return true;
   rgb = rjpeg_is_rgb(j);
   for (y = 0; y < *h; y++)
   {
      /* One transformed block per component, reused along the row.
       * The full coefficient planes and final output remain untouched. */
      uint8_t samples[3][16];
      size_t last[3] = { (size_t)-1, (size_t)-1, (size_t)-1 };
      for (x = 0; x < *w; x++, dst++)
      {
         int n;
         uint8_t c[3];
         for (n = 0; n < j->img_n; n++)
         {
            unsigned sx = x * scale * j->img_comp[n].h / j->img_h_max;
            unsigned sy = y * scale * j->img_comp[n].v / j->img_v_max;
            size_t i = (size_t)(sy / 8) * j->img_comp[n].coeff_w + sx / 8;
            if (i != last[n])
            {
               const short *src = j->img_comp[n].coeff + j->coeff_stride * i;
               rjpeg_small_idct(samples[n], side, src,
                     j->dequant[j->img_comp[n].tq], side, j->block_side);
               last[n] = i;
            }
            c[n] = samples[n][((sy % 8) * side / 8) * side + (sx % 8) * side / 8];
         }
         if (j->img_n == 1)
            *dst = 0xff000000u | c[0] * 0x010101u;
         else if (rgb)
            *dst = 0xff000000u | c[r->supports_rgba ? 0 : 2]
                  | (c[1] << 8) | (c[r->supports_rgba ? 2 : 0] << 16);
         else
         {
            rjpeg_YCbCr_to_RGB_row((uint8_t*)dst, c, c+1, c+2, 1, 4, r->supports_rgba);
#ifdef MSB_FIRST
            rjpeg_row_words(dst, 1);
#endif
         }
      }
   }
   return true;
}

/* Prefix early-start gate: return true once the resident bytes contain
 * the whole JPEG header - SOI through the SOS marker and its segment -
 * so the one-shot header parse in rjpeg_start/iterate can run without
 * hitting the frontier.  Walk the marker segments by length from SOI;
 * SOS reached with its 2-byte length resident means entropy data starts
 * next, and from there rjpeg_iterate_image feeds MCU rows against the
 * growing frontier.  Cheap scan, no allocation, no decode. */
bool rjpeg_header_ready(const uint8_t *data, size_t len)
{
   bool progressive = false, grey = false;
   size_t p = 0;
   if (!data || len < 2)
      return false;
   if (data[0] != JPEG_MARKER || data[1] != JPEG_MARKER_SOI)
      return false;   /* not a JPEG */
   p = 2;
   for (;;)
   {
      uint8_t marker;
      size_t seglen;
      /* need FF + marker byte */
      if (p + 1 >= len)
         return false;
      if (data[p] != JPEG_MARKER)
         return false;             /* desync: not at a marker */
      /* skip fill bytes (0xFF run) */
      while (p < len && data[p] == JPEG_MARKER)
         p++;
      if (p >= len)
         return false;
      marker = data[p++];
      if (marker == 0xC2) progressive = true;
      if (marker == JPEG_MARKER_SOS)
      {
         /* SOS: the scan header (its 2-byte length plus that many
          * bytes of component selectors) must be fully resident, since
          * the one-shot header parse consumes all of it before the
          * first entropy byte.  Requiring only the length field here
          * would let decode start with the cursor mid-segment, so the
          * first entropy read wall/rollback would fire at a boundary
          * the header parse had not finished consuming. */
         size_t sos_len;
         if (p + 1 >= len)
            return false;
         sos_len = ((size_t)data[p] << 8) | data[p + 1];
         if (sos_len < 2)
            return false;
         if (sos_len > len - p)          /* whole scan header resident? */
            return false;
         /* A grayscale frame uses the baseline row driver. A single
          * component of a sequential colour frame still needs the file. */
         if (!progressive && !grey && p + 2 < len && data[p + 2] <= 1)
            return false;
         return true;
      }
      if (marker == JPEG_MARKER_EOI)
         return false;             /* no scan: nothing to early-start */
      /* Standalone markers (RSTn, TEM) carry no length. */
      if ((marker >= 0xD0 && marker <= 0xD7) || marker == 0x01)
         continue;
      /* Everything else is a length-prefixed segment: skip its body. */
      if (p + 1 >= len)
         return false;
      seglen = ((size_t)data[p] << 8) | data[p + 1];
      if (seglen < 2 || seglen > len - p)
         return false;
      if ((marker == 0xC0 || marker == 0xC1) && seglen >= 8)
         grey = data[p + 7] == 1;
      p += seglen;                 /* length includes the 2 length bytes */
   }
}

/* The image's component memory set aside for the next one: the arena
 * kept as the spare, the larger of the two if there already is one */
static void rjpeg_keep_arena(rjpeg_jpeg *j)
{
   int i;
   if (j->comp_arena)
   {
      if (j->spare_arena && j->spare_arena_size >= j->comp_arena_size)
         free(j->comp_arena);
      else
      {
         free(j->spare_arena);
         j->spare_arena      = j->comp_arena;
         j->spare_arena_size = j->comp_arena_size;
      }
      j->comp_arena      = NULL;
      j->comp_arena_size = 0;
   }
   for (i = 0; i < 4; ++i)
   {
      j->img_comp[i].raw_data  = NULL;
      j->img_comp[i].data      = NULL;
      j->img_comp[i].raw_coeff = NULL;
      j->img_comp[i].coeff     = NULL;
      j->img_comp[i].linebuf   = NULL;
   }
}

static bool rjpeg_rows_run(rjpeg_t *rjpeg, rjpeg_jpeg *j,
      unsigned *width, unsigned *height)
{
   /* The header, and with it the size */
   rjpeg_iterate_image(rjpeg);
   if (rjpeg->iter_state == RJPEG_ITER_ERROR
         || rjpeg->iter_state == RJPEG_ITER_PARSE_HEADER)
      return false;

   *width  = j->img_x;
   *height = j->img_y;
   if (!rjpeg_rows_begin(rjpeg, j))
      return false;

   while (rjpeg_iterate_image(rjpeg))
      ;
   if (rjpeg->iter_state != RJPEG_ITER_DONE)
      return false;

   if (rjpeg->iter_resample_ready)
      /* Emitted as it was decoded */
      return rjpeg->iter_out_row >= j->img_y;

   /* Decoded whole, emitted now */
   if (!rjpeg_resample_setup(j, rjpeg->iter_res))
      return false;
   rjpeg->iter_out_row = 0;
   return rjpeg_output_rows(j, rjpeg->iter_res, NULL, &rjpeg->iter_out_row,
         j->img_y, rjpeg->supports_rgba, rjpeg);
}

bool rjpeg_decode_rows(rjpeg_t *rjpeg, const uint8_t *data, size_t len,
      bool rgba, const struct rjpeg_rows *rows,
      unsigned *width, unsigned *height)
{
   rjpeg_jpeg *j;
   bool        ok;
   unsigned    w = 0, h = 0;

   if (width)
      *width  = 0;
   if (height)
      *height = 0;
   if (!rjpeg || !data || !len || !rows || rjpeg->process || rjpeg->iter_j)
      return false;

   j = rjpeg->kept_j;
   if (!j)
   {
      j = (rjpeg_jpeg*)malloc(sizeof(*j));
      if (!j)
         return false;
      j->spare_arena      = NULL;
      j->spare_arena_size = 0;
      j->cms              = NULL;
      rjpeg->kept_j       = j;
   }

   /* The whole file is there; read in place, never written */
   rjpeg->buff_data      = (uint8_t*)data;
   rjpeg->buff_len       = len;
   rjpeg->avail_len      = len;
   rjpeg->avail_set      = false;
   rjpeg->need_more      = false;
   rjpeg->stall_at       = 0;
   rjpeg->row_start      = 0;
   rjpeg->row_bytes_est  = 0;
   rjpeg->supports_rgba  = rgba;
   rjpeg->rows           = rows;
   rjpeg->rows_soft      = false;
   rjpeg->rows_sized     = false;
   rjpeg_iter_init(rjpeg, j);
   rjpeg->iter_finish_comp = 0;
   rjpeg->iter_finish_row  = 0;

   ok = rjpeg_rows_run(rjpeg, j, &w, &h);

   rjpeg_keep_arena(j);
   rjpeg->iter_j       = NULL;
   rjpeg->iter_started = false;
   rjpeg->rows         = NULL;
   rjpeg->buff_data    = NULL;
   rjpeg->buff_len     = 0;
   rjpeg->avail_len    = 0;

   if (width)
      *width  = w;
   if (height)
      *height = h;
   return ok;
}

void rjpeg_free(rjpeg_t *rjpeg)
{
   if (!rjpeg)
      return;

   if (rjpeg->kept_j)
   {
      rjpeg_cleanup_jpeg(rjpeg->kept_j);
      free(rjpeg->kept_j);
      rjpeg->kept_j = NULL;
   }
   free(rjpeg->row_buf);

   if (rjpeg->process)
   {
      rjpeg_process_free(rjpeg->process);
      rjpeg->process = NULL;
   }

   /* Clean up iterative decode state if it wasn't
    * transferred to process by rjpeg_process_image */
   if (rjpeg->iter_j)
   {
      rjpeg_cleanup_jpeg(rjpeg->iter_j);
      free(rjpeg->iter_j);
      rjpeg->iter_j = NULL;
   }

   if (rjpeg->iter_output)
   {
      free(rjpeg->iter_output);
      rjpeg->iter_output = NULL;
   }

   free(rjpeg);
}

rjpeg_t *rjpeg_alloc(void)
{
   rjpeg_t *rjpeg = (rjpeg_t*)calloc(1, sizeof(*rjpeg));
   if (!rjpeg)
      return NULL;
   return rjpeg;
}
