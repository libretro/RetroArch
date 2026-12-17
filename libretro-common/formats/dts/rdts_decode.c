/*
 * rdts_decode.c, adapted from libdca parse.c
 * Copyright (C) 2004 Gildas Bazin <gbazin@videolan.org>
 * Copyright (C) 2026 The RetroArch team
 *
 * This file is part of libdca, a free DTS Coherent Acoustics stream decoder.
 * See http://www.videolan.org/developers/libdca.html for updates.
 *
 * libdca is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * libdca is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the
 * Free Software Foundation, Inc.,
 * 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
 */

/* Optional native DTS core PCM decoder (HAVE_RDTS_DECODER).
 * GPL-2.0-or-later: includes libdca synthesis and codebooks, independently
 * of the MIT-licensed frame parser. See libdca/COPYING and libdca/README.md.
 *
 * What it implements: core layouts with up to five primary channels and
 * LFE, all four 14/16-bit endian packings, scalar/Huffman/block quantizers,
 * ADPCM prediction, high-frequency VQ, transients, joint-intensity coding,
 * sum/difference stereo,
 * 32-band QMF and LFE FIR.
 * Packed input is borrowed through a bounded reader, without repacking.
 *
 * What it does not implement: layouts beyond 5.1, extension synthesis (ES/X96/HD), CRC verification,
 * partial 256-sample blocks, final deficit samples, dynamic-range control
 * or dialogue normalization.
 * Extension payloads are
 * ignored for core-only PCM; unsupported core tools fail.
 */

#include <stddef.h>
#include "rdts_output.h"
#include "../audio_pcm.h"
#include <retro_inline.h>

#include <stdlib.h>
#include <string.h>
#include <inttypes.h>

#include <math.h>

#ifndef RDTS_NATIVE_PI
#define RDTS_NATIVE_PI 3.1415926535897932384626433832795029
#endif

#include "libdca/dca.h"
#include "libdca/dca_internal.h"
#include "libdca/bitstream.h"

static const uint8_t rdts_native_dca_channels[] = {1,2,2,2,2,3,3,4,4,5,6,6,6,7,8,8};
#include "libdca/tables_huffman.h"
#include "libdca/tables_quantization.h"
#include "libdca/tables_adpcm.h"
#include "libdca/tables_fir.h"
#include "libdca/tables_vq.h"
#include "libdca/tables_joint.h"

/* #define DEBUG */

static int rdts_native_decode_blockcode (int code, int levels, int *values);

static void rdts_native_qmf_32_subbands (rdts_native_state_t * state, int chans,
                             double samples_in[32][8], rdts_native_sample_t *samples_out);

static void rdts_native_lfe_interpolation_fir (int nDecimationSelect, int nNumDeciSample,
                                   double *samples_in, rdts_native_sample_t *samples_out,
                                   rdts_native_sample_t bias);

static void rdts_native_pre_calc_cosmod( rdts_native_state_t * state );

static rdts_native_state_t * rdts_native_dca_init(void)
{
    rdts_native_state_t *state = (rdts_native_state_t*)calloc(1, sizeof(*state));
    if (state) rdts_native_pre_calc_cosmod(state);
    return state;
}

