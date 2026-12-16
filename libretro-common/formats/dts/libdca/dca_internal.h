/*
 * dca_internal.h
 * Copyright (C) 2004 Gildas Bazin <gbazin@videolan.org>
 * Copyright (C) 2000-2003 Michel Lespinasse <walken@zoy.org>
 * Copyright (C) 1999-2000 Aaron Holtzman <aholtzma@ess.engr.uvic.ca>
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

#define DCA_SUBFRAMES_MAX (16)
#define DCA_PRIM_CHANNELS_MAX (5)
#define DCA_SUBBANDS (32)
#define DCA_ABITS_MAX (32) /* Should be 28 */
#define DCA_SUBSUBFAMES_MAX (4)
#define DCA_LFE_MAX (3)

struct rdts_decoder {

    /* Frame header */
    int frame_type;             /* type of the current frame */
    int samples_deficit;        /* deficit sample count */
    int crc_present;            /* crc is present in the bitstream */
    int sample_blocks;          /* number of PCM sample blocks */
    int frame_size;             /* primary frame byte size */
    int amode;                  /* audio channels arrangement */
    int sample_rate;            /* audio sampling rate */
    int bit_rate;               /* transmission bit rate */

    int downmix;                /* embedded downmix enabled */
    int dynrange;               /* embedded dynamic range flag */
    int timestamp;              /* embedded time stamp flag */
    int aux_data;               /* auxiliary data flag */
    int hdcd;                   /* source material is mastered in HDCD */
    int ext_descr;              /* extension audio descriptor flag */
    int ext_coding;             /* extended coding flag */
    int aspf;                   /* audio sync word insertion flag */
    int lfe;                    /* low frequency effects flag */
    int predictor_history;      /* predictor history flag */
    int header_crc;             /* header crc check bytes */
    int multirate_inter;        /* multirate interpolator switch */
    int version;                /* encoder software revision */
    int copy_history;           /* copy history */
    int source_pcm_res;         /* source pcm resolution */
    int front_sum;              /* front sum/difference flag */
    int surround_sum;           /* surround sum/difference flag */
    int dialog_norm;            /* dialog normalisation parameter */

    /* Primary audio coding header */
    int subframes;              /* number of subframes */
    int prim_channels;          /* number of primary audio channels */
    /* subband activity count */
    int subband_activity[DCA_PRIM_CHANNELS_MAX];
    /* high frequency vq start subband */
    int vq_start_subband[DCA_PRIM_CHANNELS_MAX];
    /* joint intensity coding index */
    int joint_intensity[DCA_PRIM_CHANNELS_MAX];
    /* transient mode code book */
    int transient_huffman[DCA_PRIM_CHANNELS_MAX];
    /* scale factor code book */
    int scalefactor_huffman[DCA_PRIM_CHANNELS_MAX];
    /* bit allocation quantizer select */
    int bitalloc_huffman[DCA_PRIM_CHANNELS_MAX];
    /* quantization index codebook select */
    int quant_index_huffman[DCA_PRIM_CHANNELS_MAX][DCA_ABITS_MAX];
    /* scale factor adjustment */
    float scalefactor_adj[DCA_PRIM_CHANNELS_MAX][DCA_ABITS_MAX];

    /* Primary audio coding side information */
    int subsubframes;           /* number of subsubframes */
    int partial_samples;        /* partial subsubframe samples count */
    /* prediction mode (ADPCM used or not) */
    int prediction_mode[DCA_PRIM_CHANNELS_MAX][DCA_SUBBANDS];
    /* prediction VQ coefs */
    int prediction_vq[DCA_PRIM_CHANNELS_MAX][DCA_SUBBANDS];
    /* bit allocation index */
    int bitalloc[DCA_PRIM_CHANNELS_MAX][DCA_SUBBANDS];
    /* transition mode (transients) */
    int transition_mode[DCA_PRIM_CHANNELS_MAX][DCA_SUBBANDS];
    /* scale factors (2 if transient)*/
    int scale_factor[DCA_PRIM_CHANNELS_MAX][DCA_SUBBANDS][2];
    /* joint subband scale factors codebook */
    int joint_huff[DCA_PRIM_CHANNELS_MAX];
    /* joint subband scale factors */
    float joint_scale_factor[DCA_PRIM_CHANNELS_MAX][DCA_SUBBANDS];
    /* stereo downmix coefficients */
    int downmix_coef[DCA_PRIM_CHANNELS_MAX][2];
    /* dynamic range coefficient */
    int dynrange_coef;

    /* VQ encoded high frequency subbands */
    int rdts_native_high_freq_vq[DCA_PRIM_CHANNELS_MAX][DCA_SUBBANDS];

    /* Low frequency effect data */
    double lfe_data[8 + 4 * DCA_SUBSUBFAMES_MAX];
    int lfe_scale_factor;

    /* Subband samples history (for ADPCM) */
    double subband_samples_hist[DCA_PRIM_CHANNELS_MAX][DCA_SUBBANDS][4];
    double subband_fir_hist[DCA_PRIM_CHANNELS_MAX][512];
    double subband_fir_noidea[DCA_PRIM_CHANNELS_MAX][64];

    /* Audio output */
    rdts_native_level_t clev;            /* centre channel mix level */
    rdts_native_level_t slev;            /* surround channels mix level */

    int output;              /* type of output */
    rdts_native_level_t level;           /* output level */
    rdts_native_sample_t bias;           /* output bias */

    rdts_native_sample_t samples[256 * 6]; /* owned block output */
    double subband_work[DCA_PRIM_CHANNELS_MAX][DCA_SUBBANDS][8];
    rdts_native_sample_t * unused_samples;      /* pointer to the internal audio samples buffer */
    int downmixed;

    int dynrnge;             /* apply dynamic range */
    rdts_native_level_t dynrng;          /* dynamic range */
    void * dynrngdata;       /* dynamic range callback funtion and data */
    rdts_native_level_t (* dynrngcall) (rdts_native_level_t range, void * dynrngdata);

    /* Bitstream handling */
    const uint8_t *input;
    size_t input_size, input_bit;
    enum rdts_packing packing;
    int broken;
    uint32_t * buffer_start;
    uint32_t bits_left;
    uint32_t current_word;
    int      word_mode;         /* 16/14 bits word format (1 -> 16, 0 -> 14) */
    int      bigendian_mode;    /* endianness (1 -> be, 0 -> le) */

    /* Current position in DTS frame */
    int current_subframe;
    int current_subsubframe;

    unsigned last_rate;

    /* Pre-calculated cosine modulation coefs for the QMF */
    double cos_mod[544];

    /* Debug flag */
    int debug_flag;
};
