/* rvp9 -- self-contained VP9 video decoder for libretro-common.
 *
 * Decodes VP9 profiles 0-3 at 8/10/12 bits, with 4:2:0, 4:2:2,
 * 4:4:4 or 4:4:0 sampling: intra/inter frames, all transform sizes and modes,
 * switchable interpolation filters, compound prediction, high-precision
 * motion vectors, backward probability adaptation, reference-frame
 * management (including show_existing_frame) and the full loop filter.
 * Every path is verified byte-identical against libvpx.
 *
 * Segmentation decodes in full: the map (coded, temporally predicted
 * or inherited) and all four features - SEG_LVL_ALT_Q, ALT_LF,
 * REF_FRAME and SKIP - in both absolute and delta form.
 *
 * Reference dimensions may differ within VP9's scaling bounds: a current
 * dimension is at least half and at most sixteen times the reference's.
 * References must share the coded bit depth and chroma subsampling.
 * Encoding and error concealment are not implemented.
 * Tiled streams (tile columns and tile rows) decode
 * fully, so encoder defaults at any resolution are covered.
 *
 * Usage: zero-initialise an rvp9_dec (it is large; heap allocation is
 * recommended), feed each coded frame to rvp9_decode_frame(), display
 * the returned frame buffer when show_fb >= 0, and call rvp9_free()
 * when done. Frame dimensions may change; a decoder keeps one bit depth.
 *
 * SPDX-License-Identifier: MIT  (RetroArch libretro-common)
 */
#ifndef __LIBRETRO_SDK_FORMAT_RVP9_H__
#define __LIBRETRO_SDK_FORMAT_RVP9_H__

#include <stdint.h>
#include <stddef.h>

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

#define RVP9_REFS_PER_FRAME 3
#define RVP9_REF_FRAMES     8
#define RVP9_MAX_SEGMENTS   8
#define RVP9_SEG_TREE_PROBS 7
#define RVP9_PRED_PROBS     3
#define RVP9_SEG_LVL_MAX    4
#define RVP9_FRAME_CONTEXTS 4

typedef struct
{
   /* uncompressed header */
   int profile;
   int show_existing_frame, frame_to_show;
   int frame_type;          /* 0 = key, 1 = inter */
   int show_frame;
   int error_resilient;
   int intra_only;
   int reset_frame_context;
   int color_space, color_range;
   int bit_depth;           /* 8, 10 or 12 */
   int subsampling_x, subsampling_y;
   int refresh_frame_flags;
   int ref_idx[RVP9_REFS_PER_FRAME];
   int ref_sign_bias[4];     /* indexed 1=last 2=golden 3=altref */
   int allow_high_precision_mv;
   int interp_filter;        /* 0-3 fixed, 4 = switchable */
   int w, h;                 /* frame dimensions */
   int render_w, render_h;
   int refresh_frame_context;
   int frame_parallel_decoding;
   int frame_context_idx;
   /* loop filter */
   int lf_level, lf_sharpness;
   int lf_delta_enabled, lf_delta_update;
   int lf_ref_deltas[4], lf_mode_deltas[2];
   int lf_ref_delta_upd[4], lf_mode_delta_upd[2];
   /* quant */
   int base_qindex, y_dc_delta_q, uv_dc_delta_q, uv_ac_delta_q;
   int lossless;
   /* segmentation */
   int seg_enabled, seg_update_map, seg_temporal_update, seg_update_data;
   int seg_abs_delta;
   uint8_t seg_tree_probs[RVP9_SEG_TREE_PROBS];
   uint8_t seg_pred_probs[RVP9_PRED_PROBS];
   int seg_feature_enabled[RVP9_MAX_SEGMENTS][RVP9_SEG_LVL_MAX];
   int seg_feature_data[RVP9_MAX_SEGMENTS][RVP9_SEG_LVL_MAX];
   /* tiles */
   int log2_tile_cols, log2_tile_rows;
   /* compressed header size */
   int first_partition_size;
   /* derived */
   int mi_cols, mi_rows;     /* in 8x8 mode-info units */
   int sb_cols, sb_rows;     /* in 64x64 superblocks */
   size_t uncomp_size;       /* bytes consumed by the uncompressed header */
} rvp9_hdr;