static int rdts_native_dca_frame (rdts_native_state_t * state, const uint8_t * buf, int * flags,
               rdts_native_level_t * level, rdts_native_sample_t bias)
{
    int i, j;
    static const float rdts_native_adj_table[] = { 1.0, 1.1250, 1.2500, 1.4375 };

    rdts_native_dca_bitstream_init (state, buf, state->word_mode, state->bigendian_mode);

    /* Sync code */
    rdts_native_bitstream_get (state, 32);

    /* Frame header */
    state->frame_type = rdts_native_bitstream_get (state, 1);
    state->samples_deficit = rdts_native_bitstream_get (state, 5) + 1;
    state->crc_present = rdts_native_bitstream_get (state, 1);
    state->sample_blocks = rdts_native_bitstream_get (state, 7) + 1;
    state->frame_size = rdts_native_bitstream_get (state, 14) + 1;
    state->amode = rdts_native_bitstream_get (state, 6);
    state->sample_rate = rdts_native_bitstream_get (state, 4);
    state->bit_rate = rdts_native_bitstream_get (state, 5);

    state->downmix = rdts_native_bitstream_get (state, 1);
    state->dynrange = rdts_native_bitstream_get (state, 1);
    state->timestamp = rdts_native_bitstream_get (state, 1);
    state->aux_data = rdts_native_bitstream_get (state, 1);
    state->hdcd = rdts_native_bitstream_get (state, 1);
    state->ext_descr = rdts_native_bitstream_get (state, 3);
    state->ext_coding = rdts_native_bitstream_get (state, 1);
    state->aspf = rdts_native_bitstream_get (state, 1);
    state->lfe = rdts_native_bitstream_get (state, 2);
    state->predictor_history = rdts_native_bitstream_get (state, 1);

    /* TODO: check CRC */
    if (state->crc_present) state->header_crc = rdts_native_bitstream_get (state, 16);

    state->multirate_inter = rdts_native_bitstream_get (state, 1);
    state->version = rdts_native_bitstream_get (state, 4);
    state->copy_history = rdts_native_bitstream_get (state, 2);
    state->source_pcm_res = rdts_native_bitstream_get (state, 3);
    state->front_sum = rdts_native_bitstream_get (state, 1);
    state->surround_sum = rdts_native_bitstream_get (state, 1);
    state->dialog_norm = rdts_native_bitstream_get (state, 4);

    /* FIME: channels mixing levels */
    state->clev = state->slev = 1;
    state->output = state->amode | (state->lfe ? DCA_LFE : 0);
    *flags = state->output;

    state->dynrng = state->level = (*level * 2);
    state->bias = bias;
    state->dynrnge = 1;
    state->dynrngcall = NULL;


    /* Primary audio coding header */
    state->subframes = rdts_native_bitstream_get (state, 4) + 1;

    if (state->subframes > DCA_SUBFRAMES_MAX)
        return 1;

    state->prim_channels = rdts_native_bitstream_get (state, 3) + 1;

    if (state->prim_channels > DCA_PRIM_CHANNELS_MAX)
        return 1;


    for (i = 0; i < state->prim_channels; i++)
    {
        state->subband_activity[i] = rdts_native_bitstream_get (state, 5) + 2;
        if (state->subband_activity[i] > DCA_SUBBANDS)
            return 1;
    }
    for (i = 0; i < state->prim_channels; i++)
    {
        state->vq_start_subband[i] = rdts_native_bitstream_get (state, 5) + 1;
        if (state->vq_start_subband[i] > DCA_SUBBANDS)
            state->vq_start_subband[i] = DCA_SUBBANDS;
    }
    for (i = 0; i < state->prim_channels; i++)
    {
        state->joint_intensity[i] = rdts_native_bitstream_get (state, 3);
        if (state->joint_intensity[i] > i) return 1; /* source must precede target */
    }
    for (i = 0; i < state->prim_channels; i++)
    {
        state->transient_huffman[i] = rdts_native_bitstream_get (state, 2);
    }
    for (i = 0; i < state->prim_channels; i++)
    {
        state->scalefactor_huffman[i] = rdts_native_bitstream_get (state, 3);
        if (state->scalefactor_huffman[i] > 6) return 1;
    }
    for (i = 0; i < state->prim_channels; i++)
    {
        state->bitalloc_huffman[i] = rdts_native_bitstream_get (state, 3);
        /* There might be a way not to trash the whole frame, but for
         * now we must bail out or we will buffer overflow later. */
        if (state->bitalloc_huffman[i] == 7)
            return 1;
    }

    /* Get codebooks quantization indexes */
    for (i = 0; i < state->prim_channels; i++)
    {
        state->quant_index_huffman[i][0] = 0; /* Not transmitted */
        state->quant_index_huffman[i][1] = rdts_native_bitstream_get (state, 1);
    }
    for (j = 2; j < 6; j++)
        for (i = 0; i < state->prim_channels; i++)
            state->quant_index_huffman[i][j] = rdts_native_bitstream_get (state, 2);
    for (j = 6; j < 11; j++)
        for (i = 0; i < state->prim_channels; i++)
            state->quant_index_huffman[i][j] = rdts_native_bitstream_get (state, 3);
    for (j = 11; j < 27; j++)
        for (i = 0; i < state->prim_channels; i++)
            state->quant_index_huffman[i][j] = 0; /* Not transmitted */


    /* Get scale factor adjustment */
    for (j = 0; j < DCA_ABITS_MAX; j++)
    {
        for (i = 0; i < state->prim_channels; i++)
            state->scalefactor_adj[i][j] = 1;
    }
    for (i = 0; i < state->prim_channels; i++)
    {
        if (state->quant_index_huffman[i][1] == 0)
        {
            /* Transmitted only if quant_index_huffman=0 (Huffman code used) */
            state->scalefactor_adj[i][1] = rdts_native_adj_table[rdts_native_bitstream_get (state, 2)];
        }
    }
    for (j = 2; j < 6; j++)
        for (i = 0; i < state->prim_channels; i++)
            if (state->quant_index_huffman[i][j] < 3)
            {
                /* Transmitted only if quant_index_huffman < 3 */
                state->scalefactor_adj[i][j] =
                    rdts_native_adj_table[rdts_native_bitstream_get (state, 2)];
            }
    for (j = 6; j < 11; j++)
        for (i = 0; i < state->prim_channels; i++)
            if (state->quant_index_huffman[i][j] < 7)
            {
                /* Transmitted only if quant_index_huffman < 7 */
                state->scalefactor_adj[i][j] =
                    rdts_native_adj_table[rdts_native_bitstream_get (state, 2)];
            }


    if (state->crc_present)
    {
        /* Audio header CRC check */
        rdts_native_bitstream_get (state, 16);
    }

    state->current_subframe = 0;
    state->current_subsubframe = 0;

    return 0;
}

