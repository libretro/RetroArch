/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (rh265.c).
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
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM,
 * DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
 * ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

/* rh265 -- clean-room H.265/HEVC decoder (amalgamated single TU).
 * Public API: include/formats/rh265.h, mirroring rh264_video/rvp8_video
 * so a demuxer (e.g. the MP4 glue in rmp4_video.c) can dispatch H.265
 * the same way.
 *
 * Intra pictures (IDR, CRA and TRAIL I slices) support monochrome,
 * 4:2:0, 4:2:2 and joint 4:4:4. Intra decoding implements the CABAC
 * engine with the full context-init tables, the coding quadtree with intra 2Nx2N and NxN
 * partitions; all 35 intra prediction modes with reference-sample
 * substitution, [1 2 1] smoothing and the 32x32 strong-intra-smoothing
 * bilinear filter; the complete residual syntax -- last-significant
 * prefix/suffix, coded-sub-block and significance maps, greater1/
 * greater2, Rice-adapted remaining levels, sign-data hiding,
 * mode-dependent coefficient scans; cu_qp_delta quantisation groups
 * (8.6.1 predictor); the 4x4 DST and 4/8/16/32 partial-butterfly
 * inverse DCTs plus transform skip; the in-loop deblocking filter
 * (whole-picture vertical then horizontal, 8.7.2, with boundary
 * strengths from prediction and transform edges); sample-adaptive
 * offset, band and edge, classified on the fully deblocked picture
 * (8.7.3); independent and dependent slice segments per picture; POC
 * derivation (8.3.1); conformance-window cropping; and both Annex-B
 * (start-code) and length-prefixed HVCC input, with the NAL length
 * size taken from the hvcC extradata when present (default 4).
 *
 * Inter coding is implemented in full for the Main profile: P and B
 * slices with all partition modes (2Nx2N through the four AMP
 * shapes), merge mode with spatial, temporal (TMVP) and combined
 * bi-predictive candidates, AMVP with POC-distance scaling, luma
 * quarter-pel 8-tap and chroma eighth-pel 4-tap interpolation,
 * weighted uni- and bi-prediction, short- and long-term reference picture
 * set machinery (8.3.2, including inter-RPS-predicted sets stored in
 * the SPS), reference list construction with list modification, a
 * decoded picture buffer with sps_max_num_reorder_pics output
 * bumping, CRA/BLA/IDR NoRaslOutputFlag handling with RASL skipping,
 * and prevTid0 POC prediction across temporal sub-layers.
 *
 * Software reconstruction supports 8- through 16-bit samples; the
 * sample-touching layers are instantiated per bit depth from
 * rh265_bd.inc and everything above them is depth-independent apart
 * from the QpBdOffset domain, the transform scaling shifts and the
 * sao_offset_abs binarisation bound.  Above 8 bits the picture planes
 * hold uint16_t samples: rh265_video_plane still returns a byte
 * pointer (cast it; the stride counts samples) and
 * rh265_video_bit_depth reports the active depth.
 *
 * Wavefront parallel processing (entropy_coding_sync) decodes
 * serially: slice-header entry points position each CTB row's
 * substream (offsets translated from the escaped byte domain), the
 * CABAC engine re-anchors per row with contexts carried from after
 * the second CTB of the row above (9.3.2.2-3, falling back to slice
 * initialisation across slice boundaries), end_of_subset bits close
 * each row, and qPY_PREV resets to SliceQpY at row starts (8.6.1).
 * Since WPP is x265's default, this is what most real-world HEVC
 * needs.  Multi-slice pictures honour
 * slice_loop_filter_across_slices: deblocking skips slice-boundary
 * edges and SAO treats cross-slice neighbours as unavailable when
 * the flag is off (8.7.2, 8.7.3).
 *
 * Scaling lists are implemented in full: the default matrices of
 * Table 7-5/7-6 (what hardware encoders typically signal), explicit
 * SPS/PPS-coded lists with DPCM coefficients in up-right diagonal
 * order and matrix-delta prediction, and per-coefficient
 * dequantisation with the sub-sampled 16x16/32x32 grids and their
 * separate DC terms (7.3.4, 7.4.5, 8.6.3).  Version-1 4x4
 * transform-skip blocks use the lists like any other TU; the m = 16
 * transform-skip carve-out in 8.6.3 only applies to the
 * range-extension sizes.
 *
 * PCM coding units reconstruct raw samples at the signalled PCM depths.
 * Transquant bypass reconstructs lossless CU residuals directly, and
 * constrained intra prediction excludes inter-coded neighbours.
 *
 * Uniform and explicit tile grids decode in tile scan order, with
 * independent prediction/CABAC state and the PPS's tile filter boundary
 * flag. WPP context handoff stays within each tile. Filtering tiled
 * pictures waits for the complete picture rather than publishing rows
 * while other tiles still need reconstruction. Hardware tiles remain
 * outside the common hardware wrapper's supported parameter snapshot.
 *
 * Monochrome pictures expose one shared neutral chroma plane for U and V.
 * What it does not implement: separate-colour-plane 4:4:4, sample depths
 * outside 8 through 16, unequal component depths or encoding. Out-of-scope
 * streams are refused at the parameter-set or slice level.
 *
 * The CABAC context-init tables, coefficient scan orders and the
 * significance-map context maps are extracted programmatically from
 * FFmpeg's libavcodec/hevc (which carries the initValue entries of
 * ITU-T H.265 tables 9-5..9-31); no table is hand-transcribed.  The
 * conformance oracle for this file is the HM reference decoder
 * (TAppDecoder): decoded pictures validate byte-exact against it
 * across CTB sizes 16/32/64, and against FFmpeg's software decoder
 * for that conformance set except one known FFmpeg corner case (its per-CTB SAO
 * classifies CTB-corner samples against a right-hand neighbour that
 * is only vertically deblocked, visible with 16px CTBs; rh265 follows
 * the spec and HM).
 * Tile fixtures use FFmpeg for Main/Main10 streams and Kvazaar's
 * reconstruction for combined tiles+WPP, outside those two profiles.
 *
 *   rh265_video *v = rh265_video_open();
 *   rh265_video_set_extradata(v, hvcc, hvcc_len);   (the hvcC box payload)
 *   for each frame:
 *      if (rh265_video_decode(v, data, len) < 0) fail;   (1 = picture ready)
 *      y = rh265_video_plane(v, 0, &ystride, &w, &h);    (also 1=U, 2=V)
 *   rh265_video_close(v);
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stddef.h>

#include <compat/intrinsics.h>
#include <retro_atomic.h>
#ifdef HAVE_THREADS
#include <rthreads/rthreads.h>
#include <rthreads/retro_eventcount.h>
#include <rthreads/tpool.h>
#endif
#ifdef HAVE_THREADS
static retro_eventcount_t rh265_rows_ec;
static int rh265_rows_ec_ok;
#endif


/* CTB rows decoded side by side at most. */

#include <formats/rh265.h>
#include <formats/start_code.h>
#include <formats/rh265_hw.h>

#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>
#define RH265_SSE2 1
#define RH265_VEC  1
#elif (defined(__ARM_NEON) || defined(__ARM_NEON__)) && !defined(__ARM_BIG_ENDIAN) && !defined(__ARMEB__)
#include <arm_neon.h>
#define RH265_NEON 1
#define RH265_VEC  1
#endif

#if defined(_MSC_VER)
#define RH265_INLINE __forceinline
#elif defined(__GNUC__)
#define RH265_INLINE __inline__ __attribute__((always_inline))
#else
#define RH265_INLINE
#endif

static RH265_INLINE int rh265_min(int a, int b) { return a < b ? a : b; }
static RH265_INLINE int rh265_clip3(int lo, int hi, int v)
{ return v < lo ? lo : (v > hi ? hi : v); }


/* ==================== rh265_bits.h ==================== */
/* Plain (non-arithmetic) bitstream reader for NAL headers, parameter
 * sets and slice headers, with Exp-Golomb; same design as rh264_bits. */

typedef struct
{
   const uint8_t *buf;
   size_t size;
   size_t bitpos;
   size_t bytepos;
   int malformed;
   int escaped, zeros;
   uint8_t current;
} rh265_bits;

static void rh265_bits_init(rh265_bits *b, const uint8_t *buf, size_t size)
{
   b->buf = buf; b->size = size; b->bitpos = 0; b->bytepos = 0;
   b->malformed = 0; b->escaped = 0; b->zeros = 0; b->current = 0;
}

static uint32_t rh265_u1(rh265_bits *b)
{
   uint32_t v;
   if (b->escaped)
   {
      if (!(b->bitpos & 7))
      {
         if (b->bytepos >= b->size) goto missing;
         b->current = b->buf[b->bytepos++];
         if (b->zeros == 2 && b->current <= 3)
         {
            if (b->current != 3 || b->bytepos >= b->size
                  || b->buf[b->bytepos] > 3) goto missing;
            b->current = b->buf[b->bytepos++];
            b->zeros = 0;
         }
         b->zeros = b->current ? 0 : b->zeros + 1;
      }
      v = (uint32_t)(b->current >> (7 - (b->bitpos & 7))) & 1u;
      b->bitpos++;
      return v;
missing:
      b->malformed = 1;
      b->bitpos++;
      return 0;
   }
   if (b->bitpos >= b->size * 8) { b->bitpos++; return 0; }
   v = (uint32_t)(b->buf[b->bitpos >> 3] >> (7 - (b->bitpos & 7))) & 1u;
   b->bitpos++;
   return v;
}

static uint32_t rh265_un(rh265_bits *b, int n)
{
   uint32_t v = 0;
   while (n--) v = (v << 1) | rh265_u1(b);
   return v;
}

/* No ue(v) field used for reconstruction goes past 2^25 - 2 - the largest
 * are picture sizes and cropping, which stop at 16888 - so a longer
 * code marks the unit malformed (and reads as 0). That keeps every
 * value well inside int, and the sums the parsers make of them from
 * overflowing. Metadata allowing 2^32 - 2 uses rh265_ue32(). */
#define RH265_UE_MAX_LZ 24

static uint32_t rh265_ue(rh265_bits *b)
{
   int lz = 0;
   while (lz <= RH265_UE_MAX_LZ && !rh265_u1(b)) lz++;
   if (lz > RH265_UE_MAX_LZ)
   {
      b->malformed = 1;
      return 0;
   }
   if (!lz) return 0;
   return (uint32_t)((1u << lz) - 1u + rh265_un(b, lz));
}

static uint32_t rh265_ue32(rh265_bits *b)
{
   int lz = 0;
   while (lz < 32 && !rh265_u1(b)) lz++;
   if (lz >= 32)
   {
      b->malformed = 1;
      return 0;
   }
   if (!lz) return 0;
   return (uint32_t)((1u << lz) - 1u + rh265_un(b, lz));
}

static int32_t rh265_se(rh265_bits *b)
{
   uint32_t k = rh265_ue(b);
   uint32_t m = (k + 1) >> 1;
   return (k & 1) ? (int32_t)m : -(int32_t)m;
}

static int rh265_bits_overrun(const rh265_bits *b)
{ return b->malformed || b->bitpos > b->size * 8; }



/* ==================== rh265_nal.h ==================== */

#define RH265_NAL_TRAIL_N        0
#define RH265_NAL_TRAIL_R        1
#define RH265_NAL_TSA_N          2
#define RH265_NAL_TSA_R          3
#define RH265_NAL_STSA_N         4
#define RH265_NAL_STSA_R         5
#define RH265_NAL_RADL_N         6
#define RH265_NAL_RADL_R         7
#define RH265_NAL_RASL_N         8
#define RH265_NAL_RASL_R         9
#define RH265_NAL_BLA_W_LP      16
#define RH265_NAL_BLA_W_RADL    17
#define RH265_NAL_BLA_N_LP      18
#define RH265_NAL_IDR_W_RADL    19
#define RH265_NAL_IDR_N_LP      20
#define RH265_NAL_CRA           21
#define RH265_NAL_VPS           32
#define RH265_NAL_SPS           33
#define RH265_NAL_PPS           34
#define RH265_NAL_AUD           35
#define RH265_NAL_EOS           36
#define RH265_NAL_EOB           37
#define RH265_NAL_FD            38
#define RH265_NAL_SEI_PREFIX    39
#define RH265_NAL_SEI_SUFFIX    40

#define RH265_IS_SLICE(t)  ((t) <= RH265_NAL_CRA)
#define RH265_IS_IRAP(t)   ((t) >= RH265_NAL_BLA_W_LP && (t) <= RH265_NAL_CRA)
#define RH265_IS_IDR(t)    ((t) == RH265_NAL_IDR_W_RADL || (t) == RH265_NAL_IDR_N_LP)

/* ==================== rh265_ps.h ==================== */

#define RH265_MAX_SPS       16
#define RH265_MAX_PPS       64
#define RH265_MAX_ST_RPS    65
/* one substream per CTB row: 16888 / 16 rows at the smallest CTB */
#define RH265_MAX_ENTRY_POINTS RH265_SLICE_ENTRY_POINTS_MAX
#define RH265_MAX_REFS      16
#define RH265_MAX_TB        32   /* MaxTbSizeY */

/* One short-term reference picture set, fully resolved (after inter-set
 * prediction) into delta POCs and used-by-curr flags. */
typedef struct
{
   int32_t delta_poc_s0[RH265_MAX_REFS];   /* negative deltas, closest first */
   int32_t delta_poc_s1[RH265_MAX_REFS];   /* positive deltas, closest first */
   uint8_t used_s0[RH265_MAX_REFS];
   uint8_t used_s1[RH265_MAX_REFS];
   int     num_negative;
   int     num_positive;
} rh265_st_rps;

/* Derived scaling lists in raster order per size class: 4x4 entries
 * are full, the 8x8 grids also serve 16x16 and 32x32 through the
 * (x >> s, y >> s) sub-sampling of 7-4x, with the coded DC values
 * kept separately for the two larger sizes. */
typedef struct
{
   uint8_t l4[6][16];
   uint8_t l8[6][64];
   uint8_t l16[6][64];
   uint8_t l32[6][64];
   uint8_t dc16[6];
   uint8_t dc32[6];
} rh265_scaling;

typedef struct
{
   int valid;
   int chroma_format_idc;               /* 0 = monochrome, 1 = 4:2:0, 2 = 4:2:2, 3 = 4:4:4 */
   int width, height;                   /* pic_{width,height}_in_luma_samples */
   int crop_left, crop_right, crop_top, crop_bottom;  /* conformance window, coded units */
   int bit_depth_luma, bit_depth_chroma;
   int implicit_rdpcm, explicit_rdpcm;
   int extended_precision;
   int log2_max_poc_lsb;
   int log2_min_cb;                     /* MinCbLog2SizeY */
   int log2_ctb;                        /* CtbLog2SizeY */
   int log2_min_tb;                     /* MinTbLog2SizeY */
   int log2_max_tb;                     /* MaxTbLog2SizeY */
   int max_transform_hierarchy_depth_inter;
   int max_transform_hierarchy_depth_intra;
   int scaling_list_enabled;
   rh265_scaling sl;          /* defaults or the SPS-coded lists */
   int amp_enabled;
   int sao_enabled;
   int pcm_enabled, pcm_depth[2], pcm_min_log2, pcm_max_log2;
   int pcm_filter_disabled;
   int num_st_rps;
   rh265_st_rps st_rps[RH265_MAX_ST_RPS];
   rh265_video_color_t color;
   rh265_sequence_info_t sequence;
   int long_term_ref_pics_present;
   int num_long_term_ref_pics;
   int lt_ref_poc_lsb[32];
   int lt_used_by_curr[32];
   int temporal_mvp_enabled;
   int strong_intra_smoothing;
   int max_dec_pic_buffering;           /* sps_max_dec_pic_buffering_minus1+1, highest sub-layer */
   int max_num_reorder_pics;

   /* derived */
   int ctb_w, ctb_h;                    /* PicWidthInCtbsY, PicHeightInCtbsY */
   int pic_size_ctbs;
   /* sps_max_sub_layers_minus1: a sub-layer non-reference picture is
    * droppable only in the highest sub-layer, where nothing above it
    * can reference it. */
   int max_sub_layers_minus1;
} rh265_sps;

typedef struct
{
   int valid;
   int sps_id;
   int dependent_slice_segments_enabled;
   int output_flag_present;
   int num_extra_slice_header_bits;
   int sign_data_hiding;
   int cabac_init_present;
   int num_ref_idx_l0_default;
   int num_ref_idx_l1_default;
   int init_qp;                         /* init_qp_minus26 + 26 */
   int constrained_intra_pred;
   int transform_skip_enabled;
   int cross_component_prediction;
   unsigned sao_offset_scale[2];
   int cu_qp_delta_enabled;
   int diff_cu_qp_delta_depth;
   int cb_qp_offset, cr_qp_offset;
   int slice_chroma_qp_offsets_present;
   int weighted_pred, weighted_bipred;
   int transquant_bypass_enabled;
   int tiles_enabled;
   int entropy_coding_sync_enabled;
   int tile_cols, tile_rows, tile_uniform;
   int tile_width[19], tile_height[21];
   int loop_filter_across_tiles;
   int loop_filter_across_slices;
   int deblocking_filter_control_present;
   int deblocking_filter_override_enabled;
   int deblocking_filter_disabled;
   int beta_offset_div2, tc_offset_div2;
   int lists_modification_present;
   int log2_parallel_merge_level;
   int slice_segment_header_extension_present;
   int has_scaling;           /* pps_scaling_list_data_present */
   rh265_scaling sl;
} rh265_pps;


/* ==================== scaling lists (7.3.4 / 7.4.5) ==================== */


/* up-right diagonal scan (6.5.3): coded scaling-list coefficients and
 * their raster positions */
static const uint8_t rh265_diag4[16] =
{
    0, 4, 1, 8, 5, 2,12, 9,
    6, 3,13,10, 7,14,11,15
};
static const uint8_t rh265_diag8[64] =
{
    0, 8, 1,16, 9, 2,24,17,
   10, 3,32,25,18,11, 4,40,
   33,26,19,12, 5,48,41,34,
   27,20,13, 6,56,49,42,35,
   28,21,14, 7,57,50,43,36,
   29,22,15,58,51,44,37,30,
   23,59,52,45,38,31,60,53,
   46,39,61,54,47,62,55,63
};

/* default matrices (Table 7-5/7-6): 4x4 is flat 16; the 8x8 pair also
 * seeds 16x16 and 32x32 */
static const uint8_t rh265_sl_default_intra8[64] =
{
   16,16,16,16,17,18,21,24,
   16,16,16,16,17,19,22,25,
   16,16,17,18,20,22,25,29,
   16,16,18,21,24,27,31,36,
   17,17,20,24,30,35,41,47,
   18,19,22,27,35,44,54,65,
   21,22,25,31,41,54,70,88,
   24,25,29,36,47,65,88,115
};
static const uint8_t rh265_sl_default_inter8[64] =
{
   16,16,16,16,17,18,20,24,
   16,16,16,17,18,20,24,25,
   16,16,17,18,20,24,25,28,
   16,17,18,20,24,25,28,33,
   17,18,20,24,25,28,33,41,
   18,20,24,25,28,33,41,54,
   20,24,25,28,33,41,54,71,
   24,25,28,33,41,54,71,91
};

static void rh265_sl_set_default(rh265_scaling *sl, int size_id,
      int matrix_id)
{
   const uint8_t *d8 = (matrix_id < 3)
         ? rh265_sl_default_intra8 : rh265_sl_default_inter8;
   switch (size_id)
   {
      case 0: memset(sl->l4[matrix_id], 16, 16); break;
      case 1: memcpy(sl->l8[matrix_id],  d8, 64); break;
      case 2: memcpy(sl->l16[matrix_id], d8, 64);
              sl->dc16[matrix_id] = 16; break;
      default: memcpy(sl->l32[matrix_id], d8, 64);
              sl->dc32[matrix_id] = 16; break;
   }
}

static void rh265_sl_defaults(rh265_scaling *sl)
{
   int size_id, matrix_id;
   for (size_id = 0; size_id < 4; size_id++)
      for (matrix_id = 0; matrix_id < 6; matrix_id++)
         rh265_sl_set_default(sl, size_id, matrix_id);
}

/* scaling_list_data, stored (7.3.4); the walker this replaces only
 * kept the bit position. */
static int rh265_parse_scaling_list_data(rh265_bits *b, rh265_scaling *sl)
{
   int size_id, matrix_id;
   for (size_id = 0; size_id < 4; size_id++)
      for (matrix_id = 0; matrix_id < 6;
            matrix_id += (size_id == 3) ? 3 : 1)
      {
         uint8_t *dst = (size_id == 0) ? sl->l4[matrix_id]
                      : (size_id == 1) ? sl->l8[matrix_id]
                      : (size_id == 2) ? sl->l16[matrix_id]
                      :                  sl->l32[matrix_id];
         if (!rh265_u1(b))               /* scaling_list_pred_mode_flag */
         {
            int delta = (int)rh265_ue(b);
            int step  = (size_id == 3) ? 3 : 1;
            int ref   = matrix_id - delta * step;
            if (delta == 0)
               rh265_sl_set_default(sl, size_id, matrix_id);
            else
            {
               if (ref < 0)
                  return -1;
               switch (size_id)
               {
                  case 0: memcpy(dst, sl->l4[ref], 16); break;
                  case 1: memcpy(dst, sl->l8[ref], 64); break;
                  case 2: memcpy(dst, sl->l16[ref], 64);
                          sl->dc16[matrix_id] = sl->dc16[ref]; break;
                  default: memcpy(dst, sl->l32[ref], 64);
                          sl->dc32[matrix_id] = sl->dc32[ref]; break;
               }
            }
         }
         else
         {
            int coef_num = rh265_min(64, 1 << (4 + (size_id << 1)));
            const uint8_t *scan = (size_id == 0)
                  ? rh265_diag4 : rh265_diag8;
            int next = 8;
            int i;
            if (size_id > 1)
            {
               int dc = 8 + (int)rh265_se(b);
               if (dc < 1 || dc > 255)
                  return -1;
               next = dc;
               if (size_id == 2)
                  sl->dc16[matrix_id] = (uint8_t)dc;
               else
                  sl->dc32[matrix_id] = (uint8_t)dc;
            }
            for (i = 0; i < coef_num; i++)
            {
               int delta = (int)rh265_se(b);
               if (delta < -128 || delta > 127)
                  return -1;
               next = (next + delta + 256) % 256;
               if (next == 0)
                  return -1;      /* zero scaling coefficients invalid */
               dst[scan[i]] = (uint8_t)next;
            }
         }
      }
   return rh265_bits_overrun(b) ? -1 : 0;
}

static void rh265_parse_ptl(rh265_bits *b, int max_sub_layers_minus1,
      rh265_sequence_info_t *out)
{
   int i;
   int sub_layer_profile_present[7];
   int sub_layer_level_present[7];
   out->profile_space = rh265_un(b, 2);
   out->tier_flag = rh265_u1(b);
   out->profile_idc = rh265_un(b, 5);
   out->profile_compatibility_flags = rh265_un(b, 32);
   out->constraint_flags_hi = rh265_un(b, 32);
   out->constraint_flags_lo = rh265_un(b, 16);
   out->level_idc = rh265_un(b, 8);
   for (i = 0; i < max_sub_layers_minus1; i++)
   {
      sub_layer_profile_present[i] = (int)rh265_u1(b);
      sub_layer_level_present[i]   = (int)rh265_u1(b);
   }
   if (max_sub_layers_minus1 > 0)
      for (i = max_sub_layers_minus1; i < 8; i++)
         rh265_un(b, 2);
   for (i = 0; i < max_sub_layers_minus1; i++)
   {
      if (sub_layer_profile_present[i])
      {
         rh265_un(b, 8); rh265_un(b, 32);
         rh265_un(b, 32); rh265_un(b, 16);
      }
      if (sub_layer_level_present[i])
         rh265_un(b, 8);
   }
}

static int rh265_parse_vps(const uint8_t *rbsp, size_t size,
      rh265_vps_info_t *out)
{
   rh265_bits b;
   rh265_sequence_info_t *s = &out->sequence;
   unsigned i, first, layers;
   memset(out, 0, sizeof(*out));
   rh265_bits_init(&b, rbsp, size);
   b.escaped = 1;
   s->vps_id = rh265_un(&b, 4);
   if (rh265_un(&b, 2) != 3 || rh265_un(&b, 6)) return -1;
   layers = rh265_un(&b, 3);
   if (layers > 6) return -1;
   s->max_sub_layers_minus1 = layers;
   s->temporal_id_nesting = rh265_u1(&b);
   if (rh265_un(&b, 16) != 65535) return -1;
   rh265_parse_ptl(&b, (int)layers, s);
   first = rh265_u1(&b) ? 0 : layers;
   for (i = first; i <= layers; i++)
   {
      unsigned buffering = rh265_ue(&b), reorder = rh265_ue(&b);
      if (buffering > 15 || reorder > buffering) return -1;
      s->max_dec_pic_buffering[i] = buffering + 1;
      s->max_num_reorder_pics[i] = reorder;
      s->max_latency_increase_plus1[i] = rh265_ue32(&b);
   }
   for (i = 0; i < first; i++)
   {
      s->max_dec_pic_buffering[i] = s->max_dec_pic_buffering[first];
      s->max_num_reorder_pics[i] = s->max_num_reorder_pics[first];
      s->max_latency_increase_plus1[i] = s->max_latency_increase_plus1[first];
   }
   if (rh265_un(&b, 6) || rh265_ue(&b)) return -1;
   out->timing_present = rh265_u1(&b);
   if (out->timing_present)
   {
      out->num_units_in_tick = rh265_un(&b, 32);
      out->time_scale = rh265_un(&b, 32);
      out->poc_proportional = rh265_u1(&b);
      if (out->poc_proportional)
         out->num_ticks_poc_diff_one_minus1 = rh265_ue32(&b);
      if (!out->num_units_in_tick || !out->time_scale || rh265_ue(&b)) return -1;
   }
   if (rh265_u1(&b)) return -1; /* VPS extension */
   return rh265_bits_overrun(&b) ? -1 : 0;
}


/* st_ref_pic_set (7.3.7), resolving inter-RPS prediction against the
 * previously parsed sets so every set is stored in explicit form. */
static int rh265_parse_st_rps(rh265_bits *b, const rh265_sps *s, int idx,
      rh265_st_rps *rps, int is_slice_header, int *predictor)
{
   int inter_pred = 0;
   if (idx > 0)
      inter_pred = (int)rh265_u1(b);   /* inter_ref_pic_set_prediction_flag */
   if (inter_pred)
   {
      const rh265_st_rps *ref;
      unsigned delta_idx = 1, abs_delta_rps_minus1;
      int delta_rps_sign;
      int64_t delta_rps;
      int num_delta_pocs;
      int32_t s0[RH265_MAX_REFS] = {0}, s1[RH265_MAX_REFS] = {0};
      uint8_t u0[RH265_MAX_REFS] = {0}, u1[RH265_MAX_REFS] = {0};
      int n0 = 0, n1 = 0;
      if (is_slice_header)
      {
         unsigned delta_idx_minus1 = rh265_ue(b);
         if (delta_idx_minus1 >= (unsigned)idx) return -1;
         delta_idx = delta_idx_minus1 + 1;
      }
      if (delta_idx > (unsigned)idx) return -1;
      if (predictor) *predictor = idx - delta_idx;
      ref = &s->st_rps[idx - delta_idx];
      delta_rps_sign       = (int)rh265_u1(b);
      abs_delta_rps_minus1 = rh265_ue(b);
      delta_rps = (1 - 2 * delta_rps_sign) * ((int64_t)abs_delta_rps_minus1 + 1);
      if (rh265_bits_overrun(b) || delta_rps < INT32_MIN || delta_rps > INT32_MAX) return -1;
      num_delta_pocs = ref->num_negative + ref->num_positive;
      if (num_delta_pocs > RH265_MAX_REFS * 2) return -1;
      /* 7.4.8: build the new set from used_by_curr/use_delta flags */
      {
         int use[RH265_MAX_REFS * 2 + 1];
         int used_by[RH265_MAX_REFS * 2 + 1];
         int k;
         for (k = 0; k <= num_delta_pocs; k++)
         {
            used_by[k] = (int)rh265_u1(b);
            use[k] = used_by[k] ? 1 : (int)rh265_u1(b);
         }
         /* negative half: iterate ref positive high->low then delta itself,
          * then ref negative (spec 7.4.8 derivation) */
         for (k = ref->num_positive - 1; k >= 0; k--)
         {
            int64_t d = (int64_t)ref->delta_poc_s1[k] + delta_rps;
            int ri = ref->num_negative + k;
            if (d < 0 && use[ri])
            { if (n0 >= RH265_MAX_REFS || d < INT32_MIN) return -1;
              s0[n0] = (int32_t)d; u0[n0] = (uint8_t)used_by[ri]; n0++; }
         }
         if (delta_rps < 0 && use[num_delta_pocs])
         { if (n0 >= RH265_MAX_REFS) return -1;
           s0[n0] = (int32_t)delta_rps; u0[n0] = (uint8_t)used_by[num_delta_pocs]; n0++; }
         for (k = 0; k < ref->num_negative; k++)
         {
            int64_t d = (int64_t)ref->delta_poc_s0[k] + delta_rps;
            if (d < 0 && use[k])
            { if (n0 >= RH265_MAX_REFS || d < INT32_MIN) return -1;
              s0[n0] = (int32_t)d; u0[n0] = (uint8_t)used_by[k]; n0++; }
         }
         /* positive half */
         for (k = ref->num_negative - 1; k >= 0; k--)
         {
            int64_t d = (int64_t)ref->delta_poc_s0[k] + delta_rps;
            if (d > 0 && use[k])
            { if (n1 >= RH265_MAX_REFS || d > INT32_MAX) return -1;
              s1[n1] = (int32_t)d; u1[n1] = (uint8_t)used_by[k]; n1++; }
         }
         if (delta_rps > 0 && use[num_delta_pocs])
         { if (n1 >= RH265_MAX_REFS) return -1;
           s1[n1] = (int32_t)delta_rps; u1[n1] = (uint8_t)used_by[num_delta_pocs]; n1++; }
         for (k = 0; k < ref->num_positive; k++)
         {
            int64_t d = (int64_t)ref->delta_poc_s1[k] + delta_rps;
            int ri = ref->num_negative + k;
            if (d > 0 && use[ri])
            { if (n1 >= RH265_MAX_REFS || d > INT32_MAX) return -1;
              s1[n1] = (int32_t)d; u1[n1] = (uint8_t)used_by[ri]; n1++; }
         }
      }
      memcpy(rps->delta_poc_s0, s0, sizeof(s0));
      memcpy(rps->delta_poc_s1, s1, sizeof(s1));
      memcpy(rps->used_s0, u0, sizeof(u0));
      memcpy(rps->used_s1, u1, sizeof(u1));
      rps->num_negative = n0;
      rps->num_positive = n1;
   }
   else
   {
      unsigned num_neg = rh265_ue(b);
      unsigned num_pos = rh265_ue(b);
      unsigned i;
      int64_t prev;
      if (rh265_bits_overrun(b) || num_neg > RH265_MAX_REFS || num_pos > RH265_MAX_REFS) return -1;
      prev = 0;
      for (i = 0; i < num_neg; i++)
      {
         int64_t d = (int64_t)rh265_ue(b) + 1;
         prev -= d;
         if (rh265_bits_overrun(b) || prev < INT32_MIN) return -1;
         rps->delta_poc_s0[i] = (int32_t)prev;
         rps->used_s0[i] = (uint8_t)rh265_u1(b);
      }
      prev = 0;
      for (i = 0; i < num_pos; i++)
      {
         int64_t d = (int64_t)rh265_ue(b) + 1;
         prev += d;
         if (rh265_bits_overrun(b) || prev > INT32_MAX) return -1;
         rps->delta_poc_s1[i] = (int32_t)prev;
         rps->used_s1[i] = (uint8_t)rh265_u1(b);
      }
      rps->num_negative = num_neg;
      rps->num_positive = num_pos;
   }
   return 0;
}

/* Conformance window offsets count chroma samples, or individual
 * luma samples for a monochrome sequence. */
static int rh265_crop_unit_x(const rh265_sps *s)
{
   return s->chroma_format_idc == 1 || s->chroma_format_idc == 2 ? 2 : 1;
}

static int rh265_crop_unit_y(const rh265_sps *s)
{
   return s->chroma_format_idc == 1 ? 2 : 1;
}

/* Walk VUI timing and HRD to reach the reconstruction extensions. */
static int rh265_skip_hrd(rh265_bits *b, int max_sub_layer)
{
   int nal = rh265_u1(b), vcl = rh265_u1(b), sub_pic = 0;
   int layer, type;
   if (nal || vcl)
   {
      sub_pic = rh265_u1(b);
      if (sub_pic) rh265_un(b, 19);
      rh265_un(b, sub_pic ? 12 : 8);
      rh265_un(b, 15);
   }
   for (layer = 0; layer <= max_sub_layer; layer++)
   {
      unsigned i, cpb_minus1 = 0;
      int low_delay = 0;
      if (rh265_u1(b) || rh265_u1(b))
         rh265_ue(b);                    /* elemental_duration_in_tc_minus1 */
      else
         low_delay = rh265_u1(b);
      if (!low_delay) cpb_minus1 = rh265_ue(b);
      if (cpb_minus1 > 31) return -1;
      for (type = 0; type < 2; type++)
         if (type ? vcl : nal)
            for (i = 0; i <= cpb_minus1; i++)
            {
               rh265_ue32(b);
               rh265_ue32(b);
               if (sub_pic) { rh265_ue32(b); rh265_ue32(b); }
               rh265_u1(b);
            }
   }
   return rh265_bits_overrun(b) ? -1 : 0;
}

static int rh265_parse_sps(const uint8_t *rbsp, size_t size, int escaped, rh265_sps *s,
      int *out_id)
{
   rh265_bits b;
   int max_sub_layers_minus1, sps_id, i;
   int conformance_window;
   memset(s, 0, sizeof(*s));
   rh265_bits_init(&b, rbsp, size);
   b.escaped = escaped;
   s->sequence.vps_id = rh265_un(&b, 4);
   max_sub_layers_minus1 = (int)rh265_un(&b, 3);
   if (max_sub_layers_minus1 > 6) return -1;
   s->sequence.max_sub_layers_minus1 = (unsigned)max_sub_layers_minus1;
   s->sequence.temporal_id_nesting = rh265_u1(&b);
   rh265_parse_ptl(&b, max_sub_layers_minus1, &s->sequence);
   sps_id = (int)rh265_ue(&b);
   if (sps_id >= RH265_MAX_SPS) return -1;
   s->max_sub_layers_minus1 = max_sub_layers_minus1;
   s->chroma_format_idc = (int)rh265_ue(&b);
   if (s->chroma_format_idc > 3) return -1;
   if (s->chroma_format_idc == 3 && rh265_u1(&b))
      return -2;                      /* separate_colour_plane_flag */
   s->width  = (int)rh265_ue(&b);
   s->height = (int)rh265_ue(&b);
   if (s->width <= 0 || s->height <= 0 ||
       s->width > 16888 || s->height > 16888)
      return -1;
   conformance_window = (int)rh265_u1(&b);
   if (conformance_window)
   {
      int sub_width_c = rh265_crop_unit_x(s);
      int sub_height_c = rh265_crop_unit_y(s);
      s->crop_left   = (int)rh265_ue(&b);
      s->crop_right  = (int)rh265_ue(&b);
      s->crop_top    = (int)rh265_ue(&b);
      s->crop_bottom = (int)rh265_ue(&b);
      if (sub_width_c * ((int64_t)s->crop_left + s->crop_right) >= s->width ||
          sub_height_c * ((int64_t)s->crop_top + s->crop_bottom) >= s->height)
         return -1;
   }
   s->bit_depth_luma   = (int)rh265_ue(&b) + 8;
   s->bit_depth_chroma = (int)rh265_ue(&b) + 8;
   s->log2_max_poc_lsb = (int)rh265_ue(&b) + 4;
   if (s->log2_max_poc_lsb > 16) return -1;
   {
      int sub_layer_ordering = (int)rh265_u1(&b);
      int first = sub_layer_ordering ? 0 : max_sub_layers_minus1;
      for (i = first; i <= max_sub_layers_minus1; i++)
      {
         unsigned buffering = rh265_ue(&b), reorder = rh265_ue(&b);
         if (buffering > 15 || reorder > buffering) return -1;
         s->sequence.max_dec_pic_buffering[i] = buffering + 1;
         s->sequence.max_num_reorder_pics[i] = reorder;
         s->sequence.max_latency_increase_plus1[i] = rh265_ue32(&b);
      }
      for (i = 0; i < first; i++)
      {
         s->sequence.max_dec_pic_buffering[i] = s->sequence.max_dec_pic_buffering[first];
         s->sequence.max_num_reorder_pics[i] = s->sequence.max_num_reorder_pics[first];
         s->sequence.max_latency_increase_plus1[i] = s->sequence.max_latency_increase_plus1[first];
      }
      s->max_dec_pic_buffering = (int)s->sequence.max_dec_pic_buffering[max_sub_layers_minus1];
      s->max_num_reorder_pics = (int)s->sequence.max_num_reorder_pics[max_sub_layers_minus1];
   }
   s->log2_min_cb = (int)rh265_ue(&b) + 3;
   s->log2_ctb    = s->log2_min_cb + (int)rh265_ue(&b);
   s->log2_min_tb = (int)rh265_ue(&b) + 2;
   s->log2_max_tb = s->log2_min_tb + (int)rh265_ue(&b);
   if (s->log2_min_cb < 3 || s->log2_ctb > 6 || s->log2_ctb < s->log2_min_cb ||
       s->log2_min_tb < 2 || s->log2_max_tb > 5 ||
       s->log2_min_tb >= s->log2_min_cb)
      return -1;
   s->max_transform_hierarchy_depth_inter = (int)rh265_ue(&b);
   s->max_transform_hierarchy_depth_intra = (int)rh265_ue(&b);
   s->scaling_list_enabled = (int)rh265_u1(&b);
   if (s->scaling_list_enabled)
      rh265_sl_defaults(&s->sl);
   if (s->scaling_list_enabled)
   {
      if (rh265_u1(&b))                  /* sps_scaling_list_data_present */
      {
         if (rh265_parse_scaling_list_data(&b, &s->sl) < 0)
            return -1;
      }
   }
   s->amp_enabled = (int)rh265_u1(&b);
   s->sao_enabled = (int)rh265_u1(&b);
   s->pcm_enabled = (int)rh265_u1(&b);
   if (s->pcm_enabled)
   {
      unsigned min_size, diff;
      s->pcm_depth[0] = 1 + (int)rh265_un(&b, 4);
      s->pcm_depth[1] = 1 + (int)rh265_un(&b, 4);
      min_size = rh265_ue(&b);
      diff = rh265_ue(&b);
      if (min_size > 2 || diff > 2 - min_size ||
          s->pcm_depth[0] > s->bit_depth_luma ||
          s->pcm_depth[1] > s->bit_depth_chroma)
         return -1;
      s->pcm_min_log2 = 3 + (int)min_size;
      s->pcm_max_log2 = s->pcm_min_log2 + (int)diff;
      s->pcm_filter_disabled = (int)rh265_u1(&b);
   }
   s->num_st_rps = (int)rh265_ue(&b);
   if (s->num_st_rps > 64) return -1;
   for (i = 0; i < s->num_st_rps; i++)
      if (rh265_parse_st_rps(&b, s, i, &s->st_rps[i], 0, NULL) < 0)
         return -1;
   s->long_term_ref_pics_present = (int)rh265_u1(&b);
   if (s->long_term_ref_pics_present)
   {
      s->num_long_term_ref_pics = (int)rh265_ue(&b);
      if (s->num_long_term_ref_pics > 32) return -1;
      for (i = 0; i < s->num_long_term_ref_pics; i++)
      {
         s->lt_ref_poc_lsb[i]   = (int)rh265_un(&b, s->log2_max_poc_lsb);
         s->lt_used_by_curr[i]  = (int)rh265_u1(&b);
      }
   }
   s->temporal_mvp_enabled   = (int)rh265_u1(&b);
   s->strong_intra_smoothing = (int)rh265_u1(&b);
   s->color.primaries = s->color.transfer = s->color.matrix = 2;
   if (rh265_u1(&b))
   {
      if (rh265_u1(&b))                 /* aspect_ratio_info_present */
      {
         if (rh265_un(&b, 8) == 255)
         { rh265_un(&b, 16); rh265_un(&b, 16); }
      }
      if (rh265_u1(&b)) rh265_u1(&b);   /* overscan */
      s->color.video_signal_present = (int)rh265_u1(&b);
      if (s->color.video_signal_present)
      {
         rh265_un(&b, 3);              /* video_format */
         s->color.full_range = rh265_u1(&b);
         s->color.description_present = (int)rh265_u1(&b);
         if (s->color.description_present)
         {
            s->color.primaries = rh265_un(&b, 8);
            s->color.transfer = rh265_un(&b, 8);
            s->color.matrix = rh265_un(&b, 8);
         }
      }
      if (rh265_u1(&b))               /* chroma_loc_info_present_flag */
      { rh265_ue(&b); rh265_ue(&b); }
      rh265_u1(&b);                    /* neutral_chroma_indication_flag */
      s->sequence.field_seq = rh265_u1(&b);
      rh265_u1(&b);                    /* frame_field_info_present_flag */
      if (rh265_u1(&b))                 /* default_display_window_flag */
         for (i = 0; i < 4; i++) rh265_ue(&b);
      if (rh265_u1(&b))                 /* vui_timing_info_present_flag */
      {
         rh265_un(&b, 32);
         rh265_un(&b, 32);
         if (rh265_u1(&b)) rh265_ue32(&b);
         if (rh265_u1(&b) && rh265_skip_hrd(&b, max_sub_layers_minus1) < 0)
            return -1;
      }
      if (rh265_u1(&b))                 /* bitstream_restriction_flag */
      {
         rh265_un(&b, 3);
         for (i = 0; i < 5; i++) rh265_ue(&b);
      }
   }
   if (rh265_u1(&b))                    /* sps_extension_present_flag */
   {
      int range = rh265_u1(&b);
      if (rh265_un(&b, 7)) return rh265_bits_overrun(&b) ? -1 : -2;
      if (range)
      {
         if (rh265_un(&b, 2)) return -2;
         s->implicit_rdpcm = rh265_u1(&b);
         s->explicit_rdpcm = rh265_u1(&b);
         s->extended_precision = rh265_u1(&b);
         if (rh265_un(&b, 4)) return -2;
      }
   }
   if (rh265_bits_overrun(&b)) return -1;

   /* pic dims must be multiples of MinCbSizeY (A.4.1) */
   if ((s->width  & ((1 << s->log2_min_cb) - 1)) ||
       (s->height & ((1 << s->log2_min_cb) - 1)))
      return -1;

   s->ctb_w = (s->width  + (1 << s->log2_ctb) - 1) >> s->log2_ctb;
   s->ctb_h = (s->height + (1 << s->log2_ctb) - 1) >> s->log2_ctb;
   s->pic_size_ctbs = s->ctb_w * s->ctb_h;
   s->valid = 1;
   *out_id = sps_id;
   return 0;
}

static int rh265_parse_pps(const uint8_t *rbsp, size_t size, int escaped, rh265_pps *p,
      int *out_id)
{
   rh265_bits b;
   int pps_id;
   memset(p, 0, sizeof(*p));
   rh265_bits_init(&b, rbsp, size);
   b.escaped = escaped;
   pps_id = (int)rh265_ue(&b);
   if (pps_id >= RH265_MAX_PPS) return -1;
   p->sps_id = (int)rh265_ue(&b);
   if (p->sps_id >= RH265_MAX_SPS) return -1;
   p->dependent_slice_segments_enabled = (int)rh265_u1(&b);
   p->output_flag_present              = (int)rh265_u1(&b);
   p->num_extra_slice_header_bits      = (int)rh265_un(&b, 3);
   p->sign_data_hiding                 = (int)rh265_u1(&b);
   p->cabac_init_present               = (int)rh265_u1(&b);
   p->num_ref_idx_l0_default           = (int)rh265_ue(&b) + 1;
   p->num_ref_idx_l1_default           = (int)rh265_ue(&b) + 1;
   p->init_qp                          = 26 + (int)rh265_se(&b);
   p->constrained_intra_pred           = (int)rh265_u1(&b);
   p->transform_skip_enabled           = (int)rh265_u1(&b);
   p->cu_qp_delta_enabled              = (int)rh265_u1(&b);
   if (p->cu_qp_delta_enabled)
      p->diff_cu_qp_delta_depth        = (int)rh265_ue(&b);
   p->cb_qp_offset                     = (int)rh265_se(&b);
   p->cr_qp_offset                     = (int)rh265_se(&b);
   p->slice_chroma_qp_offsets_present  = (int)rh265_u1(&b);
   p->weighted_pred                    = (int)rh265_u1(&b);
   p->weighted_bipred                  = (int)rh265_u1(&b);
   p->transquant_bypass_enabled        = (int)rh265_u1(&b);
   p->tiles_enabled                    = (int)rh265_u1(&b);
   p->entropy_coding_sync_enabled      = (int)rh265_u1(&b);
   if (p->tiles_enabled)
   {
      unsigned cols = rh265_ue(&b), rows = rh265_ue(&b);
      int i;
      /* Annex A limits the supported Main/Main10 profiles to 20x22. */
      if (cols >= 20 || rows >= 22) return -1;
      p->tile_cols = (int)cols + 1;
      p->tile_rows = (int)rows + 1;
      p->tile_uniform = (int)rh265_u1(&b);
      if (!p->tile_uniform)
      {
         for (i = 0; i < (int)cols; i++)
         {
            unsigned n = rh265_ue(&b);
            if (n >= 65535) return -1;
            p->tile_width[i] = (int)n + 1;
         }
         for (i = 0; i < (int)rows; i++)
         {
            unsigned n = rh265_ue(&b);
            if (n >= 65535) return -1;
            p->tile_height[i] = (int)n + 1;
         }
      }
      p->loop_filter_across_tiles = (int)rh265_u1(&b);
   }
   p->loop_filter_across_slices        = (int)rh265_u1(&b);
   p->deblocking_filter_control_present = (int)rh265_u1(&b);
   if (p->deblocking_filter_control_present)
   {
      p->deblocking_filter_override_enabled = (int)rh265_u1(&b);
      p->deblocking_filter_disabled         = (int)rh265_u1(&b);
      if (!p->deblocking_filter_disabled)
      {
         p->beta_offset_div2 = (int)rh265_se(&b);
         p->tc_offset_div2   = (int)rh265_se(&b);
      }
   }
   if ((p->has_scaling = (int)rh265_u1(&b)))
   {
      rh265_sl_defaults(&p->sl);
      if (rh265_parse_scaling_list_data(&b, &p->sl) < 0)
         return -1;
   }
   p->lists_modification_present       = (int)rh265_u1(&b);
   p->log2_parallel_merge_level        = (int)rh265_ue(&b) + 2;
   p->slice_segment_header_extension_present = (int)rh265_u1(&b);
   if (rh265_u1(&b))                    /* pps_extension_present_flag */
   {
      int range = rh265_u1(&b);
      if (rh265_un(&b, 7)) return rh265_bits_overrun(&b) ? -1 : -2;
      if (range)
      {
         if (p->transform_skip_enabled && rh265_ue(&b)) return -2;
         p->cross_component_prediction = rh265_u1(&b);
         if (rh265_u1(&b)) return -2;   /* CU chroma QP offset list */
         p->sao_offset_scale[0] = rh265_ue(&b);
         p->sao_offset_scale[1] = rh265_ue(&b);
         if (p->sao_offset_scale[0] > 6 || p->sao_offset_scale[1] > 6)
            return -1;
      }
   }
   if (rh265_bits_overrun(&b)) return -1;
   p->valid = 1;
   *out_id = pps_id;
   return 0;
}

/* ==================== rh265_slice.h ==================== */

/* PPS dimensions depend on the selected SPS, which may be replaced under
 * the same id. Derive and validate them when the pair is used, not when
 * the PPS arrives. Boundaries are in CTBs; the last tile absorbs the rest. */
static int rh265_tile_layout(const rh265_pps *p, const rh265_sps *s,
      int *cols, int *rows)
{
   int axis;
   for (axis = 0; axis < 2; axis++)
   {
      int n = p->tiles_enabled ? (axis ? p->tile_rows : p->tile_cols) : 1;
      int extent = axis ? s->ctb_h : s->ctb_w;
      const int *sizes = axis ? p->tile_height : p->tile_width;
      int *out = axis ? rows : cols;
      int i, sum = 0;
      if (n < 1 || n > extent) return -1;
      if (out) out[0] = 0;
      for (i = 1; i < n; i++)
      {
         if (p->tile_uniform)
            sum = i * extent / n;
         else
            sum += sizes[i - 1];
         if (sum >= extent) return -1;
         if (out) out[i] = sum;
      }
      if (out) out[n] = extent;
   }
   return 0;
}

#define RH265_SLICE_B 0
#define RH265_SLICE_P 1
#define RH265_SLICE_I 2

typedef struct
{
   int first_slice_in_pic;
   int dependent_segment;
   int pps_id;
   int slice_segment_address;
   int slice_type;
   int pic_output_flag;
   int colour_plane_id;
   int poc_lsb;
   rh265_st_rps rps;          /* resolved RPS for this slice */
   rh265_long_term_refs_t long_term;
   int short_term_rps_sps_idx;   /* -1 when coded in the slice header */
   unsigned short_term_rps_bits;
   int predictor_delta_pocs, no_output_of_prior_pics;
   int sao_luma, sao_chroma;
   int slice_qp;              /* SliceQpY */
   int cb_qp_offset, cr_qp_offset;   /* slice-level */
   int deblocking_filter_disabled;
   int beta_offset_div2, tc_offset_div2;
   int loop_filter_across_slices;

   /* P/B slices */
   int slice_tmvp;            /* slice_temporal_mvp_enabled_flag */
   int nb_refs[2];            /* num_ref_idx_lX_active */
   int rpl_mod[2];            /* ref_pic_list_modification_flag_lX */
   uint8_t list_entry[2][16];
   int mvd_l1_zero;
   int cabac_init;
   int collocated_from_l0;
   int collocated_ref_idx;
   int max_merge;             /* MaxNumMergeCand */
   /* pred_weight_table (weights already folded to (1<<denom) defaults) */
   int luma_log2_denom, chroma_log2_denom;
   int16_t luma_w[2][16], luma_o[2][16];
   int16_t chroma_w[2][16][2], chroma_o[2][16][2];

   /* WPP substream entry points: offsets between consecutive
    * substreams in escaped slice-data bytes (7.4.7.1) */
   int      num_entry_points;
   uint32_t entry_point[RH265_MAX_ENTRY_POINTS];   /* stays last */
} rh265_shdr;

/* A slice header is its fields and the entry points it codes: copies
 * and clears stop there, as nothing reads past num_entry_points. */
#define RH265_SHDR_HEAD offsetof(rh265_shdr, entry_point)
#define RH265_SHDR_COPY(dst, src) memcpy((dst), (src), RH265_SHDR_HEAD \
      + (size_t)(src)->num_entry_points * sizeof(uint32_t))

/* 7.3.6.3 pred_weight_table.  Weights fold to (1 << denom) and offsets
 * to 0 for references whose flag is absent, so the prediction stage can
 * apply the weighted formulas unconditionally when weighting is on. */
static int rh265_parse_pred_weight_table(rh265_bits *b, rh265_shdr *sh,
      int is_b, int chroma)
{
   int list, i, c;
   int nlists = is_b ? 2 : 1;
   uint8_t lflag[RH265_MAX_REFS], cflag[RH265_MAX_REFS];
   sh->luma_log2_denom = (int)rh265_ue(b);
   if (sh->luma_log2_denom > 7)
      return -1;
   sh->chroma_log2_denom = sh->luma_log2_denom + (chroma ? (int)rh265_se(b) : 0);
   if (sh->chroma_log2_denom < 0 || sh->chroma_log2_denom > 7)
      return -1;
   for (list = 0; list < nlists; list++)
   {
      int nrefs = sh->nb_refs[list];
      if (nrefs < 1 || nrefs > RH265_MAX_REFS)
         return -1;
      for (i = 0; i < nrefs; i++)
         lflag[i] = (uint8_t)rh265_u1(b);
      for (i = 0; i < nrefs; i++)
         cflag[i] = chroma ? (uint8_t)rh265_u1(b) : 0;
      for (i = 0; i < nrefs; i++)
      {
         sh->luma_w[list][i] = (int16_t)(1 << sh->luma_log2_denom);
         sh->luma_o[list][i] = 0;
         if (lflag[i])
         {
            int dw = (int)rh265_se(b);
            int o  = (int)rh265_se(b);
            if (dw < -128 || dw > 127 || o < -128 || o > 127)
               return -1;
            sh->luma_w[list][i] = (int16_t)((1 << sh->luma_log2_denom) + dw);
            sh->luma_o[list][i] = (int16_t)o;
         }
         for (c = 0; c < 2; c++)
         {
            sh->chroma_w[list][i][c] = (int16_t)(1 << sh->chroma_log2_denom);
            sh->chroma_o[list][i][c] = 0;
         }
         if (cflag[i])
            for (c = 0; c < 2; c++)
            {
               int dw = (int)rh265_se(b);
               int dof = (int)rh265_se(b);
               int w, o;
               if (dw < -128 || dw > 127 || dof < -512 || dof > 511)
                  return -1;
               w = (1 << sh->chroma_log2_denom) + dw;
               o = 128 + dof - ((128 * w) >> sh->chroma_log2_denom);
               sh->chroma_w[list][i][c] = (int16_t)w;
               sh->chroma_o[list][i][c] = (int16_t)rh265_clip3(-128, 127, o);
            }
      }
   }
   return 0;
}

/* Parse one slice segment header.  Returns 0 on success, -1 on
 * malformed data, -2 on valid-but-unsupported. */
static int rh265_parse_slice_header(rh265_bits *b, int nal_type,
      const rh265_sps *s, const rh265_pps *p, rh265_pps *pps_tab,
      rh265_sps *sps_tab, rh265_shdr *sh, const rh265_shdr *previous)
{
   int i;
   memset(sh, 0, RH265_SHDR_HEAD);
   sh->short_term_rps_sps_idx = -1;
   sh->first_slice_in_pic = (int)rh265_u1(b);
   if (RH265_IS_IRAP(nal_type))
      sh->no_output_of_prior_pics = (int)rh265_u1(b);
   sh->pps_id = (int)rh265_ue(b);
   if (sh->pps_id >= RH265_MAX_PPS || !pps_tab[sh->pps_id].valid)
      return -1;
   p = &pps_tab[sh->pps_id];
   s = &sps_tab[p->sps_id];
   if (!s->valid) return -1;
   if (p->cross_component_prediction && s->chroma_format_idc != 3) return -1;
   if (p->sao_offset_scale[0] > (unsigned)(s->bit_depth_luma > 10 ? s->bit_depth_luma - 10 : 0) ||
       p->sao_offset_scale[1] > (unsigned)(s->bit_depth_chroma > 10 ? s->bit_depth_chroma - 10 : 0))
      return -1;
   if (rh265_tile_layout(p, s, NULL, NULL) < 0) return -1;
   if (!sh->first_slice_in_pic)
   {
      int addr_bits;
      if (p->dependent_slice_segments_enabled)
         sh->dependent_segment = (int)rh265_u1(b);
      addr_bits = 0;
      while ((1 << addr_bits) < s->pic_size_ctbs) addr_bits++;
      sh->slice_segment_address = (int)rh265_un(b, addr_bits);
      if (!sh->slice_segment_address || sh->slice_segment_address >= s->pic_size_ctbs) return -1;
   }
   if (sh->dependent_segment)
   {
      int address = sh->slice_segment_address;
      if (!previous || previous->pps_id != sh->pps_id
            || previous->no_output_of_prior_pics != sh->no_output_of_prior_pics)
         return -1;
      /* The segment carries its own entry points and extension, while
       * picture/slice syntax belongs to the preceding independent segment. */
      memcpy(sh, previous, RH265_SHDR_HEAD);
      sh->first_slice_in_pic = 0;
      sh->dependent_segment = 1;
      sh->slice_segment_address = address;
      goto segment_tail;
   }
   for (i = 0; i < p->num_extra_slice_header_bits; i++)
      rh265_u1(b);
   sh->slice_type = (int)rh265_ue(b);
   if (sh->slice_type > 2) return -1;
   sh->pic_output_flag = 1;
   if (p->output_flag_present)
      sh->pic_output_flag = (int)rh265_u1(b);
   if (!RH265_IS_IDR(nal_type))
   {
      sh->poc_lsb = (int)rh265_un(b, s->log2_max_poc_lsb);
      if (!rh265_u1(b))                 /* short_term_ref_pic_set_sps_flag */
      {
         size_t start = b->bitpos;
         int predictor = -1;
         /* parse an explicit set at virtual index num_st_rps; inter-set
          * prediction only reads the sets already stored in the SPS, so
          * the SPS is passed directly (and never written) */
         if (rh265_parse_st_rps(b, s, s->num_st_rps, &sh->rps, 1, &predictor) < 0)
            return -1;
         sh->short_term_rps_bits = (unsigned)(b->bitpos - start);
         if (predictor >= 0)
            sh->predictor_delta_pocs = s->st_rps[predictor].num_negative
               + s->st_rps[predictor].num_positive;
      }
      else if (s->num_st_rps > 0)
      {
         int idx = 0, nbits = 0;
         while ((1 << nbits) < s->num_st_rps) nbits++;
         if (nbits)
            idx = (int)rh265_un(b, nbits);
         if (idx >= s->num_st_rps) return -1;
         sh->short_term_rps_sps_idx = idx;
         memcpy(&sh->rps, &s->st_rps[idx], sizeof(sh->rps));
      }
      if (s->long_term_ref_pics_present)
      {
         unsigned num_sps = s->num_long_term_ref_pics ? rh265_ue(b) : 0;
         unsigned num_pics = rh265_ue(b);
         unsigned n, index_bits = 0;
         uint64_t cycle = 0;
         if (rh265_bits_overrun(b) || num_sps > (unsigned)s->num_long_term_ref_pics
               || num_pics > RH265_MAX_REFS || num_sps > RH265_MAX_REFS - num_pics)
            return -1;
         while ((1u << index_bits) < (unsigned)s->num_long_term_ref_pics) index_bits++;
         sh->long_term.count = num_sps + num_pics;
         for (n = 0; n < sh->long_term.count; n++)
         {
            if (n < num_sps)
            {
               unsigned index = index_bits ? rh265_un(b, index_bits) : 0;
               if (index >= (unsigned)s->num_long_term_ref_pics) return -1;
               sh->long_term.poc_lsb[n] = (uint32_t)s->lt_ref_poc_lsb[index];
               sh->long_term.used[n] = (uint8_t)s->lt_used_by_curr[index];
            }
            else
            {
               sh->long_term.poc_lsb[n] = rh265_un(b, s->log2_max_poc_lsb);
               sh->long_term.used[n] = (uint8_t)rh265_u1(b);
            }
            sh->long_term.msb_present[n] = (uint8_t)rh265_u1(b);
            if (sh->long_term.msb_present[n])
            {
               unsigned delta = rh265_ue(b);
               if (!n || n == num_sps) cycle = delta;
               else cycle += delta;
            }
            if (cycle > UINT32_MAX || rh265_bits_overrun(b)) return -1;
            sh->long_term.msb_cycle[n] = sh->long_term.msb_present[n] ? (uint32_t)cycle : 0;
         }
      }
      if (s->temporal_mvp_enabled)
         sh->slice_tmvp = (int)rh265_u1(b);
   }
   if (s->sao_enabled)
   {
      sh->sao_luma   = (int)rh265_u1(b);
      sh->sao_chroma = s->chroma_format_idc && rh265_u1(b);
   }
   if (sh->slice_type != RH265_SLICE_I)
   {
      int is_b = (sh->slice_type == RH265_SLICE_B);
      int num_pics_total_curr = 0;
      sh->nb_refs[0] = p->num_ref_idx_l0_default;
      sh->nb_refs[1] = is_b ? p->num_ref_idx_l1_default : 0;
      if (rh265_u1(b))                  /* num_ref_idx_active_override */
      {
         sh->nb_refs[0] = (int)rh265_ue(b) + 1;
         if (is_b)
            sh->nb_refs[1] = (int)rh265_ue(b) + 1;
      }
      if (sh->nb_refs[0] > RH265_MAX_REFS ||
          sh->nb_refs[1] > RH265_MAX_REFS)
         return -1;
      for (i = 0; i < sh->rps.num_negative; i++)
         if (sh->rps.used_s0[i])
            num_pics_total_curr++;
      for (i = 0; i < sh->rps.num_positive; i++)
         if (sh->rps.used_s1[i])
            num_pics_total_curr++;
      for (i = 0; i < (int)sh->long_term.count; i++)
         num_pics_total_curr += sh->long_term.used[i];
      if (p->lists_modification_present && num_pics_total_curr > 1)
      {
         int nbits = 0, list, j;
         while ((1 << nbits) < num_pics_total_curr) nbits++;
         for (list = 0; list < (is_b ? 2 : 1); list++)
         {
            sh->rpl_mod[list] = (int)rh265_u1(b);
            if (sh->rpl_mod[list])
               for (j = 0; j < sh->nb_refs[list]; j++)
               {
                  int e = (int)rh265_un(b, nbits);
                  if (e >= num_pics_total_curr) return -1;
                  sh->list_entry[list][j] = (uint8_t)e;
               }
         }
      }
      if (is_b)
         sh->mvd_l1_zero = (int)rh265_u1(b);
      if (p->cabac_init_present)
         sh->cabac_init = (int)rh265_u1(b);
      sh->collocated_from_l0 = 1;
      if (sh->slice_tmvp)
      {
         if (is_b)
            sh->collocated_from_l0 = (int)rh265_u1(b);
         if ((sh->collocated_from_l0 && sh->nb_refs[0] > 1) ||
             (!sh->collocated_from_l0 && sh->nb_refs[1] > 1))
         {
            sh->collocated_ref_idx = (int)rh265_ue(b);
            if (sh->collocated_ref_idx >=
                  sh->nb_refs[sh->collocated_from_l0 ? 0 : 1])
               return -1;
         }
      }
      if ((p->weighted_pred && sh->slice_type == RH265_SLICE_P) ||
          (p->weighted_bipred && is_b))
      {
         if (rh265_parse_pred_weight_table(b, sh, is_b, s->chroma_format_idc) < 0)
            return -1;
      }
      sh->max_merge = 5 - (int)rh265_ue(b);
      if (sh->max_merge < 1 || sh->max_merge > 5)
         return -1;
   }
   sh->slice_qp = p->init_qp + (int)rh265_se(b);
   if (sh->slice_qp < -6 * (s->bit_depth_luma - 8) || sh->slice_qp > 51) return -1;
   if (p->slice_chroma_qp_offsets_present)
   {
      sh->cb_qp_offset = (int)rh265_se(b);
      sh->cr_qp_offset = (int)rh265_se(b);
   }
   sh->deblocking_filter_disabled = p->deblocking_filter_disabled;
   sh->beta_offset_div2 = p->beta_offset_div2;
   sh->tc_offset_div2   = p->tc_offset_div2;
   {
      int override = 0;
      if (p->deblocking_filter_override_enabled)
         override = (int)rh265_u1(b);
      if (override)
      {
         sh->deblocking_filter_disabled = (int)rh265_u1(b);
         if (!sh->deblocking_filter_disabled)
         {
            sh->beta_offset_div2 = (int)rh265_se(b);
            sh->tc_offset_div2   = (int)rh265_se(b);
         }
      }
   }
   sh->loop_filter_across_slices = p->loop_filter_across_slices;
   if (p->loop_filter_across_slices &&
       (sh->sao_luma || sh->sao_chroma || !sh->deblocking_filter_disabled))
      sh->loop_filter_across_slices = (int)rh265_u1(b);
segment_tail:
   sh->num_entry_points = 0;
   if (p->tiles_enabled || p->entropy_coding_sync_enabled)
   {
      /* Each tile, or each CTB row within a WPP tile, is a substream. */
      int n = (int)rh265_ue(b);
      if (n < 0 || n > RH265_MAX_ENTRY_POINTS)
         return -1;
      if (n > 0)
      {
         int olen = (int)rh265_ue(b) + 1;
         if (olen < 1 || olen > 32)
            return -1;
         sh->num_entry_points = n;
         for (i = 0; i < n; i++)
         {
            uint32_t offset = rh265_un(b, olen);
            if (offset == UINT32_MAX) return -1;
            sh->entry_point[i] = offset + 1;
         }
      }
   }
   if (p->slice_segment_header_extension_present)
   {
      int len = (int)rh265_ue(b);
      if (rh265_bits_overrun(b) || (size_t)len > b->size - (b->bitpos >> 3))
         return -1;
      for (i = 0; i < len; i++)
         rh265_un(b, 8);
   }
   /* byte_alignment() */
   if (!rh265_u1(b)) return -1;         /* alignment_bit_equal_to_one */
   while (b->bitpos & 7)
      if (rh265_u1(b)) return -1;
   if (rh265_bits_overrun(b)) return -1;
   return 0;
}

/* ==================== rh265_cabac_tables.h ==================== */
/* CABAC core tables (H.265 clause 9.3.4.3).  The arithmetic engine is
 * the same M-coder as H.264 (identical rangeTabLPS and state
 * transitions); the tables and the engine below are ported from
 * rh264.c. */

/* Table 9-46: rangeTabLps[pStateIdx][qRangeIdx] */
static const uint8_t rh265_rangeTabLPS[64][4]={
 {128,176,208,240},{128,167,197,227},{128,158,187,216},{123,150,178,205},
 {116,142,169,195},{111,135,160,185},{105,128,152,175},{100,122,144,166},
 { 95,116,137,158},{ 90,110,130,150},{ 85,104,123,142},{ 81, 99,117,135},
 { 77, 94,111,128},{ 73, 89,105,122},{ 69, 85,100,116},{ 66, 80, 95,110},
 { 62, 76, 90,104},{ 59, 72, 86, 99},{ 56, 69, 81, 94},{ 53, 65, 77, 89},
 { 51, 62, 73, 85},{ 48, 59, 69, 80},{ 46, 56, 66, 76},{ 43, 53, 63, 72},
 { 41, 50, 59, 69},{ 39, 48, 56, 65},{ 37, 45, 54, 62},{ 35, 43, 51, 59},
 { 33, 41, 48, 56},{ 32, 39, 46, 53},{ 30, 37, 43, 50},{ 29, 35, 41, 48},
 { 27, 33, 39, 45},{ 26, 31, 37, 43},{ 24, 30, 35, 41},{ 23, 28, 33, 39},
 { 22, 27, 32, 37},{ 21, 26, 30, 35},{ 20, 24, 29, 33},{ 19, 23, 27, 31},
 { 18, 22, 26, 30},{ 17, 21, 25, 28},{ 16, 20, 23, 27},{ 15, 19, 22, 25},
 { 14, 18, 21, 24},{ 14, 17, 20, 23},{ 13, 16, 19, 22},{ 12, 15, 18, 21},
 { 12, 14, 17, 20},{ 11, 14, 16, 19},{ 11, 13, 15, 18},{ 10, 12, 15, 17},
 { 10, 12, 14, 16},{  9, 11, 13, 15},{  9, 11, 12, 14},{  8, 10, 12, 14},
 {  8,  9, 11, 13},{  7,  9, 11, 12},{  7,  9, 10, 12},{  7,  8, 10, 11},
 {  6,  8,  9, 11},{  6,  7,  9, 10},{  6,  7,  8,  9},{  2,  2,  2,  2}};

/* Table 9-47: transIdxLps / transIdxMps */
static const uint8_t rh265_transIdxLPS[64]={
  0, 0, 1, 2, 2, 4, 4, 5, 6, 7, 8, 9, 9,11,11,12,
 13,13,15,15,16,16,18,18,19,19,21,21,22,22,23,24,
 24,25,26,26,27,27,28,29,29,30,30,30,31,32,32,33,
 33,33,34,34,35,35,35,36,36,36,37,37,37,38,38,63};
static const uint8_t rh265_transIdxMPS[64]={
  1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,15,16,
 17,18,19,20,21,22,23,24,25,26,27,28,29,30,31,32,
 33,34,35,36,37,38,39,40,41,42,43,44,45,46,47,48,
 49,50,51,52,53,54,55,56,57,58,59,60,61,62,62,63};

/* Context ordering and initValue tables extracted programmatically from
 * FFmpeg libavcodec/hevc/cabac.c (init_values[3][HEVC_CONTEXTS]); the
 * values are the initValue entries of ITU-T H.265 tables 9-5..9-31 laid
 * out per syntax element, indexed by initType 0..2.  No table is
 * hand-transcribed. */
enum
{
   RH265_CTX_SAO_MERGE_FLAG = 0,
   RH265_CTX_SAO_TYPE_IDX = 1,
   RH265_CTX_SAO_EO_CLASS = 2,
   RH265_CTX_SAO_BAND_POSITION = 2,
   RH265_CTX_SAO_OFFSET_ABS = 2,
   RH265_CTX_SAO_OFFSET_SIGN = 2,
   RH265_CTX_END_OF_SLICE_FLAG = 2,
   RH265_CTX_SPLIT_CODING_UNIT_FLAG = 2,
   RH265_CTX_CU_TRANSQUANT_BYPASS_FLAG = 5,
   RH265_CTX_SKIP_FLAG = 6,
   RH265_CTX_CU_QP_DELTA = 9,
   RH265_CTX_PRED_MODE_FLAG = 12,
   RH265_CTX_PART_MODE = 13,
   RH265_CTX_PCM_FLAG = 17,
   RH265_CTX_PREV_INTRA_LUMA_PRED_FLAG = 17,
   RH265_CTX_MPM_IDX = 18,
   RH265_CTX_REM_INTRA_LUMA_PRED_MODE = 18,
   RH265_CTX_INTRA_CHROMA_PRED_MODE = 18,
   RH265_CTX_MERGE_FLAG = 20,
   RH265_CTX_MERGE_IDX = 21,
   RH265_CTX_INTER_PRED_IDC = 22,
   RH265_CTX_REF_IDX_L0 = 27,
   RH265_CTX_REF_IDX_L1 = 29,
   RH265_CTX_ABS_MVD_GREATER0_FLAG = 31,
   RH265_CTX_ABS_MVD_GREATER1_FLAG = 33,
   RH265_CTX_ABS_MVD_MINUS2 = 35,
   RH265_CTX_MVD_SIGN_FLAG = 35,
   RH265_CTX_MVP_LX_FLAG = 35,
   RH265_CTX_NO_RESIDUAL_DATA_FLAG = 36,
   RH265_CTX_SPLIT_TRANSFORM_FLAG = 37,
   RH265_CTX_CBF_LUMA = 40,
   RH265_CTX_CBF_CB_CR = 42,
   RH265_CTX_TRANSFORM_SKIP_FLAG = 47,
   RH265_CTX_EXPLICIT_RDPCM_FLAG = 49,
   RH265_CTX_EXPLICIT_RDPCM_DIR_FLAG = 51,
   RH265_CTX_LAST_SIGNIFICANT_COEFF_X_PREFIX = 53,
   RH265_CTX_LAST_SIGNIFICANT_COEFF_Y_PREFIX = 71,
   RH265_CTX_LAST_SIGNIFICANT_COEFF_X_SUFFIX = 89,
   RH265_CTX_LAST_SIGNIFICANT_COEFF_Y_SUFFIX = 89,
   RH265_CTX_SIGNIFICANT_COEFF_GROUP_FLAG = 89,
   RH265_CTX_SIGNIFICANT_COEFF_FLAG = 93,
   RH265_CTX_COEFF_ABS_LEVEL_GREATER1_FLAG = 137,
   RH265_CTX_COEFF_ABS_LEVEL_GREATER2_FLAG = 161,
   RH265_CTX_COEFF_ABS_LEVEL_REMAINING = 167,
   RH265_CTX_COEFF_SIGN_FLAG = 167,
   RH265_CTX_LOG2_RES_SCALE_ABS = 167,
   RH265_CTX_RES_SCALE_SIGN_FLAG = 175,
   RH265_CTX_CU_CHROMA_QP_OFFSET_FLAG = 177,
   RH265_CTX_CU_CHROMA_QP_OFFSET_IDX = 178,
   RH265_CTX_COUNT = 179
};

static const uint8_t rh265_ctx_init[3][RH265_CTX_COUNT]={
   {
   153,200,139,141,157,154,154,154,154,154,154,154,154,184,154,
   154,154,184,63,139,154,154,154,154,154,154,154,154,154,154,
   154,154,154,154,154,154,154,153,138,138,111,141,94,138,182,
   154,154,139,139,139,139,139,139,110,110,124,125,140,153,125,
   127,140,109,111,143,127,111,79,108,123,63,110,110,124,125,
   140,153,125,127,140,109,111,143,127,111,79,108,123,63,91,
   171,134,141,111,111,125,110,110,94,124,108,124,107,125,141,
   179,153,125,107,125,141,179,153,125,107,125,141,179,153,125,
   140,139,182,182,152,136,152,136,153,136,139,111,136,139,111,
   141,111,140,92,137,138,140,152,138,139,153,74,149,92,139,
   107,122,152,140,179,166,182,140,227,122,197,138,153,136,167,
   152,152,154,154,154,154,154,154,154,154,154,154,154,154
   },
   {
   153,185,107,139,126,154,197,185,201,154,154,154,149,154,139,
   154,154,154,152,139,110,122,95,79,63,31,31,153,153,153,
   153,140,198,140,198,168,79,124,138,94,153,111,149,107,167,
   154,154,139,139,139,139,139,139,125,110,94,110,95,79,125,
   111,110,78,110,111,111,95,94,108,123,108,125,110,94,110,
   95,79,125,111,110,78,110,111,111,95,94,108,123,108,121,
   140,61,154,155,154,139,153,139,123,123,63,153,166,183,140,
   136,153,154,166,183,140,136,153,154,166,183,140,136,153,154,
   170,153,123,123,107,121,107,121,167,151,183,140,151,183,140,
   140,140,154,196,196,167,154,152,167,182,182,134,149,136,153,
   121,136,137,169,194,166,167,154,167,137,182,107,167,91,122,
   107,167,154,154,154,154,154,154,154,154,154,154,154,154
   },
   {
   153,160,107,139,126,154,197,185,201,154,154,154,134,154,139,
   154,154,183,152,139,154,137,95,79,63,31,31,153,153,153,
   153,169,198,169,198,168,79,224,167,122,153,111,149,92,167,
   154,154,139,139,139,139,139,139,125,110,124,110,95,94,125,
   111,111,79,125,126,111,111,79,108,123,93,125,110,124,110,
   95,94,125,111,111,79,125,126,111,111,79,108,123,93,121,
   140,61,154,170,154,139,153,139,123,123,63,124,166,183,140,
   136,153,154,166,183,140,136,153,154,166,183,140,136,153,154,
   170,153,138,138,122,121,122,121,167,151,183,140,151,183,140,
   140,140,154,196,167,167,154,152,167,182,182,134,149,136,153,
   121,136,122,169,208,166,167,154,152,167,182,107,167,91,107,
   107,167,154,154,154,154,154,154,154,154,154,154,154,154
   },
};

/* ---- rh265_cabac.h ---- */

/* @value is ivlOffset with the @cnt bits that follow it, 16 of them or
 * more between calls, so that a bin compares and subtracts and a run of
 * bypass bins divides. Bytes past the end read as zero. */
typedef struct
{
   const uint8_t *data;
   size_t   pos, size;
   size_t   value;
   uint32_t range;                       /* ivlCurrRange */
   int      cnt;
   uint8_t  state[RH265_CTX_COUNT];
   uint8_t  mps[RH265_CTX_COUNT];
} rh265_cabac;

static void rh265_cabac_refill(rh265_cabac *c)
{
   if (sizeof(c->value) > 4 && c->pos + 4 <= c->size)
   {
      const uint8_t *p = c->data + c->pos;
      c->value = ((c->value << 16) << 16) | ((uint32_t)p[0] << 24)
            | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
      c->pos  += 4;
      c->cnt  += 32;
      return;
   }
   do
   {
      c->value = (c->value << 8) | (c->pos < c->size ? c->data[c->pos] : 0);
      c->pos++;
      c->cnt  += 8;
   } while (c->cnt < 16);
}

static void rh265_cabac_init_engine(rh265_cabac *c,
      const uint8_t *data, size_t pos, size_t size)
{
   c->data  = data;
   c->pos   = pos;
   c->size  = size;
   c->value = 0;
   c->range = 510;
   c->cnt   = -9;
   rh265_cabac_refill(c);
   /* no stream starts with 510 or 511 (9.3.2.5); held below the range,
    * as it is from here on, whatever a damaged one does */
   if (c->value >= (size_t)c->range << c->cnt)
      c->value = ((size_t)c->range << c->cnt) - 1;
}

/* The first byte that no bit has been taken from */
static size_t rh265_cabac_next_byte(const rh265_cabac *c)
{
   size_t pos = c->pos - (size_t)(c->cnt >> 3);
   return pos < c->size ? pos : c->size;
}

/* 9.3.2.2 context initialisation from the 8-bit initValue at SliceQpY.
 * initType is 0 for I slices, 1/2 for P/B (per cabac_init_flag). */
static void rh265_cabac_init_contexts(rh265_cabac *c, int sliceQP, int initType)
{
   int i;
   int qp = rh265_clip3(0, 51, sliceQP);
   for (i = 0; i < RH265_CTX_COUNT; i++)
   {
      int iv  = rh265_ctx_init[initType][i];
      int m   = ((iv >> 4) * 5) - 45;
      int n   = ((iv & 15) << 3) - 16;
      int pre = rh265_clip3(1, 126, ((m * qp) >> 4) + n);
      if (pre <= 63) { c->state[i] = (uint8_t)(63 - pre); c->mps[i] = 0; }
      else           { c->state[i] = (uint8_t)(pre - 64); c->mps[i] = 1; }
   }
}

static int rh265_cabac_decode(rh265_cabac *c, int ctxIdx)
{
   int pState     = c->state[ctxIdx];
   int bin        = c->mps[ctxIdx];
   uint32_t rLPS  = rh265_rangeTabLPS[pState][(c->range >> 6) & 3];
   uint32_t range = c->range - rLPS;
   size_t scaled  = (size_t)range << c->cnt;
   int n;
   if (c->value >= scaled)
   {
      c->value -= scaled;
      if (pState == 0)
         c->mps[ctxIdx] = (uint8_t)(1 - bin);
      bin      ^= 1;
      c->state[ctxIdx] = rh265_transIdxLPS[pState];
      /* 6 to 240, so one to six doublings restore it */
      n         = (int)compat_clz_u32(rLPS) - 23;
      c->range  = rLPS << n;
   }
   else
   {
      c->state[ctxIdx] = rh265_transIdxMPS[pState];
      /* never below 128 */
      n         = (int)((range >> 8) ^ 1);
      c->range  = range << n;
   }
   c->cnt -= n;
   if (c->cnt < 16)
      rh265_cabac_refill(c);
   return bin;
}

static int rh265_cabac_bypass(rh265_cabac *c)
{
   size_t scaled = (size_t)c->range << --c->cnt;
   int bin       = c->value >= scaled;
   if (bin)
      c->value -= scaled;
   if (c->cnt < 16)
      rh265_cabac_refill(c);
   return bin;
}

/* The next @n bypass bins, 1 to 16, the first of them on top: a bin is
 * a step of the long division of the offset by the range */
static RH265_INLINE uint32_t rh265_cabac_bypass_bits(rh265_cabac *c, int n)
{
   uint32_t v;
   c->cnt   -= n;
   v         = (uint32_t)(c->value >> c->cnt) / c->range;
   c->value -= (size_t)(v * c->range) << c->cnt;
   if (c->cnt < 16)
      rh265_cabac_refill(c);
   return v;
}

static int rh265_cabac_terminate(rh265_cabac *c)
{
   c->range -= 2;
   if (c->value >= (size_t)c->range << c->cnt)
      return 1;
   if (c->range < 256)
   {
      c->range <<= 1;
      if (--c->cnt < 16)
         rh265_cabac_refill(c);
   }
   return 0;
}

/* ==================== rh265_scan.h ==================== */
/* Coefficient-group and in-group scan orders and the significance-map
 * context maps (H.265 clauses 6.5.3 and 9.3.4.2.5), extracted from
 * FFmpeg libavcodec/hevc/{data.c,cabac.c}. */

static const uint8_t rh265_scan_1x1[1]={0};
static const uint8_t rh265_diag4x4_x[16]={0,0,1,0,1,2,0,1,2,3,1,2,3,2,3,3};
static const uint8_t rh265_diag4x4_y[16]={0,1,0,2,1,0,3,2,1,0,3,2,1,3,2,3};
static const uint8_t rh265_diag2x2_x[4]={0,0,1,1};
static const uint8_t rh265_diag2x2_y[4]={0,1,0,1};
static const uint8_t rh265_diag2x2_inv[2][2]={{0,2},{1,3}};
static const uint8_t rh265_diag4x4_inv[4][4]={
   {0,2,5,9},{1,4,8,12},{3,7,11,14},{6,10,13,15}};
static const uint8_t rh265_diag8x8_x[64]={
   0,0,1,0,1,2,0,1,2,3,0,1,2,3,4,0,1,2,3,4,5,0,1,2,3,4,5,6,
   0,1,2,3,4,5,6,7,1,2,3,4,5,6,7,2,3,4,5,6,7,3,4,5,6,7,4,5,
   6,7,5,6,7,6,7,7};
static const uint8_t rh265_diag8x8_y[64]={
   0,1,0,2,1,0,3,2,1,0,4,3,2,1,0,5,4,3,2,1,0,6,5,4,3,2,1,0,
   7,6,5,4,3,2,1,0,7,6,5,4,3,2,1,7,6,5,4,3,2,7,6,5,4,3,7,6,
   5,4,7,6,5,7,6,7};
static const uint8_t rh265_diag8x8_inv[8][8]={
   { 0, 2, 5, 9,14,20,27,35},{ 1, 4, 8,13,19,26,34,42},
   { 3, 7,12,18,25,33,41,48},{ 6,11,17,24,32,40,47,53},
   {10,16,23,31,39,46,52,57},{15,22,30,38,45,51,56,60},
   {21,29,37,44,50,55,59,62},{28,36,43,49,54,58,61,63}};
static const uint8_t rh265_horiz2x2_x[4]={0,1,0,1};
static const uint8_t rh265_horiz2x2_y[4]={0,0,1,1};
static const uint8_t rh265_horiz4x4_x[16]={0,1,2,3,0,1,2,3,0,1,2,3,0,1,2,3};
static const uint8_t rh265_horiz4x4_y[16]={0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3};
static const uint8_t rh265_horiz8x8_inv[8][8]={
   { 0, 1, 2, 3,16,17,18,19},{ 4, 5, 6, 7,20,21,22,23},
   { 8, 9,10,11,24,25,26,27},{12,13,14,15,28,29,30,31},
   {32,33,34,35,48,49,50,51},{36,37,38,39,52,53,54,55},
   {40,41,42,43,56,57,58,59},{44,45,46,47,60,61,62,63}};

/* significance-map context maps composed with the intra-CG scan,
 * indexed by scan position; rows: 4x4 map, prev_sig 0/1/2, default */
static const uint8_t rh265_sig_ctx_map[3][5*16]={
   {  /* diagonal */
      0,2,1,6,3,4,7,6,4,5,7,8,5,8,8,8,
      1,1,1,1,1,1,0,0,0,0,0,0,0,0,0,0,
      2,1,2,0,1,2,0,0,1,2,0,0,1,0,0,0,
      2,2,1,2,1,0,2,1,0,0,1,0,0,0,0,0,
      2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2
   },
   {  /* horizontal */
      0,1,4,5,2,3,4,5,6,6,8,8,7,7,8,8,
      1,1,1,0,1,1,0,0,1,0,0,0,0,0,0,0,
      2,2,2,2,1,1,1,1,0,0,0,0,0,0,0,0,
      2,1,0,0,2,1,0,0,2,1,0,0,2,1,0,0,
      2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2
   },
   {  /* vertical */
      0,2,6,7,1,3,6,7,4,4,8,8,5,5,8,8,
      1,1,1,0,1,1,0,0,1,0,0,0,0,0,0,0,
      2,1,0,0,2,1,0,0,2,1,0,0,2,1,0,0,
      2,2,2,2,1,1,1,1,0,0,0,0,0,0,0,0,
      2,2,2,2,2,2,2,2,2,2,2,2,2,2,2,2
   }
};

/* ==================== rh265_frame.h ==================== */

typedef struct
{
   uint8_t type_idx[3];       /* 0 off, 1 band, 2 edge */
   uint8_t band_pos[3];
   uint8_t eo_class[3];
   int8_t  off[3][4];
} rh265_sao_params;

/* ==================== rh265_pic.h ==================== */

typedef struct { int16_t x, y; } rh265_mv;

/* Motion metadata per 4x4 luma block.  The POC of each reference is
 * stored directly (rather than a list index) so TMVP by later pictures
 * and boundary-strength ref comparisons never need the originating
 * slice's reference lists. */
typedef struct
{
   rh265_mv mv[2];
   int32_t  poc[2];
   int8_t   ref_idx[2];
   uint8_t  pred;             /* 0 intra, 1 L0, 2 L1, 3 bi */
   uint8_t  long_term;        /* reference-class bits for L0/L1 */
} rh265_mvfield;

#define RH265_MAX_DPB  18
#define RH265_MAX_CTX  8
#define RH265_NAL_POOL 32

/* A pool slot holds a pointer or nothing, and changes hands in one
 * atomic swap: whoever swaps a pointer out owns it. Without pointer
 * atomics a decoder runs on the one thread that calls it, so its
 * slots are plain. */
#ifdef RETRO_ATOMIC_HAS_PTR
typedef retro_atomic_ptr_t rh265_slot_t;
#define rh265_slot_peek(s)    retro_atomic_load_relaxed_ptr(s)
#define rh265_slot_take(s)    retro_atomic_exchange_ptr((s), NULL)
#define rh265_slot_fill(s, p) retro_atomic_cas_ptr((s), NULL, (p))
#else
typedef void *rh265_slot_t;
#define rh265_slot_peek(s)    (*(s))

static void *rh265_slot_take(rh265_slot_t *s)
{
   void *p = *s;
   *s      = NULL;
   return p;
}

static int rh265_slot_fill(rh265_slot_t *s, void *p)
{
   if (*s)
      return 0;
   *s = p;
   return 1;
}
#endif

typedef struct
{
   int64_t timestamp;
   /* The three planes and the motion field are views into arena. */
   uint8_t *arena;
   uint8_t *pl[3];            /* Y, U, V planes */
   struct { int width, height, stride; size_t offset; } visible[3];
   int bit_depth;
   rh265_mvfield *mvf;        /* per 4x4, kept for TMVP */
   int      poc;
   int      is_ref;           /* member of the active RPS */
   int      long_term;
   int      needed_out;       /* not yet emitted through the API */
   int      discard_output;
   int      in_use;
   int      rows;             /* CTB rows of its own SPS */
   /* CTB rows of this picture that are final - reconstructed,
    * deblocked, SAO'd, nothing writes them again - counted from the
    * top by the row hook and set to the whole picture at the finish.
    * A picture predicting from this one waits on it, for the rows its
    * read reaches and no more; on one thread it is complete before
    * anyone asks. */
   retro_atomic_int_t rows_final;
   /* In-flight decoding and reference users retain the slot. */
   retro_atomic_int_t readers;
} rh265_pic;

#define RH265_MAX_PB 64
/* No slice's offsets, which pack to 0xcc at most */
#define RH265_NO_DEBLOCK 0xff

/* An SPS/PPS pair as one picture decodes against it. Snapshots are
 * shared: every picture whose parameter sets are unchanged holds the
 * same one, and a snapshot no picture holds keeps its contents until
 * it is wanted again or overwritten. Taken and let go on the
 * submitting thread only. */
typedef struct rh265_pic_params
{
   rh265_sps sps;
   rh265_pps pps;
   struct rh265_pic_params *next;   /* every snapshot made */
   unsigned sps_ver, pps_ver;
   int sps_id, pps_id;
   int refs;                        /* contexts holding it */
} rh265_pic_params;

typedef struct
{
   rh265_pic_params *params;
   const rh265_sps *sps;
   const rh265_pps *pps;
   rh265_shdr sh;

   uint8_t *pl[3];            /* aliases of the current picture's planes */
   int strd[3];
   void  *sao_band[3];        /* SAO's band of deblocked samples, per plane */
   size_t sao_band_cap[3];
   /* The loop filters run a CTB row at a time behind the decode: rows
    * below rows_deblocked are deblocked, rows below rows_sao are done
    * with SAO too - and final. A picture the hook could not take (the
    * wavefront, more than one slice) filters whole at the finish. */
   int    rows_deblocked;
   int    rows_sao;
   int    sao_wanted;         /* any CTB of the picture asked for SAO */
   /* the picture's queued slices, how their run ended, and the
    * pictures this one holds as a reader while it decodes */
   struct rh265_slice_job *jobs, *jobs_tail;
   int    job_rc;
   int    completed;
   int    posted;
   int    ctb_end;            /* CTBs decoded so far, in order */
   retro_atomic_int_t busy;
   struct rh265_video *owner;
   rh265_pic *pinned[2 * RH265_MAX_REFS + 2];
   int    npinned;
   int pw[3], ph[3];

   /* current picture and its reference lists */
   rh265_pic *cur;
   rh265_pic *ref_list[2][RH265_MAX_REFS];
   int        ref_poc[2][RH265_MAX_REFS];
   uint8_t    ref_long_term[2][RH265_MAX_REFS];
   int        nb_refs[2];
   rh265_pic *col_ref;        /* TMVP collocated picture */
   rh265_mvfield *mvf;        /* alias of cur->mvf */

   /* per-4x4 (luma coords >> 2) metadata */
   /* The per-block and per-CTB maps from ipm through ctb_deblock are
    * views into this one block, sized from the SPS geometry. */
   uint8_t *meta;
   uint8_t *ipm;              /* luma intra prediction mode */
   uint8_t *ctd;              /* coding-tree depth */
   uint8_t *vedge, *hedge;    /* deblocking boundary strength (0..2) */
   uint8_t *nzc;              /* luma TB has nonzero coefficients */
   uint8_t *skipm;            /* cu_skip_flag per 4x4 */
   int w4, h4;

   int8_t *qpy;
   uint8_t *bypm;             /* per 8x8: the CU codes its residual as is (transquant bypass) */               /* QpY per 8x8 (luma coords >> 3) */
   int w8, h8;

   rh265_sao_params *sao;     /* per CTB */

   rh265_cabac cb;

   /* current-slice decode state */
   int slice_start_zaddr;
   int        slice_start_ctb;   /* raster CTB address of the slice start */
   int tile_col_bd[21], tile_row_bd[23];
   int tile_left, tile_right, tile_top, tile_bottom;

   /* Large per-call work buffers.  These live here rather than on the
    * stack because several console targets run threads on 8 KiB
    * stacks; the decode call tree is single-threaded and none of these
    * are live across the calls that use them. */
   /* Predictions before rounding: 16 bits hold them up to 12-bit video */
   union { int i[RH265_MAX_PB * RH265_MAX_PB];
           int16_t s[RH265_MAX_PB * RH265_MAX_PB]; } mc_val0, mc_val1;
   /* element capacity for either pel width; the bit-depth template
    * views this as RH265_PEL[] */
   uint16_t mc_patch[(RH265_MAX_PB + 7) * (RH265_MAX_PB + 7)];
   union { int i[(RH265_MAX_PB + 7) * RH265_MAX_PB];
           int16_t s[(RH265_MAX_PB + 7) * RH265_MAX_PB]; } mc_tmp;
   int32_t  coeff_scratch[32 * 32];
   int32_t  luma_residual[32 * 32];

   /* active scaling lists (PPS override, else SPS defaults/coded);
    * NULL when scaling_list_enabled is off, keeping the flat-16
    * dequantisation path untouched */
   const rh265_scaling *sl;

   /* per-CTB slice index and its loop_filter_across_slices flag, for
    * the 8.7.2/8.7.3 slice-boundary filtering restriction */
   uint16_t *ctb_slice;
   uint8_t  *ctb_lf_across;
   /* the slice's deblocking offsets, halved and raised by 6, beta's in
    * the high nibble; RH265_NO_DEBLOCK */
   uint8_t  *ctb_deblock;
   int       slice_seq;

   /* WPP row-context storage (9.3.2.3) */
   uint8_t  wpp_state[RH265_CTX_COUNT];
   uint8_t  wpp_mps[RH265_CTX_COUNT];
   int wpp_have_save;

   /* active bit depth and its per-depth function table */
   int      bd;
   int      pel_bytes;
   const struct rh265_bd_fns_s *fns;
   int cur_zaddr;             /* z-scan address of the current TU/CU origin */
   int qp_y;                  /* current QpY */
   int qp_y_pred;             /* qPY_PREV of 8.6.1 */
   int first_qg;
   int cu_qp_delta;           /* pending delta for the current quant group */
   int is_cu_qp_delta_coded;
   int cu_transquant_bypass;  /* the CU being decoded codes its residual as is */
   int intra_split;           /* PartMode == PART_NxN */
   int intra_pred_mode[4];    /* luma modes of the (up to 4) PUs */
   int intra_pred_mode_c[4];
   uint8_t chroma_mode_derived[4];
   int pu_log2, pu_x0, pu_y0; /* current CU for chroma-mode DM lookup */

   /* current-CU inter state */
   int cu_pred_intra;         /* CuPredMode == MODE_INTRA */
   int part_mode;             /* RH265_PART_* */
   int cu_x, cu_y, cu_log2;   /* current CU geometry */
   int ct_depth_cur;          /* ctDepth of the current CU */
   int meta_ctbs;             /* CTBs the per-CTB tables in meta hold */
   int max_merge;             /* MaxNumMergeCand */
   int slice_tmvp;            /* slice_temporal_mvp_enabled_flag */
} rh265_dec;

/* One slice's data decode, queued on its picture's context: the
 * unescape buffer it was parsed from (the job takes the buffer; the
 * decoder draws another from a pool), the slice header and the lists
 * as the submitter built them. Drained on the submitting thread this
 * is the decoder as it was; on a pool thread it is a picture in
 * flight. */
typedef struct rh265_slice_job
{
   struct rh265_slice_job *next;
   uint8_t   *buf;
   size_t     cap;
   size_t     rbsp_off, rbsp_size;
   int        esc_count;
   int        slice_seq;
   rh265_shdr sh;
   rh265_pic *ref_list[2][RH265_MAX_REFS];
   rh265_pic *col_ref;
   int ref_poc[2][RH265_MAX_REFS];
   uint8_t ref_long_term[2][RH265_MAX_REFS];
   int nb_refs[2];
   int max_merge, slice_tmvp;
} rh265_slice_job;

/* A reference read waits for the rows it reaches (defined with the
 * row hook below). */
static void rh265_ref_wait_rows(const rh265_dec *d, const rh265_pic *ref,
      int row);

/* Per-bit-depth entry points, instantiated from rh265_bd.inc.  Common
 * code never touches samples directly: everything pixel-typed goes
 * through this table, selected once per SPS activation. */
typedef struct rh265_bd_fns_s
{
   void (*intra_pred)(rh265_dec *d, int x0, int y0, int log2_size,
         int c_idx, int mode);
   void (*add_residual)(rh265_dec *d, int c_idx, int px, int py,
         const int32_t *coeffs, int size);
   void (*mc_pu)(rh265_dec *d, int x0, int y0, int w, int h,
         const rh265_mvfield *mv);
   void (*deblock_frame)(rh265_dec *d);
   int  (*sao_frame)(rh265_dec *d);
   void (*deblock_rows)(rh265_dec *d, int y_lo, int y_hi);
   int  (*sao_row)(rh265_dec *d, int ry);
} rh265_bd_fns;

static const rh265_bd_fns *rh265_get_fns(int bd);

#define RH265_PF_L0 1
#define RH265_PF_L1 2
#define RH265_PF_BI 3

enum
{
   RH265_PART_2Nx2N = 0,
   RH265_PART_2NxN,
   RH265_PART_Nx2N,
   RH265_PART_NxN,
   RH265_PART_2NxnU,
   RH265_PART_2NxnD,
   RH265_PART_nLx2N,
   RH265_PART_nRx2N
};

static RH265_INLINE rh265_mvfield *rh265_mvf_at(const rh265_dec *d,
      int x, int y)
{
   return &d->mvf[(y >> 2) * d->w4 + (x >> 2)];
}

static RH265_INLINE int rh265_clip_int16(int v)
{
   return v < -32768 ? -32768 : (v > 32767 ? 32767 : v);
}


/* z-scan address of the min-TB containing luma sample (x,y): CTB raster
 * index scaled by the CTB area in 4x4 units, plus the Morton interleave
 * of the in-CTB 4x4 coordinates (6.5.2). */
static RH265_INLINE int rh265_tile_id(const rh265_dec *d, int rx, int ry)
{
   int col = 0, row = 0;
   if (!d->pps->tiles_enabled) return 0;
   while (rx >= d->tile_col_bd[col + 1]) col++;
   while (ry >= d->tile_row_bd[row + 1]) row++;
   return row * d->pps->tile_cols + col;
}

static RH265_INLINE int rh265_ctb_ts(const rh265_dec *d, int cx, int cy)
{
   int col = 0, row = 0, x, y, w, h;
   if (!d->pps->tiles_enabled) return cy * d->sps->ctb_w + cx;
   while (cx >= d->tile_col_bd[col + 1]) col++;
   while (cy >= d->tile_row_bd[row + 1]) row++;
   x = d->tile_col_bd[col];
   y = d->tile_row_bd[row];
   w = d->tile_col_bd[col + 1] - x;
   h = d->tile_row_bd[row + 1] - y;
   return y * d->sps->ctb_w + x * h + (cy - y) * w + cx - x;
}

static RH265_INLINE int rh265_filter_avail(const rh265_dec *d, int pc, int qc)
{
   int w = d->sps->ctb_w;
   if (d->pps->tiles_enabled && !d->pps->loop_filter_across_tiles &&
       rh265_tile_id(d, pc % w, pc / w) !=
       rh265_tile_id(d, qc % w, qc / w))
      return 0;
   return d->ctb_slice[pc] == d->ctb_slice[qc] || d->ctb_lf_across[qc];
}

static RH265_INLINE int rh265_zaddr(const rh265_dec *d, int x, int y)
{
   const rh265_sps *s = d->sps;
   int log2 = s->log2_ctb;
   int cx = x >> log2, cy = y >> log2;
   int ix = (x & ((1 << log2) - 1)) >> 2;
   int iy = (y & ((1 << log2) - 1)) >> 2;
   int m = 0, i;
   for (i = 0; i < 4; i++)
      m |= ((ix >> i) & 1) << (2 * i) | ((iy >> i) & 1) << (2 * i + 1);
   return rh265_ctb_ts(d, cx, cy) * (1 << (2 * (log2 - 2))) + m;
}

/* Availability of the block containing luma sample (x,y) for prediction
 * from the block at tile-scan z address cur (6.4.1). */
static RH265_INLINE int rh265_avail(const rh265_dec *d, int x, int y, int cur)
{
   int z;
   if (x < 0 || y < 0 || x >= d->sps->width || y >= d->sps->height)
      return 0;
   if (d->pps->tiles_enabled &&
       ((x >> d->sps->log2_ctb) < d->tile_left ||
        (x >> d->sps->log2_ctb) >= d->tile_right ||
        (y >> d->sps->log2_ctb) < d->tile_top ||
        (y >> d->sps->log2_ctb) >= d->tile_bottom))
      return 0;
   z = rh265_zaddr(d, x, y);
   return z >= d->slice_start_zaddr && z < cur;
}

#ifdef RH265_VEC
/* Eight 16-bit lanes and four 32-bit ones, under one name on either
 * architecture */
#ifdef RH265_SSE2
typedef __m128i rh265_v16;
typedef __m128i rh265_v32;
#define RH265_LD(p)        _mm_loadu_si128((const __m128i*)(p))
#define RH265_LDL(p)       _mm_loadl_epi64((const __m128i*)(p))
#define RH265_ST(p, v)     _mm_storeu_si128((__m128i*)(p), v)
#define RH265_STL(p, v)    _mm_storel_epi64((__m128i*)(p), v)
#define RH265_LDB(p)       _mm_unpacklo_epi8(RH265_LDL(p), _mm_setzero_si128())
#define RH265_STB(p, v)    _mm_storel_epi64((__m128i*)(p), _mm_packus_epi16(v, v))
#define RH265_SET(x)       _mm_set1_epi16((short)(x))
#define RH265_ADDS(a, b)   _mm_adds_epi16(a, b)
#define RH265_SUB(a, b)    _mm_sub_epi16(a, b)
#define RH265_MIN(a, b)    _mm_min_epi16(a, b)
#define RH265_MAX(a, b)    _mm_max_epi16(a, b)
#define RH265_AND(a, b)    _mm_and_si128(a, b)
#define RH265_ANDNOT(m, a) _mm_andnot_si128(m, a)
/* the low halves of two; the high half of one, as the low */
#define RH265_LOW2(a, b)   _mm_unpacklo_epi64(a, b)
#define RH265_HIGH(a)      _mm_unpackhi_epi64(a, a)
#define RH265_OR(a, b)     _mm_or_si128(a, b)
#define RH265_EQ(a, b)     _mm_cmpeq_epi16(a, b)
#define RH265_GT(a, b)     _mm_cmpgt_epi16(a, b)
#define RH265_SRA(a, n)    _mm_sra_epi16(a, _mm_cvtsi32_si128(n))
#define RH265_SHL(a, n)    _mm_sll_epi16(a, _mm_cvtsi32_si128(n))
#define RH265_SET32(x)     _mm_set1_epi32(x)
#define RH265_LD32(p)      _mm_loadu_si128((const __m128i*)(p))
#define RH265_ST32(p, v)   _mm_storeu_si128((__m128i*)(p), v)
#define RH265_ADD32(a, b)  _mm_add_epi32(a, b)
#define RH265_SUB32(a, b)  _mm_sub_epi32(a, b)
#define RH265_SRA32(a, n)  _mm_sra_epi32(a, _mm_cvtsi32_si128(n))
#define RH265_NARROW(a, b) _mm_packs_epi32(a, b)
/* Two inputs made ready for RH265_PAIRMAC: lo and hi += a * x + b * y */
#define RH265_PAIR(a, b) do { \
   const __m128i a_ = (a), b_ = (b); \
   a = _mm_unpacklo_epi16(a_, b_); \
   b = _mm_unpackhi_epi16(a_, b_); \
} while (0)
#define RH265_PAIRMAC(lo, hi, a, b, x, y) do { \
   const __m128i k_ = _mm_set1_epi32((int)( \
            ((uint32_t)(uint16_t)(int16_t)(y) << 16) \
            | (uint32_t)(uint16_t)(int16_t)(x))); \
   lo = _mm_add_epi32(lo, _mm_madd_epi16(a, k_)); \
   hi = _mm_add_epi32(hi, _mm_madd_epi16(b, k_)); \
} while (0)
/* lo and hi += a * x + b * y, by lanes */
#define RH265_MAC2(lo, hi, a, b, x, y) do { \
   const __m128i k_ = _mm_set1_epi32((int)( \
            ((uint32_t)(uint16_t)(int16_t)(y) << 16) \
            | (uint32_t)(uint16_t)(int16_t)(x))); \
   const __m128i a_ = (a), b_ = (b); \
   lo = _mm_add_epi32(lo, _mm_madd_epi16(_mm_unpacklo_epi16(a_, b_), k_)); \
   hi = _mm_add_epi32(hi, _mm_madd_epi16(_mm_unpackhi_epi16(a_, b_), k_)); \
} while (0)

static RH265_INLINE __m128i rh265_ldb4(const uint8_t *p)
{
   int32_t v;
   memcpy(&v, p, sizeof(v));
   return _mm_unpacklo_epi8(_mm_cvtsi32_si128(v), _mm_setzero_si128());
}

static RH265_INLINE void rh265_stb4(uint8_t *p, __m128i v)
{
   int32_t x = _mm_cvtsi128_si32(_mm_packus_epi16(v, v));
   memcpy(p, &x, sizeof(x));
}

static RH265_INLINE void rh265_tr8(__m128i *r)
{
   __m128i a0 = _mm_unpacklo_epi16(r[0], r[4]), a1 = _mm_unpackhi_epi16(r[0], r[4]);
   __m128i a2 = _mm_unpacklo_epi16(r[2], r[6]), a3 = _mm_unpackhi_epi16(r[2], r[6]);
   __m128i b0 = _mm_unpacklo_epi16(r[1], r[5]), b1 = _mm_unpackhi_epi16(r[1], r[5]);
   __m128i b2 = _mm_unpacklo_epi16(r[3], r[7]), b3 = _mm_unpackhi_epi16(r[3], r[7]);
   __m128i c0 = _mm_unpacklo_epi16(a0, a2), c1 = _mm_unpackhi_epi16(a0, a2);
   __m128i c2 = _mm_unpacklo_epi16(a1, a3), c3 = _mm_unpackhi_epi16(a1, a3);
   __m128i d0 = _mm_unpacklo_epi16(b0, b2), d1 = _mm_unpackhi_epi16(b0, b2);
   __m128i d2 = _mm_unpacklo_epi16(b1, b3), d3 = _mm_unpackhi_epi16(b1, b3);
   r[0] = _mm_unpacklo_epi16(c0, d0); r[1] = _mm_unpackhi_epi16(c0, d0);
   r[2] = _mm_unpacklo_epi16(c1, d1); r[3] = _mm_unpackhi_epi16(c1, d1);
   r[4] = _mm_unpacklo_epi16(c2, d2); r[5] = _mm_unpackhi_epi16(c2, d2);
   r[6] = _mm_unpacklo_epi16(c3, d3); r[7] = _mm_unpackhi_epi16(c3, d3);
}

/* Two blocks of 4x4, one in the low halves and one in the high */
static RH265_INLINE void rh265_tr4x2(__m128i *r)
{
   __m128i a = _mm_unpacklo_epi16(r[0], r[1]), b = _mm_unpackhi_epi16(r[0], r[1]);
   __m128i c = _mm_unpacklo_epi16(r[2], r[3]), d = _mm_unpackhi_epi16(r[2], r[3]);
   __m128i e = _mm_unpacklo_epi32(a, c), f = _mm_unpackhi_epi32(a, c);
   __m128i g = _mm_unpacklo_epi32(b, d), h = _mm_unpackhi_epi32(b, d);
   r[0] = _mm_unpacklo_epi64(e, g); r[1] = _mm_unpackhi_epi64(e, g);
   r[2] = _mm_unpacklo_epi64(f, h); r[3] = _mm_unpackhi_epi64(f, h);
}

static RH265_INLINE void rh265_tr4(__m128i *r)
{
   __m128i a = _mm_unpacklo_epi32(r[0], r[1]), b = _mm_unpackhi_epi32(r[0], r[1]);
   __m128i c = _mm_unpacklo_epi32(r[2], r[3]), d = _mm_unpackhi_epi32(r[2], r[3]);
   r[0] = _mm_unpacklo_epi64(a, c); r[1] = _mm_unpackhi_epi64(a, c);
   r[2] = _mm_unpacklo_epi64(b, d); r[3] = _mm_unpackhi_epi64(b, d);
}
#else
typedef int16x8_t rh265_v16;
typedef int32x4_t rh265_v32;
#define RH265_LD(p)        vld1q_s16((const int16_t*)(p))
#define RH265_LDL(p)       vcombine_s16(vld1_s16((const int16_t*)(p)), vdup_n_s16(0))
#define RH265_ST(p, v)     vst1q_s16((int16_t*)(p), v)
#define RH265_STL(p, v)    vst1_s16((int16_t*)(p), vget_low_s16(v))
#define RH265_LDB(p)       vreinterpretq_s16_u16(vmovl_u8(vld1_u8((const uint8_t*)(p))))
#define RH265_STB(p, v)    vst1_u8((uint8_t*)(p), vqmovun_s16(v))
#define RH265_SET(x)       vdupq_n_s16((int16_t)(x))
#define RH265_ADDS(a, b)   vqaddq_s16(a, b)
#define RH265_SUB(a, b)    vsubq_s16(a, b)
#define RH265_MIN(a, b)    vminq_s16(a, b)
#define RH265_MAX(a, b)    vmaxq_s16(a, b)
#define RH265_AND(a, b)    vandq_s16(a, b)
#define RH265_ANDNOT(m, a) vbicq_s16(a, m)
#define RH265_LOW2(a, b)   vcombine_s16(vget_low_s16(a), vget_low_s16(b))
#define RH265_HIGH(a)      vcombine_s16(vget_high_s16(a), vget_high_s16(a))
#define RH265_OR(a, b)     vorrq_s16(a, b)
#define RH265_EQ(a, b)     vreinterpretq_s16_u16(vceqq_s16(a, b))
#define RH265_GT(a, b)     vreinterpretq_s16_u16(vcgtq_s16(a, b))
#define RH265_SRA(a, n)    vshlq_s16(a, vdupq_n_s16((int16_t)-(n)))
#define RH265_SHL(a, n)    vshlq_s16(a, vdupq_n_s16((int16_t)(n)))
#define RH265_SET32(x)     vdupq_n_s32(x)
#define RH265_LD32(p)      vld1q_s32((const int32_t*)(p))
#define RH265_ST32(p, v)   vst1q_s32((int32_t*)(p), v)
#define RH265_ADD32(a, b)  vaddq_s32(a, b)
#define RH265_SUB32(a, b)  vsubq_s32(a, b)
#define RH265_SRA32(a, n)  vshlq_s32(a, vdupq_n_s32(-(n)))
#define RH265_NARROW(a, b) vcombine_s16(vqmovn_s32(a), vqmovn_s32(b))
#define RH265_PAIR(a, b)   do { } while (0)
#define RH265_PAIRMAC      RH265_MAC2
/* lo and hi += a * x + b * y, by lanes */
#define RH265_MAC2(lo, hi, a, b, x, y) do { \
   const int16x8_t a_ = (a), b_ = (b); \
   lo = vmlal_n_s16(vmlal_n_s16(lo, vget_low_s16(a_), (int16_t)(x)), \
         vget_low_s16(b_), (int16_t)(y)); \
   hi = vmlal_n_s16(vmlal_n_s16(hi, vget_high_s16(a_), (int16_t)(x)), \
         vget_high_s16(b_), (int16_t)(y)); \
} while (0)

static RH265_INLINE int16x8_t rh265_ldb4(const uint8_t *p)
{
   uint8_t v[8];
   memcpy(v, p, 4);
   memset(v + 4, 0, 4);
   return vreinterpretq_s16_u16(vmovl_u8(vld1_u8(v)));
}

static RH265_INLINE void rh265_stb4(uint8_t *p, int16x8_t v)
{
   uint8_t x[8];
   vst1_u8(x, vqmovun_s16(v));
   memcpy(p, x, 4);
}

static RH265_INLINE void rh265_tr4x2(int16x8_t *r)
{
   int16x8x2_t a = vtrnq_s16(r[0], r[1]), b = vtrnq_s16(r[2], r[3]);
   int32x4x2_t c = vtrnq_s32(vreinterpretq_s32_s16(a.val[0]),
         vreinterpretq_s32_s16(b.val[0]));
   int32x4x2_t d = vtrnq_s32(vreinterpretq_s32_s16(a.val[1]),
         vreinterpretq_s32_s16(b.val[1]));
   r[0] = vreinterpretq_s16_s32(c.val[0]);
   r[1] = vreinterpretq_s16_s32(d.val[0]);
   r[2] = vreinterpretq_s16_s32(c.val[1]);
   r[3] = vreinterpretq_s16_s32(d.val[1]);
}

static RH265_INLINE void rh265_tr4(int32x4_t *r)
{
   int32x4x2_t a = vtrnq_s32(r[0], r[1]), b = vtrnq_s32(r[2], r[3]);
   r[0] = vcombine_s32(vget_low_s32(a.val[0]),  vget_low_s32(b.val[0]));
   r[1] = vcombine_s32(vget_low_s32(a.val[1]),  vget_low_s32(b.val[1]));
   r[2] = vcombine_s32(vget_high_s32(a.val[0]), vget_high_s32(b.val[0]));
   r[3] = vcombine_s32(vget_high_s32(a.val[1]), vget_high_s32(b.val[1]));
}

static RH265_INLINE void rh265_tr8(int16x8_t *r)
{
   int i;
   int32x4_t t[2][4];
   for (i = 0; i < 4; i++)
   {
      int16x8x2_t a = vtrnq_s16(r[2 * i], r[2 * i + 1]);
      t[i >> 1][(i & 1) * 2]     = vreinterpretq_s32_s16(a.val[0]);
      t[i >> 1][(i & 1) * 2 + 1] = vreinterpretq_s32_s16(a.val[1]);
   }
   for (i = 0; i < 2; i++)
   {
      int32x4x2_t a = vtrnq_s32(t[i][0], t[i][2]);
      int32x4x2_t b = vtrnq_s32(t[i][1], t[i][3]);
      t[i][0] = a.val[0];
      t[i][1] = b.val[0];
      t[i][2] = a.val[1];
      t[i][3] = b.val[1];
   }
   for (i = 0; i < 4; i++)
   {
      r[i]     = vreinterpretq_s16_s32(vcombine_s32(
               vget_low_s32(t[0][i]), vget_low_s32(t[1][i])));
      r[i + 4] = vreinterpretq_s16_s32(vcombine_s32(
               vget_high_s32(t[0][i]), vget_high_s32(t[1][i])));
   }
}
#endif

/* @n lanes, 8 or 4, of samples that are bytes or (@wide) 16-bit */
static RH265_INLINE rh265_v16 rh265_ld_n(const void *p, ptrdiff_t at,
      int wide, int n)
{
   if (wide)
      return n == 8 ? RH265_LD((const int16_t*)p + at)
         : RH265_LDL((const int16_t*)p + at);
   return n == 8 ? RH265_LDB((const uint8_t*)p + at)
      : rh265_ldb4((const uint8_t*)p + at);
}

static RH265_INLINE void rh265_st_n(void *p, ptrdiff_t at, rh265_v16 v,
      int wide, int n)
{
   if (wide)
   {
      if (n == 8)
         RH265_ST((int16_t*)p + at, v);
      else
         RH265_STL((int16_t*)p + at, v);
   }
   else if (n == 8)
      RH265_STB((uint8_t*)p + at, v);
   else
      rh265_stb4((uint8_t*)p + at, v);
}

/* A row of an interpolation filter: @n samples from @at, each of @taps
 * inputs @step apart. The sums fit 16 bits once shifted and less @bias,
 * up to 12-bit video. */
static RH265_INLINE void rh265_fir_n(int16_t *out, const void *src,
      ptrdiff_t at, ptrdiff_t step, int wide, const int8_t *f, int taps,
      int shift, int bias, int n)
{
   rh265_v32 lo = RH265_SET32(-bias * (1 << shift)), hi = lo;
#define RH265_TAP(k) rh265_ld_n(src, at + (k) * step, wide, n)
   RH265_MAC2(lo, hi, RH265_TAP(0), RH265_TAP(1), f[0], f[1]);
   RH265_MAC2(lo, hi, RH265_TAP(2), RH265_TAP(3), f[2], f[3]);
   if (taps == 8)
   {
      RH265_MAC2(lo, hi, RH265_TAP(4), RH265_TAP(5), f[4], f[5]);
      RH265_MAC2(lo, hi, RH265_TAP(6), RH265_TAP(7), f[6], f[7]);
   }
#undef RH265_TAP
   rh265_st_n(out, 0, RH265_NARROW(RH265_SRA32(lo, shift),
            RH265_SRA32(hi, shift)), 1, n);
}

static RH265_INLINE void rh265_fir_block(int16_t *out, const void *src,
      ptrdiff_t stride, ptrdiff_t step, int wide, int w, int h,
      const int8_t *f, int taps, int shift, int bias)
{
   int i, j, k;
   for (j = 0; j < h; j++, out += w)
   {
      ptrdiff_t at = j * stride;
      for (i = 0; i + 8 <= w; i += 8)
         rh265_fir_n(out + i, src, at + i, step, wide, f, taps, shift, bias, 8);
      if (i + 4 <= w)
      {
         rh265_fir_n(out + i, src, at + i, step, wide, f, taps, shift, bias, 4);
         i += 4;
      }
      for (; i < w; i++)
      {
         int sum = 0;
         for (k = 0; k < taps; k++)
            sum += f[k] * (wide ? ((const int16_t*)src)[at + i + k * step]
                  : ((const uint8_t*)src)[at + i + k * step]);
         out[i] = (int16_t)((sum >> shift) - bias);
      }
   }
}

/* The four shapes there are, each compiled once. */
static void rh265_fir8_b(int16_t *out, const void *src, ptrdiff_t stride,
      ptrdiff_t step, int w, int h, const int8_t *f, int shift,
      int bias)
{
   rh265_fir_block(out, src, stride, step, 0, w, h, f, 8, shift, bias);
}

static void rh265_fir8_w(int16_t *out, const void *src, ptrdiff_t stride,
      ptrdiff_t step, int w, int h, const int8_t *f, int shift,
      int bias)
{
   rh265_fir_block(out, src, stride, step, 1, w, h, f, 8, shift, bias);
}

static void rh265_fir4_b(int16_t *out, const void *src, ptrdiff_t stride,
      ptrdiff_t step, int w, int h, const int8_t *f, int shift,
      int bias)
{
   rh265_fir_block(out, src, stride, step, 0, w, h, f, 4, shift, bias);
}

static void rh265_fir4_w(int16_t *out, const void *src, ptrdiff_t stride,
      ptrdiff_t step, int w, int h, const int8_t *f, int shift,
      int bias)
{
   rh265_fir_block(out, src, stride, step, 1, w, h, f, 4, shift, bias);
}
#endif

/* ==================== rh265_intra.h ==================== */

/* Table 8-4: intraPredAngle for modes 2..34 */
static const int8_t rh265_pred_angle[35]={
   0,0, 32,26,21,17,13,9,5,2,0,-2,-5,-9,-13,-17,-21,-26,-32,
   -26,-21,-17,-13,-9,-5,-2,0,2,5,9,13,17,21,26,32};
/* Table 8-5: invAngle for modes 11..25 */
static const int16_t rh265_inv_angle[35]={
   0,0,0,0,0,0,0,0,0,0,0,
   -4096,-1638,-910,-630,-482,-390,-315,-256,
   -315,-390,-482,-630,-910,-1638,-4096};

/* Predict one nTbS x nTbS intra block.  x0/y0 are luma sample
 * coordinates of the TB; for chroma the plane coordinates are x0>>1,
 * y0>>1.  Writes into the frame planes. */
/* ==================== rh265_xform.h ==================== */

/* HEVC inverse-transform basis (H.265 clause 8.6.4.2 constants), rows are
 * frequencies, columns sample positions; extracted programmatically from
 * FFmpeg libavcodec/hevc/dsp.c. */
static const int8_t rh265_t32[32][32]={
   {64,64,64,64,64,64,64,64,64,64,64,64,64,64,64,64,64,64,64,64,64,64,64,64,64,64,64,64,64,64,64,64},
   {90,90,88,85,82,78,73,67,61,54,46,38,31,22,13,4,-4,-13,-22,-31,-38,-46,-54,-61,-67,-73,-78,-82,-85,-88,-90,-90},
   {90,87,80,70,57,43,25,9,-9,-25,-43,-57,-70,-80,-87,-90,-90,-87,-80,-70,-57,-43,-25,-9,9,25,43,57,70,80,87,90},
   {90,82,67,46,22,-4,-31,-54,-73,-85,-90,-88,-78,-61,-38,-13,13,38,61,78,88,90,85,73,54,31,4,-22,-46,-67,-82,-90},
   {89,75,50,18,-18,-50,-75,-89,-89,-75,-50,-18,18,50,75,89,89,75,50,18,-18,-50,-75,-89,-89,-75,-50,-18,18,50,75,89},
   {88,67,31,-13,-54,-82,-90,-78,-46,-4,38,73,90,85,61,22,-22,-61,-85,-90,-73,-38,4,46,78,90,82,54,13,-31,-67,-88},
   {87,57,9,-43,-80,-90,-70,-25,25,70,90,80,43,-9,-57,-87,-87,-57,-9,43,80,90,70,25,-25,-70,-90,-80,-43,9,57,87},
   {85,46,-13,-67,-90,-73,-22,38,82,88,54,-4,-61,-90,-78,-31,31,78,90,61,4,-54,-88,-82,-38,22,73,90,67,13,-46,-85},
   {83,36,-36,-83,-83,-36,36,83,83,36,-36,-83,-83,-36,36,83,83,36,-36,-83,-83,-36,36,83,83,36,-36,-83,-83,-36,36,83},
   {82,22,-54,-90,-61,13,78,85,31,-46,-90,-67,4,73,88,38,-38,-88,-73,-4,67,90,46,-31,-85,-78,-13,61,90,54,-22,-82},
   {80,9,-70,-87,-25,57,90,43,-43,-90,-57,25,87,70,-9,-80,-80,-9,70,87,25,-57,-90,-43,43,90,57,-25,-87,-70,9,80},
   {78,-4,-82,-73,13,85,67,-22,-88,-61,31,90,54,-38,-90,-46,46,90,38,-54,-90,-31,61,88,22,-67,-85,-13,73,82,4,-78},
   {75,-18,-89,-50,50,89,18,-75,-75,18,89,50,-50,-89,-18,75,75,-18,-89,-50,50,89,18,-75,-75,18,89,50,-50,-89,-18,75},
   {73,-31,-90,-22,78,67,-38,-90,-13,82,61,-46,-88,-4,85,54,-54,-85,4,88,46,-61,-82,13,90,38,-67,-78,22,90,31,-73},
   {70,-43,-87,9,90,25,-80,-57,57,80,-25,-90,-9,87,43,-70,-70,43,87,-9,-90,-25,80,57,-57,-80,25,90,9,-87,-43,70},
   {67,-54,-78,38,85,-22,-90,4,90,13,-88,-31,82,46,-73,-61,61,73,-46,-82,31,88,-13,-90,-4,90,22,-85,-38,78,54,-67},
   {64,-64,-64,64,64,-64,-64,64,64,-64,-64,64,64,-64,-64,64,64,-64,-64,64,64,-64,-64,64,64,-64,-64,64,64,-64,-64,64},
   {61,-73,-46,82,31,-88,-13,90,-4,-90,22,85,-38,-78,54,67,-67,-54,78,38,-85,-22,90,4,-90,13,88,-31,-82,46,73,-61},
   {57,-80,-25,90,-9,-87,43,70,-70,-43,87,9,-90,25,80,-57,-57,80,25,-90,9,87,-43,-70,70,43,-87,-9,90,-25,-80,57},
   {54,-85,-4,88,-46,-61,82,13,-90,38,67,-78,-22,90,-31,-73,73,31,-90,22,78,-67,-38,90,-13,-82,61,46,-88,4,85,-54},
   {50,-89,18,75,-75,-18,89,-50,-50,89,-18,-75,75,18,-89,50,50,-89,18,75,-75,-18,89,-50,-50,89,-18,-75,75,18,-89,50},
   {46,-90,38,54,-90,31,61,-88,22,67,-85,13,73,-82,4,78,-78,-4,82,-73,-13,85,-67,-22,88,-61,-31,90,-54,-38,90,-46},
   {43,-90,57,25,-87,70,9,-80,80,-9,-70,87,-25,-57,90,-43,-43,90,-57,-25,87,-70,-9,80,-80,9,70,-87,25,57,-90,43},
   {38,-88,73,-4,-67,90,-46,-31,85,-78,13,61,-90,54,22,-82,82,-22,-54,90,-61,-13,78,-85,31,46,-90,67,4,-73,88,-38},
   {36,-83,83,-36,-36,83,-83,36,36,-83,83,-36,-36,83,-83,36,36,-83,83,-36,-36,83,-83,36,36,-83,83,-36,-36,83,-83,36},
   {31,-78,90,-61,4,54,-88,82,-38,-22,73,-90,67,-13,-46,85,-85,46,13,-67,90,-73,22,38,-82,88,-54,-4,61,-90,78,-31},
   {25,-70,90,-80,43,9,-57,87,-87,57,-9,-43,80,-90,70,-25,-25,70,-90,80,-43,-9,57,-87,87,-57,9,43,-80,90,-70,25},
   {22,-61,85,-90,73,-38,-4,46,-78,90,-82,54,-13,-31,67,-88,88,-67,31,13,-54,82,-90,78,-46,4,38,-73,90,-85,61,-22},
   {18,-50,75,-89,89,-75,50,-18,-18,50,-75,89,-89,75,-50,18,18,-50,75,-89,89,-75,50,-18,-18,50,-75,89,-89,75,-50,18},
   {13,-38,61,-78,88,-90,85,-73,54,-31,4,22,-46,67,-82,90,-90,82,-67,46,-22,-4,31,-54,73,-85,90,-88,78,-61,38,-13},
   {9,-25,43,-57,70,-80,87,-90,90,-87,80,-70,57,-43,25,-9,-9,25,-43,57,-70,80,-87,90,-90,87,-80,70,-57,43,-25,9},
   {4,-13,22,-31,38,-46,54,-61,67,-73,78,-82,85,-88,90,-90,90,-90,88,-85,82,-78,73,-67,61,-54,46,-38,31,-22,13,-4}
};

/* Inverse 4x4 DST-VII for intra luma (8.6.4.1), constants as used by the
 * two-pass butterfly in FFmpeg dsp_template.c. */
static RH265_INLINE void rh265_idst4_pass(int32_t *dst, const int32_t *src,
      int dstep, int sstep, int shift, int clip_range)
{
   int add = 1 << (shift - 1);
   int c0 = src[0 * sstep] + src[2 * sstep];
   int c1 = src[2 * sstep] + src[3 * sstep];
   int c2 = src[0 * sstep] - src[3 * sstep];
   int c3 = 74 * src[1 * sstep];
   int v;
   v = 74 * (src[0 * sstep] - src[2 * sstep] + src[3 * sstep]);
   dst[2 * dstep] = clip_range ? rh265_clip3(-clip_range, clip_range - 1, (v + add) >> shift) : (v + add) >> shift;
   v = 29 * c0 + 55 * c1 + c3;
   dst[0 * dstep] = clip_range ? rh265_clip3(-clip_range, clip_range - 1, (v + add) >> shift) : (v + add) >> shift;
   v = 55 * c2 - 29 * c1 + c3;
   dst[1 * dstep] = clip_range ? rh265_clip3(-clip_range, clip_range - 1, (v + add) >> shift) : (v + add) >> shift;
   v = 55 * c0 + 29 * c2 - c3;
   dst[3 * dstep] = clip_range ? rh265_clip3(-clip_range, clip_range - 1, (v + add) >> shift) : (v + add) >> shift;
}

static void rh265_idst4(int32_t *coeffs, int bd, int range)
{
   int i;
   for (i = 0; i < 4; i++)
      rh265_idst4_pass(coeffs + i, coeffs + i, 4, 4, 7, 1 << range);
   for (i = 0; i < 4; i++)
      rh265_idst4_pass(coeffs + 4 * i, coeffs + 4 * i, 1, 1, 5 + range - bd, 0);
}

/* One inverse-DCT pass of length size: dst[n] = sum_k src[k]*T[k][n],
 * with TN[k][n] = T32[k*32/size][n] (8.6.4.2). */
static void rh265_idct_pass(int32_t *dst, const int32_t *src,
      int dstep, int sstep, int size, int shift, int clip_range)
{
   int add = 1 << (shift - 1);
   int step = 32 / size;
   int k, n;
   int64_t acc[32];
   for (n = 0; n < size; n++)
      acc[n] = 0;
   for (k = 0; k < size; k++)
   {
      int32_t c = src[k * sstep];
      const int8_t *row;
      if (!c)
         continue;
      row = rh265_t32[k * step];
      for (n = 0; n < size; n++)
         acc[n] += c * row[n];
   }
   for (n = 0; n < size; n++)
   {
      int value = (int)((acc[n] + add) >> shift);
      dst[n * dstep] = clip_range ? rh265_clip3(-clip_range, clip_range - 1, value) : value;
   }
}

#ifdef RH265_VEC
/* One pass over eight columns of 16-bit coefficients, @r its @size rows,
 * which it uses up: those from @rows, a multiple of four, on are zero.
 * @e gets the sums, two vectors to a row. Each step makes the outputs of
 * a transform of twice the size, from the frequencies that are odd in
 * it: their basis is the same from either end but for its sign. */
static RH265_INLINE void rh265_idct_sums(rh265_v16 *r, int size, int rows,
      int add, rh265_v32 *e)
{
   int len, k, n;
   for (k = rows; k < size; k++)
      r[k] = RH265_SET(0);
   RH265_PAIR(r[0], r[size >> 1]);
   e[0] = e[1] = e[2] = e[3] = RH265_SET32(add);
   RH265_PAIRMAC(e[0], e[1], r[0], r[size >> 1], 64, 64);
   RH265_PAIRMAC(e[2], e[3], r[0], r[size >> 1], 64, -64);
   for (len = 4; len <= size; len <<= 1)
   {
      const int step = size / len, basis = 32 / len;
      for (k = 1; k < len && k * step < rows; k += 4)
         RH265_PAIR(r[k * step], r[(k + 2) * step]);
      for (n = 0; n < len >> 1; n++)
      {
         rh265_v32 lo  = RH265_SET32(0), hi = lo;
         rh265_v32 elo = e[2 * n], ehi = e[2 * n + 1];
         for (k = 1; k < len && k * step < rows; k += 4)
            RH265_PAIRMAC(lo, hi, r[k * step], r[(k + 2) * step],
                  rh265_t32[k * basis][n], rh265_t32[(k + 2) * basis][n]);
         e[2 * n]                 = RH265_ADD32(elo, lo);
         e[2 * n + 1]             = RH265_ADD32(ehi, hi);
         e[2 * (len - 1 - n)]     = RH265_SUB32(elo, lo);
         e[2 * (len - 1 - n) + 1] = RH265_SUB32(ehi, hi);
      }
   }
}

/* rh265_idct() of 16-bit coefficients: the columns, turned on their side
 * in @scratch, and then the same again. A transform of four has every
 * lane twice. */
static RH265_INLINE void rh265_idct_vec(int32_t *coeffs, int size, int shift,
      int rows, int cols, int16_t *scratch)
{
   rh265_v16 r[32];
   rh265_v32 e[64], t[4];
   int x, y, k, n;
   for (x = 0; x < cols; x += 8)
   {
      for (k = 0; k < rows; k++)
      {
         const int32_t *c = coeffs + k * size + x;
         r[k] = RH265_NARROW(RH265_LD32(c), RH265_LD32(size > 4 ? c + 4 : c));
      }
      rh265_idct_sums(r, size, rows, 64, e);
      for (n = 0; n < size; n += 8)
      {
         for (k = 0; k < 8; k++)
         {
            int from = 2 * ((n + k) & (size - 1));
            r[k] = RH265_NARROW(RH265_SRA32(e[from], 7),
                  RH265_SRA32(e[from + 1], 7));
         }
         rh265_tr8(r);
         for (k = 0; k < (size > 4 ? 8 : 4); k++)
            RH265_ST(scratch + (x + k) * 32 + n, r[k]);
      }
   }
   for (y = 0; y < size; y += 8)
   {
      for (k = 0; k < cols; k++)
         r[k] = RH265_LD(scratch + k * 32 + y);
      rh265_idct_sums(r, size, cols, 1 << (shift - 1), e);
      for (n = 0; n < size; n += 4)
      {
         int half;
         for (half = 0; half < (size > 4 ? 2 : 1); half++)
         {
            for (k = 0; k < 4; k++)
               t[k] = RH265_SRA32(e[2 * (n + k) + half], shift);
            rh265_tr4(t);
            for (k = 0; k < 4; k++)
               RH265_ST32(coeffs + (y + 4 * half + k) * size + n, t[k]);
         }
      }
   }
}
#endif

/* The inverse transform of a block whose coefficients all lie in its
 * first @rows rows and @cols columns, each 1 or a multiple of four.
 * @scratch has room for 32 by 32. */
static void rh265_idct(int32_t *coeffs, int log2_size, int bd, int range,
      int rows, int cols, int16_t *scratch)
{
   int size = 1 << log2_size;
   int i;
   if (range == 15 && rows == 1 && cols == 1)
   {
      /* one value all over */
      int v = (64 * rh265_clip3(-32768, 32767, (64 * coeffs[0] + 64) >> 7)
            + (1 << (19 - bd))) >> (20 - bd);
      for (i = 0; i < size * size; i++)
         coeffs[i] = v;
      return;
   }
#ifdef RH265_VEC
   if (range == 15)
   {
      rows = (rows + 3) & ~3;
      cols = (cols + 3) & ~3;
      switch (log2_size)
      {
         case 2:  rh265_idct_vec(coeffs, 4,  20 - bd, rows, cols, scratch); break;
         case 3:  rh265_idct_vec(coeffs, 8,  20 - bd, rows, cols, scratch); break;
         case 4:  rh265_idct_vec(coeffs, 16, 20 - bd, rows, cols, scratch); break;
         default: rh265_idct_vec(coeffs, 32, 20 - bd, rows, cols, scratch); break;
      }
      return;
   }
#else
   (void)scratch;
#endif
   for (i = 0; i < size; i++)
      rh265_idct_pass(coeffs + i, coeffs + i, size, size, size, 7, 1 << range);
   for (i = 0; i < size; i++)
      rh265_idct_pass(coeffs + size * i, coeffs + size * i, 1, 1, size,
            5 + range - bd, 0);
}

/* Transform skip uses the active transform dynamic range (8.6.4). */
static void rh265_tskip_rescale(int32_t *coeffs, int log2_size, int bd, int range)
{
   int shift = range - bd - log2_size;
   int n = 1 << (2 * log2_size);
   int i;
   if (shift > 0)
   {
      int off = 1 << (shift - 1);
      for (i = 0; i < n; i++)
         coeffs[i] = (coeffs[i] + off) >> shift;
   }
   else if (shift < 0)
      for (i = 0; i < n; i++)
         coeffs[i] *= 1 << -shift;
}

/* chroma QP mapping for 4:2:0 (Table 8-10) */
static const uint8_t rh265_qp_c[14]={29,30,31,32,33,33,34,34,35,35,36,36,37,37};
static const uint8_t rh265_level_scale[6]={40,45,51,57,64,72};

static int rh265_chroma_qp(int qp_y, int offset, int bd, int format)
{
   int qp_i = rh265_clip3(-6 * (bd - 8), 57, qp_y + offset);
   if (format >= 2) return rh265_min(qp_i, 51);
   if (qp_i < 30) return qp_i;
   if (qp_i > 43) return qp_i - 6;
   return rh265_qp_c[qp_i - 30];
}

/* ==================== rh265_residual.h ==================== */

#define RH265_SCAN_DIAG  0
#define RH265_SCAN_HORIZ 1
#define RH265_SCAN_VERT  2

static int rh265_last_sig_prefix(rh265_cabac *cb, int c_idx, int log2_size,
      int base_ctx)
{
   int i = 0;
   int max = (log2_size << 1) - 1;
   int ctx_offset, ctx_shift;
   if (!c_idx)
   {
      ctx_offset = 3 * (log2_size - 2) + ((log2_size - 1) >> 2);
      ctx_shift  = (log2_size + 1) >> 2;
   }
   else
   {
      ctx_offset = 15;
      ctx_shift  = log2_size - 2;
   }
   while (i < max &&
          rh265_cabac_decode(cb, base_ctx + (i >> ctx_shift) + ctx_offset))
      i++;
   return i;
}

static int rh265_last_sig_suffix(rh265_cabac *cb, int prefix)
{
   return (int)rh265_cabac_bypass_bits(cb, (prefix >> 1) - 1);
}

/* coeff_abs_level_remaining: truncated-Rice prefix then EGk suffix */
static int rh265_coeff_abs_remaining(rh265_cabac *cb, int rice, int limit_range)
{
   int prefix = 0;
   int k;
   /* Extended precision caps the unary prefix; its longest code has
    * no terminating zero and uses a fixed-width suffix. */
   int limit = limit_range ? 32 - limit_range : 31;
   if (!limit_range)
   {
      /* nearly every one is over within the next 16 bins */
      uint32_t bins = (uint32_t)(cb->value >> (cb->cnt - 16)) / cb->range;
      if (bins < 0xfff8)
      {
         int all;
         prefix = (int)compat_clz_u32(~bins & 0xffff) - 16;
         k      = (prefix < 3 ? 0 : prefix - 3) + rice;
         all    = prefix + 1 + k;
         if (all <= 16)
         {
            bins     >>= 16 - all;
            cb->cnt   -= all;
            cb->value -= (size_t)(bins * cb->range) << cb->cnt;
            if (cb->cnt < 16)
               rh265_cabac_refill(cb);
            bins      &= (1u << k) - 1;
            return ((prefix < 3 ? prefix : (1 << (prefix - 3)) + 2) << rice)
                  + (int)bins;
         }
         prefix = 0;
      }
   }
   while (prefix < limit && rh265_cabac_bypass(cb))
      prefix++;
   if (prefix < 3)
      return (prefix << rice)
            + (rice ? (int)rh265_cabac_bypass_bits(cb, rice) : 0);
   else
   {
      int suffix = 0;
      k = limit_range && prefix == limit ? limit_range : prefix - 3 + rice;
      if (prefix == 31 || k > 22)
         return 0;                       /* malformed; the terminate check
                                          * at slice end will catch it */
      if (k > 16)
      {
         suffix = (int)rh265_cabac_bypass_bits(cb, k - 16) << 16;
         k      = 16;
      }
      if (k)
         suffix |= (int)rh265_cabac_bypass_bits(cb, k);
      return ((((1 << (prefix - 3)) + 3 - 1)) << rice) + suffix;
   }
}

/* residual_coding (7.3.8.11 / 9.3.4.2.5-7), with scaling lists and
 * transquant bypass and residual DPCM.
 * Decodes, dequantises and inverse-transforms one TB. */
static int rh265_residual_coding(rh265_dec *d, int32_t *coeffs,
      int log2_size, int scan_idx, int c_idx, int intra_mode)
{
   const rh265_pps *pps = d->pps;
   rh265_cabac *cb = &d->cb;
   int trafo_size = 1 << log2_size;
   int transform_skip_flag = 0;
   int rdpcm_step = 0;
   int last_x, last_y, last_scan_pos, n_end, num_coeff = 0;
   int greater1_ctx = 1;
   int num_last_subset;
   int cg_rows = 1, cg_cols = 1;       /* groups with a coefficient */
   int x_cg_last, y_cg_last;
   const uint8_t *scan_x_cg, *scan_y_cg, *scan_x_off, *scan_y_off;
   uint8_t sig_cg[8][8];
   int qp, shift, add, scale;
   int range = d->sps->extended_precision && d->bd > 9 ? d->bd + 6 : 15;
   int coeff_limit = 1 << range;
   const uint8_t *sl_m;
   int sl_dc, sl_sub, sl_row;
   int i;

   memset(sig_cg, 0, sizeof(sig_cg));
   memset(coeffs, 0, sizeof(*coeffs) << (2 * log2_size));

   if (c_idx == 0)
      qp = d->qp_y + 6 * (d->bd - 8);
   else
   {
      int off = (c_idx == 1)
            ? pps->cb_qp_offset + d->sh.cb_qp_offset
            : pps->cr_qp_offset + d->sh.cr_qp_offset;
      qp = rh265_chroma_qp(d->qp_y, off, d->bd, d->sps->chroma_format_idc) + 6 * (d->bd - 8);
   }
   shift = d->bd + log2_size + 10 - range;
   add   = 1 << (shift - 1);
   scale = rh265_level_scale[qp % 6] << (qp / 6);

   /* m[x][y] of 8.6.3: raster lists per size class, the two larger
    * grids sub-sampled from their 8x8 form with the coded DC at the
    * origin.  Flat 16 when lists are off or the block is transform
    * skip. */
   sl_m    = NULL;
   sl_dc   = 16;
   sl_sub  = 0;
   sl_row  = 8;
   if (d->sl)
   {
      int matrix_id = (d->cu_pred_intra ? 0 : 3) + c_idx;
      switch (log2_size)
      {
         case 2:  sl_m = d->sl->l4[matrix_id];  sl_row = 4; break;
         case 3:  sl_m = d->sl->l8[matrix_id];  break;
         case 4:  sl_m = d->sl->l16[matrix_id];
                  sl_dc = d->sl->dc16[matrix_id];
                  sl_sub = 1; break;
         default: sl_m = c_idx ? d->sl->l16[matrix_id] : d->sl->l32[matrix_id];
                  sl_dc = c_idx ? d->sl->dc16[matrix_id] : d->sl->dc32[matrix_id];
                  sl_sub = 2; break;
      }
   }

   if (pps->transform_skip_enabled && !d->cu_transquant_bypass
         && log2_size <= 2)
      transform_skip_flag = rh265_cabac_decode(cb,
            RH265_CTX_TRANSFORM_SKIP_FLAG + (c_idx ? 1 : 0));

   if (transform_skip_flag || d->cu_transquant_bypass)
   {
      if (d->cu_pred_intra && d->sps->implicit_rdpcm)
         rdpcm_step = intra_mode == 10 ? 1 :
               (intra_mode == 26 ? trafo_size : 0);
      else if (!d->cu_pred_intra && d->sps->explicit_rdpcm &&
            rh265_cabac_decode(cb, RH265_CTX_EXPLICIT_RDPCM_FLAG + !!c_idx))
         rdpcm_step = rh265_cabac_decode(cb,
               RH265_CTX_EXPLICIT_RDPCM_DIR_FLAG + !!c_idx) ? trafo_size : 1;
   }

   last_x = rh265_last_sig_prefix(cb, c_idx, log2_size,
         RH265_CTX_LAST_SIGNIFICANT_COEFF_X_PREFIX);
   last_y = rh265_last_sig_prefix(cb, c_idx, log2_size,
         RH265_CTX_LAST_SIGNIFICANT_COEFF_Y_PREFIX);
   if (last_x > 3)
      last_x = (1 << ((last_x >> 1) - 1)) * (2 + (last_x & 1))
            + rh265_last_sig_suffix(cb, last_x);
   if (last_y > 3)
      last_y = (1 << ((last_y >> 1) - 1)) * (2 + (last_y & 1))
            + rh265_last_sig_suffix(cb, last_y);
   if (scan_idx == RH265_SCAN_VERT)
   {
      int t = last_x; last_x = last_y; last_y = t;
   }
   if (last_x >= trafo_size || last_y >= trafo_size)
      return -1;
   x_cg_last = last_x >> 2;
   y_cg_last = last_y >> 2;

   switch (scan_idx)
   {
      case RH265_SCAN_DIAG:
         scan_x_off = rh265_diag4x4_x;
         scan_y_off = rh265_diag4x4_y;
         num_coeff  = rh265_diag4x4_inv[last_y & 3][last_x & 3];
         if (trafo_size == 4)
         {
            scan_x_cg = rh265_scan_1x1;
            scan_y_cg = rh265_scan_1x1;
         }
         else if (trafo_size == 8)
         {
            num_coeff += rh265_diag2x2_inv[y_cg_last][x_cg_last] << 4;
            scan_x_cg = rh265_diag2x2_x;
            scan_y_cg = rh265_diag2x2_y;
         }
         else if (trafo_size == 16)
         {
            num_coeff += rh265_diag4x4_inv[y_cg_last][x_cg_last] << 4;
            scan_x_cg = rh265_diag4x4_x;
            scan_y_cg = rh265_diag4x4_y;
         }
         else
         {
            num_coeff += rh265_diag8x8_inv[y_cg_last][x_cg_last] << 4;
            scan_x_cg = rh265_diag8x8_x;
            scan_y_cg = rh265_diag8x8_y;
         }
         break;
      case RH265_SCAN_HORIZ:
         scan_x_cg  = rh265_horiz2x2_x;
         scan_y_cg  = rh265_horiz2x2_y;
         scan_x_off = rh265_horiz4x4_x;
         scan_y_off = rh265_horiz4x4_y;
         num_coeff  = rh265_horiz8x8_inv[last_y][last_x];
         break;
      default:
         scan_x_cg  = rh265_horiz2x2_y;
         scan_y_cg  = rh265_horiz2x2_x;
         scan_x_off = rh265_horiz4x4_y;
         scan_y_off = rh265_horiz4x4_x;
         num_coeff  = rh265_horiz8x8_inv[last_x][last_y];
         break;
   }
   num_coeff++;
   num_last_subset = (num_coeff - 1) >> 4;

   for (i = num_last_subset; i >= 0; i--)
   {
      int n, m;
      int x_cg, y_cg;
      int implicit_non_zero_coeff = 0;
      int prev_sig = 0;
      int offset = i << 4;
      uint8_t sig_idx[16];
      int nb_sig = 0;

      x_cg = scan_x_cg[i];
      y_cg = scan_y_cg[i];

      if (i < num_last_subset && i > 0)
      {
         int ctx_cg = 0;
         if (x_cg < (1 << (log2_size - 2)) - 1)
            ctx_cg += sig_cg[x_cg + 1][y_cg];
         if (y_cg < (1 << (log2_size - 2)) - 1)
            ctx_cg += sig_cg[x_cg][y_cg + 1];
         sig_cg[x_cg][y_cg] = (uint8_t)rh265_cabac_decode(cb,
               RH265_CTX_SIGNIFICANT_COEFF_GROUP_FLAG
               + rh265_min(ctx_cg, 1) + (c_idx ? 2 : 0));
         implicit_non_zero_coeff = 1;
      }
      else
         sig_cg[x_cg][y_cg] = (uint8_t)
               ((x_cg == x_cg_last && y_cg == y_cg_last) ||
                (x_cg == 0 && y_cg == 0));

      last_scan_pos = num_coeff - offset - 1;
      if (i == num_last_subset)
      {
         n_end = last_scan_pos - 1;
         sig_idx[0] = (uint8_t)last_scan_pos;
         nb_sig = 1;
      }
      else
         n_end = 15;

      if (x_cg < ((1 << log2_size) - 1) >> 2)
         prev_sig = sig_cg[x_cg + 1][y_cg] ? 1 : 0;
      if (y_cg < ((1 << log2_size) - 1) >> 2)
         prev_sig += sig_cg[x_cg][y_cg + 1] ? 2 : 0;

      if (sig_cg[x_cg][y_cg] && n_end >= 0)
      {
         const uint8_t *map;
         int scf_offset = 0;
         int nb0;
         if (c_idx != 0)
            scf_offset = 27;
         if (log2_size == 2)
            map = &rh265_sig_ctx_map[scan_idx][0];
         else
         {
            map = &rh265_sig_ctx_map[scan_idx][(prev_sig + 1) << 4];
            if (c_idx == 0)
            {
               if (x_cg > 0 || y_cg > 0)
                  scf_offset += 3;
               if (log2_size == 3)
                  scf_offset += (scan_idx == RH265_SCAN_DIAG) ? 9 : 15;
               else
                  scf_offset += 21;
            }
            else
            {
               if (log2_size == 3)
                  scf_offset += 9;
               else
                  scf_offset += 12;
            }
         }
         nb0 = nb_sig;
         for (n = n_end; n > 0; n--)
         {
            int sig = rh265_cabac_decode(cb,
                  RH265_CTX_SIGNIFICANT_COEFF_FLAG + map[n] + scf_offset);
            sig_idx[nb_sig] = (uint8_t)n;
            nb_sig += sig;
         }
         if (nb_sig != nb0)
            implicit_non_zero_coeff = 0;
         if (implicit_non_zero_coeff == 0)
         {
            if (i == 0)
               scf_offset = c_idx ? 27 : 0;
            else
               scf_offset = 2 + scf_offset;
            sig_idx[nb_sig] = 0;
            nb_sig += rh265_cabac_decode(cb,
                  RH265_CTX_SIGNIFICANT_COEFF_FLAG + scf_offset);
         }
         else
         {
            sig_idx[nb_sig] = 0;
            nb_sig++;
         }
      }

      n_end = nb_sig;
      if (n_end)
      {
         int first_nz, last_nz;
         int rice = 0;
         int first_gt1_idx = -1;
         uint8_t gt1[8];
         uint32_t sign_flags;
         int sum_abs = 0;
         int sign_hidden;
         int ctx_set = (i > 0 && c_idx == 0) ? 2 : 0;
         int nsigns;

         if (cg_rows <= y_cg)
            cg_rows = y_cg + 1;
         if (cg_cols <= x_cg)
            cg_cols = x_cg + 1;
         if (i != num_last_subset && greater1_ctx == 0)
            ctx_set++;
         greater1_ctx = 1;
         last_nz = sig_idx[0];

         for (m = 0; m < (n_end > 8 ? 8 : n_end); m++)
         {
            int inc  = (ctx_set << 2) + greater1_ctx;
            int flag = rh265_cabac_decode(cb,
                  RH265_CTX_COEFF_ABS_LEVEL_GREATER1_FLAG
                  + (c_idx ? 16 : 0) + inc);
            gt1[m] = (uint8_t)flag;
            if (flag)
            {
               if (first_gt1_idx == -1)
                  first_gt1_idx = m;
               greater1_ctx = 0;
            }
            else if (greater1_ctx > 0 && greater1_ctx < 3)
               greater1_ctx++;
         }
         first_nz = sig_idx[n_end - 1];
         sign_hidden = (last_nz - first_nz >= 4) && !d->cu_transquant_bypass && !rdpcm_step;
         if (first_gt1_idx != -1)
            gt1[first_gt1_idx] = (uint8_t)(gt1[first_gt1_idx]
                  + rh265_cabac_decode(cb,
                        RH265_CTX_COEFF_ABS_LEVEL_GREATER2_FLAG
                        + (c_idx ? 4 : 0) + ctx_set));
         nsigns = n_end;
         if (pps->sign_data_hiding && sign_hidden)
            nsigns--;
         sign_flags = rh265_cabac_bypass_bits(cb, nsigns) << (32 - nsigns);

         for (m = 0; m < n_end; m++)
         {
            int32_t level;
            int x_c, y_c;
            n = sig_idx[m];
            x_c = (x_cg << 2) + scan_x_off[n];
            y_c = (y_cg << 2) + scan_y_off[n];
            if (m < 8)
            {
               level = 1 + gt1[m];
               if (level == ((m == first_gt1_idx) ? 3 : 2))
               {
                  int rem = rh265_coeff_abs_remaining(cb, rice, d->sps->extended_precision ? range : 0);
                  level += rem;
                  if (level > (3 << rice))
                     rice = rh265_min(rice + 1, 4);
               }
            }
            else
            {
               int rem = rh265_coeff_abs_remaining(cb, rice, d->sps->extended_precision ? range : 0);
               level = 1 + rem;
               if (level > (3 << rice))
                  rice = rh265_min(rice + 1, 4);
            }
            if (pps->sign_data_hiding && sign_hidden)
            {
               sum_abs += level;
               if (n == first_nz && (sum_abs & 1))
                  level = -level;
            }
            if (sign_flags & 0x80000000u)
               level = -level;
            sign_flags <<= 1;
            if (d->cu_transquant_bypass)
               /* 8.6.2: the residual is the level itself */
               coeffs[y_c * trafo_size + x_c] = level;
            else
            {
               int m = 16;
               int64_t t;
               /* 8.6.3: m stays 16 for transform skip only when
                * nTbS > 4 (a range-extension case); the 4x4
                * transform-skip blocks of version-1 streams use the
                * scaling list like any other TU */
               if (sl_m)
               {
                  if (sl_sub && x_c == 0 && y_c == 0)
                     m = sl_dc;
                  else
                     m = sl_m[(y_c >> sl_sub) * sl_row
                           + (x_c >> sl_sub)];
               }
               t = ((int64_t)level * scale * m + add) >> shift;
               coeffs[y_c * trafo_size + x_c] = t < -coeff_limit ? -coeff_limit :
                     (t >= coeff_limit ? coeff_limit - 1 : (int)t);
            }
         }
      }
   }

   if (d->cu_transquant_bypass)
      ;                                /* the levels are the residual */
   else if (transform_skip_flag)
      rh265_tskip_rescale(coeffs, log2_size, d->bd, range);
   else if (c_idx == 0 && log2_size == 2 && intra_mode >= 0)
      rh265_idst4(coeffs, d->bd, range);
   else
      /* no motion compensation is under way */
      rh265_idct(coeffs, log2_size, d->bd, range,
            num_coeff > 1 ? 4 * cg_rows : 1, num_coeff > 1 ? 4 * cg_cols : 1,
            d->mc_tmp.s);

   if (rdpcm_step)
   {
      int line, sample;
      int limit = d->pps->cross_component_prediction ? INT32_MAX - 65535 : (1 << d->bd) - 1;
      for (line = 0; line < trafo_size; line++)
      {
         int pos = rdpcm_step == 1 ? line * trafo_size : line;
         int64_t sum = 0;
         for (sample = 0; sample < trafo_size; sample++, pos += rdpcm_step)
         {
            sum += coeffs[pos];
            /* Keep luma residuals available for chroma prediction. Bound
             * the stored value so adding a sample stays in int32_t. */
            coeffs[pos] = sum < -limit ? -limit : (sum > limit ? limit : (int)sum);
         }
      }
   }

   return 0;
}

/* ==================== rh265_qp.h ==================== */

/* 8.6.1 derivation of QpY for the current quantisation group. */
static void rh265_set_qpy(rh265_dec *d, int xBase, int yBase)
{
   const rh265_sps *sps = d->sps;
   const rh265_pps *pps = d->pps;
   int ctb_mask = (1 << sps->log2_ctb) - 1;
   int qg_mask  = (1 << (sps->log2_ctb - pps->diff_cu_qp_delta_depth)) - 1;
   int x_qg = xBase - (xBase & qg_mask);
   int y_qg = yBase - (yBase & qg_mask);
   int avail_a = (xBase & ctb_mask) && (x_qg & ctb_mask);
   int avail_b = (yBase & ctb_mask) && (y_qg & ctb_mask);
   int qpy_pred, qpy_a, qpy_b;

   if (d->first_qg || (!x_qg && !y_qg))
   {
      d->first_qg = !d->is_cu_qp_delta_coded;
      qpy_pred = d->sh.slice_qp;
   }
   else
      qpy_pred = d->qp_y_pred;

   qpy_a = avail_a ? d->qpy[(y_qg >> 3) * d->w8 + ((x_qg - 1) >> 3)] : qpy_pred;
   qpy_b = avail_b ? d->qpy[((y_qg - 1) >> 3) * d->w8 + (x_qg >> 3)] : qpy_pred;
   qpy_pred = (qpy_a + qpy_b + 1) >> 1;

   if (d->cu_qp_delta != 0)
   {
      int offset = 6 * (d->bd - 8);
      d->qp_y = (qpy_pred + d->cu_qp_delta + 52 + 2 * offset) %
            (52 + offset) - offset;
   }
   else
      d->qp_y = qpy_pred;
}

static int rh265_cu_qp_delta_abs(rh265_cabac *cb)
{
   int prefix = 0, suffix = 0;
   int inc = 0;
   while (prefix < 5 && rh265_cabac_decode(cb, RH265_CTX_CU_QP_DELTA + inc))
   {
      prefix++;
      inc = 1;
   }
   if (prefix >= 5)
   {
      int k = 0;
      while (k < 7 && rh265_cabac_bypass(cb))
      {
         suffix += 1 << k;
         k++;
      }
      if (k == 7)
         return -1000;
      while (k--)
         suffix += rh265_cabac_bypass(cb) << k;
   }
   return prefix + suffix;
}

/* ==================== rh265_tu.h ==================== */

/* 8.7.2.4 boundary strength for one edge between two inter 4x4 blocks
 * (neither side intra, no coded coefficients adjacent).  Reference
 * comparisons use the POCs stored in the motion field. */
static int rh265_mv_bs(const rh265_mvfield *c, const rh265_mvfield *n)
{
#define RH265_MVD4(a, b)    ((a).x - (b).x >= 4 || (b).x - (a).x >= 4 ||     (a).y - (b).y >= 4 || (b).y - (a).y >= 4)
   if (c->pred == RH265_PF_BI && n->pred == RH265_PF_BI)
   {
      if (c->poc[0] == n->poc[0] && c->poc[0] == c->poc[1] &&
          n->poc[0] == n->poc[1])
         return (RH265_MVD4(n->mv[0], c->mv[0]) ||
                 RH265_MVD4(n->mv[1], c->mv[1])) &&
                (RH265_MVD4(n->mv[1], c->mv[0]) ||
                 RH265_MVD4(n->mv[0], c->mv[1]));
      if (n->poc[0] == c->poc[0] && n->poc[1] == c->poc[1])
         return RH265_MVD4(n->mv[0], c->mv[0]) ||
                RH265_MVD4(n->mv[1], c->mv[1]);
      if (n->poc[1] == c->poc[0] && n->poc[0] == c->poc[1])
         return RH265_MVD4(n->mv[1], c->mv[0]) ||
                RH265_MVD4(n->mv[0], c->mv[1]);
      return 1;
   }
   if (c->pred != RH265_PF_BI && n->pred != RH265_PF_BI)
   {
      rh265_mv a, b;
      int poc_a, poc_b;
      if (c->pred & RH265_PF_L0) { a = c->mv[0]; poc_a = c->poc[0]; }
      else                       { a = c->mv[1]; poc_a = c->poc[1]; }
      if (n->pred & RH265_PF_L0) { b = n->mv[0]; poc_b = n->poc[0]; }
      else                       { b = n->mv[1]; poc_b = n->poc[1]; }
      if (poc_a == poc_b)
         return RH265_MVD4(a, b);
      return 1;
   }
   return 1;
#undef RH265_MVD4
}

/* Compute deblocking boundary strengths for one transform block (or a
 * whole CU when it carries no transform tree), mirroring the reference
 * structure: TU edges on the 8-grid combine the intra / coded-residual
 * / motion tests, and the block interior gets the pure motion test on
 * the 8-grid, which resolves PU boundaries inside inter TUs.  The
 * current block's nzc entries must be filled before the call. */
static void rh265_bs_edges(rh265_dec *d, int x0, int y0, int log2_size)
{
   int size = 1 << log2_size;
   int i, j;
   int is_intra = rh265_mvf_at(d, x0, y0)->pred == 0;

   if (y0 > 0 && !(y0 & 7))
   {
      int slice_ok = rh265_zaddr(d, x0, y0 - 1) >= d->slice_start_zaddr;
      if (d->sh.loop_filter_across_slices || slice_ok ||
          (y0 & ((1 << d->sps->log2_ctb) - 1)))
         for (i = 0; i < size && x0 + i < d->sps->width; i += 4)
         {
            const rh265_mvfield *top = rh265_mvf_at(d, x0 + i, y0 - 1);
            const rh265_mvfield *cu2 = rh265_mvf_at(d, x0 + i, y0);
            int bs;
            if (cu2->pred == 0 || top->pred == 0)
               bs = 2;
            else if (d->nzc[((y0 - 1) >> 2) * d->w4 + ((x0 + i) >> 2)] ||
                     d->nzc[(y0 >> 2) * d->w4 + ((x0 + i) >> 2)])
               bs = 1;
            else
               bs = rh265_mv_bs(cu2, top);
            d->hedge[(y0 >> 2) * d->w4 + ((x0 + i) >> 2)] = (uint8_t)bs;
         }
   }
   if (x0 > 0 && !(x0 & 7))
   {
      int slice_ok = rh265_zaddr(d, x0 - 1, y0) >= d->slice_start_zaddr;
      if (d->sh.loop_filter_across_slices || slice_ok ||
          (x0 & ((1 << d->sps->log2_ctb) - 1)))
         for (i = 0; i < size && y0 + i < d->sps->height; i += 4)
         {
            const rh265_mvfield *left = rh265_mvf_at(d, x0 - 1, y0 + i);
            const rh265_mvfield *cu2 = rh265_mvf_at(d, x0, y0 + i);
            int bs;
            if (cu2->pred == 0 || left->pred == 0)
               bs = 2;
            else if (d->nzc[((y0 + i) >> 2) * d->w4 + ((x0 - 1) >> 2)] ||
                     d->nzc[((y0 + i) >> 2) * d->w4 + (x0 >> 2)])
               bs = 1;
            else
               bs = rh265_mv_bs(cu2, left);
            d->vedge[((y0 + i) >> 2) * d->w4 + (x0 >> 2)] = (uint8_t)bs;
         }
   }
   if (log2_size > 2 && !is_intra)
   {
      for (j = 8; j < size; j += 8)
         for (i = 0; i < size && x0 + i < d->sps->width; i += 4)
         {
            if (y0 + j >= d->sps->height) break;
            d->hedge[((y0 + j) >> 2) * d->w4 + ((x0 + i) >> 2)] =
                  (uint8_t)rh265_mv_bs(rh265_mvf_at(d, x0 + i, y0 + j),
                        rh265_mvf_at(d, x0 + i, y0 + j - 1));
         }
      for (j = 0; j < size && y0 + j < d->sps->height; j += 4)
         for (i = 8; i < size; i += 8)
         {
            if (x0 + i >= d->sps->width) break;
            d->vedge[((y0 + j) >> 2) * d->w4 + ((x0 + i) >> 2)] =
                  (uint8_t)rh265_mv_bs(rh265_mvf_at(d, x0 + i, y0 + j),
                        rh265_mvf_at(d, x0 + i - 1, y0 + j));
         }
   }
}

static void rh265_fill_nzc(rh265_dec *d, int x0, int y0, int log2_size,
      int cbf)
{
   int size4 = 1 << (log2_size - 2);
   int x4 = x0 >> 2, y4 = y0 >> 2;
   int i, j;
   for (j = 0; j < size4 && y4 + j < d->h4; j++)
      for (i = 0; i < size4 && x4 + i < d->w4; i++)
         d->nzc[(y4 + j) * d->w4 + x4 + i] = (uint8_t)cbf;
}

static int rh265_residual_scale(rh265_cabac *cb, int plane)
{
   int ctx = RH265_CTX_LOG2_RES_SCALE_ABS + 4 * (plane - 1);
   int bins = 0;
   while (bins < 4 && rh265_cabac_decode(cb, ctx + bins))
      bins++;
   if (!bins)
      return 0;
   return (rh265_cabac_decode(cb, RH265_CTX_RES_SCALE_SIGN_FLAG + plane - 1)
         ? -1 : 1) * (1 << (bins - 1));
}

static int rh265_transform_unit(rh265_dec *d, int x0, int y0,
      int xBase, int yBase, int cb_x, int cb_y, int log2_cb, int log2_size,
      int blk_idx, int cbf_luma, int cbf_cb, int cbf_cr)
{
   const rh265_pps *pps = d->pps;
   int scan_idx = RH265_SCAN_DIAG;
   int scan_idx_c = RH265_SCAN_DIAG;
   int luma_mode = d->intra_split
         ? d->intra_pred_mode[((y0 > cb_y) << 1) | (x0 > cb_x)]
         : d->intra_pred_mode[0];
   int full_chroma = d->sps->chroma_format_idc == 3;
   int chroma_pu = full_chroma && d->intra_split ?
         ((y0 > cb_y) << 1) | (x0 > cb_x) : 0;
   int chroma_mode = d->intra_pred_mode_c[chroma_pu];
   (void)log2_cb;

   /* the luma prediction for this TB happens before its residual so the
    * reconstructed neighbours are in place for the next TB; inter CUs
    * were fully predicted at the PU stage */
   if (d->cu_pred_intra)
   {
      d->cur_zaddr = rh265_zaddr(d, x0, y0);
      d->fns->intra_pred(d, x0, y0, log2_size, 0, luma_mode);
   }
   else
      luma_mode = chroma_mode = -1;    /* DCT everywhere, no MDCS */

   if (cbf_luma || cbf_cb || cbf_cr)
   {
      if (pps->cu_qp_delta_enabled && !d->is_cu_qp_delta_coded)
      {
         int v = rh265_cu_qp_delta_abs(&d->cb);
         if (v == -1000) return -1;
         d->cu_qp_delta = v;
         if (v != 0 && rh265_cabac_bypass(&d->cb))
            d->cu_qp_delta = -v;
         d->is_cu_qp_delta_coded = 1;
         if (d->cu_qp_delta < -26 - 3 * (d->bd - 8) ||
             d->cu_qp_delta > 25 + 3 * (d->bd - 8))
            return -1;
         rh265_set_qpy(d, cb_x, cb_y);
      }

      if (log2_size < 4 && d->cu_pred_intra)
      {
         if (luma_mode >= 6 && luma_mode <= 14)
            scan_idx = RH265_SCAN_VERT;
         else if (luma_mode >= 22 && luma_mode <= 30)
            scan_idx = RH265_SCAN_HORIZ;
         if (chroma_mode >= 6 && chroma_mode <= 14)
            scan_idx_c = RH265_SCAN_VERT;
         else if (chroma_mode >= 22 && chroma_mode <= 30)
            scan_idx_c = RH265_SCAN_HORIZ;
      }

      if (cbf_luma)
      {
         int32_t *res = pps->cross_component_prediction ? d->luma_residual : d->coeff_scratch;
         if (rh265_residual_coding(d, res, log2_size, scan_idx, 0, luma_mode) < 0)
            return -1;
         d->fns->add_residual(d, 0, x0, y0, res, 1 << log2_size);
      }
   }

   if (!d->sps->chroma_format_idc)
      return 0;

   if (full_chroma || log2_size > 2 || blk_idx == 3)
   {
      int log2_c = full_chroma ? log2_size : (log2_size > 2 ? log2_size - 1 : 2);
      int cx = full_chroma || log2_size > 2 ? x0 : xBase;
      int cy = full_chroma || log2_size > 2 ? y0 : yBase;
      int blocks = d->sps->chroma_format_idc == 2 ? 2 : 1;
      int plane, i;
      for (plane = 1; plane <= 2; plane++)
      {
         int flags = plane == 1 ? cbf_cb : cbf_cr;
         for (i = 0; i < blocks; i++)
         {
            int ty = cy + (i << log2_c);
            int coded = flags & (1 << i);
            int size = 1 << log2_c;
            int scale = 0;
            int32_t *res = d->coeff_scratch;
            if (d->cu_pred_intra)
            {
               d->cur_zaddr = rh265_zaddr(d, cx, ty);
               d->fns->intra_pred(d, cx, ty, log2_c, plane, chroma_mode);
            }
            if (pps->cross_component_prediction && cbf_luma &&
                  (!d->cu_pred_intra || d->chroma_mode_derived[chroma_pu]))
               scale = rh265_residual_scale(&d->cb, plane);
            if (coded && rh265_residual_coding(d, res, log2_c, scan_idx_c,
                     plane, chroma_mode) < 0)
               return -1;
            if (scale)
            {
               int n, limit = (1 << d->bd) - 1;
               for (n = 0; n < size * size; n++)
               {
                  int64_t value = ((int64_t)scale * d->luma_residual[n]) >> 3;
                  if (coded) value += res[n];
                  res[n] = value < -limit ? -limit : (value > limit ? limit : (int)value);
               }
            }
            if (coded || scale)
               d->fns->add_residual(d, plane, cx >> !full_chroma,
                     ty >> (d->sps->chroma_format_idc == 1), res, size);
         }
      }
   }
   return 0;
}

static int rh265_transform_tree(rh265_dec *d, int x0, int y0,
      int xBase, int yBase, int cb_x, int cb_y, int log2_cb, int log2_size,
      int depth, int blk_idx, int base_cbf_cb, int base_cbf_cr)
{
   const rh265_sps *sps = d->sps;
   int split;
   int cbf_cb = base_cbf_cb;
   int cbf_cr = base_cbf_cr;
   int inter_split = !d->cu_pred_intra && depth == 0 &&
         d->part_mode != RH265_PART_2Nx2N &&
         sps->max_transform_hierarchy_depth_inter == 0;
   int max_depth = d->cu_pred_intra
         ? sps->max_transform_hierarchy_depth_intra
               + (d->intra_split ? 1 : 0)
         : sps->max_transform_hierarchy_depth_inter;

   if (log2_size <= sps->log2_max_tb &&
       log2_size >  sps->log2_min_tb &&
       depth < max_depth &&
       !(d->intra_split && depth == 0) && !inter_split)
      split = rh265_cabac_decode(&d->cb,
            RH265_CTX_SPLIT_TRANSFORM_FLAG + 5 - log2_size);
   else
      split = (log2_size > sps->log2_max_tb) ||
              (d->intra_split && depth == 0) || inter_split;

   if (sps->chroma_format_idc && (log2_size > 2 || sps->chroma_format_idc == 3))
   {
      if (depth == 0 || cbf_cb)
      {
         cbf_cb = rh265_cabac_decode(&d->cb, RH265_CTX_CBF_CB_CR + depth);
         if (sps->chroma_format_idc == 2 && (!split || log2_size == 3))
            cbf_cb |= rh265_cabac_decode(&d->cb, RH265_CTX_CBF_CB_CR + depth) << 1;
      }
      if (depth == 0 || cbf_cr)
      {
         cbf_cr = rh265_cabac_decode(&d->cb, RH265_CTX_CBF_CB_CR + depth);
         if (sps->chroma_format_idc == 2 && (!split || log2_size == 3))
            cbf_cr |= rh265_cabac_decode(&d->cb, RH265_CTX_CBF_CB_CR + depth) << 1;
      }
   }

   if (split)
   {
      int half = 1 << (log2_size - 1);
      if (rh265_transform_tree(d, x0, y0, x0, y0, cb_x, cb_y,
            log2_cb, log2_size - 1, depth + 1, 0, cbf_cb, cbf_cr) < 0)
         return -1;
      if (rh265_transform_tree(d, x0 + half, y0, x0, y0, cb_x, cb_y,
            log2_cb, log2_size - 1, depth + 1, 1, cbf_cb, cbf_cr) < 0)
         return -1;
      if (rh265_transform_tree(d, x0, y0 + half, x0, y0, cb_x, cb_y,
            log2_cb, log2_size - 1, depth + 1, 2, cbf_cb, cbf_cr) < 0)
         return -1;
      if (rh265_transform_tree(d, x0 + half, y0 + half, x0, y0, cb_x, cb_y,
            log2_cb, log2_size - 1, depth + 1, 3, cbf_cb, cbf_cr) < 0)
         return -1;
   }
   else
   {
      int cbf_luma = 1;
      if (d->cu_pred_intra || depth != 0 || cbf_cb || cbf_cr)
         cbf_luma = rh265_cabac_decode(&d->cb,
               RH265_CTX_CBF_LUMA + (depth ? 0 : 1));
      rh265_fill_nzc(d, x0, y0, log2_size, cbf_luma);
      rh265_bs_edges(d, x0, y0, log2_size);
      if (rh265_transform_unit(d, x0, y0, xBase, yBase, cb_x, cb_y,
            log2_cb, log2_size, blk_idx, cbf_luma, cbf_cb, cbf_cr) < 0)
         return -1;
   }
   return 0;
}

/* ==================== rh265_mc.h ==================== */

/* Inter prediction (8.5.4).  The arithmetic mirrors FFmpeg's 8-bit
 * dsp_template kernels exactly: the intermediate domain is sample*64
 * held in int (the "14-bit" domain at bit depth 8), uni prediction
 * rounds with (+32 >> 6), bi prediction averages two intermediates
 * with (+64 >> 7), and the weighted variants follow 8.5.4.2.3. */

static const int8_t rh265_qpel_filt[4][8] =
{
   {  0,  0,  0, 64,  0,  0,  0,  0 },
   { -1,  4,-10, 58, 17, -5,  1,  0 },
   { -1,  4,-11, 40, 40,-11,  4, -1 },
   {  0,  1, -5, 17, 58,-10,  4, -1 }
};
static const int8_t rh265_epel_filt[8][4] =
{
   {  0, 64,  0,  0 },
   { -2, 58, 10, -2 },
   { -4, 54, 16, -2 },
   { -6, 46, 28, -4 },
   { -4, 36, 36, -4 },
   { -4, 28, 46, -6 },
   { -2, 16, 54, -4 },
   { -2, 10, 58, -2 }
};


/* Fetch a (w x h) source patch whose top-left is (x, y) in the given
 * reference plane, with picture-edge clamping, into a tightly packed
 * buffer.  Coordinates may be negative or beyond the plane. */
/* ==================== rh265_mv.h ==================== */

/* Merge and AMVP candidate derivation (8.5.3).  The structure follows
 * FFmpeg's mvs.c, which implements the clause faithfully; reference
 * comparisons use stored POCs so neighbouring slices with different
 * lists need no translation. */


/* 8.5.3.2.8 motion vector scaling by POC distance */
static void rh265_mv_scale(rh265_mv *dst, const rh265_mv *src,
      int64_t td, int64_t tb)
{
   int tx, sf, v;
   td = td < -128 ? -128 : (td > 127 ? 127 : td);
   tb = tb < -128 ? -128 : (tb > 127 ? 127 : tb);
   tx = (int)((0x4000 + (td < 0 ? -td / 2 : td / 2)) / td);
   sf = (int)((tb * tx + 32) >> 6);
   sf = sf < -4096 ? -4096 : (sf > 4095 ? 4095 : sf);
   v = sf * src->x;
   dst->x = (int16_t)rh265_clip_int16((v + 127 + (v < 0)) >> 8);
   v = sf * src->y;
   dst->y = (int16_t)rh265_clip_int16((v + 127 + (v < 0)) >> 8);
}

static int rh265_same_mer(const rh265_dec *d, int xN, int yN,
      int xP, int yP)
{
   int l = d->pps->log2_parallel_merge_level;
   return (xN >> l) == (xP >> l) && (yN >> l) == (yP >> l);
}

static int rh265_mvf_equal(const rh265_mvfield *a, const rh265_mvfield *b)
{
   if (a->pred != b->pred)
      return 0;
   if (a->pred == RH265_PF_BI)
      return a->ref_idx[0] == b->ref_idx[0]
          && a->mv[0].x == b->mv[0].x && a->mv[0].y == b->mv[0].y
          && a->ref_idx[1] == b->ref_idx[1]
          && a->mv[1].x == b->mv[1].x && a->mv[1].y == b->mv[1].y;
   if (a->pred == RH265_PF_L0)
      return a->ref_idx[0] == b->ref_idx[0]
          && a->mv[0].x == b->mv[0].x && a->mv[0].y == b->mv[0].y;
   if (a->pred == RH265_PF_L1)
      return a->ref_idx[1] == b->ref_idx[1]
          && a->mv[1].x == b->mv[1].x && a->mv[1].y == b->mv[1].y;
   return 0;
}

/* 8.5.3.1.8: map one collocated MvField entry onto the current
 * reference, scaling by POC distance when they differ */
static int rh265_tmvp_mvset(const rh265_dec *d, rh265_mv *out,
      const rh265_mvfield *col, int list_col, int X, int ref_idx,
      int col_poc)
{
   int64_t col_diff, cur_diff;
   if (((col->long_term >> list_col) & 1) != d->ref_long_term[X][ref_idx]) return 0;
   if (d->ref_long_term[X][ref_idx])
   {
      *out = col->mv[list_col];
      return 1;
   }
   col_diff = (int64_t)col_poc - col->poc[list_col];
   cur_diff = (int64_t)d->cur->poc - d->ref_poc[X][ref_idx];
   if (col_diff == cur_diff || !col_diff)
      *out = col->mv[list_col];
   else
      rh265_mv_scale(out, &col->mv[list_col], col_diff, cur_diff);
   return 1;
}

static int rh265_tmvp_colocated(const rh265_dec *d,
      const rh265_mvfield *col, int ref_idx, rh265_mv *out, int X,
      int col_poc)
{
   if (col->pred == 0)
      return 0;
   if (!(col->pred & RH265_PF_L0))
      return rh265_tmvp_mvset(d, out, col, 1, X, ref_idx, col_poc);
   else if (col->pred == RH265_PF_L0)
      return rh265_tmvp_mvset(d, out, col, 0, X, ref_idx, col_poc);
   else
   {
      int has_future = 0;
      int i, l;
      for (l = 0; l < 2; l++)
         for (i = 0; i < d->nb_refs[l]; i++)
            if (d->ref_poc[l][i] > d->cur->poc)
            { has_future = 1; l = 2; break; }
      if (!has_future)
         return rh265_tmvp_mvset(d, out, col, X, X, ref_idx, col_poc);
      return rh265_tmvp_mvset(d, out, col,
            d->sh.collocated_from_l0 ? 1 : 0, X, ref_idx, col_poc);
   }
}

/* 8.5.3.1.7 temporal luma motion vector prediction */
static int rh265_temporal_mv(const rh265_dec *d, int x0, int y0,
      int nPbW, int nPbH, int ref_idx, rh265_mv *out, int X)
{
   const rh265_sps *sps = d->sps;
   const rh265_pic *ref = d->col_ref;
   int x, y;
   if (!ref || !ref->mvf)
   {
      out->x = out->y = 0;
      return 0;
   }
   /* the bottom-right candidate stays in this CTB row; both reads are
    * of the row the block is in */
   rh265_ref_wait_rows(d, ref, y0 >> sps->log2_ctb);
   /* bottom-right collocated block */
   x = x0 + nPbW;
   y = y0 + nPbH;
   if ((y0 >> sps->log2_ctb) == (y >> sps->log2_ctb) &&
       y < sps->height && x < sps->width)
   {
      const rh265_mvfield *col =
            &ref->mvf[((y & ~15) >> 2) * d->w4 + ((x & ~15) >> 2)];
      if (rh265_tmvp_colocated(d, col, ref_idx, out, X, ref->poc))
         return 1;
   }
   /* centre collocated block */
   x = (x0 + (nPbW >> 1)) & ~15;
   y = (y0 + (nPbH >> 1)) & ~15;
   {
      const rh265_mvfield *col =
            &ref->mvf[(y >> 2) * d->w4 + (x >> 2)];
      return rh265_tmvp_colocated(d, col, ref_idx, out, X, ref->poc);
   }
}

/* Prediction-block neighbour availability (6.4.2), following the
 * reference decoder split: the left, above and above-left neighbours of
 * a prediction block are always decoded when they fall inside the
 * picture and the current slice, because prediction units within a CU
 * reconstruct in coding order regardless of the 4x4 z-scan; only the
 * two diagonal positions (above-right, below-left) additionally need
 * the 6.4.1 z-scan check because they can point at undecoded blocks. */
typedef struct
{
   int left, up, up_left, up_right, bottom_left;
} rh265_pb_na;

/* has the CTB at raster position (rx, ry) been decoded in this slice */
static RH265_INLINE int rh265_ctb_avail(const rh265_dec *d, int rx, int ry)
{
   if (rx < 0 || ry < 0 || rx >= d->sps->ctb_w || ry >= d->sps->ctb_h)
      return 0;
   if (d->pps->tiles_enabled &&
       (rx < d->tile_left || rx >= d->tile_right ||
        ry < d->tile_top || ry >= d->tile_bottom))
      return 0;
   return rh265_zaddr(d, rx << d->sps->log2_ctb,
         ry << d->sps->log2_ctb) >= d->slice_start_zaddr;
}

static void rh265_set_pb_na(const rh265_dec *d, int x0, int y0,
      int nPbW, int nPbH, rh265_pb_na *na)
{
   int log2 = d->sps->log2_ctb;
   int mask = (1 << log2) - 1;
   int x0b = x0 & mask, y0b = y0 & mask;
   int rx = x0 >> log2, ry = y0 >> log2;
   int ctb_left    = rh265_ctb_avail(d, rx - 1, ry);
   int ctb_up      = rh265_ctb_avail(d, rx, ry - 1);
   int ctb_up_left = rh265_ctb_avail(d, rx - 1, ry - 1);
   int ctb_up_rght = rh265_ctb_avail(d, rx + 1, ry - 1);
   int ctb_bottom  = (ry + 1) << log2;
   int end_y = ctb_bottom < d->sps->height ? ctb_bottom : d->sps->height;
   na->left    = ctb_left || x0b;
   na->up      = ctb_up || y0b;
   na->up_left = (x0b || y0b) ? (na->left && na->up) : ctb_up_left;
   na->up_right = (x0b + nPbW == 1 << log2)
         ? (ctb_up_rght && !y0b) : na->up;
   na->bottom_left = (y0 + nPbH >= end_y) ? 0 : na->left;
}

/* 6.4.1 z-scan order block availability for the diagonal candidates */
static RH265_INLINE int rh265_zscan_avail(const rh265_dec *d,
      int xc, int yc, int xn, int yn)
{
   int log2 = d->sps->log2_ctb;
   if ((yn >> log2) < (yc >> log2) || (xn >> log2) < (xc >> log2))
      return 1;
   return rh265_zaddr(d, xn, yn) <= rh265_zaddr(d, xc, yc);
}

/* gate flag plus the not-intra requirement; the flag must imply the
 * position is inside the picture before the motion field is read */
#define RH265_MV_CAND(gate, xx, yy) \
   ((gate) && rh265_mvf_at(d, xx, yy)->pred != 0)

static const uint8_t rh265_l0_l1_cand[12][2] =
{
   {0,1},{1,0},{0,2},{2,0},{1,2},{2,1},
   {0,3},{3,0},{1,3},{3,1},{2,3},{3,2}
};

/* 8.5.3.1.1/2 merge candidate list; early-outs once merge_idx is
 * reached, exactly like the reference structure it follows */
static void rh265_merge_mode(rh265_dec *d, int x0, int y0,
      int nPbW, int nPbH, int part_idx, int merge_idx, rh265_mvfield *mv)
{
   const int is_b = (d->sh.slice_type == RH265_SLICE_B);
   int singleMCL = 0;
   rh265_mvfield cand[5];
   int nb = 0, nb_orig, zero_idx = 0;
   int xA1, yA1, xB1, yB1, xB0, yB0, xA0, yA0, xB2, yB2;
   int avail_a1 = 0, avail_b1 = 0;
   rh265_pb_na na;
   int nb_refs = is_b
         ? (d->nb_refs[0] < d->nb_refs[1] ? d->nb_refs[0] : d->nb_refs[1])
         : d->nb_refs[0];
   int nPbW2 = nPbW, nPbH2 = nPbH;

   if (d->pps->log2_parallel_merge_level > 2 && d->cu_log2 == 3)
   {
      singleMCL = 1;
      x0 = d->cu_x;
      y0 = d->cu_y;
      nPbW = nPbH = 8;
      part_idx = 0;
   }
   rh265_set_pb_na(d, x0, y0, nPbW, nPbH, &na);

   xA1 = x0 - 1;        yA1 = y0 + nPbH - 1;
   xB1 = x0 + nPbW - 1; yB1 = y0 - 1;
   xB0 = x0 + nPbW;     yB0 = y0 - 1;
   xA0 = x0 - 1;        yA0 = y0 + nPbH;
   xB2 = x0 - 1;        yB2 = y0 - 1;

   memset(cand, 0, sizeof(cand));

   if ((!singleMCL && part_idx == 1 &&
        (d->part_mode == RH265_PART_Nx2N ||
         d->part_mode == RH265_PART_nLx2N ||
         d->part_mode == RH265_PART_nRx2N)) ||
       rh265_same_mer(d, xA1, yA1, x0, y0))
      avail_a1 = 0;
   else
   {
      avail_a1 = RH265_MV_CAND(na.left, xA1, yA1);
      if (avail_a1)
      {
         cand[nb] = *rh265_mvf_at(d, xA1, yA1);
         if (merge_idx == 0) goto done;
         nb++;
      }
   }

   if ((!singleMCL && part_idx == 1 &&
        (d->part_mode == RH265_PART_2NxN ||
         d->part_mode == RH265_PART_2NxnU ||
         d->part_mode == RH265_PART_2NxnD)) ||
       rh265_same_mer(d, xB1, yB1, x0, y0))
      avail_b1 = 0;
   else
   {
      avail_b1 = RH265_MV_CAND(na.up, xB1, yB1);
      if (avail_b1 &&
          !(avail_a1 && rh265_mvf_equal(rh265_mvf_at(d, xB1, yB1),
                rh265_mvf_at(d, xA1, yA1))))
      {
         cand[nb] = *rh265_mvf_at(d, xB1, yB1);
         if (merge_idx == nb) goto done;
         nb++;
      }
   }

   if (RH265_MV_CAND(na.up_right, xB0, yB0) &&
       xB0 < d->sps->width &&
       rh265_zscan_avail(d, x0, y0, xB0, yB0) &&
       !rh265_same_mer(d, xB0, yB0, x0, y0) &&
       !(avail_b1 && rh265_mvf_equal(rh265_mvf_at(d, xB0, yB0),
             rh265_mvf_at(d, xB1, yB1))))
   {
      cand[nb] = *rh265_mvf_at(d, xB0, yB0);
      if (merge_idx == nb) goto done;
      nb++;
   }

   if (RH265_MV_CAND(na.bottom_left, xA0, yA0) &&
       yA0 < d->sps->height &&
       rh265_zscan_avail(d, x0, y0, xA0, yA0) &&
       !rh265_same_mer(d, xA0, yA0, x0, y0) &&
       !(avail_a1 && rh265_mvf_equal(rh265_mvf_at(d, xA0, yA0),
             rh265_mvf_at(d, xA1, yA1))))
   {
      cand[nb] = *rh265_mvf_at(d, xA0, yA0);
      if (merge_idx == nb) goto done;
      nb++;
   }

   if (nb != 4 &&
       RH265_MV_CAND(na.up_left, xB2, yB2) &&
       !rh265_same_mer(d, xB2, yB2, x0, y0) &&
       !(avail_a1 && rh265_mvf_equal(rh265_mvf_at(d, xB2, yB2),
             rh265_mvf_at(d, xA1, yA1))) &&
       !(avail_b1 && rh265_mvf_equal(rh265_mvf_at(d, xB2, yB2),
             rh265_mvf_at(d, xB1, yB1))))
   {
      cand[nb] = *rh265_mvf_at(d, xB2, yB2);
      if (merge_idx == nb) goto done;
      nb++;
   }

   if (d->slice_tmvp && nb < d->max_merge)
   {
      rh265_mv c0, c1;
      int a0, a1;
      c0.x = c0.y = c1.x = c1.y = 0;
      a0 = rh265_temporal_mv(d, x0, y0, nPbW, nPbH, 0, &c0, 0);
      a1 = is_b ? rh265_temporal_mv(d, x0, y0, nPbW, nPbH, 0, &c1, 1) : 0;
      if (a0 || a1)
      {
         cand[nb].pred = (uint8_t)(a0 + (a1 << 1));
         cand[nb].ref_idx[0] = 0;
         cand[nb].ref_idx[1] = 0;
         cand[nb].mv[0] = c0;
         cand[nb].mv[1] = c1;
         cand[nb].poc[0] = d->ref_poc[0][0];
         cand[nb].poc[1] = is_b ? d->ref_poc[1][0] : 0;
         if (merge_idx == nb) goto done;
         nb++;
      }
   }

   nb_orig = nb;
   if (is_b && nb_orig > 1 && nb_orig < d->max_merge)
   {
      int ci;
      for (ci = 0; nb < d->max_merge &&
            ci < nb_orig * (nb_orig - 1); ci++)
      {
         const rh265_mvfield *l0c = &cand[rh265_l0_l1_cand[ci][0]];
         const rh265_mvfield *l1c = &cand[rh265_l0_l1_cand[ci][1]];
         if ((l0c->pred & RH265_PF_L0) && (l1c->pred & RH265_PF_L1) &&
             (l0c->poc[0] != l1c->poc[1] ||
              l0c->mv[0].x != l1c->mv[1].x ||
              l0c->mv[0].y != l1c->mv[1].y))
         {
            cand[nb].pred = RH265_PF_BI;
            cand[nb].ref_idx[0] = l0c->ref_idx[0];
            cand[nb].ref_idx[1] = l1c->ref_idx[1];
            cand[nb].mv[0]  = l0c->mv[0];
            cand[nb].mv[1]  = l1c->mv[1];
            cand[nb].poc[0] = l0c->poc[0];
            cand[nb].poc[1] = l1c->poc[1];
            if (merge_idx == nb) goto done;
            nb++;
         }
      }
   }

   while (nb <= merge_idx)
   {
      int zr = zero_idx < nb_refs ? zero_idx : 0;
      cand[nb].pred = (uint8_t)(RH265_PF_L0 + (is_b << 1));
      cand[nb].mv[0].x = cand[nb].mv[0].y = 0;
      cand[nb].mv[1].x = cand[nb].mv[1].y = 0;
      cand[nb].ref_idx[0] = (int8_t)zr;
      cand[nb].ref_idx[1] = (int8_t)zr;
      cand[nb].poc[0] = d->nb_refs[0] ? d->ref_poc[0][zr] : 0;
      cand[nb].poc[1] = is_b && d->nb_refs[1] ? d->ref_poc[1][zr] : 0;
      if (merge_idx == nb) break;
      nb++;
      zero_idx++;
   }
done:
   *mv = cand[merge_idx > nb ? nb : merge_idx];
   if (mv->pred == RH265_PF_BI && (nPbW2 + nPbH2) == 12)
      mv->pred = RH265_PF_L0;
}

/* one AMVP spatial probe: same reference picture, no scaling */
static int rh265_amvp_direct(const rh265_dec *d, int x, int y, int pfi,
      rh265_mv *mv, int lx, int ref_idx)
{
   const rh265_mvfield *f = rh265_mvf_at(d, x, y);
   if ((f->pred & (1 << pfi)) &&
       f->poc[pfi] == d->ref_poc[lx][ref_idx] &&
       ((f->long_term >> pfi) & 1) == d->ref_long_term[lx][ref_idx])
   {
      *mv = f->mv[pfi];
      return 1;
   }
   return 0;
}

/* one AMVP spatial probe with POC-distance scaling */
static int rh265_amvp_scaled(const rh265_dec *d, int x, int y, int pfi,
      rh265_mv *mv, int lx, int ref_idx)
{
   const rh265_mvfield *f = rh265_mvf_at(d, x, y);
   if ((f->pred & (1 << pfi)) &&
         ((f->long_term >> pfi) & 1) == d->ref_long_term[lx][ref_idx])
   {
      *mv = f->mv[pfi];
      if (!d->ref_long_term[lx][ref_idx] && f->poc[pfi] != d->ref_poc[lx][ref_idx])
      {
         int64_t diff = (int64_t)d->cur->poc - f->poc[pfi];
         if (!diff) diff = 1;
         rh265_mv_scale(mv, mv, diff, (int64_t)d->cur->poc - d->ref_poc[lx][ref_idx]);
      }
      return 1;
   }
   return 0;
}

/* 8.5.3.1.5/6 AMVP: fill mv->mv[lx] from the predictor selected by
 * mvp_flag; mv->ref_idx[lx] must be set on entry */
static void rh265_amvp_mode(rh265_dec *d, int x0, int y0,
      int nPbW, int nPbH, rh265_mvfield *mv, int mvp_flag, int lx)
{
   rh265_pb_na na;
   int ref_idx = mv->ref_idx[lx];
   int pf0 = lx, pf1 = !lx;
   int is_scaled = 0, avail_a = 1, avail_b = 1, ncand = 0;
   int xA0, yA0, xA1, yA1, xB0, yB0, xB1, yB1, xB2, yB2;
   int is_a0, is_a1, is_b0, is_b1, is_b2;
   rh265_mv list[2];
   rh265_mv mxA, mxB;
   mxA.x = mxA.y = mxB.x = mxB.y = 0;
   list[0].x = list[0].y = list[1].x = list[1].y = 0;

   rh265_set_pb_na(d, x0, y0, nPbW, nPbH, &na);
   xA0 = x0 - 1; yA0 = y0 + nPbH;
   xA1 = x0 - 1; yA1 = y0 + nPbH - 1;
   is_a0 = RH265_MV_CAND(na.bottom_left, xA0, yA0) &&
         yA0 < d->sps->height &&
         rh265_zscan_avail(d, x0, y0, xA0, yA0);
   is_a1 = RH265_MV_CAND(na.left, xA1, yA1);
   if (is_a0 || is_a1)
      is_scaled = 1;

   if (is_a0 && (rh265_amvp_direct(d, xA0, yA0, pf0, &mxA, lx, ref_idx) ||
                 rh265_amvp_direct(d, xA0, yA0, pf1, &mxA, lx, ref_idx)))
      goto b_cand;
   if (is_a1 && (rh265_amvp_direct(d, xA1, yA1, pf0, &mxA, lx, ref_idx) ||
                 rh265_amvp_direct(d, xA1, yA1, pf1, &mxA, lx, ref_idx)))
      goto b_cand;
   if (is_a0 && (rh265_amvp_scaled(d, xA0, yA0, pf0, &mxA, lx, ref_idx) ||
                 rh265_amvp_scaled(d, xA0, yA0, pf1, &mxA, lx, ref_idx)))
      goto b_cand;
   if (is_a1 && (rh265_amvp_scaled(d, xA1, yA1, pf0, &mxA, lx, ref_idx) ||
                 rh265_amvp_scaled(d, xA1, yA1, pf1, &mxA, lx, ref_idx)))
      goto b_cand;
   avail_a = 0;

b_cand:
   xB0 = x0 + nPbW;     yB0 = y0 - 1;
   xB1 = x0 + nPbW - 1; yB1 = y0 - 1;
   xB2 = x0 - 1;        yB2 = y0 - 1;
   is_b0 = RH265_MV_CAND(na.up_right, xB0, yB0) &&
         xB0 < d->sps->width &&
         rh265_zscan_avail(d, x0, y0, xB0, yB0);
   is_b1 = RH265_MV_CAND(na.up, xB1, yB1);
   is_b2 = RH265_MV_CAND(na.up_left, xB2, yB2);

   if (is_b0 && (rh265_amvp_direct(d, xB0, yB0, pf0, &mxB, lx, ref_idx) ||
                 rh265_amvp_direct(d, xB0, yB0, pf1, &mxB, lx, ref_idx)))
      goto scalef;
   if (is_b1 && (rh265_amvp_direct(d, xB1, yB1, pf0, &mxB, lx, ref_idx) ||
                 rh265_amvp_direct(d, xB1, yB1, pf1, &mxB, lx, ref_idx)))
      goto scalef;
   if (is_b2 && (rh265_amvp_direct(d, xB2, yB2, pf0, &mxB, lx, ref_idx) ||
                 rh265_amvp_direct(d, xB2, yB2, pf1, &mxB, lx, ref_idx)))
      goto scalef;
   avail_b = 0;

scalef:
   if (!is_scaled)
   {
      if (avail_b)
      {
         avail_a = 1;
         mxA = mxB;
      }
      avail_b = 0;
      if (is_b0)
      {
         avail_b = rh265_amvp_scaled(d, xB0, yB0, pf0, &mxB, lx, ref_idx);
         if (!avail_b)
            avail_b = rh265_amvp_scaled(d, xB0, yB0, pf1, &mxB, lx, ref_idx);
      }
      if (is_b1 && !avail_b)
      {
         avail_b = rh265_amvp_scaled(d, xB1, yB1, pf0, &mxB, lx, ref_idx);
         if (!avail_b)
            avail_b = rh265_amvp_scaled(d, xB1, yB1, pf1, &mxB, lx, ref_idx);
      }
      if (is_b2 && !avail_b)
      {
         avail_b = rh265_amvp_scaled(d, xB2, yB2, pf0, &mxB, lx, ref_idx);
         if (!avail_b)
            avail_b = rh265_amvp_scaled(d, xB2, yB2, pf1, &mxB, lx, ref_idx);
      }
   }

   if (avail_a)
      list[ncand++] = mxA;
   if (avail_b && (!avail_a || mxA.x != mxB.x || mxA.y != mxB.y))
      list[ncand++] = mxB;
   if (ncand < 2 && d->slice_tmvp && mvp_flag == ncand)
   {
      rh265_mv col;
      if (rh265_temporal_mv(d, x0, y0, nPbW, nPbH, ref_idx, &col, lx))
         list[ncand++] = col;
   }
   mv->mv[lx] = list[mvp_flag];
}

/* ==================== rh265_cu.h ==================== */

/* 8.4.2 derivation of the luma intra prediction mode via the three most
 * probable modes. */
static int rh265_luma_intra_mode(rh265_dec *d, int x0, int y0, int pu_size,
      int prev_flag, int mpm_or_rem)
{
   const rh265_sps *sps = d->sps;
   int x4 = x0 >> 2, y4 = y0 >> 2;
   int cand_left = 1, cand_up = 1;
   int candidate[3];
   int mode;
   int size4, i, j;
   int cur = rh265_zaddr(d, x0, y0);

   if (rh265_avail(d, x0 - 1, y0, cur))
      cand_left = d->ipm[y4 * d->w4 + (x4 - 1)];
   if (y0 > 0 && ((y0 - 1) >> sps->log2_ctb) == (y0 >> sps->log2_ctb) &&
       rh265_avail(d, x0, y0 - 1, cur))
      cand_up = d->ipm[(y4 - 1) * d->w4 + x4];

   if (cand_left == cand_up)
   {
      if (cand_left < 2)
      {
         candidate[0] = 0;
         candidate[1] = 1;
         candidate[2] = 26;
      }
      else
      {
         candidate[0] = cand_left;
         candidate[1] = 2 + ((cand_left - 2 - 1 + 32) & 31);
         candidate[2] = 2 + ((cand_left - 2 + 1) & 31);
      }
   }
   else
   {
      candidate[0] = cand_left;
      candidate[1] = cand_up;
      if (candidate[0] != 0 && candidate[1] != 0)
         candidate[2] = 0;
      else if (candidate[0] != 1 && candidate[1] != 1)
         candidate[2] = 1;
      else
         candidate[2] = 26;
   }

   if (prev_flag)
      mode = candidate[mpm_or_rem];
   else
   {
      int t;
      if (candidate[0] > candidate[1])
      { t = candidate[0]; candidate[0] = candidate[1]; candidate[1] = t; }
      if (candidate[0] > candidate[2])
      { t = candidate[0]; candidate[0] = candidate[2]; candidate[2] = t; }
      if (candidate[1] > candidate[2])
      { t = candidate[1]; candidate[1] = candidate[2]; candidate[2] = t; }
      mode = mpm_or_rem;
      for (i = 0; i < 3; i++)
         if (mode >= candidate[i])
            mode++;
   }

   size4 = pu_size >> 2;
   if (!size4) size4 = 1;
   for (i = 0; i < size4; i++)
      for (j = 0; j < size4; j++)
         d->ipm[(y4 + i) * d->w4 + x4 + j] = (uint8_t)mode;
   return mode;
}

/* 7.3.8.6 prediction_unit: parse, derive the motion field, store it,
 * and run motion compensation. */
static int rh265_pred_unit(rh265_dec *d, int x0, int y0, int w, int h,
      int part_idx, int is_skip)
{
   rh265_cabac *cb = &d->cb;
   rh265_mvfield mv;
   int merge = 1;
   int i, j, l;

   memset(&mv, 0, sizeof(mv));
   if (!is_skip)
      merge = rh265_cabac_decode(cb, RH265_CTX_MERGE_FLAG);
   if (merge)
   {
      int merge_idx = 0;
      if (d->max_merge > 1)
      {
         merge_idx = rh265_cabac_decode(cb, RH265_CTX_MERGE_IDX);
         if (merge_idx)
            while (merge_idx < d->max_merge - 1 && rh265_cabac_bypass(cb))
               merge_idx++;
      }
      rh265_merge_mode(d, x0, y0, w, h, part_idx, merge_idx, &mv);
   }
   else
   {
      int idc = RH265_PF_L0;
      int mvd_x[2], mvd_y[2];
      mvd_x[0] = mvd_y[0] = mvd_x[1] = mvd_y[1] = 0;
      if (d->sh.slice_type == RH265_SLICE_B)
      {
         if (w + h != 12)
         {
            if (rh265_cabac_decode(cb,
                  RH265_CTX_INTER_PRED_IDC + d->ct_depth_cur))
               idc = RH265_PF_BI;
            else
               idc = rh265_cabac_decode(cb, RH265_CTX_INTER_PRED_IDC + 4)
                     ? RH265_PF_L1 : RH265_PF_L0;
         }
         else
            idc = rh265_cabac_decode(cb, RH265_CTX_INTER_PRED_IDC + 4)
                  ? RH265_PF_L1 : RH265_PF_L0;
      }
      mv.pred = (uint8_t)idc;
      for (l = 0; l < 2; l++)
      {
         int mvp_flag;
         if (!(idc & (1 << l)))
            continue;
         /* ref_idx_lX */
         if (d->nb_refs[l] > 1)
         {
            int ri = 0;
            int max = d->nb_refs[l] - 1;
            int max_ctx = max < 2 ? max : 2;
            /* both lists share the same two ref_idx contexts; the L1
             * element slots in the init table are unused padding */
            while (ri < max_ctx && rh265_cabac_decode(cb,
                  RH265_CTX_REF_IDX_L0 + ri))
               ri++;
            if (ri == 2)
               while (ri < max && rh265_cabac_bypass(cb))
                  ri++;
            mv.ref_idx[l] = (int8_t)ri;
         }
         /* mvd_coding, suppressed for L1 under mvd_l1_zero on BI */
         if (!(l == 1 && d->sh.mvd_l1_zero && idc == RH265_PF_BI))
         {
            int gx = rh265_cabac_decode(cb, RH265_CTX_ABS_MVD_GREATER0_FLAG);
            int gy = rh265_cabac_decode(cb, RH265_CTX_ABS_MVD_GREATER0_FLAG);
            /* the live greater1 context sits in the second slot of its
             * 2-entry element (first is unused padding, as in the
             * reference init tables) */
            if (gx)
               gx += rh265_cabac_decode(cb,
                     RH265_CTX_ABS_MVD_GREATER1_FLAG + 1);
            if (gy)
               gy += rh265_cabac_decode(cb,
                     RH265_CTX_ABS_MVD_GREATER1_FLAG + 1);
            if (gx == 2)
            {
               int v = 2, k = 1;
               while (k < 30 && rh265_cabac_bypass(cb))
               {
                  v += 1 << k;
                  k++;
               }
               while (k--)
                  v += (int)rh265_cabac_bypass(cb) << k;
               mvd_x[l] = rh265_cabac_bypass(cb) ? -v : v;
            }
            else if (gx == 1)
               mvd_x[l] = rh265_cabac_bypass(cb) ? -1 : 1;
            if (gy == 2)
            {
               int v = 2, k = 1;
               while (k < 30 && rh265_cabac_bypass(cb))
               {
                  v += 1 << k;
                  k++;
               }
               while (k--)
                  v += (int)rh265_cabac_bypass(cb) << k;
               mvd_y[l] = rh265_cabac_bypass(cb) ? -v : v;
            }
            else if (gy == 1)
               mvd_y[l] = rh265_cabac_bypass(cb) ? -1 : 1;
         }
         mvp_flag = rh265_cabac_decode(cb, RH265_CTX_MVP_LX_FLAG);
         rh265_amvp_mode(d, x0, y0, w, h, &mv, mvp_flag, l);
         mv.mv[l].x = (int16_t)(mv.mv[l].x + mvd_x[l]);
         mv.mv[l].y = (int16_t)(mv.mv[l].y + mvd_y[l]);
      }
   }

   /* Reference identity and class come from this slice's lists. */
   mv.long_term = 0;
   for (l = 0; l < 2; l++)
      if (mv.pred & (1 << l))
      {
         if (mv.ref_idx[l] >= d->nb_refs[l])
            return -1;
         mv.poc[l] = d->ref_poc[l][mv.ref_idx[l]];
         mv.long_term |= (uint8_t)(d->ref_long_term[l][mv.ref_idx[l]] << l);
      }

   for (j = 0; j < (h >> 2); j++)
      for (i = 0; i < (w >> 2); i++)
      {
         int y4 = (y0 >> 2) + j, x4 = (x0 >> 2) + i;
         if (y4 < d->h4 && x4 < d->w4)
            d->mvf[y4 * d->w4 + x4] = mv;
      }

   d->fns->mc_pu(d, x0, y0, w, h, &mv);
   return merge;
}

/* prediction-unit geometry per part mode: offsets and sizes in
 * quarters of the CU side (part_geom[mode][pu] = {x, y, w, h}/4) */
static const uint8_t rh265_part_geom[8][4][4] =
{
   { {0,0,4,4}, {0,0,0,0}, {0,0,0,0}, {0,0,0,0} },   /* 2Nx2N */
   { {0,0,4,2}, {0,2,4,2}, {0,0,0,0}, {0,0,0,0} },   /* 2NxN  */
   { {0,0,2,4}, {2,0,2,4}, {0,0,0,0}, {0,0,0,0} },   /* Nx2N  */
   { {0,0,2,2}, {2,0,2,2}, {0,2,2,2}, {2,2,2,2} },   /* NxN   */
   { {0,0,4,1}, {0,1,4,3}, {0,0,0,0}, {0,0,0,0} },   /* 2NxnU */
   { {0,0,4,3}, {0,3,4,1}, {0,0,0,0}, {0,0,0,0} },   /* 2NxnD */
   { {0,0,1,4}, {1,0,3,4}, {0,0,0,0}, {0,0,0,0} },   /* nLx2N */
   { {0,0,3,4}, {3,0,1,4}, {0,0,0,0}, {0,0,0,0} }    /* nRx2N */
};
static const uint8_t rh265_part_count[8] = { 1, 2, 2, 4, 2, 2, 2, 2 };

static int rh265_coding_unit(rh265_dec *d, int x0, int y0, int log2_cb)
{
   const rh265_sps *sps = d->sps;
   static const uint8_t chroma_tab[4] = { 0, 26, 10, 1 };
   int cb_size = 1 << log2_cb;
   int part_nxn = 0;
   int side, pb_size;
   int i, j;
   uint8_t prev_flag[4];
   int mpm_or_rem[4];
   int is_pb = (d->sh.slice_type != RH265_SLICE_I);
   int skip = 0;
   int merge_2nx2n = 0;
   int rqt_root = 1;

   d->intra_split = 0;
   d->intra_pred_mode[0] = d->intra_pred_mode[1] = 1;
   d->intra_pred_mode[2] = d->intra_pred_mode[3] = 1;
   d->cu_pred_intra = 1;
   d->part_mode = RH265_PART_2Nx2N;
   d->cu_x = x0;
   d->cu_y = y0;
   d->cu_log2 = log2_cb;

   /* cu_transquant_bypass_flag (7.3.8.5): the CU's residual is its
    * coded levels, no scaling, no transform, and the loop filters
    * leave its samples as they are */
   d->cu_transquant_bypass = 0;
   if (d->pps->transquant_bypass_enabled)
      d->cu_transquant_bypass = rh265_cabac_decode(&d->cb,
            RH265_CTX_CU_TRANSQUANT_BYPASS_FLAG);
   {
      int n8 = cb_size >> 3, y8 = y0 >> 3, x8 = x0 >> 3;
      for (i = 0; i < n8; i++)
         for (j = 0; j < n8; j++)
            if (y8 + i < d->h8 && x8 + j < d->w8)
               d->bypm[(y8 + i) * d->w8 + x8 + j] = (uint8_t)d->cu_transquant_bypass;
   }
   if (is_pb)
   {
      int cur = rh265_zaddr(d, x0, y0);
      int inc = 0;
      if (rh265_avail(d, x0 - 1, y0, cur) &&
          d->skipm[(y0 >> 2) * d->w4 + ((x0 - 1) >> 2)])
         inc++;
      if (rh265_avail(d, x0, y0 - 1, cur) &&
          d->skipm[((y0 - 1) >> 2) * d->w4 + (x0 >> 2)])
         inc++;
      skip = rh265_cabac_decode(&d->cb, RH265_CTX_SKIP_FLAG + inc);
      for (i = 0; i < (cb_size >> 2); i++)
         for (j = 0; j < (cb_size >> 2); j++)
         {
            int y4 = (y0 >> 2) + i, x4 = (x0 >> 2) + j;
            if (y4 < d->h4 && x4 < d->w4)
               d->skipm[y4 * d->w4 + x4] = (uint8_t)skip;
         }
   }

   if (skip)
   {
      d->cu_pred_intra = 0;
      if (rh265_pred_unit(d, x0, y0, cb_size, cb_size, 0, 1) < 0)
         return -1;
      rh265_fill_nzc(d, x0, y0, log2_cb, 0);
      rh265_bs_edges(d, x0, y0, log2_cb);
      goto qp_tail;
   }

   if (is_pb)
      d->cu_pred_intra = rh265_cabac_decode(&d->cb,
            RH265_CTX_PRED_MODE_FLAG);

   if (!d->cu_pred_intra)
   {
      /* inter part_mode, full binarization incl. AMP */
      int pm = RH265_PART_2Nx2N;
      if (!rh265_cabac_decode(&d->cb, RH265_CTX_PART_MODE))
      {
         if (log2_cb == sps->log2_min_cb)
         {
            if (rh265_cabac_decode(&d->cb, RH265_CTX_PART_MODE + 1))
               pm = RH265_PART_2NxN;
            else if (log2_cb == 3)
               pm = RH265_PART_Nx2N;
            else if (rh265_cabac_decode(&d->cb, RH265_CTX_PART_MODE + 2))
               pm = RH265_PART_Nx2N;
            else
               pm = RH265_PART_NxN;
         }
         else if (!sps->amp_enabled)
            pm = rh265_cabac_decode(&d->cb, RH265_CTX_PART_MODE + 1)
                  ? RH265_PART_2NxN : RH265_PART_Nx2N;
         else if (rh265_cabac_decode(&d->cb, RH265_CTX_PART_MODE + 1))
         {
            if (rh265_cabac_decode(&d->cb, RH265_CTX_PART_MODE + 3))
               pm = RH265_PART_2NxN;
            else
               pm = rh265_cabac_bypass(&d->cb)
                     ? RH265_PART_2NxnD : RH265_PART_2NxnU;
         }
         else
         {
            if (rh265_cabac_decode(&d->cb, RH265_CTX_PART_MODE + 3))
               pm = RH265_PART_Nx2N;
            else
               pm = rh265_cabac_bypass(&d->cb)
                     ? RH265_PART_nRx2N : RH265_PART_nLx2N;
         }
      }
      d->part_mode = pm;
      for (i = 0; i < rh265_part_count[pm]; i++)
      {
         const uint8_t *g = rh265_part_geom[pm][i];
         int px = x0 + ((cb_size * g[0]) >> 2);
         int py = y0 + ((cb_size * g[1]) >> 2);
         int pw = (cb_size * g[2]) >> 2;
         int ph = (cb_size * g[3]) >> 2;
         {
            int mrg = rh265_pred_unit(d, px, py, pw, ph, i, 0);
            if (mrg < 0)
               return -1;
            if (i == 0 && pm == RH265_PART_2Nx2N)
               merge_2nx2n = mrg;
         }
      }
      goto inter_residual;
   }

   if (log2_cb == sps->log2_min_cb)
   {
      /* part_mode: one context-coded bin for intra */
      part_nxn = !rh265_cabac_decode(&d->cb, RH265_CTX_PART_MODE);
      d->intra_split = part_nxn;
      d->part_mode = part_nxn ? RH265_PART_NxN : RH265_PART_2Nx2N;
   }

   if (sps->pcm_enabled && !part_nxn &&
       log2_cb >= sps->pcm_min_log2 && log2_cb <= sps->pcm_max_log2 &&
       rh265_cabac_terminate(&d->cb))
   {
      rh265_cabac *cb = &d->cb;
      int samples = cb_size * cb_size;
      int bytes = (samples * sps->pcm_depth[0] +
                   (sps->chroma_format_idc ? ((samples * 2) >> ((sps->chroma_format_idc != 3) + (sps->chroma_format_idc == 1))) : 0) * sps->pcm_depth[1]) / 8;
      int plane, have = 0;
      uint32_t acc = 0;
      size_t at = rh265_cabac_next_byte(cb);
      /* The arithmetic decoder has consumed the final byte of the
       * terminated substream. PCM samples start at the next byte. */
      if (cb->size - at < (size_t)bytes + 2)
         return -1;
      for (plane = 0; plane < (sps->chroma_format_idc ? 3 : 1); plane++)
      {
         int shift = plane && sps->chroma_format_idc != 3;
         int size = cb_size >> shift;
         int vshift = shift && sps->chroma_format_idc != 2;
         int bits = sps->pcm_depth[plane != 0];
         for (i = 0; i < (cb_size >> vshift); i++)
         {
            int pos = ((y0 >> vshift) + i) * d->strd[plane] + (x0 >> shift);
            for (j = 0; j < size; j++)
            {
               int sample;
               for (; have < bits; have += 8)
                  acc = (acc << 8) | cb->data[at++];
               have  -= bits;
               sample = (int)((acc >> have) & ((1u << bits) - 1))
                     << (d->bd - bits);
               if (d->bd == 8)
                  d->pl[plane][pos + j] = (uint8_t)sample;
               else
                  ((uint16_t *)d->pl[plane])[pos + j] = (uint16_t)sample;
            }
         }
      }
      rh265_cabac_init_engine(cb, cb->data, at, cb->size);
      if (sps->pcm_filter_disabled)
         for (i = 0; i < cb_size / 8; i++)
            memset(d->bypm + ((y0 >> 3) + i) * d->w8 + (x0 >> 3), 1, cb_size / 8);
      rh265_fill_nzc(d, x0, y0, log2_cb, 0);
      rh265_bs_edges(d, x0, y0, log2_cb);
      goto qp_tail;
   }

   side = part_nxn ? 2 : 1;
   pb_size = cb_size >> part_nxn;

   for (i = 0; i < side; i++)
      for (j = 0; j < side; j++)
         prev_flag[2 * i + j] = (uint8_t)rh265_cabac_decode(&d->cb,
               RH265_CTX_PREV_INTRA_LUMA_PRED_FLAG);
   for (i = 0; i < side; i++)
      for (j = 0; j < side; j++)
      {
         if (prev_flag[2 * i + j])
         {
            /* mpm_idx: TR cMax=2, bypass */
            int v = rh265_cabac_bypass(&d->cb);
            if (v)
               v += rh265_cabac_bypass(&d->cb);
            mpm_or_rem[2 * i + j] = v;
         }
         else
            mpm_or_rem[2 * i + j] = (int)rh265_cabac_bypass_bits(&d->cb, 5);
      }
   for (i = 0; i < side; i++)
      for (j = 0; j < side; j++)
         d->intra_pred_mode[2 * i + j] = rh265_luma_intra_mode(d,
               x0 + pb_size * j, y0 + pb_size * i, pb_size,
               prev_flag[2 * i + j], mpm_or_rem[2 * i + j]);

   if (sps->chroma_format_idc)
   {
      int modes = sps->chroma_format_idc == 3 ? side * side : 1;
      for (i = 0; i < modes; i++)
      {
         int mode = d->intra_pred_mode[i];
         d->chroma_mode_derived[i] = !rh265_cabac_decode(&d->cb, RH265_CTX_INTRA_CHROMA_PRED_MODE);
         if (!d->chroma_mode_derived[i])
         {
            int candidate = chroma_tab[rh265_cabac_bypass_bits(&d->cb, 2)];
            mode = candidate == mode ? 34 : candidate;
         }
         d->intra_pred_mode_c[i] = mode;
      }
   }
   if (sps->chroma_format_idc == 2)
   {
      static const uint8_t mode422[35] = {
         0,1,2,2,2,2,3,5,7,8,10,12,13,15,17,18,19,20,
         21,22,23,23,24,24,25,25,26,27,27,28,28,29,29,30,31
      };
      d->intra_pred_mode_c[0] = mode422[d->intra_pred_mode_c[0]];
   }
   d->pu_log2 = log2_cb;
   d->pu_x0 = x0;
   d->pu_y0 = y0;

inter_residual:
   if (!d->cu_pred_intra)
   {
      /* rqt_root_cbf, inferred 1 except after a non-merge parse or a
       * partitioned CU (7.3.8.5) */
      if (!(d->part_mode == RH265_PART_2Nx2N && merge_2nx2n))
         rqt_root = rh265_cabac_decode(&d->cb,
               RH265_CTX_NO_RESIDUAL_DATA_FLAG);
      if (!rqt_root)
      {
         rh265_fill_nzc(d, x0, y0, log2_cb, 0);
         rh265_bs_edges(d, x0, y0, log2_cb);
         goto qp_tail;
      }
   }

   if (rh265_transform_tree(d, x0, y0, x0, y0, x0, y0,
         log2_cb, log2_cb, 0, 0, 0, 0) < 0)
      return -1;

qp_tail:
   /* 8.6.1: QP bookkeeping for CUs with no coded delta, the per-8x8 QP
    * map (used by chroma derivation of later CUs and by deblocking), and
    * the previous-QG predictor update */
   if (d->pps->cu_qp_delta_enabled && !d->is_cu_qp_delta_coded)
      rh265_set_qpy(d, x0, y0);
   {
      int x8 = x0 >> 3, y8 = y0 >> 3;
      int n8 = cb_size >> 3;
      for (i = 0; i < n8; i++)
         for (j = 0; j < n8; j++)
            if (y8 + i < d->h8 && x8 + j < d->w8)
               d->qpy[(y8 + i) * d->w8 + x8 + j] = (int8_t)d->qp_y;
   }
   {
      int qg_mask = (1 << (sps->log2_ctb
            - d->pps->diff_cu_qp_delta_depth)) - 1;
      if (((x0 + cb_size) & qg_mask) == 0 && ((y0 + cb_size) & qg_mask) == 0)
         d->qp_y_pred = d->qp_y;
   }
   return 0;
}

static int rh265_coding_quadtree(rh265_dec *d, int x0, int y0,
      int log2_cb, int depth)
{
   const rh265_sps *sps = d->sps;
   const rh265_pps *pps = d->pps;
   int cb_size = 1 << log2_cb;
   int split;
   int i, j;

   if (x0 + cb_size <= sps->width && y0 + cb_size <= sps->height &&
       log2_cb > sps->log2_min_cb)
   {
      int cur = rh265_zaddr(d, x0, y0);
      int inc = 0;
      if (rh265_avail(d, x0 - 1, y0, cur) &&
          d->ctd[(y0 >> 2) * d->w4 + ((x0 - 1) >> 2)] > depth)
         inc++;
      if (rh265_avail(d, x0, y0 - 1, cur) &&
          d->ctd[((y0 - 1) >> 2) * d->w4 + (x0 >> 2)] > depth)
         inc++;
      split = rh265_cabac_decode(&d->cb,
            RH265_CTX_SPLIT_CODING_UNIT_FLAG + inc);
   }
   else
      split = (log2_cb > sps->log2_min_cb);

   if (pps->cu_qp_delta_enabled &&
       log2_cb >= sps->log2_ctb - pps->diff_cu_qp_delta_depth)
   {
      d->is_cu_qp_delta_coded = 0;
      d->cu_qp_delta = 0;
   }

   if (split)
   {
      int half = cb_size >> 1;
      int x1 = x0 + half, y1 = y0 + half;
      if (rh265_coding_quadtree(d, x0, y0, log2_cb - 1, depth + 1) < 0)
         return -1;
      if (x1 < sps->width)
         if (rh265_coding_quadtree(d, x1, y0, log2_cb - 1, depth + 1) < 0)
            return -1;
      if (y1 < sps->height)
         if (rh265_coding_quadtree(d, x0, y1, log2_cb - 1, depth + 1) < 0)
            return -1;
      if (x1 < sps->width && y1 < sps->height)
         if (rh265_coding_quadtree(d, x1, y1, log2_cb - 1, depth + 1) < 0)
            return -1;
      {
         int qg_mask = (1 << (sps->log2_ctb
               - pps->diff_cu_qp_delta_depth)) - 1;
         if (((x0 + cb_size) & qg_mask) == 0 &&
             ((y0 + cb_size) & qg_mask) == 0)
            d->qp_y_pred = d->qp_y;
      }
   }
   else
   {
      /* record the coding-tree depth for split_cu_flag contexts */
      for (i = 0; i < (cb_size >> 2); i++)
         for (j = 0; j < (cb_size >> 2); j++)
         {
            int y4 = (y0 >> 2) + i, x4 = (x0 >> 2) + j;
            if (y4 < d->h4 && x4 < d->w4)
               d->ctd[y4 * d->w4 + x4] = (uint8_t)depth;
         }
      d->ct_depth_cur = depth;
      if (rh265_coding_unit(d, x0, y0, log2_cb) < 0)
         return -1;
   }
   return 0;
}

/* ==================== rh265_deblock.h ==================== */

static const uint8_t rh265_betatable[52]={
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 6, 7, 8,
    9,10,11,12,13,14,15,16,17,18,20,22,24,26,28,30,32,34,36,
   38,40,42,44,46,48,50,52,54,56,58,60,62,64};
static const uint8_t rh265_tctable[54]={
   0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,1,
   1,1,1,1,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,
   5,5,6,6,7,8,9,10,11,13,14,16,18,20,22,24};

/* filter one 4-line luma edge segment (8.7.2.5.7); pix points at q0 of
 * the first line, xs steps across the edge, ys along it */
/* ==================== rh265_sao.h ==================== */

static const int8_t rh265_sao_eo_dx[4]={-1, 0,-1, 1};
static const int8_t rh265_sao_eo_dy[4]={ 0,-1,-1,-1};

/* Apply SAO for one component of one CTB, reading the deblocked picture
 * from src (a copy) and writing into the frame plane (8.7.3). */
/* ==================== bit-depth instantiations ==================== */

#define RH265_BD  8
#define RH265_PEL uint8_t
#define RH265_FN(name) rh265_ ## name ## _8
#include "rh265_bd.inc"
#undef RH265_BD
#undef RH265_PEL
#undef RH265_FN

#define RH265_BD  9
#define RH265_PEL uint16_t
#define RH265_FN(name) rh265_ ## name ## _9
#include "rh265_bd.inc"
#undef RH265_BD
#undef RH265_PEL
#undef RH265_FN

#define RH265_BD  10
#define RH265_PEL uint16_t
#define RH265_FN(name) rh265_ ## name ## _10
#include "rh265_bd.inc"
#undef RH265_BD
#undef RH265_PEL
#undef RH265_FN

#define RH265_BD  11
#define RH265_PEL uint16_t
#define RH265_FN(name) rh265_ ## name ## _11
#include "rh265_bd.inc"
#undef RH265_BD
#undef RH265_PEL
#undef RH265_FN

#define RH265_BD  12
#define RH265_PEL uint16_t
#define RH265_FN(name) rh265_ ## name ## _12
#include "rh265_bd.inc"
#undef RH265_BD
#undef RH265_PEL
#undef RH265_FN

#define RH265_BD  13
#define RH265_PEL uint16_t
#define RH265_FN(name) rh265_ ## name ## _13
#include "rh265_bd.inc"
#undef RH265_BD
#undef RH265_PEL
#undef RH265_FN

#define RH265_BD  14
#define RH265_PEL uint16_t
#define RH265_FN(name) rh265_ ## name ## _14
#include "rh265_bd.inc"
#undef RH265_BD
#undef RH265_PEL
#undef RH265_FN

#define RH265_BD  15
#define RH265_PEL uint16_t
#define RH265_FN(name) rh265_ ## name ## _15
#include "rh265_bd.inc"
#undef RH265_BD
#undef RH265_PEL
#undef RH265_FN

#define RH265_BD  16
#define RH265_PEL uint16_t
#define RH265_FN(name) rh265_ ## name ## _16
#include "rh265_bd.inc"
#undef RH265_BD
#undef RH265_PEL
#undef RH265_FN

static const rh265_bd_fns *rh265_get_fns(int bd)
{
   static const rh265_bd_fns *const kernels[] = {
      &rh265_kernels_8,  &rh265_kernels_9,  &rh265_kernels_10,
      &rh265_kernels_11, &rh265_kernels_12, &rh265_kernels_13,
      &rh265_kernels_14, &rh265_kernels_15, &rh265_kernels_16
   };
   return kernels[bd - 8];
}

/* sao syntax for one CTB (7.3.8.3) */
static void rh265_sao_param(rh265_dec *d, int rx, int ry)
{
   rh265_cabac *cb = &d->cb;
   rh265_sao_params *sao = &d->sao[ry * d->sps->ctb_w + rx];
   int merge_left = 0, merge_up = 0;
   int c_idx, i;

   memset(sao, 0, sizeof(*sao));
   if (!d->sh.sao_luma && !d->sh.sao_chroma)
      return;

   /* SAO merge cannot cross either a slice or a tile boundary. */
   if (rx > 0 && rh265_avail(d, (rx << d->sps->log2_ctb) - 1,
         ry << d->sps->log2_ctb, d->cur_zaddr))
      merge_left = rh265_cabac_decode(cb, RH265_CTX_SAO_MERGE_FLAG);
   if (ry > 0 && !merge_left && rh265_avail(d, rx << d->sps->log2_ctb,
         (ry << d->sps->log2_ctb) - 1, d->cur_zaddr))
      merge_up = rh265_cabac_decode(cb, RH265_CTX_SAO_MERGE_FLAG);
   if (merge_left)
   {
      memcpy(sao, &d->sao[ry * d->sps->ctb_w + rx - 1], sizeof(*sao));
      return;
   }
   if (merge_up)
   {
      memcpy(sao, &d->sao[(ry - 1) * d->sps->ctb_w + rx], sizeof(*sao));
      return;
   }

   for (c_idx = 0; c_idx < 3; c_idx++)
   {
      int enabled = c_idx ? d->sh.sao_chroma : d->sh.sao_luma;
      int abs_off[4];
      if (!enabled)
         continue;
      if (c_idx == 2)
      {
         sao->type_idx[2] = sao->type_idx[1];
         sao->eo_class[2] = sao->eo_class[1];
      }
      else
      {
         if (!rh265_cabac_decode(cb, RH265_CTX_SAO_TYPE_IDX))
            sao->type_idx[c_idx] = 0;
         else
            sao->type_idx[c_idx] = rh265_cabac_bypass(cb) ? 2 : 1;
      }
      if (!sao->type_idx[c_idx])
         continue;
      {
         /* sao_offset_abs is truncated-Rice with
          * cMax = (1 << (Min(bitDepth, 10) - 5)) - 1: 7 at 8-bit but
          * 31 at 10-bit, so the bound is bitstream syntax, not just a
          * value range */
         int cmax = d->bd >= 10 ? 31 : (1 << (d->bd - 5)) - 1;
         for (i = 0; i < 4; i++)
         {
            int v = 0;
            while (v < cmax && rh265_cabac_bypass(cb))
               v++;
            abs_off[i] = v;
         }
      }
      if (sao->type_idx[c_idx] == 1)
      {
         for (i = 0; i < 4; i++)
         {
            int sign = 0;
            if (abs_off[i])
               sign = rh265_cabac_bypass(cb);
            sao->off[c_idx][i] = (int8_t)(sign ? -abs_off[i] : abs_off[i]);
         }
         sao->band_pos[c_idx] = (uint8_t)rh265_cabac_bypass_bits(cb, 5);
      }
      else
      {
         if (c_idx != 2)
            sao->eo_class[c_idx] = (uint8_t)rh265_cabac_bypass_bits(cb, 2);
         for (i = 0; i < 4; i++)
            sao->off[c_idx][i] = (int8_t)((i > 1) ? -abs_off[i] : abs_off[i]);
      }
   }
}

/* ==================== rh265_video.h ==================== */

typedef struct rh265_hw
{
   int64_t timestamp[32], shown_timestamp;
   rh265_hw_session_t session;
   rh265_hw_backend_t backend;
   rh265_video_params_t params;
   rh265_access_unit_t au;
   rh265_nal_t slices[64];
   video_hw_frame_t shown;
   const uint8_t *packet;
   size_t size;
   int pending;
} rh265_hw_t;

typedef struct rh265_raw_parameters
{
   rh265_nal_t vps[16], sps[RH265_MAX_SPS], pps[RH265_MAX_PPS];
} rh265_raw_parameters_t;

struct rh265_video
{
   int64_t packet_timestamp;
   rh265_hw_t *hw;
   rh265_raw_parameters_t *raw_parameters;
   /* Reusable NAL scratch holds the optional escape-position list first,
    * followed by the unescaped RBSP. A queued job takes the block. */
   uint8_t  *nal_scratch;
   size_t    nal_scratch_cap;
   /* pictures decode concurrently on the pool (frame threading); the
    * wavefront stays off then, the pool being the pictures' */
   int       threaded;
   int       nal_seen;          /* an SPS, PPS or slice was handled */
   /* finished slice jobs between uses, each with its unescape buffer */
   rh265_slot_t job_pool[RH265_NAL_POOL];
   rh265_sps sps[RH265_MAX_SPS];
   rh265_vps_info_t vps[16];
   uint8_t vps_valid[16];
   rh265_pps pps[RH265_MAX_PPS];
   /* parameter-set snapshots for pictures in flight, and the count of
    * content changes per SPS/PPS id that keys them */
   rh265_pic_params *params_all;
   unsigned sps_ver[RH265_MAX_SPS];
   unsigned pps_ver[RH265_MAX_PPS];
   /* One decode state per picture that can be in flight; a new picture
    * takes the next one round. With one context that is the same one
    * every time, which is the decoder as it was. */
   rh265_dec  ctx[RH265_MAX_CTX];
   rh265_dec *cur;
   int        nctx;
   int alloc_w, alloc_h;      /* dimensions the frame buffers were sized for */
   int alloc_bd, alloc_chroma;
   int poc;
   int prev_poc_tid0;         /* prevTid0Pic POC for 8.3.1 */
   int length_size;           /* NAL length prefix size from hvcC, else 0 */
   int saw_annexb;

   rh265_pic dpb[RH265_MAX_DPB];
   int cur_slot;              /* DPB slot of the picture being decoded */
   int out_fifo[RH265_MAX_DPB];
   int out_count;
   int out_pic;               /* slot whose planes the API exposes, -1 */
   int first_pic_decoded;     /* a NoRaslOutputFlag anchor was seen */
   int rasl_skip;             /* drop RASL pictures after that anchor */
   /* When set, a sub-layer non-reference picture in the highest
    * sub-layer is consumed without being decoded: nothing can
    * reference it, so what follows decodes unchanged and only its
    * own output is missing. For a caller behind its clock. */
   retro_atomic_int_t skip_nonref;  /* set from the caller's thread, read by the decode's */
   int skip_pic;              /* the picture being passed over, all slices */
   int dropped;               /* the last decode call passed a picture over */

   /* RefPicSetStCurrBefore/After of the current picture (DPB slots) */
   int st_bef[RH265_MAX_REFS], st_aft[RH265_MAX_REFS];
   int nb_st_bef, nb_st_aft;
   int lt_curr[RH265_MAX_REFS], nb_lt_curr;

   /* Parameter-set and slice-header parse scratch.  rh265_sps alone is
    * ~11 KiB (the SPS-stored RPS list), far over the 8 KiB thread
    * stacks of some console targets, so these cannot be locals. */
   rh265_sps  sps_tmp;
   rh265_pps  pps_tmp;
   rh265_shdr sh_tmp;
   /* Owner-thread header history, separate from worker-owned picture state. */
   rh265_shdr sh_previous;
   int sh_previous_valid, sh_previous_type, sh_previous_tid;
   unsigned sh_previous_pps_ver, sh_previous_sps_ver;

   /* WPP row threading (rh265_video_set_thread_pool): the pool and
    * thread count, a shadow decoder per extra thread - a shallow copy
    * of d taken per picture, so the planes, metadata and reference
    * lists are shared and the CABAC engine, scratch and per-CU state
    * are private - and per-row arrays: each row's substream start in
    * the unescaped slice data, the CABAC contexts saved after its
    * second CTB for the row below, and how many CTBs of it are done. */
   void      *pool;
   unsigned   threads;
};

/* A synchronous slice with no emulation prevention bytes already is
 * an RBSP. Its packet remains live until decoding returns. */
static const uint8_t *rh265_first_escape(const uint8_t *p, size_t len)
{
   const uint8_t *end = p + len;
   const uint8_t *q = p + (len < 2 ? len : 2);
   while ((q = (const uint8_t*)memchr(q, 3, (size_t)(end - q))) != NULL)
   {
      if (!q[-1] && !q[-2])
         return q;
      q++;
   }
   return NULL;
}

/* Slices with entry points need escape positions to translate substream
 * offsets. For other slices the whole block holds RBSP bytes. */
static uint8_t *rh265_unescape_scratch(struct rh265_video *v,
      const uint8_t *nal, size_t len, const uint8_t *escape, size_t *out_size,
      uint32_t **esc_pos, int *esc_count, int want_esc)
{
   /* escape list first, RBSP behind it on a 64-byte boundary */
   size_t   tail = len - (size_t)(escape - nal);
   size_t   o_rbsp = want_esc ? (((tail / 3 + 1) * sizeof(uint32_t) + 63) & ~(size_t)63) : 0;
   size_t   need   = o_rbsp + len;
   uint8_t *rbsp;
   uint32_t *ep = NULL;
   int      ec  = 0;
   const uint8_t *src = nal, *end = nal + len;
   uint8_t *dst;
   if (need > v->nal_scratch_cap)
   {
      uint8_t *grown = (uint8_t*)realloc(v->nal_scratch, need);
      if (!grown)
         return NULL;
      v->nal_scratch     = grown;
      v->nal_scratch_cap = need;
   }
   rbsp = v->nal_scratch + o_rbsp;
   if (want_esc)
      ep = (uint32_t*)v->nal_scratch;
   dst = rbsp;
   do
   {
      size_t run = (size_t)(escape - src);
      memcpy(dst, src, run);
      dst += run;
      if (ep)
         ep[ec++] = (uint32_t)(escape - nal);
      src = escape + 1;
      escape = rh265_first_escape(src, (size_t)(end - src));
   } while (escape);
   memcpy(dst, src, (size_t)(end - src));
   *out_size = (size_t)(dst - rbsp) + (size_t)(end - src);
   *esc_pos   = ep;
   *esc_count = ec;
   return rbsp;
}

/* A context's per-picture maps go. */
static void rh265_dec_free_meta(rh265_dec *d)
{
   int i;
   for (i = 0; i < 3; i++)
      d->pl[i] = NULL;
   d->mvf = NULL;
   d->cur = NULL;
   d->col_ref = NULL;
   free(d->meta);
   d->meta  = NULL;
   d->ipm   = d->ctd = d->vedge = d->hedge = d->nzc = d->skipm = NULL;
   d->qpy   = NULL;
   d->bypm  = NULL;
   d->sao   = NULL;
   d->ctb_slice     = NULL;
   d->ctb_lf_across = NULL;
   d->ctb_deblock   = NULL;
}

/* A picture arena may outlive its decoder while a consumer uploads its
 * planes. The decode owner alone acquires references; any thread releases.
 * Keep the plane offsets unchanged by reserving one cache line for the count. */
#define RH265_PICTURE_HEADER 64

static retro_atomic_int_t *rh265_picture_refs(const void *arena)
{
   return (retro_atomic_int_t*)((uint8_t*)arena - RH265_PICTURE_HEADER);
}

void rh265_video_release_planes(void *owner)
{
   if (owner && retro_atomic_fetch_sub_int(rh265_picture_refs(owner), 1) == 1)
      free((void*)rh265_picture_refs(owner));
}

static void rh265_free_frame(rh265_video *v)
{
   int i, p;
   for (p = 0; p < RH265_MAX_DPB; p++)
   {
      rh265_video_release_planes(v->dpb[p].arena);
      v->dpb[p].arena = NULL;
      for (i = 0; i < 3; i++)
         v->dpb[p].pl[i] = NULL;
      v->dpb[p].mvf = NULL;
      v->dpb[p].in_use = 0;
   }
   v->out_pic = -1;
   v->out_count = 0;
   for (i = 0; i < RH265_MAX_CTX; i++)
      rh265_dec_free_meta(&v->ctx[i]);
}

/* Region spacing inside the meta and picture arenas, in bytes: every
 * map and plane starts on a 64-byte boundary. */
#define RH265_ARENA_ALIGN 64
#define RH265_ARENA_NEXT(cur, bytes) \
   ((((cur) + (bytes) + RH265_ARENA_ALIGN - 1) / RH265_ARENA_ALIGN) \
    * RH265_ARENA_ALIGN)

static int rh265_alloc_frame(rh265_video *v, const rh265_sps *s)
{
   rh265_dec *d = v->cur;
   size_t n4, o_ctd, o_vedge, o_hedge, o_nzc, o_skipm, o_qpy, o_sao,
          o_slice, o_lfa, o_dbk, o_byp, len;
   d->bd        = s->bit_depth_luma;
   d->pel_bytes = 1 + (d->bd > 8);
   d->fns       = rh265_get_fns(d->bd);
   if (v->alloc_w == s->width && v->alloc_h == s->height
         && v->alloc_bd == d->bd && v->alloc_chroma == s->chroma_format_idc && d->ipm
         && d->meta_ctbs == s->pic_size_ctbs)
      return 0;
   /* The DPB and every context go when the geometry changes; a
    * context arriving at a geometry the decoder already has, or with
    * another CTB size, takes only its own maps. */
   if (v->alloc_w != s->width || v->alloc_h != s->height
         || v->alloc_bd != d->bd || v->alloc_chroma != s->chroma_format_idc)
      rh265_free_frame(v);
   else
      rh265_dec_free_meta(d);
   v->alloc_bd = d->bd;
   v->alloc_chroma = s->chroma_format_idc;
   d->pw[0] = s->width;      d->ph[0] = s->height;
   d->pw[1] = s->width >> (s->chroma_format_idc != 3);
   d->ph[1] = s->height >> (s->chroma_format_idc < 2);
   d->pw[2] = d->pw[1];      d->ph[2] = d->ph[1];
   d->strd[0] = (d->pw[0] + 15) & ~15;
   d->strd[1] = (d->pw[1] + 15) & ~15;
   d->strd[2] = d->strd[1];
   d->w4 = (s->width + 3) >> 2;
   d->h4 = (s->height + 3) >> 2;
   d->w8 = (s->width + 7) >> 3;
   d->h8 = (s->height + 7) >> 3;
   /* Six 4x4-granular maps, the 8x8 QP map and four per-CTB tables out
    * of one block. */
   n4      = (size_t)d->w4 * d->h4;
   o_ctd   = RH265_ARENA_NEXT(0,       n4);
   o_vedge = RH265_ARENA_NEXT(o_ctd,   n4);
   o_hedge = RH265_ARENA_NEXT(o_vedge, n4);
   o_nzc   = RH265_ARENA_NEXT(o_hedge, n4);
   o_skipm = RH265_ARENA_NEXT(o_nzc,   n4);
   o_qpy   = RH265_ARENA_NEXT(o_skipm, n4);
   o_sao   = RH265_ARENA_NEXT(o_qpy,   (size_t)d->w8 * d->h8);
   o_slice = RH265_ARENA_NEXT(o_sao,
         (size_t)s->pic_size_ctbs * sizeof(rh265_sao_params));
   o_lfa   = RH265_ARENA_NEXT(o_slice,
         (size_t)s->pic_size_ctbs * sizeof(uint16_t));
   o_dbk   = RH265_ARENA_NEXT(o_lfa,   (size_t)s->pic_size_ctbs);
   o_byp   = RH265_ARENA_NEXT(o_dbk,   (size_t)s->pic_size_ctbs);
   len     = RH265_ARENA_NEXT(o_byp,   (size_t)d->w8 * d->h8);
   if (!(d->meta = (uint8_t*)malloc(len)))
      goto fail;
   d->ipm   = d->meta;
   d->ctd   = d->meta + o_ctd;
   d->vedge = d->meta + o_vedge;
   d->hedge = d->meta + o_hedge;
   d->nzc   = d->meta + o_nzc;
   d->skipm = d->meta + o_skipm;
   d->qpy   = (int8_t*)(d->meta + o_qpy);
   d->sao   = (rh265_sao_params*)(d->meta + o_sao);
   d->ctb_slice     = (uint16_t*)(d->meta + o_slice);
   d->ctb_lf_across = d->meta + o_lfa;
   d->ctb_deblock   = d->meta + o_dbk;
   d->bypm          = d->meta + o_byp;
   d->meta_ctbs     = s->pic_size_ctbs;
   v->alloc_w = s->width;
   v->alloc_h = s->height;
   v->out_pic = -1;
   return 0;
fail:
   rh265_free_frame(v);
   return -1;
}

/* Allocate (or reuse) planes and the motion field of one DPB slot: one
 * block per slot, the three planes followed by the motion field, each
 * starting on a 64-byte boundary. */
static int rh265_pic_alloc(rh265_video *v, int slot)
{
   rh265_dec *d = v->cur;
   rh265_pic *p = &v->dpb[slot];
   size_t off[3], cur = 0, len;
   uint8_t *block;
   int i;
   const rh265_sps *s = d->sps;
   int crop_x = rh265_crop_unit_x(s);
   int crop_y = rh265_crop_unit_y(s);
   /* The active context may start a new SPS while this picture is still
    * queued for display. Keep the borrowed view with the picture. */
   p->bit_depth = d->bd;
   for (i = 0; i < 3; i++)
   {
      int sx = i && s->chroma_format_idc != 3;
      int sy = i && s->chroma_format_idc < 2;
      int x = (s->crop_left * crop_x) >> sx;
      int y = (s->crop_top * crop_y) >> sy;
      p->visible[i].offset = ((size_t)y * d->strd[i] + x) * d->pel_bytes;
      p->visible[i].stride = d->strd[i];
      p->visible[i].width = (s->width - crop_x * (s->crop_left + s->crop_right) + sx) >> sx;
      p->visible[i].height = (s->height - crop_y * (s->crop_top + s->crop_bottom) + sy) >> sy;
   }
   if (p->arena)
   {
      if (retro_atomic_load_acquire_int(rh265_picture_refs(p->arena)) == 1)
         return 0;
      /* The slot is reusable, but an upload still owns its old pixels.
       * Drop the decoder's reference and replace the storage without waiting. */
      rh265_video_release_planes(p->arena);
      p->arena = NULL;
      p->mvf = NULL;
      for (i = 0; i < 3; i++)
         p->pl[i] = NULL;
   }
   for (i = 0; i < 3; i++)
   {
      /* Both borrowed chroma views of a monochrome picture are neutral. */
      if (i == 2 && !v->alloc_chroma)
      {
         off[i] = off[1];
         continue;
      }
      off[i] = cur;
      cur    = RH265_ARENA_NEXT(cur,
            (size_t)d->strd[i] * d->ph[i] * d->pel_bytes);
   }
   len = RH265_ARENA_NEXT(cur,
         (size_t)d->w4 * d->h4 * sizeof(rh265_mvfield));
   if (len > (size_t)-1 - RH265_PICTURE_HEADER
         || !(block = (uint8_t*)malloc(len + RH265_PICTURE_HEADER)))
      return -1;
   p->arena = block + RH265_PICTURE_HEADER;
   retro_atomic_store_relaxed_int(rh265_picture_refs(p->arena), 1);
   for (i = 0; i < 3; i++)
   {
      size_t n = (size_t)d->strd[i] * d->ph[i];
      p->pl[i] = p->arena + off[i];
      if (i == 2 && !v->alloc_chroma) continue;
      if (!i)
         memset(p->pl[i], 0, n * d->pel_bytes);
      else if (d->bd == 8)
         memset(p->pl[i], 128, n);
      else
      {
         uint16_t *q = (uint16_t*)p->pl[i];
         size_t k;
         for (k = 0; k < n; k++)
            q[k] = (uint16_t)(1 << (d->bd - 1));
      }
   }
   p->mvf = (rh265_mvfield*)(p->arena + cur);
   return 0;
}

/* Free every slot that no longer serves any purpose. */
static void rh265_dpb_prune(rh265_video *v)
{
   int p, i;
   for (p = 0; p < RH265_MAX_DPB; p++)
   {
      rh265_pic *pic = &v->dpb[p];
      if (!pic->in_use || pic->is_ref || pic->needed_out ||
          p == v->out_pic || p == v->cur_slot)
         continue;
      for (i = 0; i < v->out_count; i++)
         if (v->out_fifo[i] == p)
            break;
      if (i < v->out_count)
         continue;
      pic->in_use = 0;
   }
}

/* Emit pictures whose output can no longer be affected: while more than
 * sps_max_num_reorder_pics pictures wait, the smallest POC leaves. */
static void rh265_dpb_bump(rh265_video *v, int reorder)
{
   for (;;)
   {
      int p, waiting = 0, best = -1;
      for (p = 0; p < RH265_MAX_DPB; p++)
         if (v->dpb[p].in_use && v->dpb[p].needed_out)
         {
            waiting++;
            if (best < 0 || v->dpb[p].poc < v->dpb[best].poc)
               best = p;
         }
      if (waiting <= reorder || best < 0 ||
          v->out_count >= RH265_MAX_DPB)
         break;
      v->dpb[best].needed_out = 0;
      v->out_fifo[v->out_count++] = best;
   }
   rh265_dpb_prune(v);
}

void rh265_video_set_contexts(rh265_video *v, int n)
{
   if (!v)
      return;
   if (n < 1) n = 1;
   if (n > RH265_MAX_CTX) n = RH265_MAX_CTX;
   v->nctx = n;
}

#ifdef HAVE_THREADS
static void rh265_ctx_join(rh265_video *v, rh265_dec *d);
#endif

void rh265_video_set_thread_pool(rh265_video *v, void *pool,
      unsigned threads)
{
   if (!v || v->hw)
      return;
#ifdef HAVE_THREADS
   /* the pool and the mode are read by every picture in flight:
    * they all land first */
   if (v->threaded)
   {
      int k;
      for (k = 0; k < v->nctx; k++)
         rh265_ctx_join(v, &v->ctx[k]);
   }
   if (threads > RH265_MAX_CTX - 1)
      threads = RH265_MAX_CTX - 1;
#ifndef RETRO_ATOMIC_HAS_PTR
   /* Pictures in flight on the pool hand their buffers over through
    * the slots: no pool without pointer atomics */
   pool = NULL;
#endif
   if (!pool || threads <= 1)
   {
      v->pool     = NULL;
      v->threads  = 1;
      v->threaded = 0;
      return;
   }
   v->pool    = pool;
   v->threads = threads;
   /* Pictures decode concurrently on the pool: one context per thread
    * that may be decoding and one being built. The wavefront stays
    * off then - the pool is the pictures', and a picture waits on the
    * rows of the ones it predicts from instead. */
   if (!rh265_rows_ec_ok)
   {
      if (!retro_eventcount_init(&rh265_rows_ec))
      {
         retro_eventcount_free(&rh265_rows_ec);
         return;
      }
      rh265_rows_ec_ok = 1;
   }
   rh265_video_set_contexts(v, (int)threads + 1);
   v->threaded = v->nctx > 1;
#else
   (void)pool; (void)threads;
#endif
}


/* The miss counter every reference read consults: on one thread a
 * reference is complete before it is read, so a read that finds its
 * rows short is a wrong counter or a wrong bound - a sample asserts
 * it never happens. */
static retro_atomic_int_t rh265_ref_wait_misses;

int rh265_video_ref_wait_misses(void)
{
   return retro_atomic_load_acquire_int(&rh265_ref_wait_misses);
}

/* rh265_rows_ec: one eventcount for every row publication, every wait
 * on one, and the join of a picture, shared by the decoders in the
 * process - a publication notifies without a lock unless a thread is
 * parked. Made by the first decoder given a pool for its pictures;
 * declared with the pool includes. */

static rh265_slice_job *rh265_job_take(rh265_video *v)
{
   int i;
   for (i = 0; i < RH265_NAL_POOL; i++)
   {
      void *j;
      if (     rh265_slot_peek(&v->job_pool[i])
            && (j = rh265_slot_take(&v->job_pool[i])))
         return (rh265_slice_job*)j;
   }
   return NULL;
}

/* Back to the pool with its buffer, or freed when the pool is full. */
static void rh265_job_park(rh265_video *v, rh265_slice_job *j)
{
   int i;
   for (i = 0; i < RH265_NAL_POOL; i++)
      if (    !rh265_slot_peek(&v->job_pool[i])
            && rh265_slot_fill(&v->job_pool[i], j))
         return;
   free(j->buf);
   free(j);
}

#ifdef HAVE_THREADS
/* A test knob: hold each row's publication for a random number of
 * thread yields, so that a picture reading from this one finds its
 * rows missing far more often than real content arranges, and the
 * wait is what decodes the picture rather than luck. Output must be
 * byte-exact under it, or the wait is wrong. 0 (the default) is off. */
static int rh265_publish_delay;
static retro_atomic_int_t rh265_publish_seed;
#endif

void rh265_video_set_publish_delay(int max_yields)
{
#ifdef HAVE_THREADS
   rh265_publish_delay = max_yields > 0 ? max_yields : 0;
#else
   (void)max_yields;
#endif
}

/* Publish that @rows CTB rows of @pic are final. */
static void rh265_pic_publish_rows(rh265_pic *pic, int rows)
{
#ifdef HAVE_THREADS
   if (rh265_publish_delay > 0 && rows > 0)
   {
      unsigned r = (unsigned)retro_atomic_fetch_add_int(&rh265_publish_seed, 0x9E3779B1);
      unsigned n;
      r = r * 1103515245u + 12345u;
      n = (r >> 16) % (unsigned)rh265_publish_delay;
      while (n--)
         sthread_yield();
   }
#endif
   retro_atomic_store_release_int(&pic->rows_final, rows);
#ifdef HAVE_THREADS
   if (rh265_rows_ec_ok)
      retro_eventcount_notify(&rh265_rows_ec);
#endif
}

/* Before a read of @ref reaches CTB row @row: the rows it reaches
 * must be final. On one thread they are; a picture on another thread
 * will wait here. */
static void rh265_ref_wait_rows(const rh265_dec *d, const rh265_pic *ref,
      int row)
{
   int rows = row + 1;
   if (!ref)
      return;
   if (rows > d->sps->ctb_h)
      rows = d->sps->ctb_h;
   if (retro_atomic_load_acquire_int(&ref->rows_final) < rows)
   {
#ifdef HAVE_THREADS
      if (rh265_rows_ec_ok)
      {
         /* another thread is still on the reference: sleep until it
          * has published the row */
         while (retro_atomic_load_acquire_int(&ref->rows_final) < rows)
         {
            int key = retro_eventcount_prepare_wait(&rh265_rows_ec);
            if (retro_atomic_load_acquire_int(&ref->rows_final) >= rows)
            {
               retro_eventcount_cancel_wait(&rh265_rows_ec);
               break;
            }
            retro_eventcount_commit_wait(&rh265_rows_ec, key);
         }
         return;
      }
#endif
      retro_atomic_fetch_add_int(&rh265_ref_wait_misses, 1);
   }
}

/* CTB row @ry of the picture in @d is reconstructed. Intra prediction
 * reads reconstructed samples before the in-loop filters, and the
 * next row's first line predicts from this row's last, so this row
 * is not filtered yet: the row ABOVE is, now that nothing will
 * predict from it - its vertical edges, then its horizontal edges
 * from its top edge down to, not including, the edge it shares with
 * this row, which is filtered with this row on the next call. SAO,
 * reading a row's neighbours as deblocked, runs two rows behind. Only
 * for a picture decoding in order on one thread as one slice;
 * anything else filters whole at the finish. */
static void rh265_row_done(rh265_video *v, rh265_dec *d, int ry)
{
   const rh265_sps *sps = d->sps;
   int ctb = 1 << sps->log2_ctb;
   int sao = d->sao_wanted && sps->sao_enabled;
   if (ry < 1 || d->rows_deblocked != ry - 1)
      return;                          /* out of order, or a slice edge */
   d->fns->deblock_rows(d, (ry - 1) * ctb, ry * ctb);
   d->rows_deblocked = ry;
   if (sao)
   {
      if (ry >= 2 && d->rows_sao == ry - 2)
      {
         if (d->fns->sao_row(d, ry - 2) < 0)
            return;
         d->rows_sao = ry - 1;
      }
   }
   else
      d->rows_sao = ry - 1;
   /* final: SAO done, and the edge below deblocked - both true of
    * the rows below rows_sao */
   if (d->cur)
      rh265_pic_publish_rows(d->cur, d->rows_sao);
   (void)v;
}

/* The finish: whatever the hook left - the last row's SAO, or the
 * whole picture when the hook could not run. */
static int rh265_filters_finish(rh265_dec *d)
{
   const rh265_sps *sps = d->sps;
   int ctb = 1 << sps->log2_ctb;
   if (d->rows_deblocked < sps->ctb_h)
      d->fns->deblock_rows(d, d->rows_deblocked * ctb, sps->height);
   d->rows_deblocked = sps->ctb_h;
   if (sps->sao_enabled && d->sao_wanted)
   {
      int ry;
      for (ry = d->rows_sao; ry < sps->ctb_h; ry++)
         if (d->fns->sao_row(d, ry) < 0)
            return -1;
   }
   d->rows_sao = sps->ctb_h;
   if (d->cur)
      rh265_pic_publish_rows(d->cur, sps->ctb_h);
   return 0;
}

static int rh265_decode_slice_data(rh265_video *v, rh265_dec *d, const uint8_t *rbsp,
      size_t size, const uint32_t *esc_pos, int esc_count)
{
   const rh265_sps *sps = d->sps;
   int ctb_addr = d->sh.slice_segment_address;
   int ctb_ts;
   int tiles = d->pps->tiles_enabled;
   int end_of_slice = 0;
   int wpp = d->pps->entropy_coding_sync_enabled;
   int substream = 0;
   int have_save = d->sh.dependent_segment ? d->wpp_have_save : 0;
   /* the escaped-domain position of the current unescaped slice-data
    * byte: entry-point offsets count escaped bytes, so each jump adds
    * the coded offset here and translates back by subtracting the
    * escapes before that point */
   size_t esc_base = 0;
   int    esc_idx = 0;

   if (rh265_tile_layout(d->pps, sps, d->tile_col_bd,
         d->tile_row_bd) < 0)
      return -1;
   ctb_ts = rh265_ctb_ts(d, ctb_addr % sps->ctb_w, ctb_addr / sps->ctb_w);

   if (ctb_ts != d->ctb_end) return -1;

   rh265_cabac_init_engine(&d->cb, rbsp, 0, size);
   if (!d->sh.dependent_segment)
   {
      int init_type = 0;
      if (d->sh.slice_type == RH265_SLICE_P)
         init_type = d->sh.cabac_init ? 2 : 1;
      else if (d->sh.slice_type == RH265_SLICE_B)
         init_type = d->sh.cabac_init ? 1 : 2;
      rh265_cabac_init_contexts(&d->cb, d->sh.slice_qp, init_type);
   }

   d->sl = NULL;
   if (sps->scaling_list_enabled)
      d->sl = d->pps->has_scaling ? &d->pps->sl : &sps->sl;

   if (!d->sh.dependent_segment)
   {
      d->qp_y = d->sh.slice_qp;
      d->qp_y_pred = d->sh.slice_qp;
      d->first_qg = 1;
      d->cu_qp_delta = 0;
      d->is_cu_qp_delta_coded = 0;
      d->slice_start_ctb = ctb_addr;
      d->slice_start_zaddr = rh265_zaddr(d,
            (ctb_addr % sps->ctb_w) << sps->log2_ctb,
            (ctb_addr / sps->ctb_w) << sps->log2_ctb);
   }
   if (d->sh.sao_luma || d->sh.sao_chroma)
      d->sao_wanted = 1;
   while (ctb_addr < sps->pic_size_ctbs)
   {
      int rx = ctb_addr % sps->ctb_w;
      int ry = ctb_addr / sps->ctb_w;
      int x0 = rx << sps->log2_ctb;
      int y0 = ry << sps->log2_ctb;
      int col = 0, row = 0, tile_start, subset_end;
      if (tiles)
      {
         while (rx >= d->tile_col_bd[col + 1]) col++;
         while (ry >= d->tile_row_bd[row + 1]) row++;
      }
      d->tile_left = d->tile_col_bd[col];
      d->tile_right = d->tile_col_bd[col + 1];
      d->tile_top = d->tile_row_bd[row];
      d->tile_bottom = d->tile_row_bd[row + 1];
      tile_start = rx == d->tile_left && ry == d->tile_top;
      subset_end = rx == d->tile_right - 1 &&
            (wpp || (tiles && ry == d->tile_bottom - 1));

      if (((tiles && tile_start) || (wpp && rx == d->tile_left)) &&
          ctb_addr != d->sh.slice_segment_address)
      {
         /* CTB-row start (9.3.1): the substream begins at the next
          * entry point, byte-positioned in the unescaped buffer by
          * removing the escapes the coded offset counted */
         size_t un;
         if (substream >= d->sh.num_entry_points)
            return -1;             /* fewer entry points than rows */
         if (d->sh.entry_point[substream] >
             size + (size_t)esc_count - esc_base)
            return -1;
         esc_base += d->sh.entry_point[substream];
         substream++;
         while (esc_idx < esc_count && esc_pos[esc_idx] < esc_base)
            esc_idx++;
         un = esc_base - (size_t)esc_idx;
         if (un > size)
            return -1;
         rh265_cabac_init_engine(&d->cb, rbsp, un, size);
         /* contexts continue from the stored state after the second
          * CTB of the row above when that CTB lies in this slice;
          * otherwise the row initialises like a slice (9.3.2.2) */
         if (wpp && !tile_start && have_save &&
             rh265_ctb_avail(d, rx + 1, ry - 1))
         {
            memcpy(d->cb.state, d->wpp_state, sizeof(d->cb.state));
            memcpy(d->cb.mps,   d->wpp_mps,   sizeof(d->cb.mps));
         }
         else
         {
            int init_type = 0;
            if (d->sh.slice_type == RH265_SLICE_P)
               init_type = d->sh.cabac_init ? 2 : 1;
            else if (d->sh.slice_type == RH265_SLICE_B)
               init_type = d->sh.cabac_init ? 1 : 2;
            rh265_cabac_init_contexts(&d->cb, d->sh.slice_qp, init_type);
         }
         /* qPY_PREV resets to SliceQpY at the first quantisation group
          * of a WPP CTB row (8.6.1) */
         d->qp_y_pred = d->sh.slice_qp;
         d->first_qg  = 1;
      }
      if (d->sh.dependent_segment && ctb_addr == d->sh.slice_segment_address
            && ((tiles && tile_start) || (wpp && rx == d->tile_left)))
      {
         if (wpp && !tile_start && have_save &&
               rh265_ctb_avail(d, rx + 1, ry - 1))
         {
            memcpy(d->cb.state, d->wpp_state, sizeof(d->cb.state));
            memcpy(d->cb.mps, d->wpp_mps, sizeof(d->cb.mps));
         }
         else
         {
            int init_type = d->sh.slice_type == RH265_SLICE_I ? 0
               : d->sh.slice_type == RH265_SLICE_P
               ? (d->sh.cabac_init ? 2 : 1) : (d->sh.cabac_init ? 1 : 2);
            rh265_cabac_init_contexts(&d->cb, d->sh.slice_qp, init_type);
         }
         d->qp_y_pred = d->sh.slice_qp;
         d->first_qg = 1;
      }
      if (tile_start) have_save = 0;

      d->ctb_slice[ctb_addr]     = (uint16_t)d->slice_seq;
      d->ctb_lf_across[ctb_addr] =
            (uint8_t)d->sh.loop_filter_across_slices;
      d->ctb_deblock[ctb_addr]   = d->sh.deblocking_filter_disabled
            ? RH265_NO_DEBLOCK
            : (uint8_t)(((rh265_clip3(-6, 6, d->sh.beta_offset_div2) + 6) << 4)
                  | (rh265_clip3(-6, 6, d->sh.tc_offset_div2) + 6));
      d->cur_zaddr = rh265_zaddr(d, x0, y0);
      if (sps->sao_enabled)
         rh265_sao_param(d, rx, ry);
      if (rh265_coding_quadtree(d, x0, y0, sps->log2_ctb, 0) < 0)
         return -1;
      if (wpp && rx == d->tile_left + 1)
      {
         /* storage process (9.3.2.3): contexts after the second CTB of
          * a row seed the row below */
         memcpy(d->wpp_state, d->cb.state, sizeof(d->cb.state));
         memcpy(d->wpp_mps,   d->cb.mps,   sizeof(d->cb.mps));
         have_save = 1;
      }
      ctb_ts++;
      if (tiles && rx == d->tile_right - 1)
      {
         if (ry + 1 < d->tile_bottom)
            ctb_addr = (ry + 1) * sps->ctb_w + d->tile_left;
         else if (col + 1 < d->pps->tile_cols)
            ctb_addr = d->tile_top * sps->ctb_w + d->tile_right;
         else
            ctb_addr = d->tile_bottom * sps->ctb_w;
      }
      else
         ctb_addr++;
      /* the row is reconstructed: a single-slice picture decoding in
       * order filters it now, a CTB row behind the decode */
      if (!tiles && !wpp && d->slice_seq == 0 && rx == sps->ctb_w - 1)
         rh265_row_done(v, d, ry);
      end_of_slice = rh265_cabac_terminate(&d->cb);
      if (end_of_slice)
         break;
      if (subset_end)
      {
         /* end_of_subset_one_bit closes the row's substream; the next
          * row re-anchors at its entry point above */
         if (!rh265_cabac_terminate(&d->cb))
            return -1;
      }
   }
   /* the slice must end exactly with the last CTB of its coverage; a
    * terminate bin that fires early or fails to fire at the picture end
    * means the syntax decode ran off the rails somewhere */
   if (ctb_ts >= sps->pic_size_ctbs && !end_of_slice)
      return -1;
   if (substream != d->sh.num_entry_points)
      return -1;
   d->wpp_have_save = have_save;
   return ctb_ts;
}


/* Escaped slices transfer their scratch buffer to the worker. For a slice
 * parsed directly from the packet, retain its bytes only when queued. */
static rh265_slice_job *rh265_ctx_queue_slice(rh265_video *v, rh265_dec *d,
      const uint8_t *rbsp, size_t rbsp_size,
      int esc_count, int in_scratch)
{
   rh265_slice_job *j = rh265_job_take(v);
   if (!j && !(j = (rh265_slice_job*)calloc(1, sizeof(*j))))
      return NULL;
   j->next = NULL;
   if (in_scratch)
   {
      uint8_t *spare = j->buf;
      size_t spare_cap = j->cap;
      j->buf = v->nal_scratch;
      j->cap = v->nal_scratch_cap;
      j->rbsp_off = (size_t)(rbsp - j->buf);
      v->nal_scratch = spare;
      v->nal_scratch_cap = spare_cap;
   }
   else
   {
      if (j->cap < rbsp_size)
      {
         uint8_t *grown = (uint8_t*)realloc(j->buf, rbsp_size);
         if (!grown)
         {
            rh265_job_park(v, j);
            return NULL;
         }
         j->buf = grown;
         j->cap = rbsp_size;
      }
      memcpy(j->buf, rbsp, rbsp_size);
      j->rbsp_off = 0;
   }
   j->rbsp_size = rbsp_size;
   j->esc_count = esc_count;
   j->slice_seq = d->slice_seq;
   RH265_SHDR_COPY(&j->sh, &d->sh);
   memcpy(j->ref_list, d->ref_list, sizeof(j->ref_list));
   memcpy(j->ref_poc, d->ref_poc, sizeof(j->ref_poc));
   memcpy(j->ref_long_term, d->ref_long_term, sizeof(j->ref_long_term));
   memcpy(j->nb_refs, d->nb_refs, sizeof(j->nb_refs));
   j->max_merge = d->max_merge;
   j->slice_tmvp = d->slice_tmvp;
   j->col_ref   = d->col_ref;
   if (d->jobs_tail)
      d->jobs_tail->next = j;
   else
      d->jobs = j;
   d->jobs_tail = j;
   return j;
}

static void rh265_ctx_restore_slice(rh265_dec *d, const rh265_slice_job *j)
{
   RH265_SHDR_COPY(&d->sh, &j->sh);
   d->slice_seq = j->slice_seq;
   memcpy(d->ref_list, j->ref_list, sizeof(d->ref_list));
   memcpy(d->ref_poc, j->ref_poc, sizeof(d->ref_poc));
   memcpy(d->ref_long_term, j->ref_long_term, sizeof(d->ref_long_term));
   memcpy(d->nb_refs, j->nb_refs, sizeof(d->nb_refs));
   d->max_merge = j->max_merge;
   d->slice_tmvp = j->slice_tmvp;
   d->col_ref   = j->col_ref;
}

/* A picture done with its references lets them go. */
static void rh265_ctx_unpin(rh265_dec *d)
{
   int i;
   for (i = 0; i < d->npinned; i++)
      retro_atomic_fetch_sub_int(&d->pinned[i]->readers, 1);
   d->npinned = 0;
}

static void rh265_ctx_finish_slices(rh265_dec *d)
{
   if (d->job_rc == 0 && d->cur && d->ctb_end >= d->sps->pic_size_ctbs
         && !d->completed)
   {
      if (rh265_filters_finish(d) < 0)
         d->job_rc = -1;
      d->completed = 1;
   }
   if (d->cur && !d->completed)
      /* refused or short: nobody may wait on it; the caller learns */
      rh265_pic_publish_rows(d->cur, d->sps->ctb_h);
   rh265_ctx_unpin(d);
}

/* Drain the context's slice queue in order, then complete the picture
 * once the slices cover it: the picture's own work, reading nothing
 * of the sequence. Runs on the submitting thread today and on a pool
 * thread when pictures decode concurrently. */
static void rh265_ctx_run_slices(rh265_video *v, rh265_dec *d)
{
   while (d->jobs)
   {
      rh265_slice_job *j = d->jobs;
      d->jobs = j->next;
      if (!d->jobs)
         d->jobs_tail = NULL;
      if (d->job_rc == 0)
      {
         int r;
         rh265_ctx_restore_slice(d, j);
         r = rh265_decode_slice_data(v, d, j->buf + j->rbsp_off, j->rbsp_size,
               j->esc_count ? (const uint32_t*)j->buf : NULL,
               j->esc_count);
         if (r < 0)
            d->job_rc = -1;
         else
            d->ctb_end = r;
      }
      rh265_job_park(v, j);
   }
   rh265_ctx_finish_slices(d);
}

#ifdef HAVE_THREADS
static void rh265_ctx_job(void *arg)
{
   rh265_dec *d = (rh265_dec*)arg;
   rh265_ctx_run_slices(d->owner, d);
   retro_atomic_store_release_int(&d->busy, 0);
   retro_eventcount_notify(&rh265_rows_ec);
}

/* Wait for the context's picture; take queued pictures from the pool
 * meanwhile rather than sit idle. */
static void rh265_ctx_join(rh265_video *v, rh265_dec *d)
{
   if (!rh265_rows_ec_ok)
      return;
   while (retro_atomic_load_acquire_int(&d->busy))
   {
      int key;
      if (v->pool && tpool_help((tpool_t*)v->pool))
         continue;
      key = retro_eventcount_prepare_wait(&rh265_rows_ec);
      if (retro_atomic_load_acquire_int(&d->busy))
         retro_eventcount_commit_wait(&rh265_rows_ec, key);
      else
         retro_eventcount_cancel_wait(&rh265_rows_ec);
   }
}
#endif

/* Hand the context's queued slices to the pool, or run them here. */
static void rh265_ctx_post(rh265_video *v, rh265_dec *d)
{
   if (d->posted || !d->cur)
      return;
   d->posted = 1;
#ifdef HAVE_THREADS
   if (v->threaded && v->pool)
   {
      d->pinned[d->npinned++] = d->cur;
      retro_atomic_fetch_add_int(&d->cur->readers, 1);
      retro_atomic_store_release_int(&d->busy, 1);
      if (tpool_add_work((tpool_t*)v->pool, rh265_ctx_job, d))
         return;
      retro_atomic_store_release_int(&d->busy, 0);
   }
#endif
   rh265_ctx_run_slices(v, d);
}

/* 8.3.1 picture order count.  An IRAP with NoRaslOutputFlag equal to 1
 * (IDR or BLA always, CRA when it starts the decoded sequence) resets the
 * MSB; everything else predicts it from prevTid0Pic. */
static void rh265_compute_poc(rh265_video *v, const rh265_sps *sps,
      int nal_type, int poc_lsb, int tid)
{
   int max_lsb = 1 << sps->log2_max_poc_lsb;
   int prev_lsb, prev_msb, msb;
   if (RH265_IS_IDR(nal_type))
      v->poc = 0;
   else if (nal_type >= RH265_NAL_BLA_W_LP && nal_type <= RH265_NAL_BLA_N_LP)
      v->poc = poc_lsb;
   else if (nal_type == RH265_NAL_CRA && !v->first_pic_decoded)
      v->poc = poc_lsb;
   else
   {
      prev_lsb = v->prev_poc_tid0 & (max_lsb - 1);
      prev_msb = v->prev_poc_tid0 - prev_lsb;
      if (poc_lsb < prev_lsb && prev_lsb - poc_lsb >= max_lsb / 2)
         msb = prev_msb + max_lsb;
      else if (poc_lsb > prev_lsb && poc_lsb - prev_lsb > max_lsb / 2)
         msb = prev_msb - max_lsb;
      else
         msb = prev_msb;
      v->poc = msb + poc_lsb;
   }
   /* prevTid0Pic: TemporalId 0 and neither RASL, RADL nor sub-layer
    * non-reference (the _N types are the even values below 16) */
   if (tid == 0 &&
       !(nal_type >= RH265_NAL_RADL_N && nal_type <= RH265_NAL_RASL_R) &&
       !(nal_type < 16 && !(nal_type & 1)))
      v->prev_poc_tid0 = v->poc;
}

/* 8.3.2: resolve the slice reference picture sets against the DPB.  Pictures the
 * RPS does not mention stop being references; the ones it marks as used
 * by the current picture form StCurrBefore/StCurrAfter.  A used entry
 * that is not in the DPB is a broken reference: fail. */
static int rh265_apply_rps(rh265_video *v)
{
   const rh265_st_rps *rps = &v->cur->sh.rps;
   const rh265_long_term_refs_t *lt = &v->cur->sh.long_term;
   int64_t max_lsb = (int64_t)1 << v->cur->sps->log2_max_poc_lsb;
   uint8_t keep[RH265_MAX_DPB], long_term[RH265_MAX_DPB];
   int i, p;
   if ((unsigned)(rps->num_negative + rps->num_positive) + lt->count
         >= (unsigned)v->cur->sps->max_dec_pic_buffering) return -1;
   memset(keep, 0, sizeof(keep));
   memset(long_term, 0, sizeof(long_term));
   v->nb_st_bef = v->nb_st_aft = v->nb_lt_curr = 0;
   for (i = 0; i < rps->num_negative + rps->num_positive; i++)
   {
      int neg  = i < rps->num_negative;
      int64_t poc = (int64_t)v->poc + (neg ? rps->delta_poc_s0[i]
                                    : rps->delta_poc_s1[i - rps->num_negative]);
      int used = neg ? rps->used_s0[i]
                     : rps->used_s1[i - rps->num_negative];
      int slot = -1;
      if (poc < INT32_MIN || poc > INT32_MAX) return -1;
      for (p = 0; p < RH265_MAX_DPB; p++)
         if (v->dpb[p].in_use && v->dpb[p].is_ref &&
             p != v->cur_slot && v->dpb[p].poc == poc)
         {
            slot = p;
            break;
         }
      if (slot < 0)
      {
         if (used)
            return -1;                  /* missing active reference */
         continue;
      }
      keep[slot] = 1;
      if (used)
      {
         if (neg)
            v->st_bef[v->nb_st_bef++] = slot;
         else
            v->st_aft[v->nb_st_aft++] = slot;
      }
   }
   for (i = 0; i < (int)lt->count; i++)
   {
      int slot = -1;
      int64_t poc = (int64_t)v->poc - v->cur->sh.poc_lsb + lt->poc_lsb[i]
         - (int64_t)lt->msb_cycle[i] * max_lsb;
      if (lt->msb_present[i] && (poc < INT32_MIN || poc > INT32_MAX)) return -1;
      for (p = 0; p < RH265_MAX_DPB; p++)
         if (p != v->cur_slot && v->dpb[p].in_use && v->dpb[p].is_ref &&
               (lt->msb_present[i] ? v->dpb[p].poc == poc
                : ((uint32_t)v->dpb[p].poc & (uint32_t)(max_lsb - 1)) == lt->poc_lsb[i]))
         {
            if (slot >= 0) return -1;
            slot = p;
         }
      if (slot < 0)
      {
         if (lt->used[i]) return -1;
         continue;
      }
      if (keep[slot]) return -1;
      keep[slot] = long_term[slot] = 1;
      if (lt->used[i]) v->lt_curr[v->nb_lt_curr++] = slot;
   }
   for (p = 0; p < RH265_MAX_DPB; p++)
      if (p != v->cur_slot)
      {
         if (!keep[p]) v->dpb[p].is_ref = 0;
         v->dpb[p].long_term = long_term[p];
      }
   rh265_dpb_prune(v);
   return 0;
}

/* 8.3.4: build RefPicList0/1 for the current slice from the picture's
 * short- and long-term current sets. */
static int rh265_build_ref_lists(rh265_video *v)
{
   rh265_dec *d = v->cur;
   int total = v->nb_st_bef + v->nb_st_aft + v->nb_lt_curr;
   int l, i;
   d->nb_refs[0] = d->nb_refs[1] = 0;
   d->col_ref = NULL;
   d->max_merge  = d->sh.max_merge;
   d->slice_tmvp = d->sh.slice_tmvp;
   if (d->sh.slice_type == RH265_SLICE_I)
      return 0;
   if (total == 0)
      return -1;
   for (l = 0; l < (d->sh.slice_type == RH265_SLICE_B ? 2 : 1); l++)
   {
      int tmp[RH265_MAX_REFS * 3];
      int nb_tmp = 0;
      while (nb_tmp < d->sh.nb_refs[l] && nb_tmp < RH265_MAX_REFS * 3 - total)
      {
         const int *first = l ? v->st_aft : v->st_bef;
         const int *second = l ? v->st_bef : v->st_aft;
         int nb_first = l ? v->nb_st_aft : v->nb_st_bef;
         int nb_second = l ? v->nb_st_bef : v->nb_st_aft;
         for (i = 0; i < nb_first; i++)
            tmp[nb_tmp++] = first[i];
         for (i = 0; i < nb_second; i++)
            tmp[nb_tmp++] = second[i];
         for (i = 0; i < v->nb_lt_curr; i++)
            tmp[nb_tmp++] = v->lt_curr[i];
      }
      for (i = 0; i < d->sh.nb_refs[l]; i++)
      {
         int idx = d->sh.rpl_mod[l] ? d->sh.list_entry[l][i] : i;
         if (idx >= nb_tmp)
            return -1;
         d->ref_list[l][i] = &v->dpb[tmp[idx]];
         d->ref_poc[l][i]  = v->dpb[tmp[idx]].poc;
         d->ref_long_term[l][i] = (uint8_t)v->dpb[tmp[idx]].long_term;
      }
      d->nb_refs[l] = d->sh.nb_refs[l];
   }
   if (d->sh.slice_tmvp)
   {
      int cl = d->sh.collocated_from_l0 ? 0 : 1;
      if (d->sh.collocated_ref_idx >= d->nb_refs[cl])
         return -1;
      d->col_ref = d->ref_list[cl][d->sh.collocated_ref_idx];
   }
   {
      /* Retain the union of references used by queued slices. */
      int l, r, k;
      for (l = 0; l < 2; l++)
         for (r = 0; r < d->nb_refs[l]; r++)
         {
            rh265_pic *q = d->ref_list[l][r];
            if (!q) continue;
            for (k = 0; k < d->npinned; k++)
               if (d->pinned[k] == q) break;
            if (k == d->npinned && d->npinned < (int)(sizeof(d->pinned) / sizeof(d->pinned[0])))
            {
               d->pinned[d->npinned++] = q;
               retro_atomic_fetch_add_int(&q->readers, 1);
            }
         }
   }
   return 0;
}

static void rh265_raw_parameter_store(rh265_nal_t *slot,
      const uint8_t *nal, size_t len)
{
   uint8_t *copy = NULL;
   /* a repeat keeps its bytes; a new set of the same size goes over
    * the old in place */
   if (slot->data && slot->size == len)
   {
      if (memcmp(slot->data, nal, len))
         memcpy((uint8_t*)slot->data, nal, len);
      return;
   }
   if (len <= 65536)
      copy = (uint8_t*)malloc(len);
   if (copy) memcpy(copy, nal, len);
   free((void*)slot->data);
   slot->data = copy;
   slot->size = copy ? len : 0;
}

/* The snapshot of SPS sps_id and PPS pps_id as they stand, with one
 * more holder: shared when one exists, else written into a snapshot
 * nobody holds, else a new one. At most one more snapshot than there
 * are contexts is ever made. */
static rh265_pic_params *rh265_params_take(rh265_video *v, int sps_id,
      int pps_id)
{
   rh265_pic_params *p, *idle = NULL;
   for (p = v->params_all; p; p = p->next)
   {
      if (     p->sps_id  == sps_id && p->pps_id  == pps_id
            && p->sps_ver == v->sps_ver[sps_id]
            && p->pps_ver == v->pps_ver[pps_id])
      {
         p->refs++;
         return p;
      }
      if (!p->refs)
         idle = p;
   }
   if (!(p = idle))
   {
      if (!(p = (rh265_pic_params*)malloc(sizeof(*p))))
         return NULL;
      p->next       = v->params_all;
      v->params_all = p;
   }
   memcpy(&p->sps, &v->sps[sps_id], sizeof(p->sps));
   memcpy(&p->pps, &v->pps[pps_id], sizeof(p->pps));
   p->sps_ver = v->sps_ver[sps_id];
   p->pps_ver = v->pps_ver[pps_id];
   p->sps_id  = sps_id;
   p->pps_id  = pps_id;
   p->refs    = 1;
   return p;
}

/* Header inheritance is owned by the submitter, never by a picture worker. */
static int rh265_parse_segment(rh265_video *v, rh265_bits *b,
      int type, int tid, rh265_shdr *sh)
{
   const rh265_shdr *previous = v->sh_previous_valid
      && v->sh_previous_type == type && v->sh_previous_tid == tid
      ? &v->sh_previous : NULL;
   int ret;
   if (previous && (!v->pps[previous->pps_id].valid
         || v->sh_previous_pps_ver != v->pps_ver[previous->pps_id]
         || v->sh_previous_sps_ver != v->sps_ver[v->pps[previous->pps_id].sps_id]))
      previous = NULL;
   ret = rh265_parse_slice_header(b, type, NULL, NULL,
         v->pps, v->sps, sh, previous);
   v->sh_previous_valid = ret == 0;
   if (!ret)
   {
      /* Entry points are segment-local; only inherited syntax is retained. */
      memcpy(&v->sh_previous, sh, RH265_SHDR_HEAD);
      v->sh_previous.num_entry_points = 0;
      v->sh_previous_type = type;
      v->sh_previous_tid = tid;
      v->sh_previous_pps_ver = v->pps_ver[sh->pps_id];
      v->sh_previous_sps_ver = v->sps_ver[v->pps[sh->pps_id].sps_id];
   }
   return ret;
}

/* Handle one NAL unit. Returns 1 when a picture completed, 0 otherwise,
 * negative on error. */
static int rh265_handle_nal(rh265_video *v, const uint8_t *nal, size_t len)
{
   int nal_type, ret = 0;
   const uint8_t *rbsp;
   size_t rbsp_size;
   uint32_t *esc_pos = NULL;
   int esc_count = 0;
   if (len < 3)
      return 0;
   if (nal[0] & 0x80)
      return -1;                        /* forbidden_zero_bit */
   nal_type = (nal[0] >> 1) & 0x3f;
   if ((nal[1] & 7) == 0)
      return -1;                        /* nuh_temporal_id_plus1 == 0 */

   if (nal_type == RH265_NAL_VPS)
   {
      rh265_vps_info_t info;
      unsigned id = nal[2] >> 4;
      v->vps_valid[id] = 0;
      if (!(nal[0] & 1) && nal[1] == 1
            && !rh265_parse_vps(nal + 2, len - 2, &info))
      {
         if (v->raw_parameters)
            rh265_raw_parameter_store(&v->raw_parameters->vps[id], nal, len);
         v->vps[id] = info;
         v->vps_valid[id] = 1;
      }
      return 0;
   }
   if (nal_type == RH265_NAL_AUD ||
       nal_type == RH265_NAL_SEI_PREFIX || nal_type == RH265_NAL_SEI_SUFFIX ||
       nal_type == RH265_NAL_EOS || nal_type == RH265_NAL_EOB ||
       nal_type == RH265_NAL_FD)
      return 0;                         /* nothing this decoder needs */
   if (!RH265_IS_SLICE(nal_type) &&
       nal_type != RH265_NAL_SPS && nal_type != RH265_NAL_PPS)
      return 0;                         /* reserved/unknown: skip */

   /* parameter sets are read in place through the escapes; a slice is
    * unescaped, its escape positions kept to translate WPP entry-point
    * offsets */
   v->nal_seen = 1;
   if (nal_type == RH265_NAL_SPS)
   {
      rh265_sps *sp = &v->sps_tmp;
      int id;
      ret = rh265_parse_sps(nal + 2, len - 2, 1, sp, &id);
      if (ret == 0)
      {
         if ((sp->bit_depth_luma < 8 || sp->bit_depth_luma > 16) ||
             sp->bit_depth_chroma != sp->bit_depth_luma)
            ret = -2;                   /* out of the supported profile */
         else
         {
            if (v->raw_parameters)
               rh265_raw_parameter_store(&v->raw_parameters->sps[id], nal, len);
            if (memcmp(&v->sps[id], sp, sizeof(*sp)))
            {
               memcpy(&v->sps[id], sp, sizeof(*sp));
               v->sps_ver[id]++;
            }
         }
      }
   }
   else if (nal_type == RH265_NAL_PPS)
   {
      rh265_pps *pp = &v->pps_tmp;
      int id;
      ret = rh265_parse_pps(nal + 2, len - 2, 1, pp, &id);
      if (ret == 0)
      {
         if (v->raw_parameters)
            rh265_raw_parameter_store(&v->raw_parameters->pps[id], nal, len);
         if (memcmp(&v->pps[id], pp, sizeof(*pp)))
         {
            memcpy(&v->pps[id], pp, sizeof(*pp));
            v->pps_ver[id]++;
         }
      }
   }
   else
   {
      /* slice segment */
      rh265_bits b;
      rh265_shdr *shp = &v->sh_tmp;
      rbsp = nal + 2;
      rbsp_size = len - 2;
      rh265_bits_init(&b, rbsp, rbsp_size);
      b.escaped = 1;
      ret = rh265_parse_segment(v, &b, nal_type, (nal[1] & 7) - 1, shp);
      if (ret == 0)
      {
         const rh265_pps *pps = &v->pps[shp->pps_id];
         const rh265_sps *sps = &v->sps[pps->sps_id];
         int tid = (nal[1] & 7) - 1;
         int is_rasl = nal_type == RH265_NAL_RASL_N ||
                       nal_type == RH265_NAL_RASL_R;
         int is_radl = nal_type == RH265_NAL_RADL_N ||
                       nal_type == RH265_NAL_RADL_R;
         /* Dropping, and droppable: a sub-layer non-reference picture
          * in the highest sub-layer, which nothing can reference. It
          * is passed over here, before any of the picture's state is
          * taken on, so the decoder is exactly as it was. */
         if (retro_atomic_load_acquire_int(&v->skip_nonref) && shp->first_slice_in_pic
               && nal_type < RH265_NAL_BLA_W_LP && !(nal_type & 1)
               && tid >= sps->max_sub_layers_minus1)
         {
            v->skip_pic = 1;            /* and every slice of it */
            v->dropped  = 1;
            ret = 0;
         }
         else if (v->skip_pic && !shp->first_slice_in_pic)
            ret = 0;                    /* a later slice of the same */
         else
         {
         /* byte_alignment() ends the header with a nonzero byte, so an
          * escape sequence cannot straddle the start of the CABAC payload.
          * bytepos includes any escape bytes consumed in the header. */
         rbsp += b.bytepos;
         rbsp_size -= b.bytepos;
         if (!(is_rasl && v->rasl_skip))
         {
            const uint8_t *escape;
            if (!rbsp_size) return -1;
            escape = rh265_first_escape(rbsp, rbsp_size);
            if (escape)
            {
               rbsp = rh265_unescape_scratch(v, rbsp, rbsp_size, escape, &rbsp_size,
                     &esc_pos, &esc_count, shp->num_entry_points != 0);
               if (!rbsp) return -1;
            }
         }
         v->skip_pic = 0;
         /* A new picture takes the next context round; the one it
          * leaves keeps its maps for when it comes round again, and
          * its picture is in the DPB. Its parameters are set below
          * as every picture's are. */
         if (shp->first_slice_in_pic)
         {
            /* With pictures in flight the picture leaving goes to the
             * pool from here and its place in the sequence is settled
             * now - out of the decoding slot, into the output order -
             * with its rows still counting up. */
            if (v->threaded && v->cur->cur && !v->cur->posted)
            {
               rh265_ctx_post(v, v->cur);
               v->cur_slot = -1;
               rh265_dpb_bump(v, v->cur->sps->max_num_reorder_pics);
            }
            if (v->nctx > 1)
               v->cur = &v->ctx[((int)(v->cur - v->ctx) + 1) % v->nctx];
#ifdef HAVE_THREADS
            rh265_ctx_join(v, v->cur);
#endif
            v->cur->posted    = 0;
            v->cur->completed = 0;
            v->cur->job_rc    = 0;
            v->cur->ctb_end   = 0;
            v->cur->cur       = NULL;
         }
         if (v->threaded)
         {
            if (!v->cur->params || shp->first_slice_in_pic || !v->cur->cur)
            {
               rh265_pic_params *pp = rh265_params_take(v,
                     pps->sps_id, shp->pps_id);
               if (!pp) return -1;
               if (v->cur->params) v->cur->params->refs--;
               v->cur->params = pp;
            }
            sps = &v->cur->params->sps;
            pps = &v->cur->params->pps;
         }
         v->cur->sps = sps;
         v->cur->pps = pps;
         RH265_SHDR_COPY(&v->cur->sh, shp);
         if (rh265_alloc_frame(v, sps) < 0)
            ret = -1;
         else if (is_rasl && v->rasl_skip)
            ret = 0;                    /* undecodable leading picture */
         else
         {
            if (!is_rasl && !is_radl && !RH265_IS_IRAP(nal_type))
               v->rasl_skip = 0;
            if (shp->first_slice_in_pic)
            {
               int slot, p;
               v->cur->slice_seq = 0;
               v->cur->rows_deblocked = 0;
               v->cur->rows_sao       = 0;
               v->cur->sao_wanted     = 0;
               rh265_compute_poc(v, sps, nal_type, shp->poc_lsb, tid);
               if (RH265_IS_IRAP(nal_type) &&
                   (nal_type != RH265_NAL_CRA || !v->first_pic_decoded))
               {
                  int output_start = v->out_count;
                  /* NoRaslOutputFlag: the previous sequence ends here.
                   * Flush its pending outputs (their POCs are not
                   * comparable across the discontinuity), drop its
                   * references, and skip any RASL that follows. */
                  rh265_dpb_bump(v, 0);
                  if (shp->no_output_of_prior_pics)
                     for (p = output_start; p < v->out_count; p++)
                        v->dpb[v->out_fifo[p]].discard_output = 1;
                  for (p = 0; p < RH265_MAX_DPB; p++)
                     if (p != v->out_pic)
                        v->dpb[p].is_ref = 0;
                  v->rasl_skip = 1;
               }
               v->first_pic_decoded = 1;
               slot = -1;
               for (p = 0; p < RH265_MAX_DPB; p++)
                  if (!v->dpb[p].in_use && p != v->out_pic
                        && !retro_atomic_load_acquire_int(&v->dpb[p].readers))
                  {
                     if (slot < 0)
                        slot = p;
                     /* Prefer an unheld arena, avoiding replacement allocation
                      * while the bounded upload leases are outstanding. */
                     if (!v->dpb[p].arena || retro_atomic_load_acquire_int(
                              rh265_picture_refs(v->dpb[p].arena)) == 1)
                     {
                        slot = p;
                        break;
                     }
                  }
               if (slot < 0 || rh265_pic_alloc(v, slot) < 0)
                  ret = -1;
               else
               {
                  rh265_pic *cur = &v->dpb[slot];
                  int i;
                  v->cur_slot = slot;
                  v->cur->cur = cur;
                  rh265_pic_publish_rows(cur, 0);
                  for (i = 0; i < 3; i++)
                     v->cur->pl[i] = cur->pl[i];
                  v->cur->mvf = cur->mvf;
                  memset(cur->mvf, 0,
                        (size_t)v->cur->w4 * v->cur->h4 * sizeof(rh265_mvfield));
                  memset(v->cur->ipm, 1, (size_t)v->cur->w4 * v->cur->h4);
                  memset(v->cur->ctd, 0, (size_t)v->cur->w4 * v->cur->h4);
                  memset(v->cur->vedge, 0, (size_t)v->cur->w4 * v->cur->h4);
                  memset(v->cur->hedge, 0, (size_t)v->cur->w4 * v->cur->h4);
                  memset(v->cur->nzc, 0, (size_t)v->cur->w4 * v->cur->h4);
                  memset(v->cur->skipm, 0, (size_t)v->cur->w4 * v->cur->h4);
                  memset(v->cur->bypm, 0, (size_t)v->cur->w8 * v->cur->h8);
                  memset(v->cur->qpy, (uint8_t)shp->slice_qp,
                        (size_t)v->cur->w8 * v->cur->h8);
                  memset(v->cur->sao, 0,
                        (size_t)sps->pic_size_ctbs * sizeof(rh265_sao_params));
                  cur->poc        = v->poc;
                  cur->is_ref     = 1;
                  cur->long_term  = 0;
                  cur->needed_out = shp->pic_output_flag;
                  cur->discard_output = 0;
                  cur->rows       = sps->ctb_h;
                  cur->timestamp = v->packet_timestamp;
                  cur->in_use     = 1;
                  if (!RH265_IS_IDR(nal_type))
                     ret = rh265_apply_rps(v);
                  else
                  {
                     v->nb_st_bef = v->nb_st_aft = v->nb_lt_curr = 0;
                     for (p = 0; p < RH265_MAX_DPB; p++)
                        if (p != v->cur_slot)
                           v->dpb[p].is_ref = 0;
                     rh265_dpb_prune(v);
                  }
               }
            }
            if (ret == 0 && v->cur_slot < 0)
               ret = -1;                /* first slice was lost */
            if (ret == 0)
               ret = rh265_build_ref_lists(v);
            if (ret == 0)
            {
               if (!shp->first_slice_in_pic && !shp->dependent_segment)
                  v->cur->slice_seq++;
               if (v->threaded)
               {
                  if (!rh265_ctx_queue_slice(v, v->cur, rbsp, rbsp_size,
                           esc_count, rbsp != nal + 2 + b.bytepos))
                     return -1;
               }
               else
               {
                  int end = rh265_decode_slice_data(v, v->cur, rbsp, rbsp_size,
                        esc_pos, esc_count);
                  if (end < 0)
                     v->cur->job_rc = -1;
                  else
                     v->cur->ctb_end = end;
                  rh265_ctx_finish_slices(v->cur);
                  if (v->cur->job_rc < 0)
                     return -1;
                  if (v->cur->completed)
                  {
                     v->cur_slot = -1;
                     rh265_dpb_bump(v, sps->max_num_reorder_pics);
                  }
               }
               ret = 0;
            }
         }
         }
      }
   }
   return ret;
}

/* ==================== API glue ==================== */

#ifdef RETRO_ATOMIC_HAS_PTR
static retro_atomic_ptr_t rh265_hw_backend;
#define RH265_HW_BACKEND_GET() \
   ((const rh265_hw_backend_t*)retro_atomic_load_acquire_ptr(&rh265_hw_backend))
#else
static const rh265_hw_backend_t *rh265_hw_backend;
#define RH265_HW_BACKEND_GET() (rh265_hw_backend)
#endif

void rh265_set_hw_backend(const rh265_hw_backend_t *backend)
{
#ifdef RETRO_ATOMIC_HAS_PTR
   retro_atomic_store_release_ptr(&rh265_hw_backend, (void*)backend);
#else
   rh265_hw_backend = backend;
#endif
}

int rh265_unset_hw_backend(const rh265_hw_backend_t *backend)
{
   if (!backend) return 0;
#ifdef RETRO_ATOMIC_HAS_PTR
   return retro_atomic_cas_ptr(&rh265_hw_backend, (void*)backend, NULL) ? 1 : 0;
#else
   if (rh265_hw_backend != backend) return 0;
   rh265_hw_backend = NULL;
   return 1;
#endif
}

int rh265_video_is_hw(const rh265_video *v)
{
   return v && v->hw;
}

int rh265_video_hw_failed(const rh265_video *v)
{
   return v && v->hw && v->hw->session.broken;
}

int rh265_video_set_hw(rh265_video *v, int enable)
{
   const rh265_hw_backend_t *backend;
   rh265_hw_t *hw;
   rh265_hw_ops_t ops;
   unsigned pps, slots;
   if (!v)
      return 0;
   if (v->hw)
      return 1;
   if (!enable || v->alloc_w || v->first_pic_decoded)
      return 0;
   backend = RH265_HW_BACKEND_GET();
   if (!backend || !backend->open || !backend->close)
      return 0;
   hw = (rh265_hw_t*)calloc(1, sizeof(*hw));
   if (!hw)
      return 0;
   hw->backend = *backend;
   memset(&ops, 0, sizeof(ops));
   for (pps = 0; pps < RH265_MAX_PPS; pps++)
      if (!rh265_video_get_params(v, pps, &hw->params))
         break;
   if (pps == RH265_MAX_PPS || hw->params.max_dec_pic_buffering < 1
         || hw->params.max_dec_pic_buffering > 16)
   {
      free(hw);
      return 0;
   }
   slots = (unsigned)hw->params.max_dec_pic_buffering + 1;
   if (!hw->backend.open(hw->backend.user, v, &hw->params, slots, &ops))
   {
      free(hw);
      return 0;
   }
   if (ops.available)
   {
      uint32_t available = 0;
      unsigned capacity = slots;
      if (ops.available(ops.decoder, &capacity, &available) != 0
            || capacity < slots || capacity > 32)
      {
         hw->backend.close(&ops);
         free(hw);
         return 0;
      }
      slots = capacity;
   }
   if (!rh265_hw_session_init(&hw->session, &ops, slots))
   {
      hw->backend.close(&ops);
      free(hw);
      return 0;
   }
   v->hw = hw;
   v->pool = NULL;
   v->threads = 1;
   v->threaded = 0;
   return 1;
}

int rh265_video_hw_frame(rh265_video *v, video_hw_frame_t *out)
{
   if (!v || !v->hw || !out || !v->hw->shown.image)
      return -1;
   *out = v->hw->shown;
   memset(&v->hw->shown, 0, sizeof(v->hw->shown));
   return 0;
}

static int rh265_hw_show(rh265_hw_t *hw, bool drain, bool discard)
{
   int ret, slot;
   if (hw->session.broken)
      return -1;
   if (drain && hw->session.ops.drain)
   {
      ret = hw->session.ops.drain(hw->session.ops.decoder);
      if (ret < 0)
      {
         hw->session.broken = 1;
         return -1;
      }
      if (ret > 0)
         return 2;
   }
   slot = rh265_hw_output_pick(&hw->session.state, hw->session.max_reorder,
         drain || hw->session.pressure);
   if (slot < 0)
      return 0;
   if (discard)
   {
      if (!rh265_hw_output_release(&hw->session.state, (unsigned)slot))
      {
         hw->session.broken = 1;
         return -1;
      }
      hw->session.pressure = 0;
      hw->shown_timestamp = hw->timestamp[slot];
      return 1;
   }
   ret = rh265_hw_session_output(&hw->session, drain, &hw->shown);
   if (!ret) hw->shown_timestamp = hw->timestamp[slot];
   return ret < 0 ? -1 : ret ? 2 : 1;
}

static int rh265_hw_decode(rh265_video *v, const uint8_t *data, size_t size,
      bool discard, bool ahead)
{
   rh265_hw_t *hw = v->hw;
   int ret;
   ahead = ahead || hw->session.ops.input_delay != 0;
   video_hw_frame_abandon(&hw->shown);
   memset(&hw->shown, 0, sizeof(hw->shown));
   if (hw->pending)
   {
      if (hw->packet != data || hw->size != size)
         return -1;
   }
   else
   {
      ret = rh265_video_get_access_unit(v, data, size, (unsigned)v->length_size,
            hw->slices, 64, &hw->au);
      if (ret < 0)
         return ret;
      if (!hw->au.num_slices)
         return 0;
      if (rh265_video_get_params(v, (unsigned)hw->au.first.pps_id, &hw->params))
         return -1;
      hw->packet = data;
      hw->size = size;
      hw->pending = 1;
   }
   if (hw->pending == 1)
   {
      uint64_t serial = hw->session.state.serial;
      ret = rh265_hw_session_submit(&hw->session, data, size, &hw->params,
            &hw->au, hw->slices);
      if (ret < 0)
      {
         hw->pending = 0;
         hw->packet = NULL;
         hw->size = 0;
         return ret;
      }
      if (ret == 1)
      {
         if (!hw->session.pressure && !ahead)
            return 2;
         ret = rh265_hw_show(hw, false, discard);
         return ret == 1 ? 3 : ret < 0 ? -1 : 2;
      }
      if (hw->session.state.serial != serial)
         hw->timestamp[hw->session.pending.slot] = v->packet_timestamp;
      hw->pending = 2;
   }
   ret = rh265_hw_show(hw, false, discard);
   if (ahead && ret == 2) ret = 0;
   if (ret != 2)
   {
      hw->pending = 0;
      hw->packet = NULL;
      hw->size = 0;
   }
   return ret;
}

rh265_video *rh265_video_open(void)
{
   rh265_video *v = (rh265_video*)calloc(1, sizeof(*v));
   if (v)
   {
      v->cur      = &v->ctx[0];
      v->nctx     = 1;
      {
         int k;
         for (k = 0; k < RH265_MAX_CTX; k++)
            v->ctx[k].owner = v;
      }
      v->cur_slot = -1;
      v->out_pic  = -1;
   }
   return v;
}

int rh265_video_retain_parameter_sets(rh265_video *v)
{
   unsigned i;
   if (!v || v->hw || v->nal_seen) return -1;
   if (v->raw_parameters) return 0;
   for (i = 0; i < 16; i++)
      if (v->vps_valid[i]) return -1;
   v->raw_parameters = (rh265_raw_parameters_t*)calloc(1,
         sizeof(*v->raw_parameters));
   return v->raw_parameters ? 0 : -1;
}

void rh265_video_close(rh265_video *v)
{
   if (!v)
      return;
   if (v->hw)
   {
      video_hw_frame_abandon(&v->hw->shown);
      v->hw->backend.close(&v->hw->session.ops);
      free(v->hw);
      v->hw = NULL;
   }
   {
      int k;
#ifdef HAVE_THREADS
      /* every picture in flight lands before anything of it is freed */
      for (k = 0; k < RH265_MAX_CTX; k++)
         rh265_ctx_join(v, &v->ctx[k]);
#endif
      for (k = 0; k < RH265_MAX_CTX; k++)
         while (v->ctx[k].jobs)
         {
            rh265_slice_job *j = v->ctx[k].jobs;
            v->ctx[k].jobs = j->next;
            free(j->buf);
            free(j);
         }
      for (;;)
      {
         rh265_slice_job *j = rh265_job_take(v);
         if (!j)
            break;
         free(j->buf);
         free(j);
      }
   }
   rh265_free_frame(v);
   free(v->nal_scratch);
   if (v->raw_parameters)
   {
      unsigned i;
      for (i = 0; i < 16; i++)
         free((void*)v->raw_parameters->vps[i].data);
      for (i = 0; i < RH265_MAX_SPS; i++)
         free((void*)v->raw_parameters->sps[i].data);
      for (i = 0; i < RH265_MAX_PPS; i++)
         free((void*)v->raw_parameters->pps[i].data);
      free(v->raw_parameters);
   }
   {
      int k;
      for (k = 0; k < RH265_MAX_CTX; k++)
      {
         free(v->ctx[k].sao_band[0]);
         free(v->ctx[k].sao_band[1]);
         free(v->ctx[k].sao_band[2]);
      }
      while (v->params_all)
      {
         rh265_pic_params *next = v->params_all->next;
         free(v->params_all);
         v->params_all = next;
      }
   }
   free(v);
}

int rh265_video_get_slice(rh265_video *v, const uint8_t *nal, size_t len,
      rh265_slice_info_t *out)
{
   rh265_bits b;
   rh265_shdr *sh;
   int type, ret;
   unsigned i;
   if (!out) return -1;
   memset(out, 0, sizeof(*out));
   if (!v || !nal || len < 3 || (nal[0] & 0x81) || (nal[1] >> 3)
         || !(nal[1] & 7))
   {
      if (v) v->sh_previous_valid = 0;
      return -1;
   }
   type = (nal[0] >> 1) & 63;
   if (!(type <= 9 || (type >= 16 && type <= 21))) return -2;
   sh = &v->sh_tmp;
   rh265_bits_init(&b, nal + 2, len - 2 > 65534 ? 65534 : len - 2);
   b.escaped = 1;
   ret = rh265_parse_segment(v, &b, type, (nal[1] & 7) - 1, sh);
   if (ret) return ret;
   out->header_bytes = b.bytepos + 2;
   out->header_bits = b.bitpos;
   out->nal_type = type;
   out->temporal_id = (nal[1] & 7) - 1;
   out->reference = type >= 16 || (type & 1);
   out->irap = RH265_IS_IRAP(type);
   out->idr = RH265_IS_IDR(type);
   out->first_slice_in_pic = sh->first_slice_in_pic;
   out->dependent_segment = sh->dependent_segment;
   out->no_output_of_prior_pics = sh->no_output_of_prior_pics;
   out->pps_id = sh->pps_id;
   out->slice_segment_address = sh->slice_segment_address;
   out->slice_type = sh->slice_type;
   out->pic_output_flag = sh->pic_output_flag;
   out->poc_lsb = sh->poc_lsb;
   out->short_term_rps_sps_idx = sh->short_term_rps_sps_idx;
   out->predictor_delta_pocs = sh->predictor_delta_pocs;
   out->short_term_rps_bits = sh->short_term_rps_bits;
   out->long_term = sh->long_term;
   out->num_negative = sh->rps.num_negative;
   out->num_positive = sh->rps.num_positive;
   for (i = 0; i < (unsigned)sh->rps.num_negative; i++)
   {
      out->delta_poc_before[i] = sh->rps.delta_poc_s0[i];
      out->used_before[i] = sh->rps.used_s0[i];
   }
   for (i = 0; i < (unsigned)sh->rps.num_positive; i++)
   {
      out->delta_poc_after[i] = sh->rps.delta_poc_s1[i];
      out->used_after[i] = sh->rps.used_s1[i];
   }
   return 0;
}

int rh265_video_get_slice_decode(rh265_video *v, const uint8_t *nal, size_t len,
      rh265_slice_decode_t *out, uint32_t *entries, unsigned capacity)
{
   const rh265_shdr *sh;
   const rh265_pps *pps;
   int result;
   unsigned list, i;
   if (!out)
      return -1;
   memset(out, 0, sizeof(*out));
   result = rh265_video_get_slice(v, nal, len, &out->picture);
   if (result)
      return result;
   sh = &v->sh_tmp;
   if ((unsigned)sh->num_entry_points > capacity
         || (sh->num_entry_points && !entries))
   {
      memset(out, 0, sizeof(*out));
      return -1;
   }
   pps                             = &v->pps[sh->pps_id];
   out->qp                         = sh->slice_qp;
   out->cb_qp_offset               = sh->cb_qp_offset;
   out->cr_qp_offset               = sh->cr_qp_offset;
   out->deblocking_filter_disabled = sh->deblocking_filter_disabled;
   out->beta_offset_div2           = sh->beta_offset_div2;
   out->tc_offset_div2             = sh->tc_offset_div2;
   out->loop_filter_across_slices  = sh->loop_filter_across_slices;
   out->sao_luma                   = sh->sao_luma;
   out->sao_chroma                 = sh->sao_chroma;
   out->temporal_mvp               = sh->slice_tmvp;
   memcpy(out->num_refs, sh->nb_refs, sizeof(out->num_refs));
   memcpy(out->list_modified, sh->rpl_mod, sizeof(out->list_modified));
   memcpy(out->list_entry, sh->list_entry, sizeof(out->list_entry));
   out->mvd_l1_zero        = sh->mvd_l1_zero;
   out->cabac_init         = sh->cabac_init;
   out->collocated_from_l0 = sh->collocated_from_l0;
   out->collocated_ref_idx = sh->collocated_ref_idx;
   out->max_merge          = sh->max_merge;
   out->weighted = (sh->slice_type == RH265_SLICE_P && pps->weighted_pred)
         || (sh->slice_type == RH265_SLICE_B && pps->weighted_bipred);
   out->luma_log2_denom   = sh->luma_log2_denom;
   out->chroma_log2_denom = sh->chroma_log2_denom;
   memcpy(out->luma_weight, sh->luma_w, sizeof(out->luma_weight));
   memcpy(out->luma_offset, sh->luma_o, sizeof(out->luma_offset));
   memcpy(out->chroma_weight, sh->chroma_w, sizeof(out->chroma_weight));
   memcpy(out->chroma_offset, sh->chroma_o, sizeof(out->chroma_offset));
   if (!out->weighted)
      for (list = 0; list < 2; list++)
         for (i = 0; i < (unsigned)out->num_refs[list]; i++)
         {
            out->luma_weight[list][i]      = 1;
            out->chroma_weight[list][i][0] = 1;
            out->chroma_weight[list][i][1] = 1;
         }
   out->num_entry_points = (unsigned)sh->num_entry_points;
   if (sh->num_entry_points)
      memcpy(entries, sh->entry_point,
            (size_t)sh->num_entry_points * sizeof(*entries));
   return 0;
}

static unsigned rh265_start_code(const uint8_t *data, size_t size)
{
   if (size < 3 || data[0] || data[1]) return 0;
   if (data[2] == 1) return 3;
   return size >= 4 && !data[2] && data[3] == 1 ? 4 : 0;
}

int rh265_nal_next(const uint8_t *data, size_t size, unsigned length_size,
      size_t *pos, rh265_nal_t *out)
{
   size_t begin, end, next, bytes;
   unsigned i, prefix;
   if (!out) return -1;
   memset(out, 0, sizeof(*out));
   if (!pos || length_size > 4 || (!data && size) || *pos > size) return -1;
   if (*pos == size) return 0;
   begin = *pos;
   if (length_size)
   {
      if (size - begin < length_size) return -1;
      bytes = 0;
      for (i = 0; i < length_size; i++) bytes = (bytes << 8) | data[begin++];
      if (bytes < 2 || bytes > size - begin) return -1;
      end = next = begin + bytes;
   }
   else
   {
      prefix = 0;
      while (begin < size && !(prefix = rh265_start_code(data + begin, size - begin)))
      {
         if (data[begin]) return -1;
         begin++;
      }
      if (!prefix) return -1;
      begin += prefix;
      next = begin;
      while (next < size && !rh265_start_code(data + next, size - next)) next++;
      end = next;
      while (end > begin && !data[end-1]) end--;
      if (end - begin < 2) return -1;
   }
   if ((data[begin] & 0x81) || (data[begin+1] >> 3) || !(data[begin+1] & 7))
      return -1;
   out->data = data + begin;
   out->size = end - begin;
   *pos = next;
   return 1;
}

static int rh265_parameter_repeat(rh265_video *v, unsigned type,
      const rh265_nal_t *nal)
{
   int id, ret;
   if (nal->size < 3 || nal->size > 65536) return -1;
   /* the bytes of a set already taken are that set: no parse */
   if (v->raw_parameters)
   {
      const rh265_nal_t *raw = type == RH265_NAL_SPS
            ? v->raw_parameters->sps : v->raw_parameters->pps;
      int n = type == RH265_NAL_SPS ? RH265_MAX_SPS : RH265_MAX_PPS;
      for (id = 0; id < n; id++)
         if (     raw[id].size == nal->size
               && (type == RH265_NAL_SPS ? v->sps[id].valid : v->pps[id].valid)
               && !memcmp(raw[id].data, nal->data, nal->size))
            return 0;
   }
   if (type == RH265_NAL_SPS)
   {
      ret = rh265_parse_sps(nal->data + 2, nal->size - 2, 1, &v->sps_tmp, &id);
      if (ret) return ret;
      return v->sps[id].valid && !memcmp(&v->sps[id], &v->sps_tmp, sizeof(v->sps_tmp)) ? 0 : -2;
   }
   ret = rh265_parse_pps(nal->data + 2, nal->size - 2, 1, &v->pps_tmp, &id);
   if (ret) return ret;
   return v->pps[id].valid && !memcmp(&v->pps[id], &v->pps_tmp, sizeof(v->pps_tmp)) ? 0 : -2;
}

int rh265_video_get_access_unit(rh265_video *v, const uint8_t *data,
      size_t size, unsigned length_size, rh265_nal_t *slices,
      unsigned capacity, rh265_access_unit_t *out)
{
   rh265_slice_info_t info;
   rh265_nal_t nal;
   size_t pos = 0, bytes = 0;
   unsigned count = 0, address = 0, type;
   int ret, intra = 1;
   if (!out) return -1;
   memset(out, 0, sizeof(*out));
   if (!v || !data || !size || !slices || !capacity || length_size > 4) return -1;
   while ((ret = rh265_nal_next(data, size, length_size, &pos, &nal)) > 0)
   {
      type = (nal.data[0] >> 1) & 63;
      if (type == RH265_NAL_SPS || type == RH265_NAL_PPS)
      {
         ret = rh265_parameter_repeat(v, type, &nal);
         if (ret) goto fail;
         continue;
      }
      if (type > 9 && (type < 16 || type > 21))
      {
         if (type < 32) { ret = -2; goto fail; }
         continue;
      }
      if (count == capacity) { ret = -1; goto fail; }
      ret = rh265_video_get_slice(v, nal.data, nal.size, &info);
      if (ret) goto fail;
      if (!count)
      {
         if (!info.first_slice_in_pic) { ret = -1; goto fail; }
         out->first = info;
      }
      else
      {
         const rh265_slice_info_t *first = &out->first;
         if (info.first_slice_in_pic || info.slice_segment_address <= (int)address
               || info.pps_id != first->pps_id || info.nal_type != first->nal_type
               || info.temporal_id != first->temporal_id || info.poc_lsb != first->poc_lsb
               || info.pic_output_flag != first->pic_output_flag
               || info.no_output_of_prior_pics != first->no_output_of_prior_pics
               || info.short_term_rps_sps_idx != first->short_term_rps_sps_idx
               || info.short_term_rps_bits != first->short_term_rps_bits
               || info.predictor_delta_pocs != first->predictor_delta_pocs
               || info.num_negative != first->num_negative || info.num_positive != first->num_positive
               || memcmp(info.delta_poc_before, first->delta_poc_before, sizeof(info.delta_poc_before))
               || memcmp(info.delta_poc_after, first->delta_poc_after, sizeof(info.delta_poc_after))
               || memcmp(info.used_before, first->used_before, sizeof(info.used_before))
               || memcmp(info.used_after, first->used_after, sizeof(info.used_after))
               || memcmp(&info.long_term, &first->long_term, sizeof(info.long_term)))
         { ret = -1; goto fail; }
      }
      slices[count++] = nal;
      bytes += nal.size;
      address = (unsigned)info.slice_segment_address;
      intra = intra && info.slice_type == RH265_SLICE_I;
      out->slice_types |= 1u << info.slice_type;
   }
   if (ret < 0) goto fail;
   out->num_slices = count;
   out->coded_bytes = bytes;
   out->intra = count && intra;
   return 0;
fail:
   memset(out, 0, sizeof(*out));
   return ret;
}

int rh265_video_get_color(const rh265_video *v, unsigned pps_id,
      rh265_video_color_t *out)
{
   int sps_id;
   if (!out) return -1;
   memset(out, 0, sizeof(*out));
   if (!v || pps_id >= RH265_MAX_PPS || !v->pps[pps_id].valid) return -1;
   sps_id = v->pps[pps_id].sps_id;
   if (sps_id < 0 || sps_id >= RH265_MAX_SPS || !v->sps[sps_id].valid) return -1;
   *out = v->sps[sps_id].color;
   return 0;
}

int rh265_video_get_params(const rh265_video *v, unsigned pps_id,
      rh265_video_params_t *out)
{
   const rh265_sps *s;
   const rh265_pps *p;
   const rh265_scaling *sl;
   if (!out) return -1;
   memset(out, 0, sizeof(*out));
   if (!v || pps_id >= RH265_MAX_PPS || !v->pps[pps_id].valid)
      return -1;
   p = &v->pps[pps_id];
   if (p->sps_id < 0 || p->sps_id >= RH265_MAX_SPS || !v->sps[p->sps_id].valid)
      return -1;
   s = &v->sps[p->sps_id];
   /* The common hardware parameter snapshot represents Main/Main10. */
   if (s->extended_precision || s->implicit_rdpcm || s->explicit_rdpcm ||
       p->cross_component_prediction) return -2;
   out->pps_id = (int)pps_id;
   out->sps_id = p->sps_id;
   out->chroma_format_idc = s->chroma_format_idc;
   out->bit_depth = s->bit_depth_luma;
   out->width = s->width;
   out->height = s->height;
   out->crop_left = rh265_crop_unit_x(s) * s->crop_left;
   out->crop_right = rh265_crop_unit_x(s) * s->crop_right;
   out->crop_top = rh265_crop_unit_y(s) * s->crop_top;
   out->crop_bottom = rh265_crop_unit_y(s) * s->crop_bottom;
   out->log2_min_cb = s->log2_min_cb;
   out->log2_ctb = s->log2_ctb;
   out->log2_min_tb = s->log2_min_tb;
   out->log2_max_tb = s->log2_max_tb;
   out->log2_max_poc_lsb = s->log2_max_poc_lsb;
   out->max_dec_pic_buffering = s->max_dec_pic_buffering;
   out->max_num_reorder_pics = s->max_num_reorder_pics;
   out->max_sub_layers_minus1 = s->max_sub_layers_minus1;
   out->max_transform_hierarchy_depth_inter = s->max_transform_hierarchy_depth_inter;
   out->max_transform_hierarchy_depth_intra = s->max_transform_hierarchy_depth_intra;
   out->num_st_rps = s->num_st_rps;
   out->num_long_term_ref_pics = s->num_long_term_ref_pics;
   out->long_term_ref_pics_present = s->long_term_ref_pics_present;
   out->scaling_list_enabled = s->scaling_list_enabled;
   out->amp_enabled = s->amp_enabled;
   out->sao_enabled = s->sao_enabled;
   out->pcm_enabled = s->pcm_enabled;
   out->temporal_mvp_enabled = s->temporal_mvp_enabled;
   out->strong_intra_smoothing = s->strong_intra_smoothing;
   out->dependent_slice_segments_enabled = p->dependent_slice_segments_enabled;
   out->output_flag_present = p->output_flag_present;
   out->num_extra_slice_header_bits = p->num_extra_slice_header_bits;
   out->sign_data_hiding = p->sign_data_hiding;
   out->cabac_init_present = p->cabac_init_present;
   out->num_ref_idx_l0_default = p->num_ref_idx_l0_default;
   out->num_ref_idx_l1_default = p->num_ref_idx_l1_default;
   out->init_qp = p->init_qp;
   out->constrained_intra_pred = p->constrained_intra_pred;
   out->transform_skip_enabled = p->transform_skip_enabled;
   out->cu_qp_delta_enabled = p->cu_qp_delta_enabled;
   out->diff_cu_qp_delta_depth = p->diff_cu_qp_delta_depth;
   out->cb_qp_offset = p->cb_qp_offset;
   out->cr_qp_offset = p->cr_qp_offset;
   out->slice_chroma_qp_offsets_present = p->slice_chroma_qp_offsets_present;
   out->weighted_pred = p->weighted_pred;
   out->weighted_bipred = p->weighted_bipred;
   out->transquant_bypass_enabled = p->transquant_bypass_enabled;
   out->tiles_enabled = p->tiles_enabled;
   out->entropy_coding_sync_enabled = p->entropy_coding_sync_enabled;
   out->loop_filter_across_slices = p->loop_filter_across_slices;
   out->deblocking_filter_control_present = p->deblocking_filter_control_present;
   out->deblocking_filter_override_enabled = p->deblocking_filter_override_enabled;
   out->deblocking_filter_disabled = p->deblocking_filter_disabled;
   out->beta_offset_div2 = p->beta_offset_div2;
   out->tc_offset_div2 = p->tc_offset_div2;
   out->lists_modification_present = p->lists_modification_present;
   out->log2_parallel_merge_level = p->log2_parallel_merge_level;
   out->slice_segment_header_extension_present = p->slice_segment_header_extension_present;
   if (s->scaling_list_enabled)
   {
      sl = p->has_scaling ? &p->sl : &s->sl;
      memcpy(out->list4, sl->l4, sizeof(out->list4));
      memcpy(out->list8, sl->l8, sizeof(out->list8));
      memcpy(out->list16, sl->l16, sizeof(out->list16));
      memcpy(out->list32[0], sl->l32[0], 64);
      memcpy(out->list32[1], sl->l32[3], 64);
      memcpy(out->dc16, sl->dc16, sizeof(out->dc16));
      out->dc32[0] = sl->dc32[0];
      out->dc32[1] = sl->dc32[3];
   }
   return 0;
}

static const rh265_sps *rh265_sps_for_pps(const rh265_video *v, unsigned pps_id)
{
   int sps_id;
   if (!v || pps_id >= RH265_MAX_PPS || !v->pps[pps_id].valid)
      return NULL;
   sps_id = v->pps[pps_id].sps_id;
   if (sps_id < 0 || sps_id >= RH265_MAX_SPS || !v->sps[sps_id].valid)
      return NULL;
   return &v->sps[sps_id];
}

int rh265_video_get_parameter_sets(const rh265_video *v, unsigned pps_id,
      rh265_nal_t out[3])
{
   const rh265_sps *s;
   const rh265_raw_parameters_t *raw;
   unsigned sps_id, vps_id;
   if (!out) return -1;
   memset(out, 0, 3 * sizeof(*out));
   s = rh265_sps_for_pps(v, pps_id);
   if (!s || !(raw = v->raw_parameters)) return -1;
   sps_id = (unsigned)v->pps[pps_id].sps_id;
   vps_id = s->sequence.vps_id;
   if (vps_id >= 16 || !v->vps_valid[vps_id]
         || !raw->vps[vps_id].data || !raw->sps[sps_id].data
         || !raw->pps[pps_id].data) return -1;
   out[0] = raw->vps[vps_id];
   out[1] = raw->sps[sps_id];
   out[2] = raw->pps[pps_id];
   return 0;
}

int rh265_video_get_sequence(const rh265_video *v, unsigned pps_id,
      rh265_sequence_info_t *out)
{
   const rh265_sps *s;
   int i;
   if (!out) return -1;
   memset(out, 0, sizeof(*out));
   s = rh265_sps_for_pps(v, pps_id);
   if (!s) return -1;
   *out = s->sequence;
   out->num_short_term_sets = (unsigned)s->num_st_rps;
   out->num_long_term_pics = (unsigned)s->num_long_term_ref_pics;
   for (i = 0; i < s->num_long_term_ref_pics; i++)
   {
      out->lt_poc_lsb[i] = (uint32_t)s->lt_ref_poc_lsb[i];
      out->lt_used[i] = (uint8_t)s->lt_used_by_curr[i];
   }
   return 0;
}

int rh265_video_get_vps(const rh265_video *v, unsigned pps_id,
      rh265_vps_info_t *out)
{
   const rh265_sps *s;
   if (!out) return -1;
   memset(out, 0, sizeof(*out));
   s = rh265_sps_for_pps(v, pps_id);
   if (!s || !v->vps_valid[s->sequence.vps_id]) return -1;
   *out = v->vps[s->sequence.vps_id];
   return 0;
}

int rh265_video_get_short_term_set(const rh265_video *v, unsigned pps_id,
      unsigned index, rh265_short_term_set_t *out)
{
   const rh265_sps *s;
   const rh265_st_rps *r;
   if (!out) return -1;
   memset(out, 0, sizeof(*out));
   s = rh265_sps_for_pps(v, pps_id);
   if (!s || index >= (unsigned)s->num_st_rps) return -1;
   r = &s->st_rps[index];
   out->num_before = (unsigned)r->num_negative;
   out->num_after = (unsigned)r->num_positive;
   memcpy(out->delta_before, r->delta_poc_s0, sizeof(out->delta_before));
   memcpy(out->delta_after, r->delta_poc_s1, sizeof(out->delta_after));
   memcpy(out->used_before, r->used_s0, sizeof(out->used_before));
   memcpy(out->used_after, r->used_s1, sizeof(out->used_after));
   return 0;
}

/* hvcC: HEVCDecoderConfigurationRecord (ISO/IEC 14496-15 8.3.3.1) */
int rh265_video_set_extradata(rh265_video *v, const uint8_t *hvcc, size_t len)
{
   size_t pos;
   int num_arrays, i;
   if (!v || !hvcc || v->hw)
      return -1;
   if (rh265_start_code(hvcc, len))
   {
      /* Annex-B extradata: feed it through the NAL splitter */
      return rh265_video_decode(v, hvcc, len) < 0 ? -1 : 0;
   }
   if (len < 23)
      return -1;
   v->length_size = (hvcc[21] & 3) + 1;
   num_arrays = hvcc[22];
   pos = 23;
   for (i = 0; i < num_arrays; i++)
   {
      int j, num_nals;
      if (pos + 3 > len)
         return -1;
      num_nals = (hvcc[pos + 1] << 8) | hvcc[pos + 2];
      pos += 3;
      for (j = 0; j < num_nals; j++)
      {
         size_t nal_len;
         if (pos + 2 > len)
            return -1;
         nal_len = ((size_t)hvcc[pos] << 8) | hvcc[pos + 1];
         pos += 2;
         if (pos + nal_len > len)
            return -1;
         if (rh265_handle_nal(v, hvcc + pos, nal_len) < -1)
            return -1;
         pos += nal_len;
      }
   }
   return 0;
}

/* Hand the oldest queued picture to the caller.  Returns 1 when one was
 * available. */
static int rh265_pop_output(rh265_video *v)
{
   int i;
again:
   if (v->out_count == 0)
      return 0;
#ifdef HAVE_THREADS
   /* A picture still decoding leaves only once complete; held
    * otherwise, the next call asks again. With the queue full it
    * must leave, and the wait is on its last row. */
   if (v->threaded)
   {
      rh265_pic *pic = &v->dpb[v->out_fifo[0]];
      int rows = pic->rows;
      if (rows && retro_atomic_load_acquire_int(&pic->rows_final) < rows)
      {
         if (v->out_count < RH265_MAX_DPB - 1)
            return 0;
         while (retro_atomic_load_acquire_int(&pic->rows_final) < rows)
         {
            int key = retro_eventcount_prepare_wait(&rh265_rows_ec);
            if (retro_atomic_load_acquire_int(&pic->rows_final) >= rows)
            {
               retro_eventcount_cancel_wait(&rh265_rows_ec);
               break;
            }
            retro_eventcount_commit_wait(&rh265_rows_ec, key);
         }
      }
   }
#endif
   v->out_pic = v->out_fifo[0];
   for (i = 1; i < v->out_count; i++)
      v->out_fifo[i - 1] = v->out_fifo[i];
   v->out_count--;
   if (v->dpb[v->out_pic].discard_output)
      goto again;
   return 1;
}

int rh265_video_decode(rh265_video *v, const uint8_t *data, size_t len)
{
   size_t pos = 0;
   int got = 0, ret;
   int annexb;
   if (v)
      v->dropped = 0;
   if (!v || !data || len < 4)
      return -1;

   if (v->hw)
      return rh265_hw_decode(v, data, len, false, false);

   /* hvcC extradata fixes the framing as length-prefixed; a 4-byte
    * length in 256..511 is byte-identical to a start code, so once the
    * length size is known the sniff below must not run.  Without
    * extradata, detect Annex-B by a leading start code. */
   if (v->length_size)
      annexb = 0;
   else
      annexb = (data[0] == 0 && data[1] == 0 &&
               (data[2] == 1 || (data[2] == 0 && len > 3 && data[3] == 1)));
   if (annexb)
   {
      size_t nal_start = 0, i = 0;
      int have = 0;
      while ((i = start_code_find(data, i, len)) < len)
      {
         if (have)
         {
            size_t end = i;
            if (end > nal_start && data[end - 1] == 0)
               end--;                /* 4-byte start code of the next NAL */
            ret = rh265_handle_nal(v, data + nal_start, end - nal_start);
            if (ret < 0)
               return ret;
         }
         nal_start = i + 3;
         have = 1;
         i += 3;
      }
      if (have && nal_start < len)
      {
         ret = rh265_handle_nal(v, data + nal_start, len - nal_start);
         if (ret < 0)
            return ret;
         got |= (ret == 1);
      }
   }
   else
   {
      int lsz = v->length_size ? v->length_size : 4;
      while (pos + (size_t)lsz <= len)
      {
         size_t nal_len = 0;
         int i;
         for (i = 0; i < lsz; i++)
            nal_len = (nal_len << 8) | data[pos + i];
         pos += lsz;
         if (nal_len == 0 || pos + nal_len > len)
            return -1;
         ret = rh265_handle_nal(v, data + pos, nal_len);
         if (ret < 0)
            return ret;
         pos += nal_len;
      }
   }
   (void)got;
   return rh265_pop_output(v);
}

int rh265_video_decode_timed(rh265_video *v, const uint8_t *data, size_t len,
      int64_t timestamp, int64_t *output_timestamp)
{
   int ret;
   if (!v || !output_timestamp) return -1;
   v->packet_timestamp = timestamp;
   ret = rh265_video_decode(v, data, len);
   if (ret == 1 || ret == 3)
      *output_timestamp = v->hw ? v->hw->shown_timestamp
         : v->dpb[v->out_pic].timestamp;
   return ret;
}

static int rh265_hw_drain(rh265_hw_t *hw, bool discard)
{
   int ret;
   if (hw->pending)
      return 2;
   video_hw_frame_abandon(&hw->shown);
   memset(&hw->shown, 0, sizeof(hw->shown));
   ret = rh265_hw_show(hw, true, discard);
   return ret == 1 ? 0 : ret == 2 ? 2 : ret < 0 ? -2 : -1;
}

int rh265_video_drain(rh265_video *v)
{
   if (!v)
      return -1;
   if (v->hw)
      return rh265_hw_drain(v->hw, false);
   if (v->threaded)
   {
      int k;
      /* the last picture never saw a next one open: to the pool and
       * into the order now; then everything in flight lands */
      if (v->cur->cur && !v->cur->posted)
      {
         rh265_ctx_post(v, v->cur);
         v->cur_slot = -1;
      }
#ifdef HAVE_THREADS
      for (k = 0; k < v->nctx; k++)
         rh265_ctx_join(v, &v->ctx[k]);
#endif
      (void)k;
   }
   /* everything still waiting can now leave in POC order */
   rh265_dpb_bump(v, 0);
   return rh265_pop_output(v) ? 0 : -1;
}

int rh265_video_drain_timed(rh265_video *v, int64_t *output_timestamp)
{
   int ret;
   if (!v || !output_timestamp) return -2;
   ret = rh265_video_drain(v);
   if (!ret)
      *output_timestamp = v->hw ? v->hw->shown_timestamp
         : v->dpb[v->out_pic].timestamp;
   return ret;
}

int rh265_video_decode_timed_discard(rh265_video *v, const uint8_t *data,
      size_t len, int64_t timestamp, int64_t *output_timestamp)
{
   int ret;
   if (!v || !output_timestamp) return -1;
   if (!v->hw)
      return rh265_video_decode_timed(v, data, len, timestamp, output_timestamp);
   v->dropped = 0;
   if (!data || len < 4) return -1;
   v->packet_timestamp = timestamp;
   ret = rh265_hw_decode(v, data, len, true, false);
   if (ret == 1 || ret == 3)
      *output_timestamp = v->hw->shown_timestamp;
   return ret;
}

int rh265_video_drain_timed_discard(rh265_video *v, int64_t *output_timestamp)
{
   int ret;
   if (!v || !output_timestamp) return -2;
   if (!v->hw)
      return rh265_video_drain_timed(v, output_timestamp);
   ret = rh265_hw_drain(v->hw, true);
   if (!ret)
      *output_timestamp = v->hw->shown_timestamp;
   return ret;
}

static void rh265_timing_ready(rh265_output_timing_t *out,
      int64_t timestamp, int64_t after)
{
   if (timestamp > after
         && (!out->next_valid || timestamp < out->next_timestamp))
   {
      out->next_timestamp = timestamp;
      out->next_valid = 1;
   }
}

int rh265_video_output_timing_advance(const rh265_video *v,
      rh265_output_timing_t *timing, const rh265_slice_info_t *slice,
      int64_t timestamp, int64_t after)
{
   rh265_sequence_info_t sequence;
   unsigned i, first, depth;
   if (!timing || !slice || timing->count > 32
         || rh265_video_get_sequence(v, (unsigned)slice->pps_id, &sequence))
      return -1;
   depth = sequence.max_num_reorder_pics[sequence.max_sub_layers_minus1];
   if (depth >= 32) return -1;
   if (timing->skip_nonref && slice->nal_type < 16 && !(slice->nal_type & 1)
         && (unsigned)slice->temporal_id >= sequence.max_sub_layers_minus1)
      return 0;
   if ((slice->nal_type == 8 || slice->nal_type == 9) && timing->rasl_skip)
      return 0;
   if (slice->nal_type < 6 || (slice->nal_type >= 10 && slice->nal_type < 16))
      timing->rasl_skip = 0;
   if ((slice->nal_type >= 16 && slice->nal_type <= 20)
         || (slice->nal_type == 21 && !timing->started))
   {
      if (!slice->no_output_of_prior_pics)
         for (i = 0; i < timing->count; i++)
            rh265_timing_ready(timing, timing->pending[i], after);
      timing->count = 0;
      timing->rasl_skip = 1;
   }
   timing->started = 1;
   if (!slice->pic_output_flag) return 0;
   if (timing->count >= 32) return -1;
   timing->pending[timing->count++] = timestamp;
   while (timing->count > depth)
   {
      first = 0;
      for (i = 1; i < timing->count; i++)
         if (timing->pending[i] < timing->pending[first]) first = i;
      rh265_timing_ready(timing, timing->pending[first], after);
      timing->pending[first] = timing->pending[--timing->count];
   }
   return 1;
}

int rh265_video_output_timing(const rh265_video *v, int64_t after,
      rh265_output_timing_t *out)
{
   unsigned i;
   if (!out) return -1;
   memset(out, 0, sizeof(*out));
   if (!v) return -1;
   if (v->hw)
   {
      rh265_hw_state_t state = v->hw->session.state;
      int slot;
      while ((slot = rh265_hw_output_pick(&state,
                  v->hw->session.max_reorder, false)) >= 0)
      {
         rh265_timing_ready(out, v->hw->timestamp[slot], after);
         rh265_hw_output_release(&state, (unsigned)slot);
      }
      for (i = 0; i < state.slots; i++)
         if (state.outputs & (UINT32_C(1) << i))
            out->pending[out->count++] = v->hw->timestamp[i];
      out->started = state.started;
      out->rasl_skip = state.rasl_skip;
   }
   else
   {
      for (i = 0; i < (unsigned)v->out_count; i++)
      {
         const rh265_pic *pic = &v->dpb[v->out_fifo[i]];
         if (!pic->discard_output)
            rh265_timing_ready(out, pic->timestamp, after);
      }
      for (i = 0; i < RH265_MAX_DPB; i++)
         if (v->dpb[i].in_use && v->dpb[i].needed_out)
            out->pending[out->count++] = v->dpb[i].timestamp;
      out->started = v->first_pic_decoded;
      out->rasl_skip = v->rasl_skip;
      out->skip_nonref = retro_atomic_load_acquire_int(&v->skip_nonref);
   }
   return 0;
}

void *rh265_video_retain_planes(const rh265_video *v)
{
   void *arena;
   if (!v || v->hw || v->out_pic < 0)
      return NULL;
   arena = v->dpb[v->out_pic].arena;
   if (!arena)
      return NULL;
   retro_atomic_fetch_add_int(rh265_picture_refs(arena), 1);
   return arena;
}

const uint8_t *rh265_video_plane(const rh265_video *v, int plane,
      int *stride, int *width, int *height)
{
   const rh265_pic *pic;
   if (!v || v->out_pic < 0 || plane < 0 || plane > 2)
      return NULL;
   pic = &v->dpb[v->out_pic];
   if (!pic->pl[plane]) return NULL;
   if (stride) *stride = pic->visible[plane].stride;
   if (width)  *width  = pic->visible[plane].width;
   if (height) *height = pic->visible[plane].height;
   return pic->pl[plane] + pic->visible[plane].offset;
}

void rh265_video_set_skip_nonref(rh265_video *v, int skip)
{
   if (v)
      retro_atomic_store_release_int(&v->skip_nonref, skip ? 1 : 0);
}

int rh265_video_dropped(const rh265_video *v)
{
   return v ? v->dropped : 0;
}

int rh265_video_bit_depth(const rh265_video *v)
{
   if (v && v->out_pic >= 0) return v->dpb[v->out_pic].bit_depth;
   return (v && v->cur->bd) ? v->cur->bd : 8;
}

unsigned rh265_video_reorder_depth(const rh265_video *v)
{
   unsigned i, depth = 0;
   if (!v) return 0;
   for (i = 0; i < RH265_MAX_SPS; i++)
      if (v->sps[i].valid && v->sps[i].max_num_reorder_pics > (int)depth)
         depth = (unsigned)v->sps[i].max_num_reorder_pics;
   return depth;
}

int rh265_video_decode_timed_ahead(rh265_video *v, const uint8_t *data,
      size_t len, int64_t timestamp, int64_t *output_timestamp)
{
   int ret;
   if (!v || !output_timestamp) return -1;
   if (!v->hw)
      return rh265_video_decode_timed(v, data, len, timestamp, output_timestamp);
   v->dropped = 0;
   if (!data || len < 4) return -1;
   v->packet_timestamp = timestamp;
   ret = rh265_hw_decode(v, data, len, false, true);
   if (ret == 1 || ret == 3)
      *output_timestamp = v->hw->shown_timestamp;
   return ret;
}
