/* uint16 reconstruction template; included for each supported depth.
 * SPDX-License-Identifier: MIT */
#define RVP9_RECON_HBD   1
#define RVP9_PIXEL       uint16_t
#define RVP9_PXMAX       ((1 << RVP9_RECON_DEPTH) - 1)
#define RVP9_PXMID       (1 << (RVP9_RECON_DEPTH - 1))
#define RVP9_PXFILL(d, v, n) \
   do { RVP9_PIXEL *px_ = (d); size_t nx_ = (n); RVP9_PIXEL vx_ = (RVP9_PIXEL)(v); \
        while (nx_--) *px_++ = vx_; } while (0)
#define RVP9_PXCOPY(d, s, n) memcpy((d), (s), (n) * sizeof(RVP9_PIXEL))
#define RVP9_LF_F        int16_t
#define RVP9_LF_T(x)     ((int)(x) << (RVP9_RECON_DEPTH - 8))
#define RVP9_LF_CLAMP_MIN (-(1 << (RVP9_RECON_DEPTH - 1)))
#define RVP9_LF_CLAMP_MAX ((1 << (RVP9_RECON_DEPTH - 1)) - 1)
#define RVP9_LF_PS(v)    ((RVP9_LF_F)((int)(v) - (1 << (RVP9_RECON_DEPTH - 1))))
#define RVP9_LF_UNPS(x)  ((RVP9_PIXEL)(rvp9_signed_char_clamp(x) + (1 << (RVP9_RECON_DEPTH - 1))))
#define rvp9_lf_absdiff RVP9_DEPTH_FN(rvp9_lf_absdiff)
#define rvp9_lf_absdiff_n RVP9_DEPTH_FN(rvp9_lf_absdiff_n)
#define rvp9_lf_clampv RVP9_DEPTH_FN(rvp9_lf_clampv)
#define rvp9_lf_clampv_n RVP9_DEPTH_FN(rvp9_lf_clampv_n)
#define rvp9_lf_transpose8x8_hbd RVP9_DEPTH_FN(rvp9_lf_transpose8x8_hbd)
#define rvp9_lf_transpose8x8_hbd_n RVP9_DEPTH_FN(rvp9_lf_transpose8x8_hbd_n)
#define rvp9_lpf_horizontal_16_hbd_neon RVP9_DEPTH_FN(rvp9_lpf_horizontal_16_hbd_neon)
#define rvp9_lpf_horizontal_16_hbd_sse2 RVP9_DEPTH_FN(rvp9_lpf_horizontal_16_hbd_sse2)
#define rvp9_lpf_horizontal_4_hbd_neon RVP9_DEPTH_FN(rvp9_lpf_horizontal_4_hbd_neon)
#define rvp9_lpf_horizontal_4_hbd_sse2 RVP9_DEPTH_FN(rvp9_lpf_horizontal_4_hbd_sse2)
#define rvp9_lpf_horizontal_8_hbd_neon RVP9_DEPTH_FN(rvp9_lpf_horizontal_8_hbd_neon)
#define rvp9_lpf_horizontal_8_hbd_sse2 RVP9_DEPTH_FN(rvp9_lpf_horizontal_8_hbd_sse2)
#define rvp9_lpf_vertical_16_hbd_neon RVP9_DEPTH_FN(rvp9_lpf_vertical_16_hbd_neon)
#define rvp9_lpf_vertical_16_hbd_sse2 RVP9_DEPTH_FN(rvp9_lpf_vertical_16_hbd_sse2)
#define rvp9_lpf_vertical_4_hbd_neon RVP9_DEPTH_FN(rvp9_lpf_vertical_4_hbd_neon)
#define rvp9_lpf_vertical_4_hbd_sse2 RVP9_DEPTH_FN(rvp9_lpf_vertical_4_hbd_sse2)
#define rvp9_lpf_vertical_8_hbd_neon RVP9_DEPTH_FN(rvp9_lpf_vertical_8_hbd_neon)
#define rvp9_lpf_vertical_8_hbd_sse2 RVP9_DEPTH_FN(rvp9_lpf_vertical_8_hbd_sse2)
#define rvp9_above_block_mode RVP9_DEPTH_FN(rvp9_above_block_mode)
#define rvp9_above_pred_mask RVP9_DEPTH_FN(rvp9_above_pred_mask)
#define rvp9_above_pred_mask_uv RVP9_DEPTH_FN(rvp9_above_pred_mask_uv)
#define rvp9_above_txf_mask RVP9_DEPTH_FN(rvp9_above_txf_mask)
#define rvp9_above_txf_mask_uv RVP9_DEPTH_FN(rvp9_above_txf_mask_uv)
#define rvp9_add_residual RVP9_DEPTH_FN(rvp9_add_residual)
#define rvp9_adjust_mask RVP9_DEPTH_FN(rvp9_adjust_mask)
#define rvp9_assign_mv RVP9_DEPTH_FN(rvp9_assign_mv)
#define rvp9_average_split_mvs RVP9_DEPTH_FN(rvp9_average_split_mvs)
#define rvp9_build_inter_pred RVP9_DEPTH_FN(rvp9_build_inter_pred)
#define rvp9_build_intra RVP9_DEPTH_FN(rvp9_build_intra)
#define rvp9_build_masks RVP9_DEPTH_FN(rvp9_build_masks)
#define rvp9_build_mc_border RVP9_DEPTH_FN(rvp9_build_mc_border)
#define rvp9_build_y_mask RVP9_DEPTH_FN(rvp9_build_y_mask)
#define rvp9_clamp RVP9_DEPTH_FN(rvp9_clamp)
#define rvp9_clip8 RVP9_DEPTH_FN(rvp9_clip8)
#define rvp9_convolve8 RVP9_DEPTH_FN(rvp9_convolve8)
#define rvp9_convolve_hbd RVP9_DEPTH_FN(rvp9_convolve_hbd)
#define rvp9_convolve_hbd_row RVP9_DEPTH_FN(rvp9_convolve_hbd_row)
#define rvp9_convolve_horiz RVP9_DEPTH_FN(rvp9_convolve_horiz)
#define rvp9_convolve_vert RVP9_DEPTH_FN(rvp9_convolve_vert)
#define rvp9_d117_predictor RVP9_DEPTH_FN(rvp9_d117_predictor)
#define rvp9_d117_predictor_4x4 RVP9_DEPTH_FN(rvp9_d117_predictor_4x4)
#define rvp9_d135_predictor RVP9_DEPTH_FN(rvp9_d135_predictor)
#define rvp9_d135_predictor_4x4 RVP9_DEPTH_FN(rvp9_d135_predictor_4x4)
#define rvp9_d153_predictor RVP9_DEPTH_FN(rvp9_d153_predictor)
#define rvp9_d153_predictor_4x4 RVP9_DEPTH_FN(rvp9_d153_predictor_4x4)
#define rvp9_d207_predictor RVP9_DEPTH_FN(rvp9_d207_predictor)
#define rvp9_d207_predictor_4x4 RVP9_DEPTH_FN(rvp9_d207_predictor_4x4)
#define rvp9_d45_predictor RVP9_DEPTH_FN(rvp9_d45_predictor)
#define rvp9_d45_predictor_4x4 RVP9_DEPTH_FN(rvp9_d45_predictor_4x4)
#define rvp9_d63_predictor RVP9_DEPTH_FN(rvp9_d63_predictor)
#define rvp9_d63_predictor_4x4 RVP9_DEPTH_FN(rvp9_d63_predictor_4x4)
#define rvp9_dc_128_predictor RVP9_DEPTH_FN(rvp9_dc_128_predictor)
#define rvp9_dc_left_predictor RVP9_DEPTH_FN(rvp9_dc_left_predictor)
#define rvp9_dc_predictor RVP9_DEPTH_FN(rvp9_dc_predictor)
#define rvp9_dc_top_predictor RVP9_DEPTH_FN(rvp9_dc_top_predictor)
#define rvp9_decode_block RVP9_DEPTH_FN(rvp9_decode_block)
#define rvp9_decode_frame_impl RVP9_DEPTH_FN(rvp9_decode_frame_impl)
#define rvp9_decode_partition RVP9_DEPTH_FN(rvp9_decode_partition)
#define rvp9_decode_tile_cols RVP9_DEPTH_FN(rvp9_decode_tile_cols)
#define rvp9_tile_job_run RVP9_DEPTH_FN(rvp9_tile_job_run)
#define rvp9_extend_modes RVP9_DEPTH_FN(rvp9_extend_modes)
#define rvp9_filter16 RVP9_DEPTH_FN(rvp9_filter16)
#define rvp9_filter4 RVP9_DEPTH_FN(rvp9_filter4)
#define rvp9_filter8 RVP9_DEPTH_FN(rvp9_filter8)
#define rvp9_filter_horiz_line RVP9_DEPTH_FN(rvp9_filter_horiz_line)
#define rvp9_filter_mask RVP9_DEPTH_FN(rvp9_filter_mask)
#define rvp9_filter_chroma RVP9_DEPTH_FN(rvp9_filter_chroma)
#define rvp9_filter_sb RVP9_DEPTH_FN(rvp9_filter_sb)
#define rvp9_filter_vert_line RVP9_DEPTH_FN(rvp9_filter_vert_line)
#define rvp9_flat_mask4 RVP9_DEPTH_FN(rvp9_flat_mask4)
#define rvp9_flat_mask5 RVP9_DEPTH_FN(rvp9_flat_mask5)
#define rvp9_get_mode_context RVP9_DEPTH_FN(rvp9_get_mode_context)
#define rvp9_get_y_mode RVP9_DEPTH_FN(rvp9_get_y_mode)
#define rvp9_h_predictor RVP9_DEPTH_FN(rvp9_h_predictor)
#define rvp9_hev_mask RVP9_DEPTH_FN(rvp9_hev_mask)
#define rvp9_iht_add RVP9_DEPTH_FN(rvp9_iht_add)
#define rvp9_inter_predict RVP9_DEPTH_FN(rvp9_inter_predict)
#define rvp9_iwht4x4_add RVP9_DEPTH_FN(rvp9_iwht4x4_add)
#define rvp9_left_block_mode RVP9_DEPTH_FN(rvp9_left_block_mode)
#define rvp9_left_pred_mask RVP9_DEPTH_FN(rvp9_left_pred_mask)
#define rvp9_left_pred_mask_uv RVP9_DEPTH_FN(rvp9_left_pred_mask_uv)
#define rvp9_left_txf_mask RVP9_DEPTH_FN(rvp9_left_txf_mask)
#define rvp9_left_txf_mask_uv RVP9_DEPTH_FN(rvp9_left_txf_mask_uv)
#define rvp9_lf_absd8 RVP9_DEPTH_FN(rvp9_lf_absd8)
#define rvp9_lf_blend8 RVP9_DEPTH_FN(rvp9_lf_blend8)
#define rvp9_lf_filter16_neon RVP9_DEPTH_FN(rvp9_lf_filter16_neon)
#define rvp9_lf_filter16_sse2 RVP9_DEPTH_FN(rvp9_lf_filter16_sse2)
#define rvp9_lf_filter4_neon RVP9_DEPTH_FN(rvp9_lf_filter4_neon)
#define rvp9_lf_filter4_sse2 RVP9_DEPTH_FN(rvp9_lf_filter4_sse2)
#define rvp9_lf_filter8_neon RVP9_DEPTH_FN(rvp9_lf_filter8_neon)
#define rvp9_lf_filter8_sse2 RVP9_DEPTH_FN(rvp9_lf_filter8_sse2)
#define rvp9_lf_flat4_neon RVP9_DEPTH_FN(rvp9_lf_flat4_neon)
#define rvp9_lf_flat4_sse2 RVP9_DEPTH_FN(rvp9_lf_flat4_sse2)
#define rvp9_lf_init RVP9_DEPTH_FN(rvp9_lf_init)
#define rvp9_lf_le8 RVP9_DEPTH_FN(rvp9_lf_le8)
#define rvp9_lf_mask_hev_neon RVP9_DEPTH_FN(rvp9_lf_mask_hev_neon)
#define rvp9_lf_mask_hev_sse2 RVP9_DEPTH_FN(rvp9_lf_mask_hev_sse2)
#define rvp9_lf_r3 RVP9_DEPTH_FN(rvp9_lf_r3)
#define rvp9_lf_r3_neon RVP9_DEPTH_FN(rvp9_lf_r3_neon)
#define rvp9_lf_r4 RVP9_DEPTH_FN(rvp9_lf_r4)
#define rvp9_lf_r4_neon RVP9_DEPTH_FN(rvp9_lf_r4_neon)
#define rvp9_lf_transpose8x8 RVP9_DEPTH_FN(rvp9_lf_transpose8x8)
#define rvp9_lf_transpose8x8_neon RVP9_DEPTH_FN(rvp9_lf_transpose8x8_neon)
#define rvp9_loop_filter_frame RVP9_DEPTH_FN(rvp9_loop_filter_frame)
#define rvp9_lpf_horizontal_16 RVP9_DEPTH_FN(rvp9_lpf_horizontal_16)
#define rvp9_lpf_horizontal_16_neon RVP9_DEPTH_FN(rvp9_lpf_horizontal_16_neon)
#define rvp9_lpf_horizontal_16_sse2 RVP9_DEPTH_FN(rvp9_lpf_horizontal_16_sse2)
#define rvp9_lpf_horizontal_4 RVP9_DEPTH_FN(rvp9_lpf_horizontal_4)
#define rvp9_lpf_horizontal_4_neon RVP9_DEPTH_FN(rvp9_lpf_horizontal_4_neon)
#define rvp9_lpf_horizontal_4_sse2 RVP9_DEPTH_FN(rvp9_lpf_horizontal_4_sse2)
#define rvp9_lpf_horizontal_8 RVP9_DEPTH_FN(rvp9_lpf_horizontal_8)
#define rvp9_lpf_horizontal_8_neon RVP9_DEPTH_FN(rvp9_lpf_horizontal_8_neon)
#define rvp9_lpf_horizontal_8_sse2 RVP9_DEPTH_FN(rvp9_lpf_horizontal_8_sse2)
#define rvp9_lpf_vertical_16 RVP9_DEPTH_FN(rvp9_lpf_vertical_16)
#define rvp9_lpf_vertical_16_neon RVP9_DEPTH_FN(rvp9_lpf_vertical_16_neon)
#define rvp9_lpf_vertical_16_sse2 RVP9_DEPTH_FN(rvp9_lpf_vertical_16_sse2)
#define rvp9_lpf_vertical_4 RVP9_DEPTH_FN(rvp9_lpf_vertical_4)
#define rvp9_lpf_vertical_4_neon RVP9_DEPTH_FN(rvp9_lpf_vertical_4_neon)
#define rvp9_lpf_vertical_4_sse2 RVP9_DEPTH_FN(rvp9_lpf_vertical_4_sse2)
#define rvp9_lpf_vertical_8 RVP9_DEPTH_FN(rvp9_lpf_vertical_8)
#define rvp9_lpf_vertical_8_neon RVP9_DEPTH_FN(rvp9_lpf_vertical_8_neon)
#define rvp9_lpf_vertical_8_sse2 RVP9_DEPTH_FN(rvp9_lpf_vertical_8_sse2)
#define rvp9_mb_lpf_horizontal_edge_w RVP9_DEPTH_FN(rvp9_mb_lpf_horizontal_edge_w)
#define rvp9_mb_lpf_vertical_edge_w RVP9_DEPTH_FN(rvp9_mb_lpf_vertical_edge_w)
#define rvp9_mode_lf_lut RVP9_DEPTH_FN(rvp9_mode_lf_lut)
#define rvp9_read_inter_block_mode RVP9_DEPTH_FN(rvp9_read_inter_block_mode)
#define rvp9_read_inter_mode RVP9_DEPTH_FN(rvp9_read_inter_mode)
#define rvp9_read_intra_mode RVP9_DEPTH_FN(rvp9_read_intra_mode)
#define rvp9_read_ref_frames RVP9_DEPTH_FN(rvp9_read_ref_frames)
#define rvp9_read_tx_size RVP9_DEPTH_FN(rvp9_read_tx_size)
#define rvp9_setup_mask RVP9_DEPTH_FN(rvp9_setup_mask)
#define rvp9_signed_char_clamp RVP9_DEPTH_FN(rvp9_signed_char_clamp)
#define rvp9_size_group RVP9_DEPTH_FN(rvp9_size_group)
#define rvp9_size_mask RVP9_DEPTH_FN(rvp9_size_mask)
#define rvp9_size_mask_uv RVP9_DEPTH_FN(rvp9_size_mask_uv)
#define rvp9_tm_predictor RVP9_DEPTH_FN(rvp9_tm_predictor)
#define rvp9_v_predictor RVP9_DEPTH_FN(rvp9_v_predictor)
#define RVP9_RECON_PART 1
#include "rvp9_recon.inc"
#undef RVP9_RECON_PART
#define RVP9_RECON_PART 2
#include "rvp9_recon.inc"
#undef RVP9_RECON_PART
#define RVP9_RECON_PART 3
#include "rvp9_recon.inc"
#undef RVP9_RECON_PART
#define RVP9_RECON_PART 4
#include "rvp9_recon.inc"
#undef RVP9_RECON_PART
#undef rvp9_lf_absdiff
#undef rvp9_lf_absdiff_n
#undef rvp9_lf_clampv
#undef rvp9_lf_clampv_n
#undef rvp9_lf_transpose8x8_hbd
#undef rvp9_lf_transpose8x8_hbd_n
#undef rvp9_lpf_horizontal_16_hbd_neon
#undef rvp9_lpf_horizontal_16_hbd_sse2
#undef rvp9_lpf_horizontal_4_hbd_neon
#undef rvp9_lpf_horizontal_4_hbd_sse2
#undef rvp9_lpf_horizontal_8_hbd_neon
#undef rvp9_lpf_horizontal_8_hbd_sse2
#undef rvp9_lpf_vertical_16_hbd_neon
#undef rvp9_lpf_vertical_16_hbd_sse2
#undef rvp9_lpf_vertical_4_hbd_neon
#undef rvp9_lpf_vertical_4_hbd_sse2
#undef rvp9_lpf_vertical_8_hbd_neon
#undef rvp9_lpf_vertical_8_hbd_sse2
#undef rvp9_above_block_mode
#undef rvp9_above_pred_mask
#undef rvp9_above_pred_mask_uv
#undef rvp9_above_txf_mask
#undef rvp9_above_txf_mask_uv
#undef rvp9_add_residual
#undef rvp9_adjust_mask
#undef rvp9_assign_mv
#undef rvp9_average_split_mvs
#undef rvp9_build_inter_pred
#undef rvp9_build_intra
#undef rvp9_build_masks
#undef rvp9_build_mc_border
#undef rvp9_build_y_mask
#undef rvp9_clamp
#undef rvp9_clip8
#undef rvp9_convolve8
#undef rvp9_convolve_hbd
#undef rvp9_convolve_hbd_row
#undef rvp9_convolve_horiz
#undef rvp9_convolve_vert
#undef rvp9_d117_predictor
#undef rvp9_d117_predictor_4x4
#undef rvp9_d135_predictor
#undef rvp9_d135_predictor_4x4
#undef rvp9_d153_predictor
#undef rvp9_d153_predictor_4x4
#undef rvp9_d207_predictor
#undef rvp9_d207_predictor_4x4
#undef rvp9_d45_predictor
#undef rvp9_d45_predictor_4x4
#undef rvp9_d63_predictor
#undef rvp9_d63_predictor_4x4
#undef rvp9_dc_128_predictor
#undef rvp9_dc_left_predictor
#undef rvp9_dc_predictor
#undef rvp9_dc_top_predictor
#undef rvp9_decode_block
#undef rvp9_decode_frame_impl
#undef rvp9_decode_partition
#undef rvp9_decode_tile_cols
#undef rvp9_tile_job_run
#undef rvp9_extend_modes
#undef rvp9_filter16
#undef rvp9_filter4
#undef rvp9_filter8
#undef rvp9_filter_horiz_line
#undef rvp9_filter_mask
#undef rvp9_filter_chroma
#undef rvp9_filter_sb
#undef rvp9_filter_vert_line
#undef rvp9_flat_mask4
#undef rvp9_flat_mask5
#undef rvp9_get_mode_context
#undef rvp9_get_y_mode
#undef rvp9_h_predictor
#undef rvp9_hev_mask
#undef rvp9_iht_add
#undef rvp9_inter_predict
#undef rvp9_iwht4x4_add
#undef rvp9_left_block_mode
#undef rvp9_left_pred_mask
#undef rvp9_left_pred_mask_uv
#undef rvp9_left_txf_mask
#undef rvp9_left_txf_mask_uv
#undef rvp9_lf_absd8
#undef rvp9_lf_blend8
#undef rvp9_lf_filter16_neon
#undef rvp9_lf_filter16_sse2
#undef rvp9_lf_filter4_neon
#undef rvp9_lf_filter4_sse2
#undef rvp9_lf_filter8_neon
#undef rvp9_lf_filter8_sse2
#undef rvp9_lf_flat4_neon
#undef rvp9_lf_flat4_sse2
#undef rvp9_lf_init
#undef rvp9_lf_le8
#undef rvp9_lf_mask_hev_neon
#undef rvp9_lf_mask_hev_sse2
#undef rvp9_lf_r3
#undef rvp9_lf_r3_neon
#undef rvp9_lf_r4
#undef rvp9_lf_r4_neon
#undef rvp9_lf_transpose8x8
#undef rvp9_lf_transpose8x8_neon
#undef rvp9_loop_filter_frame
#undef rvp9_lpf_horizontal_16
#undef rvp9_lpf_horizontal_16_neon
#undef rvp9_lpf_horizontal_16_sse2
#undef rvp9_lpf_horizontal_4
#undef rvp9_lpf_horizontal_4_neon
#undef rvp9_lpf_horizontal_4_sse2
#undef rvp9_lpf_horizontal_8
#undef rvp9_lpf_horizontal_8_neon
#undef rvp9_lpf_horizontal_8_sse2
#undef rvp9_lpf_vertical_16
#undef rvp9_lpf_vertical_16_neon
#undef rvp9_lpf_vertical_16_sse2
#undef rvp9_lpf_vertical_4
#undef rvp9_lpf_vertical_4_neon
#undef rvp9_lpf_vertical_4_sse2
#undef rvp9_lpf_vertical_8
#undef rvp9_lpf_vertical_8_neon
#undef rvp9_lpf_vertical_8_sse2
#undef rvp9_mb_lpf_horizontal_edge_w
#undef rvp9_mb_lpf_vertical_edge_w
#undef rvp9_mode_lf_lut
#undef rvp9_read_inter_block_mode
#undef rvp9_read_inter_mode
#undef rvp9_read_intra_mode
#undef rvp9_read_ref_frames
#undef rvp9_read_tx_size
#undef rvp9_setup_mask
#undef rvp9_signed_char_clamp
#undef rvp9_size_group
#undef rvp9_size_mask
#undef rvp9_size_mask_uv
#undef rvp9_tm_predictor
#undef rvp9_v_predictor
#undef RVP9_RECON_HBD
#undef RVP9_PIXEL
#undef RVP9_PXMAX
#undef RVP9_PXMID
#undef RVP9_PXFILL
#undef RVP9_PXCOPY
#undef RVP9_LF_F
#undef RVP9_LF_T
#undef RVP9_LF_CLAMP_MIN
#undef RVP9_LF_CLAMP_MAX
#undef RVP9_LF_PS
#undef RVP9_LF_UNPS