static int rdts_native_dca_subframe_header (rdts_native_state_t * state)
{
    /* Primary audio coding side information */
    int j, k;

    /* Subsubframe count */
    state->subsubframes = rdts_native_bitstream_get (state, 2) + 1;

    /* Partial subsubframe sample count */
    state->partial_samples = rdts_native_bitstream_get (state, 3);

    /* Get prediction mode for each subband */
    for (j = 0; j < state->prim_channels; j++)
    {
        for (k = 0; k < state->subband_activity[j]; k++)
            state->prediction_mode[j][k] = rdts_native_bitstream_get (state, 1);
    }

    /* Get prediction codebook */
    for (j = 0; j < state->prim_channels; j++)
    {
        for (k = 0; k < state->subband_activity[j]; k++)
        {
            if (state->prediction_mode[j][k] > 0)
            {
                /* (Prediction coefficient VQ address) */
                state->prediction_vq[j][k] = rdts_native_bitstream_get (state, 12);
            }
        }
    }

    /* Bit allocation index */
    for (j = 0; j < state->prim_channels; j++)
    {
        for (k = 0; k < state->vq_start_subband[j]; k++)
        {
            if (state->bitalloc_huffman[j] == 6)
                state->bitalloc[j][k] = rdts_native_bitstream_get (state, 5);
            else if (state->bitalloc_huffman[j] == 5)
                state->bitalloc[j][k] = rdts_native_bitstream_get (state, 4);
            else
            {
                state->bitalloc[j][k] = rdts_native_InverseQ (state,
                    rdts_native_bitalloc_12[state->bitalloc_huffman[j]]);
            }

            if (state->bitalloc[j][k] < 0 || state->bitalloc[j][k] > 26)
            {
                /* reported through the decode result */
                return -1;
            }
        }

    }

    /* Transition mode */
    for (j = 0; j < state->prim_channels; j++)
    {
        for (k = 0; k < state->subband_activity[j]; k++)
        {
            state->transition_mode[j][k] = 0;
            if (state->subsubframes > 1 &&
                k < state->vq_start_subband[j] &&
                state->bitalloc[j][k] > 0)
            {
                /* rdts_native_tmode cannot overflow since transient_huffman[j] < 4 */
                state->transition_mode[j][k] = rdts_native_InverseQ (state,
                    rdts_native_tmode[state->transient_huffman[j]]);
            }
        }
    }

    /* Scale factors */
    for (j = 0; j < state->prim_channels; j++)
    {
        const int *scale_table;
        int scale_sum;

        for (k = 0; k < state->subband_activity[j]; k++)
        {
            state->scale_factor[j][k][0] = 0;
            state->scale_factor[j][k][1] = 0;
        }

        if (state->scalefactor_huffman[j] == 6)
            scale_table = rdts_native_scale_factor_quant7;
        else
            scale_table = rdts_native_scale_factor_quant6;

        /* When huffman coded, only the difference is encoded */
        scale_sum = 0;

        for (k = 0; k < state->subband_activity[j]; k++)
        {
            if (k >= state->vq_start_subband[j] || state->bitalloc[j][k] > 0)
            {
                if (state->scalefactor_huffman[j] < 5)
                {
                    /* huffman encoded */
                    scale_sum += rdts_native_InverseQ (state,
                        rdts_native_scales_129[state->scalefactor_huffman[j]]);
                }
                else if (state->scalefactor_huffman[j] == 5)
                {
                    scale_sum = rdts_native_bitstream_get (state, 6);
                }
                else if (state->scalefactor_huffman[j] == 6)
                {
                    scale_sum = rdts_native_bitstream_get (state, 7);
                }

                if (scale_sum < 0 || scale_sum >= (state->scalefactor_huffman[j] == 6 ? 128 : 64)) return -1;
                state->scale_factor[j][k][0] = scale_table[scale_sum];
            }

            if (k < state->vq_start_subband[j] && state->transition_mode[j][k])
            {
                /* Get second scale factor */
                if (state->scalefactor_huffman[j] < 5)
                {
                    /* huffman encoded */
                    scale_sum += rdts_native_InverseQ (state,
                        rdts_native_scales_129[state->scalefactor_huffman[j]]);
                }
                else if (state->scalefactor_huffman[j] == 5)
                {
                    scale_sum = rdts_native_bitstream_get (state, 6);
                }
                else if (state->scalefactor_huffman[j] == 6)
                {
                    scale_sum = rdts_native_bitstream_get (state, 7);
                }

                if (scale_sum < 0 || scale_sum >= (state->scalefactor_huffman[j] == 6 ? 128 : 64)) return -1;
                state->scale_factor[j][k][1] = scale_table[scale_sum];
            }
        }

    }

    /* Joint subband scale factor codebook select */
    for (j = 0; j < state->prim_channels; j++)
    {
        /* Transmitted only if joint subband coding enabled */
        if (state->joint_intensity[j] > 0)
        {
            state->joint_huff[j] = rdts_native_bitstream_get (state, 3);
            if (state->joint_huff[j] > 6) return -1;
        }
    }

    /* Scale factors for joint subband coding */
    for (j = 0; j < state->prim_channels; j++)
    {
        int source_channel;

        /* Transmitted only if joint subband coding enabled */
        if (state->joint_intensity[j] > 0)
        {
            int scale = 0;
            source_channel = state->joint_intensity[j] - 1;

            /* Unlike ordinary scale factors, joint indices are absolute. */

            for (k = state->subband_activity[j];
                 k < state->subband_activity[source_channel]; k++)
            {
                if (state->joint_huff[j] < 5)
                {
                    /* huffman encoded */
                    scale = rdts_native_InverseQ (state,
                        rdts_native_scales_129[state->joint_huff[j]]);
                }
                else if (state->joint_huff[j] == 5)
                {
                    scale = rdts_native_bitstream_get (state, 6);
                }
                else if (state->joint_huff[j] == 6)
                {
                    scale = rdts_native_bitstream_get (state, 7);
                }

                scale += 64; /* bias */
                if (scale < 0 || scale > 128) return -1;
                state->joint_scale_factor[j][k] =
                    (float)(rdts_native_joint_scale_factors[scale] / 131072.0);
            }


        }
    }

    /* Stereo downmix coefficients */
    if (state->prim_channels > 2 && state->downmix)
    {
        for (j = 0; j < state->prim_channels; j++)
        {
            state->downmix_coef[j][0] = rdts_native_bitstream_get (state, 7);
            state->downmix_coef[j][1] = rdts_native_bitstream_get (state, 7);
        }
    }

    /* Dynamic range coefficient */
    if (state->dynrange) state->dynrange_coef = rdts_native_bitstream_get (state, 8);

    /* Side information CRC check word */
    if (state->crc_present)
    {
        rdts_native_bitstream_get (state, 16);
    }

    /*
     * Primary audio data arrays
     */

    /* VQ encoded high frequency subbands */
    for (j = 0; j < state->prim_channels; j++)
    {
        for (k = state->vq_start_subband[j];
             k < state->subband_activity[j]; k++)
        {
            /* 1 vector -> 32 samples */
            state->rdts_native_high_freq_vq[j][k] = rdts_native_bitstream_get (state, 10);

        }
    }

    /* Low frequency effect data */
    if (state->lfe)
    {
        /* LFE samples */
        int lfe_samples = 2 * state->lfe * state->subsubframes;
        double lfe_scale;

        for (j = 8; j < 8 + lfe_samples; j++)
        {
            /* Signed 8 bits int */
            state->lfe_data[j] =
                (double)rdts_native_bitstream_get (state, 8);
            if (state->lfe_data[j] >= 128) state->lfe_data[j] -= 256;
        }

        /* Scale factor index */
        {
            unsigned scale_index = rdts_native_bitstream_get(state, 8);
            if (scale_index >= 128) return -1;
            state->lfe_scale_factor = rdts_native_scale_factor_quant7[scale_index];
        }

        /* Quantization step size * scale factor */
        lfe_scale = 0.035 * state->lfe_scale_factor;

        for (j = 8; j < 8 + lfe_samples; j++)
            state->lfe_data[j] *= lfe_scale;


    }

    return 0;
}