/* Parse one coded frame without allocating or reconstructing pixels.
 * previous supplies sequence color/depth; NULL starts a new sequence.
 * ref_dims contains eight logical-slot width/height pairs (zero if absent).
 * Returns 0 for a coded frame, 1 for show_existing_frame, negative on error.
 * Coded frames must include the compressed header and at least one tile byte.
 * Output is scratch on failure; previous and out must be distinct. */
int rvp9_parse_frame_header(const uint8_t *data, size_t len,
      const rvp9_hdr *previous, const int *ref_dims, rvp9_hdr *out);

typedef struct
{
   const uint8_t *buf, *end;
   uint64_t value;
   int      count;    /* bits valid in value minus 8 */
   unsigned range;
} rvp9_br;

#define RVP9_TX_SIZES         4
#define RVP9_TX_SIZE_CONTEXTS 2
#define RVP9_PLANE_TYPES      2
#define RVP9_REF_TYPES        2
#define RVP9_COEF_BANDS       6
#define RVP9_COEFF_CONTEXTS   6
#define RVP9_UNCONSTRAINED    3
#define RVP9_SKIP_CONTEXTS    3
#define RVP9_INTRA_MODES      10
#define RVP9_PARTITION_TYPES  4
#define RVP9_PARTITION_CTXS   16

typedef struct
{
   uint8_t tx8[RVP9_TX_SIZE_CONTEXTS][1];
   uint8_t tx16[RVP9_TX_SIZE_CONTEXTS][2];
   uint8_t tx32[RVP9_TX_SIZE_CONTEXTS][3];
   uint8_t coef[RVP9_TX_SIZES][RVP9_PLANE_TYPES][RVP9_REF_TYPES]
               [RVP9_COEF_BANDS][RVP9_COEFF_CONTEXTS][RVP9_UNCONSTRAINED];
   uint8_t skip[RVP9_SKIP_CONTEXTS];
   /* inter */
   uint8_t inter_mode[7][3];
   uint8_t interp[4][2];
   uint8_t intra_inter[4];
   uint8_t comp_inter[5];
   uint8_t single_ref[5][2];
   uint8_t comp_ref[5];
   uint8_t y_mode[4][9];
   uint8_t uv_mode[10][9];
   uint8_t partition[16][3];
   /* nmv context */
   uint8_t mv_joints[3];
   struct
   {
      uint8_t sign, classes[10], class0[1], bits[10];
      uint8_t class0_fp[2][3], fp[3];
      uint8_t class0_hp, hp;
   } mv_comp[2];
} rvp9_frame_ctx;

typedef struct
{
   unsigned coef[RVP9_TX_SIZES][RVP9_PLANE_TYPES][RVP9_REF_TYPES]
                [RVP9_COEF_BANDS][RVP9_COEFF_CONTEXTS][4];
   unsigned eob_branch[RVP9_TX_SIZES][RVP9_PLANE_TYPES][RVP9_REF_TYPES]
                      [RVP9_COEF_BANDS][RVP9_COEFF_CONTEXTS];
   unsigned tx8[2][2], tx16[2][3], tx32[2][4];
   unsigned skip[3][2];
   unsigned inter_mode[7][4];
   unsigned interp[4][3];
   unsigned intra_inter[4][2];
   unsigned comp_inter[5][2];
   unsigned single_ref[5][2][2];
   unsigned comp_ref[5][2];
   unsigned y_mode[4][10];
   unsigned uv_mode[10][10];
   unsigned partition[16][4];
   unsigned mv_joints[4];
   struct
   {
      unsigned sign[2], classes[11], class0[2], bits[10][2];
      unsigned class0_fp[2][4], fp[4];
      unsigned class0_hp[2], hp[2];
   } mv_comp[2];
} rvp9_counts;

typedef int32_t rvp9_tran;

typedef struct { int16_t row, col; } rvp9_mv;

typedef struct
{
   uint8_t sb_type;      /* block size 0..12                       */
   uint8_t mode;         /* y mode / inter mode (bmi[3] for <8x8)  */
   uint8_t uv_mode;
   uint8_t tx_size;
   uint8_t skip;
   uint8_t segment_id;
   uint8_t seg_id_predicted;  /* temporal seg-id prediction flag; feeds
                               * the above/left context of the next block */
   uint8_t bmodes[4];    /* sub-8x8 y modes / b inter modes        */
   int8_t  ref_frame[2]; /* 0=intra 1=last 2=golden 3=alt -1=none  */
   uint8_t interp_filter;
   rvp9_mv mv[2];        /* block MVs (== bmi[3] for sub-8x8)      */
   rvp9_mv bmv[4][2];    /* sub-8x8 MVs                            */
} rvp9_mi;