static int rdts_native_dca_subsubframe (rdts_native_state_t * state)
{
    int k, l;
    int subsubframe = state->current_subsubframe;

    const int *quant_step_table;

    /* FIXME */
    double (*subband_samples)[DCA_SUBBANDS][8] = state->subband_work;

    /*
     * Audio data
     */

    /* Select quantization step size table */
    if (state->bit_rate == 0x1f)
        quant_step_table = rdts_native_lossless_quant;
    else
        quant_step_table = rdts_native_lossy_quant;

    for (k = 0; k < state->prim_channels; k++)
    {
        for (l = 0; l < state->vq_start_subband[k] ; l++)
        {
            int m;

            /* Select the mid-tread linear quantizer */
            int abits = state->bitalloc[k][l];

            double quant_step_size = quant_step_table[abits] / 4194304.0;
            double rscale;

            /*
             * Determine quantization index code book and its type
             */

            /* Select quantization index code book */
            int sel = state->quant_index_huffman[k][abits];

            /* Determine its type */
            int q_type = 1; /* (Assume Huffman type by default) */
            if (abits >= 11 || !rdts_native_bitalloc_select[abits][sel])
            {
                /* Not Huffman type */
                if (abits <= 7) q_type = 3; /* Block code */
                else q_type = 2; /* No further encoding */
            }

            if (abits == 0) q_type = 0; /* No bits allocated */

            /*
             * Extract bits from the bit stream
             */
            switch (q_type)
            {
            case 0: /* No bits allocated */
                for (m=0; m<8; m++)
                    subband_samples[k][l][m] = 0;
                break;

            case 1: /* Huffman code */
                for (m=0; m<8; m++)
                    subband_samples[k][l][m] =
                        rdts_native_InverseQ (state, rdts_native_bitalloc_select[abits][sel]);
                break;

            case 2: /* No further encoding */
                for (m=0; m<8; m++)
                {
                    /* Extract (signed) quantization index */
                    int q_index = rdts_native_bitstream_get (state, abits - 3);
                    if( q_index & (1 << (abits - 4)) )
                    {
                        q_index = (1 << (abits - 3)) - q_index;
                        q_index = -q_index;
                    }
                    subband_samples[k][l][m] = q_index;
                }
                break;

            case 3: /* Block code */
                {
                    int block_code1, block_code2, size, levels;
                    int block[8];

                    switch (abits)
                    {
                    case 1:
                        size = 7;
                        levels = 3;
                        break;
                    case 2:
                        size = 10;
                        levels = 5;
                        break;
                    case 3:
                        size = 12;
                        levels = 7;
                        break;
                    case 4:
                        size = 13;
                        levels = 9;
                        break;
                    case 5:
                        size = 15;
                        levels = 13;
                        break;
                    case 6:
                        size = 17;
                        levels = 17;
                        break;
                    case 7:
                    default:
                        size = 19;
                        levels = 25;
                        break;
                    }

                    block_code1 = rdts_native_bitstream_get (state, size);
                    /* Should test return value */
                    if (!rdts_native_decode_blockcode (block_code1, levels, block)) return -1;
                    block_code2 = rdts_native_bitstream_get (state, size);
                    if (!rdts_native_decode_blockcode (block_code2, levels, &block[4])) return -1;
                    for (m=0; m<8; m++)
                        subband_samples[k][l][m] = block[m];

                }
                break;

            default: /* Undefined */
                /* reported through the decode result */
                return -1;
            }

            /*
             * Account for quantization step and scale factor
             */

            /* Deal with transients */
            if (state->transition_mode[k][l] &&
                subsubframe >= state->transition_mode[k][l])
                rscale = quant_step_size * state->scale_factor[k][l][1];
            else
                rscale = quant_step_size * state->scale_factor[k][l][0];

            /* Adjustment */
            rscale *= state->scalefactor_adj[k][abits];
            for (m=0; m<8; m++) subband_samples[k][l][m] *= rscale;

            /*
             * Inverse ADPCM if in prediction mode
             */
            if (state->prediction_mode[k][l])
            {
                int n;
                for (m=0; m<8; m++)
                {
                    for (n=1; n<=4; n++)
                        if (m-n >= 0)
                            subband_samples[k][l][m] +=
                              (rdts_native_adpcm_vb[state->prediction_vq[k][l]][n-1] *
                                subband_samples[k][l][m-n]/8192);
                        else if (state->predictor_history)
                            subband_samples[k][l][m] +=
                              (rdts_native_adpcm_vb[state->prediction_vq[k][l]][n-1] *
                               state->subband_samples_hist[k][l][m-n+4]/8192);
                }
            }
        }

        /*
         * Decode VQ encoded high frequencies
         */
        for (l = state->vq_start_subband[k];
             l < state->subband_activity[k]; l++)
        {
            /* 1 vector -> 32 samples but we only need the 8 samples
             * for this subsubframe. */
            int m;

            if (!(state->debug_flag & 0x01))
            {
                /* reported through the decode result */
                state->debug_flag |= 0x01;
            }

            for (m=0; m<8; m++)
            {
                subband_samples[k][l][m] =
                    rdts_native_high_freq_vq[state->rdts_native_high_freq_vq[k][l]][subsubframe*8+m]
                        * (double)state->scale_factor[k][l][0] / 16.0;
            }
        }
    }

    /* Check for DSYNC after subsubframe */
    if (state->aspf || subsubframe == state->subsubframes - 1)
    {
        if (0xFFFF == rdts_native_bitstream_get (state, 16)) /* 0xFFFF */
        {
        }
        else
        {
            return -1;
        }
    }

    /* Preserve every synthesized band: a VQ band may use ADPCM next. */
    for (k = 0; k < state->prim_channels; k++)
    {
        for (l = 0; l < DCA_SUBBANDS ; l++)
        {
            int m;
            for (m = 0; m < 4; m++)
                state->subband_samples_hist[k][l][m] =
                    l < state->subband_activity[k] ? subband_samples[k][l][4+m] : 0.0;
        }
    }

    /* Jointly coded high bands use the earlier source channel's decoded
     * spectrum. Keep the coded activity counts unchanged for the next header. */
    for (k = 0; k < state->prim_channels; k++)
        if (state->joint_intensity[k])
        {
            int source = state->joint_intensity[k] - 1;
            for (l = state->subband_activity[k]; l < state->subband_activity[source]; l++)
            {
                int m;
                for (m = 0; m < 8; m++)
                    subband_samples[k][l][m] = subband_samples[source][l][m]
                        * state->joint_scale_factor[k][l];
            }
        }

    /* 32 subbands QMF */
    for (k = 0; k < state->prim_channels; k++)
    {
        rdts_native_qmf_32_subbands (state, k, subband_samples[k], &state->samples[256*k]);
    }

    /* Generate LFE samples for this subsubframe FIXME!!! */
    if (state->output & DCA_LFE)
    {
        int i_channels = rdts_native_dca_channels[state->output & DCA_CHANNEL_MASK];

        rdts_native_lfe_interpolation_fir (state->lfe, 2 * state->lfe,
                               state->lfe_data + 8 +
                               2 * state->lfe * subsubframe,
                               &state->samples[256*i_channels], state->bias);
        /* Outputs 20bits pcm samples */
    }

    return 0;
}

static int rdts_native_dca_subframe_footer (rdts_native_state_t * state)
{
    int aux_data_count = 0, i;

    /*
     * Unpack optional information
     */

    /* Time code stamp */
    if (state->timestamp) rdts_native_bitstream_get (state, 32);

    /* Auxiliary data byte count */
    if (state->aux_data) aux_data_count = rdts_native_bitstream_get (state, 6);

    /* Auxiliary data bytes */
    for(i = 0; i < aux_data_count; i++)
        rdts_native_bitstream_get (state, 8);

    /* Optional CRC check bytes */
    if (state->crc_present && (state->downmix || state->dynrange))
        rdts_native_bitstream_get (state, 16);

    return 0;
}

static int rdts_native_dca_block (rdts_native_state_t * state)
{
    /* Sanity check */
    if (state->current_subframe >= state->subframes)
    {
        /* reported through the decode result */
        return -1;
    }

    if (!state->current_subsubframe)
    {
        /* Read subframe header */
        if (rdts_native_dca_subframe_header (state)) return -1;
    }

    /* Read subsubframe */
    if (rdts_native_dca_subsubframe (state)) return -1;

    /* Update state */
    state->current_subsubframe++;
    if (state->current_subsubframe >= state->subsubframes)
    {
        /* Seven preceding samples are needed by the 64x LFE FIR, even
         * when a subframe supplies only four. Keep a fixed eight-sample
         * history and roll it at each audio subframe, not just frame end. */
        if (state->lfe)
            memmove(state->lfe_data,
                    state->lfe_data + 2 * state->lfe * state->subsubframes,
                    8 * sizeof(state->lfe_data[0]));
        state->current_subsubframe = 0;
        state->current_subframe++;
    }
    if (state->current_subframe >= state->subframes)
    {
        /* Read subframe footer */
        if (rdts_native_dca_subframe_footer (state)) return -1;
    }

    return 0;
}