typedef struct
{
   int8_t  ref_frame[2];
   rvp9_mv mv[2];
} rvp9_mv_ref;

#define RVP9_FRAME_BUFS 10

typedef struct
{
   uint8_t *y, *u, *v;
   int      w, h;         /* crop dims */
   int      ys, uvs;      /* this picture's strides, in samples */
   int      bit_depth, subsampling_x, subsampling_y;
   int      ref_count;
   int      valid;
} rvp9_fb;

typedef struct
{
   rvp9_hdr hd;
   rvp9_frame_ctx fc;                /* working context             */
   rvp9_frame_ctx frame_ctxs[4];     /* persistent contexts         */
   int      frame_ctxs_init;
   rvp9_counts cnt;
   rvp9_br  r;                       /* tile bool decoder           */
   int      tx_mode;
   int      reference_mode;          /* 0 single 1 compound 2 select*/
   int      comp_fixed_ref, comp_var_ref[2];

   /* reference management */
   rvp9_fb  fbs[RVP9_FRAME_BUFS];
   int      ref_frame_map[8];        /* slot -> fb index, -1 empty  */
   int      new_fb;                  /* fb being decoded            */
   int      frame_refs[3];           /* LAST/GOLDEN/ALT -> fb index */

   /* prev-frame MV prediction */
   rvp9_mv_ref *prev_mvs;            /* last decoded frame's MVs    */
   rvp9_mv_ref *cur_mvs;
   int      use_prev_frame_mvs;
   int      last_w, last_h, last_show, last_intra_only, last_key;

   int      mi_cols, mi_rows;
   int      tile_col_start, tile_col_end;  /* current tile, mi units */
   rvp9_mi *mi;                      /* mi_rows * mi_cols, a block's at
                                      * its top left cell            */
   rvp9_mi **mi_grid;                /* each cell's block           */

   /* partition context (per mi col / row-within-SB) */
   uint8_t *above_seg;               /* mi_cols aligned to 8        */
   uint8_t  left_seg[8];

   /* entropy (token) context per plane, per 4x4 column/row */
   uint8_t *above_ctx[3];            /* aligned mi_cols * 2 entries */
   uint8_t  left_ctx[3][16];

   /* planes */
   uint8_t *buf_y, *buf_u, *buf_v;
   /* geometry the buffers above were sized for; every frame header can
    * change mi_cols/mi_rows, so this is what decides whether they still
    * fit */
   int      alloc_mi_cols, alloc_mi_rows;
   int      alloc_sx, alloc_sy;
   int      ys, uvs;
   int      yw, yh, uvw, uvh;        /* padded plane dims           */

   /* dequant per segment: [seg][0]=dc [1]=ac, per plane group      */
   int16_t  y_dq[8][2], uv_dq[8][2];

   /* cat6 escape token: probability pointer + extra-bit count for the
    * current frame's bit depth (14/16/18 bits for 8/10/12-bit). */
   const uint8_t *cat6_prob;
   int      cat6_bits;

   /* Coded sample depth (8/10/12), fixed for this decoder's sequence. */
   int      fb_bit_depth;

   /* Of the transform block being read: its coefficients' places, or'ed
    * together, and the sum of their sizes */
   unsigned coef_seen, coef_sum;
   int      max_blocks_wide, max_blocks_high;  /* token ctx trunc  */
   int      mb_to_right_edge, mb_to_bottom_edge; /* in 1/8 pel *8  */
   int      mb_to_left_edge, mb_to_top_edge;
   int      corrupted;
   int      lf_ref_deltas[4], lf_mode_deltas[2];   /* persistent */

   /* Segmentation state that outlives a frame.  The header struct is
    * wiped per frame, but a frame carrying seg_update_data == 0
    * inherits the previous frame's feature table, so the surviving
    * copy lives here (libvpx keeps it in cm->seg).  Reset by
    * rvp9_past_independence, exactly like the loop filter deltas. */
   int      seg_feature_enabled[RVP9_MAX_SEGMENTS][RVP9_SEG_LVL_MAX];
   int      seg_feature_data[RVP9_MAX_SEGMENTS][RVP9_SEG_LVL_MAX];
   int      seg_abs_delta;
   /* Segmentation maps, mi_cols * mi_rows bytes each: the one this
    * frame writes and the one the previous frame left behind (the
    * predictor for temporal_update and the source a frame without
    * seg_update_map copies forward).  Swapped after every decoded
    * frame while segmentation is enabled. */
   uint8_t *seg_map, *seg_map_prev;

   /* Tile-column threading (rvp9_set_tile_pool): the pool the extra
    * columns are decoded on, how many threads may share a frame, and
    * the per-thread shadows of this decoder - one rvp9_dec each, a
    * shallow copy taken at every frame so the frame-level state and
    * every buffer are shared and only the tile-local fields (bool
    * decoder, left contexts, scratch, counts, edges) are private.
    * NULL / 1 decodes every column on the calling thread. */
   void    *tile_pool;
   unsigned tile_threads;
   void    *shadows;                 /* (tile_threads - 1) rvp9_dec  */
   unsigned num_shadows;

   /* What is from here on is worked in within a block: a tile job's copy
    * of the decoder ends before it. dqcoeff is zero between blocks. */
   rvp9_tran dqcoeff[32 * 32];

   /* Reconstruction scratch, kept in the (heap-recommended) decoder
    * state rather than on the stack: several targets run decode on
    * 8 KiB thread stacks.  mc_scratch is the motion-compensation
    * edge-emulation buffer (worst case is a high-bit-depth path: a
    * 160x160 block of uint16 pixels, 50 KiB); iht_scratch holds the
    * inverse transform's row-pass output, and the residual;
    * coefficient decoding reuses it before each inverse transform. */
   uint16_t  mc_scratch[80 * 2 * 80 * 2];
   rvp9_tran iht_scratch[32 * 32];
   /* rvp9_convolve8's horizontal-pass intermediate; separate from
    * mc_scratch because both are live during edge-emulated MC. */
   uint16_t  convolve_scratch[64 * 135];
} rvp9_dec;