/* Very compact version of the block code decoder that does not use table
 * look-up but is slightly slower */
static int rdts_native_decode_blockcode( int code, int levels, int *values )
{
    int i;
    int offset = (levels - 1) >> 1;

    for (i = 0; i < 4; i++)
    {
        values[i] = (code % levels) - offset;
        code /= levels;
    }

    if (code == 0)
        return 1;
    else
    {
        /* reported through the decode result */
        return 0;
    }
}

static void rdts_native_pre_calc_cosmod( rdts_native_state_t * state )
{
    int i, j, k;

    for (j=0,k=0;k<16;k++)
        for (i=0;i<16;i++)
            state->cos_mod[j++] = cos((2*i+1)*(2*k+1)*RDTS_NATIVE_PI/64);

    for (k=0;k<16;k++)
        for (i=0;i<16;i++)
            state->cos_mod[j++] = cos((i)*(2*k+1)*RDTS_NATIVE_PI/32);

    for (k=0;k<16;k++)
        state->cos_mod[j++] = 0.25/(2*cos((2*k+1)*RDTS_NATIVE_PI/128));

    for (k=0;k<16;k++)
        state->cos_mod[j++] = -0.25/(2.0*sin((2*k+1)*RDTS_NATIVE_PI/128));
}

static void rdts_native_qmf_32_subbands (rdts_native_state_t * state, int chans,
                             double samples_in[32][8], rdts_native_sample_t *samples_out)
{
    static const double scale = 1.4142135623730951 /* sqrt(2) */ * 32768.0;
    const double *prCoeff;
    int i, j, k;
    double raXin[32];

    double *subband_fir_hist = state->subband_fir_hist[chans];
    double *subband_fir_hist2 = state->subband_fir_noidea[chans];

    int nChIndex = 0, NumSubband = 32, nStart = 0, nEnd = 8, nSubIndex;
    int active = state->subband_activity[chans];
    if (state->joint_intensity[chans])
    {
        int source = state->joint_intensity[chans] - 1;
        if (active < state->subband_activity[source]) active = state->subband_activity[source];
    }

    /* Select filter */
    if (!state->multirate_inter) /* Non-perfect reconstruction */
        prCoeff = rdts_native_fir_32bands_nonperfect;
    else /* Perfect reconstruction */
        prCoeff = rdts_native_fir_32bands_perfect;

    /* Reconstructed channel sample index */
    for (nSubIndex=nStart; nSubIndex<nEnd; nSubIndex++)
    {
        double A[16], B[16], SUM[16], DIFF[16];

        /* Load in one sample from each subband */
        for (i=0; i<active; i++)
            raXin[i] = samples_in[i][nSubIndex];

        /* Clear inactive subbands */
        for (i=active; i<NumSubband; i++)
            raXin[i] = 0.0;

        /* Multiply by cosine modulation coefficients and
         * create temporary arrays SUM and DIFF */
        for (j=0,k=0;k<16;k++)
        {
            A[k] = 0.0;
            for (i=0;i<16;i++)
                A[k]+=(raXin[2*i]+raXin[2*i+1])*state->cos_mod[j++];
        }

        for (k=0;k<16;k++)
        {
            B[k] = 0.0;
            for (i=0;i<16;i++)
            {
                if(i>0) B[k]+=(raXin[2*i]+raXin[2*i-1])*state->cos_mod[j++];
                else B[k]+=(raXin[2*i])*state->cos_mod[j++];
            }
            SUM[k]=A[k]+B[k];
            DIFF[k]=A[k]-B[k];
        }

        /* Store history */
        for (k=0;k<16;k++)
            subband_fir_hist[k]=state->cos_mod[j++]*SUM[k];
        for (k=0;k<16;k++)
            subband_fir_hist[32-k-1]=state->cos_mod[j++]*DIFF[k];
        /* Multiply by filter coefficients */
        for (k=31,i=0;i<32;i++,k--)
            for (j=0;j<512;j+=64)
                subband_fir_hist2[i] += prCoeff[i+j]*
                   (subband_fir_hist[i+j] - subband_fir_hist[j+k]);
        for (k=31,i=0;i<32;i++,k--)
            for (j=0;j<512;j+=64)
                subband_fir_hist2[32+i] += prCoeff[32+i+j]*
                    (-subband_fir_hist[i+j] - subband_fir_hist[j+k]);

        /* Create 32 PCM output samples */
        for (i=0;i<32;i++)
            samples_out[nChIndex++] = subband_fir_hist2[i] / scale;

        /* Update working arrays */
        for (i=511;i>=32;i--)
            subband_fir_hist[i] = subband_fir_hist[i-32];
        for (i=0;i<NumSubband;i++)
            subband_fir_hist2[i] = subband_fir_hist2[i+32];
        for (i=0;i<NumSubband;i++)
            subband_fir_hist2[i+32] = 0.0;
    }
}

static void rdts_native_lfe_interpolation_fir (int nDecimationSelect, int nNumDeciSample,
                                   double *samples_in, rdts_native_sample_t *samples_out,
                                   rdts_native_sample_t bias)
{
    /* samples_in: An array holding decimated samples.
     *   Samples in current subframe starts from samples_in[0],
     *   while samples_in[-1], samples_in[-2], ..., stores samples
     *   from last subframe as history.
     *
     * samples_out: An array holding interpolated samples
     */

    static const double scale = 8388608.0;
    int nDeciFactor, k, J;
    const double *prCoeff;

    int NumFIRCoef = 512; /* Number of FIR coefficients */
    int nInterpIndex = 0; /* Index to the interpolated samples */
    int nDeciIndex;

    /* Select decimation filter */
    if (nDecimationSelect==1)
    {
        /* 128 decimation */
        nDeciFactor = 128;
        /* Pointer to the FIR coefficients array */
        prCoeff = rdts_native_lfe_fir_128;
    } else {
        /* 64 decimation */
        nDeciFactor = 64;
        prCoeff = rdts_native_lfe_fir_64;
    }

    /* Interpolation */
    for (nDeciIndex=0; nDeciIndex<nNumDeciSample; nDeciIndex++)
    {
        /* One decimated sample generates nDeciFactor interpolated ones */
        for (k=0; k<nDeciFactor; k++)
        {
            /* Clear accumulation */
            double rTmp = 0.0;

            /* Accumulate */
            for (J=0; J<NumFIRCoef/nDeciFactor; J++)
                rTmp += samples_in[nDeciIndex-J]*prCoeff[k+J*nDeciFactor];

            /* Save interpolated samples */
            samples_out[nInterpIndex++] = rTmp / scale + bias;
        }
    }
}


/* Sum/difference transforms act on the two reconstructed speaker signals. */
static void rdts_native_sumdiff(rdts_native_state_t *d, unsigned first)
{
    unsigned n;
    for (n = 0; n < 256; n++)
    {
        float a = d->samples[first * 256 + n];
        float b = d->samples[(first + 1) * 256 + n];
        d->samples[first * 256 + n] = a + b;
        d->samples[(first + 1) * 256 + n] = a - b;
    }
}

/* Public native core API. Input is borrowed until this call returns. */
struct rdts_decoder *rdts_decoder_new(void)
{
    return rdts_native_dca_init();
}

void rdts_decoder_reset(struct rdts_decoder *d)
{
    if (d) memset(d, 0, offsetof(struct rdts_decoder, cos_mod));
}

void rdts_decoder_free(struct rdts_decoder *d)
{
    free(d);
}