/* Decode one coded VP9 frame (one WebM block / IVF frame payload).
 * Returns 0 on success, 1 for show_existing_frame, negative on error.
 * On success *show_fb is the index into d->fbs of the frame to display
 * (-1 when the frame is not shown).  The visible picture is the top-left
 * fb->w x fb->h region of fb->y (stride fb->ys). Chroma dimensions are
 * (w + subsampling_x) >> subsampling_x and likewise for h/subsampling_y;
 * fb->uvs is the chroma stride. Strides count samples; samples occupy
 * one byte at depth 8, two bytes at depth 10/12. */
int rvp9_decode_frame(rvp9_dec *d, const uint8_t *data, size_t len,
      int *show_fb);

/* Decode the tile columns of each frame on up to @threads threads:
 * the calling thread takes the first column and @pool (an rthreads
 * tpool_t of at least threads - 1 threads) the rest, joined before
 * the loop filter. VP9 tile columns share nothing but the frame -
 * no entropy state, no intra or motion-vector neighbours cross a
 * column edge - so this changes when pixels are written, never what
 * they are. Frames coded as a single tile column decode as before.
 * NULL or threads <= 1 restores single-threaded decoding. The pool
 * is the caller's and must outlive every decode made while it is
 * set; the extra decoder state is freed by rvp9_free. */
void rvp9_set_tile_pool(rvp9_dec *d, void *pool, unsigned threads);

/* Release all buffers owned by the decoder.  The rvp9_dec itself is
 * caller-owned.  Safe on a zero-initialised or partially set-up state. */
void rvp9_free(rvp9_dec *d);

/* Acquire on the decode owner thread for a displayed software frame's Y
 * pointer. Its planes remain immutable across later decoding, geometry
 * changes and decoder free. Release each successful lease exactly once on
 * any thread. Returns NULL when the decoder does not own that picture. */
void *rvp9_retain_planes(const rvp9_dec *d, const uint8_t *y);
void rvp9_release_planes(void *owner);

RETRO_END_DECLS

#endif