static size_t rdts_decode_pcm(struct rdts_decoder *d, const uint8_t *src,
      size_t len, float *out, int16_t *out16, rdts_frame_info_t *info,
      const struct rdts_output *dst)
{
    static const uint32_t rdts_native_source_bits[10][5] = {
        {4,0,0,0,0}, {1,2,0,0,0}, {1,2,0,0,0}, {1,2,0,0,0},
        {1,2,0,0,0}, {4,1,2,0,0}, {1,2,256,0,0},
        {4,1,2,256,0}, {1,2,512,1024,0}, {4,1,2,512,1024}
    };
    rdts_frame_info_t local;
    unsigned map[6], ch, block, blocks, primary;
    uint32_t bit;
    size_t written = 0;
    int flags, previous_lfe;
    rdts_native_level_t level = 1.0f;
    if (!info) info = &local;
    if (!d || !src || rdts_parse_frame_info(src, len, info) != RDTS_OK
          || info->kind != RDTS_KIND_CORE || info->frame_bytes > len
          || info->amode > 9 || !info->samples || (info->blocks & 7))
        return 0;
    if (d->last_rate != info->sample_rate || d->amode != (int)info->amode
          || (d->lfe != 0) != info->lfe)
        rdts_decoder_reset(d);
    d->last_rate = info->sample_rate;
    d->packing = info->packing;
    d->input_size = info->frame_bytes;
    previous_lfe = d->lfe;
    flags = (int)info->amode | (info->lfe ? DCA_LFE : 0);
    if (rdts_native_dca_frame(d, src, &flags, &level, 0.0f) || d->broken
          || d->lfe > 2 || d->samples_deficit != 32
          || d->prim_channels != (int)(info->channels - (info->lfe ? 1 : 0)))
        goto invalid;
    if (previous_lfe != d->lfe) memset(d->lfe_data, 0, sizeof(d->lfe_data));
    primary = (unsigned)d->prim_channels;
    ch = 0;
    for (bit = 1; bit <= 1024; bit <<= 1)
    {
        unsigned input;
        if (!(info->layout & bit)) continue;
        if (bit == 8) input = primary;
        else
        {
            for (input = 0; input < primary; input++)
                if (rdts_native_source_bits[info->amode][input] == bit) break;
            if (input == primary) goto invalid;
        }
        if (ch >= 6) goto invalid;
        map[ch++] = input;
    }
    if (ch != info->channels) goto invalid;
    if (dst)
    {
        for (ch = 0; ch < dst->channels; ch++)
            if ((unsigned)dst->first[ch] >= info->channels ||
                  (dst->second[ch] >= 0 && (unsigned)dst->second[ch] >= info->channels))
                goto invalid;
    }
    blocks = (info->samples + 255) / 256;
    for (block = 0; block < blocks; block++)
    {
        unsigned sample, count = info->samples - (unsigned)written;
        if (count > 256) count = 256;
        if (rdts_native_dca_block(d) || d->broken) goto invalid;
        if ((d->front_sum && d->amode > 0) || d->amode == 3)
            rdts_native_sumdiff(d, d->amode == 5 || d->amode == 7 || d->amode == 9 ? 1 : 0);
        if (d->surround_sum && d->amode >= 8)
            rdts_native_sumdiff(d, primary - 2);
        for (sample = 0; sample < count; sample++) for (ch = 0; ch < info->channels; ch++)
        {
            float value = d->samples[map[ch] * 256 + sample];
            if (value != value || value > 3.4028234e38f || value < -3.4028234e38f) goto invalid;
            if (out16)
                out16[(written + sample) * info->channels + ch] = audio_transfer_unit_to_s16(value);
            else if (out)
                out[(written + sample) * info->channels + ch] = value;
        }
        /* The native loop still checks every plane, including dropped LFE.
         * Mix from the synthesis planes before the next block reuses them. */
        if (dst)
        {
            for (ch = 0; ch < dst->channels; ch++)
            {
                const float *a = d->samples + map[dst->first[ch]] * 256;
                const float *b = dst->second[ch] < 0 ? NULL :
                      d->samples + map[dst->second[ch]] * 256;
                for (sample = 0; sample < count; sample++)
                {
                    size_t index = (written + sample) * dst->channels + ch;
                    float value = a[sample];
                    if (b) value += b[sample];
                    value *= dst->gain[ch];
                    if (dst->f32) dst->f32[index] = value;
                    else dst->s16[index] = audio_transfer_unit_to_s16(value);
                }
            }
        }
        written += count;
    }
    if (d->current_subframe != d->subframes || d->current_subsubframe) goto invalid;
    d->input = NULL; d->input_size = 0;
    return written;
invalid:
    rdts_decoder_reset(d);
    return 0;
}

size_t rdts_decode_frame(struct rdts_decoder *d, const uint8_t *src,
      size_t len, float *out, rdts_frame_info_t *info)
{
    if (!out) return 0;
    return rdts_decode_pcm(d, src, len, out, NULL, info, NULL);
}

size_t rdts_decode_preroll(struct rdts_decoder *d, const uint8_t *src,
      size_t len, rdts_frame_info_t *info)
{
    return rdts_decode_pcm(d, src, len, NULL, NULL, info, NULL);
}

size_t rdts_decode_frame_s16(struct rdts_decoder *d, const uint8_t *src,
      size_t len, int16_t *out, rdts_frame_info_t *info)
{
    if (!out) return 0;
    return rdts_decode_pcm(d, src, len, NULL, out, info, NULL);
}

size_t rdts_decode_mapped(rdts_decoder_t *d, const uint8_t *src, size_t len,
      const struct rdts_output *dst, rdts_frame_info_t *info)
{
    if (!dst || !dst->channels || dst->channels > 6
          || (dst->f32 == NULL) == (dst->s16 == NULL))
        return 0;
    return rdts_decode_pcm(d, src, len, NULL, NULL, info, dst);
}
